/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
/*
 * dijun_mali_p3_dlopen_probe.c - Stage P3 Pure Zero-LD_LIBRARY_PATH dlopen Probe
 *
 * Strictly simulates a normal OHOS client process:
 *   - ZERO direct DT_NEEDED dependency on libdijun_mali_hybris.so (libc.so only)
 *   - ZERO DT_RUNPATH on this executable
 *   - ZERO LD_LIBRARY_PATH in spawned test child environments
 *   - Directly dlopen()s /vendor/lib64/passthrough/libEGL_impl.so,
 *     /vendor/lib64/passthrough/libGLESv2_impl.so, and /vendor/lib64/libvulkan_panfrost.so
 *
 * Verifies 3 Stage P3 capabilities under reversible MS_BIND + grayscale policy:
 *   1. Whitelisted primary_proc (dijun_mali_p3_dlopen_probe) -> Mali-Hybris EGL/GLESv2
 *      64x64 offscreen Pbuffer render readback + Vulkan physical/logical device check.
 *   2. Disguised non-whitelisted argv[0] (default=panvk) AND explicit fallback_proc
 *      override -> PanVK/Zink fallback EGL/GLESv2 Pbuffer render readback + Vulkan check.
 *   3. Isolated gpu_auto_fallback.list circuit-breaker: fault-injected Mali launch
 *      auto-falls back in-process and persists proc name to isolated list; next launch
 *      with healthy Mali path automatically downgrades to PanVK/Zink.
 */

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

/* Minimal self-contained EGL / GLESv2 / Vulkan 1.1 ABI definitions */
typedef unsigned int GLenum;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef unsigned char GLubyte;

typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef int32_t EGLint;
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef void *EGLNativeDisplayType;

#define EGL_DEFAULT_DISPLAY             ((EGLNativeDisplayType)0)
#define EGL_NO_DISPLAY                  ((EGLDisplay)0)
#define EGL_NO_CONTEXT                  ((EGLContext)0)
#define EGL_NO_SURFACE                  ((EGLSurface)0)
#define EGL_FALSE                       0U
#define EGL_TRUE                        1U
#define EGL_SURFACE_TYPE                0x3033
#define EGL_PBUFFER_BIT                 0x0001
#define EGL_RENDERABLE_TYPE             0x3040
#define EGL_OPENGL_ES2_BIT              0x0004
#define EGL_OPENGL_ES_API               0x30A0
#define EGL_RED_SIZE                    0x3024
#define EGL_GREEN_SIZE                  0x3023
#define EGL_BLUE_SIZE                   0x3022
#define EGL_ALPHA_SIZE                  0x3021
#define EGL_WIDTH                       0x3057
#define EGL_HEIGHT                      0x3056
#define EGL_NONE                        0x3038
#define EGL_VENDOR                      0x3053
#define EGL_CONTEXT_CLIENT_VERSION      0x3098

#define GL_COLOR_BUFFER_BIT             0x00004000U
#define GL_UNSIGNED_BYTE                0x1401U
#define GL_RGBA                         0x1908U
#define GL_RENDERER                     0x1F01U
#define GL_VERSION                      0x1F02U

typedef int32_t VkResult;
typedef uint32_t VkFlags;
typedef void *VkInstance;
typedef void *VkPhysicalDevice;
typedef void *VkDevice;
typedef void *(*PFN_vkVoidFunction)(void);

#define VK_SUCCESS                      0
#define VK_MAKE_VER(maj, min, pat)      ((((uint32_t)(maj)) << 22) | (((uint32_t)(min)) << 12) | ((uint32_t)(pat)))

typedef struct vk_app_info {
    int32_t sType;
    uint32_t pad0;
    const void *pNext;
    const char *pApplicationName;
    uint32_t applicationVersion;
    const char *pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
    uint32_t pad1;
} vk_app_info_t;

typedef struct vk_inst_ci {
    int32_t sType;
    uint32_t pad0;
    const void *pNext;
    VkFlags flags;
    const vk_app_info_t *pApplicationInfo;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
} vk_inst_ci_t;

typedef struct vk_phys_dev_props {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char     deviceName[256];
    uint8_t  pipelineCacheUUID[16];
    uint8_t  limits_and_sparse[1024];
} vk_phys_dev_props_t;

typedef struct vk_queue_fam_props {
    VkFlags  queueFlags;
    uint32_t queueCount;
    uint32_t timestampValidBits;
    uint32_t minImageTransferGranularity[3];
} vk_queue_fam_props_t;

typedef struct vk_dev_q_ci {
    int32_t sType;
    uint32_t pad0;
    const void *pNext;
    VkFlags flags;
    uint32_t queueFamilyIndex;
    uint32_t queueCount;
    uint32_t pad1;
    const float *pQueuePriorities;
} vk_dev_q_ci_t;

typedef struct vk_dev_ci {
    int32_t sType;
    uint32_t pad0;
    const void *pNext;
    VkFlags flags;
    uint32_t queueCreateInfoCount;
    const vk_dev_q_ci_t *pQueueCreateInfos;
    uint32_t enabledLayerCount;
    const char *const *ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char *const *ppEnabledExtensionNames;
    const void *pEnabledFeatures;
} vk_dev_ci_t;

static const char *get_target_so(const char *env_key, const char *def_path) {
    const char *v = getenv(env_key);
    return (v && v[0]) ? v : def_path;
}

static void read_self_cmdline0(char *out, size_t cap) {
    if (!out || cap == 0) return;
    snprintf(out, cap, "unknown");
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    char buf[256];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n > 0) {
        buf[n] = '\0';
        const char *base = strrchr(buf, '/');
        snprintf(out, cap, "%s", base ? base + 1 : buf);
    }
}

static int is_panvk_zink_gl(const char *egl_vendor, const char *gl_ren, const char *gl_ver) {
    if (egl_vendor && strstr(egl_vendor, "Mesa") != NULL) return 1;
    if (gl_ren && (strstr(gl_ren, "zink") != NULL || strstr(gl_ren, "Zink") != NULL ||
                   strstr(gl_ren, "Mesa") != NULL || strstr(gl_ren, "PANVK") != NULL ||
                   strstr(gl_ren, "MC16") != NULL)) {
        return 1;
    }
    if (gl_ver && strstr(gl_ver, "Mesa") != NULL) return 1;
    return 0;
}

static int is_mali_proprietary_gl(const char *egl_vendor, const char *gl_ren, const char *gl_ver) {
    if (is_panvk_zink_gl(egl_vendor, gl_ren, gl_ver)) return 0;
    if (gl_ren && strstr(gl_ren, "Mali") != NULL) return 1;
    return 0;
}

static int is_panvk_vk(const char *dev_name) {
    if (!dev_name || !dev_name[0]) return 0;
    return (strstr(dev_name, "MC16") != NULL ||
            strstr(dev_name, "PanVK") != NULL ||
            strstr(dev_name, "panvk") != NULL ||
            strstr(dev_name, "Mesa") != NULL);
}

static int is_mali_proprietary_vk(const char *dev_name) {
    if (!dev_name || !dev_name[0]) return 0;
    if (is_panvk_vk(dev_name)) return 0;
    return (strstr(dev_name, "Mali-G925") != NULL || strstr(dev_name, "Mali") != NULL);
}

static int run_vk_dlopen_check(const char *vk_path, int expect_mali,
                               char *out_dev, size_t dev_cap,
                               uint32_t *out_api, uint32_t *out_drv) {
    snprintf(out_dev, dev_cap, "none");
    *out_api = 0U;
    *out_drv = 0U;

    void *vk_so = dlopen(vk_path, RTLD_NOW | RTLD_LOCAL);
    if (!vk_so) {
        fprintf(stderr, "[p3_probe] dlopen(%s) failed: %s\n", vk_path, dlerror());
        return 0;
    }

    typedef VkResult (*pfn_neg)(uint32_t *);
    typedef PFN_vkVoidFunction (*pfn_gipa)(VkInstance, const char *);
    pfn_neg fn_neg = (pfn_neg)dlsym(vk_so, "vk_icdNegotiateLoaderICDInterfaceVersion");
    pfn_gipa fn_gipa = (pfn_gipa)dlsym(vk_so, "vk_icdGetInstanceProcAddr");
    if (!fn_neg || !fn_gipa) {
        fprintf(stderr, "[p3_probe] missing vk_icd* symbols in %s\n", vk_path);
        return 0;
    }

    uint32_t icd_ver = 5U;
    if (fn_neg(&icd_ver) != VK_SUCCESS) {
        fprintf(stderr, "[p3_probe] vk_icdNegotiateLoaderICDInterfaceVersion failed\n");
        return 0;
    }

    typedef VkResult (*pfn_CreateInstance)(const vk_inst_ci_t *, const void *, VkInstance *);
    typedef void     (*pfn_DestroyInstance)(VkInstance, const void *);
    typedef VkResult (*pfn_EnumPhysDevs)(VkInstance, uint32_t *, VkPhysicalDevice *);
    typedef void     (*pfn_GetPhysProps)(VkPhysicalDevice, vk_phys_dev_props_t *);
    typedef void     (*pfn_GetQFProps)(VkPhysicalDevice, uint32_t *, vk_queue_fam_props_t *);
    typedef VkResult (*pfn_CreateDevice)(VkPhysicalDevice, const vk_dev_ci_t *, const void *, VkDevice *);
    typedef PFN_vkVoidFunction (*pfn_GDPA)(VkDevice, const char *);
    typedef void     (*pfn_DestroyDevice)(VkDevice, const void *);

    pfn_CreateInstance fn_ci = (pfn_CreateInstance)fn_gipa(NULL, "vkCreateInstance");
    if (!fn_ci) {
        fprintf(stderr, "[p3_probe] missing vkCreateInstance\n");
        return 0;
    }

    vk_app_info_t app;
    memset(&app, 0, sizeof(app));
    app.sType = 0;
    app.pApplicationName = "dijun_mali_p3_dlopen_probe";
    app.applicationVersion = 1U;
    app.pEngineName = "dijun_p3";
    app.engineVersion = 1U;
    app.apiVersion = VK_MAKE_VER(1, 1, 0);

    vk_inst_ci_t ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = 1;
    ici.pApplicationInfo = &app;

    VkInstance inst = NULL;
    if (fn_ci(&ici, NULL, &inst) != VK_SUCCESS || !inst) {
        fprintf(stderr, "[p3_probe] vkCreateInstance failed\n");
        return 0;
    }

    pfn_DestroyInstance fn_di = (pfn_DestroyInstance)fn_gipa(inst, "vkDestroyInstance");
    pfn_EnumPhysDevs fn_epd = (pfn_EnumPhysDevs)fn_gipa(inst, "vkEnumeratePhysicalDevices");
    pfn_GetPhysProps fn_gpp = (pfn_GetPhysProps)fn_gipa(inst, "vkGetPhysicalDeviceProperties");
    pfn_GetQFProps fn_gqfp = (pfn_GetQFProps)fn_gipa(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    pfn_CreateDevice fn_cd = (pfn_CreateDevice)fn_gipa(inst, "vkCreateDevice");
    pfn_GDPA fn_gdpa = (pfn_GDPA)fn_gipa(inst, "vkGetDeviceProcAddr");

    int ok = 0;
    uint32_t pd_cnt = 0U;
    VkPhysicalDevice pds[8] = {0};
    if (fn_epd && fn_gpp && fn_epd(inst, &pd_cnt, NULL) == VK_SUCCESS && pd_cnt > 0U) {
        if (pd_cnt > 8U) pd_cnt = 8U;
        if (fn_epd(inst, &pd_cnt, pds) == VK_SUCCESS) {
            vk_phys_dev_props_t pr;
            memset(&pr, 0, sizeof(pr));
            fn_gpp(pds[0], &pr);
            snprintf(out_dev, dev_cap, "%s", pr.deviceName);
            *out_api = pr.apiVersion;
            *out_drv = pr.driverVersion;

            int engine_ok = expect_mali ? is_mali_proprietary_vk(pr.deviceName)
                                        : is_panvk_vk(pr.deviceName);
            int dev_ok = 0;
            if (engine_ok && fn_cd && fn_gdpa) {
                uint32_t qfi = 0U;
                if (fn_gqfp) {
                    uint32_t qcnt = 0U;
                    vk_queue_fam_props_t qfs[16];
                    memset(qfs, 0, sizeof(qfs));
                    fn_gqfp(pds[0], &qcnt, NULL);
                    if (qcnt > 16U) qcnt = 16U;
                    fn_gqfp(pds[0], &qcnt, qfs);
                    for (uint32_t i = 0; i < qcnt; ++i) {
                        if ((qfs[i].queueFlags & 0x3U) != 0U && qfs[i].queueCount > 0U) {
                            qfi = i;
                            break;
                        }
                    }
                }
                float prio = 1.0f;
                vk_dev_q_ci_t qci;
                memset(&qci, 0, sizeof(qci));
                qci.sType = 2;
                qci.queueFamilyIndex = qfi;
                qci.queueCount = 1U;
                qci.pQueuePriorities = &prio;

                vk_dev_ci_t dci;
                memset(&dci, 0, sizeof(dci));
                dci.sType = 3;
                dci.queueCreateInfoCount = 1U;
                dci.pQueueCreateInfos = &qci;

                VkDevice dev = NULL;
                if (fn_cd(pds[0], &dci, NULL, &dev) == VK_SUCCESS && dev) {
                    pfn_DestroyDevice fn_dd = (pfn_DestroyDevice)fn_gdpa(dev, "vkDestroyDevice");
                    if (fn_dd) fn_dd(dev, NULL);
                    dev_ok = 1;
                }
            }
            ok = engine_ok && dev_ok;
        }
    }

    if (fn_di) fn_di(inst, NULL);
    /* Keep vk_so mapped until child exit to avoid musl pthread_atfork unmap hazards */
    return ok;
}

static int run_child_dlopen_case(const char *tag, int expect_mali,
                                 uint8_t exp_r, uint8_t exp_g, uint8_t exp_b) {
    const char *ldp = getenv("LD_LIBRARY_PATH");
    if (ldp && ldp[0]) {
        printf("%s=FAIL ld_library_path_must_be_unset got=\"%s\"\n", tag, ldp);
        return 1;
    }

    char proc[128];
    read_self_cmdline0(proc, sizeof(proc));

    const char *egl_path = get_target_so("DIJUN_P3_EGL_SO", "/vendor/lib64/passthrough/libEGL_impl.so");
    const char *gles_path = get_target_so("DIJUN_P3_GLESV2_SO", "/vendor/lib64/passthrough/libGLESv2_impl.so");
    const char *vk_path = get_target_so("DIJUN_P3_VK_SO", "/vendor/lib64/libvulkan_panfrost.so");

    void *egl_so = dlopen(egl_path, RTLD_NOW | RTLD_LOCAL);
    if (!egl_so) {
        printf("%s=FAIL proc=%s dlopen_egl=\"%s\" err=\"%s\"\n", tag, proc, egl_path, dlerror());
        return 1;
    }
    void *gles_so = dlopen(gles_path, RTLD_NOW | RTLD_LOCAL);
    if (!gles_so) {
        printf("%s=FAIL proc=%s dlopen_gles=\"%s\" err=\"%s\"\n", tag, proc, gles_path, dlerror());
        return 1;
    }

    typedef EGLDisplay  (*pfn_eglGetDisplay)(EGLNativeDisplayType);
    typedef EGLBoolean  (*pfn_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
    typedef EGLBoolean  (*pfn_eglBindAPI)(EGLenum);
    typedef EGLBoolean  (*pfn_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    typedef EGLSurface  (*pfn_eglCreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
    typedef EGLContext  (*pfn_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    typedef EGLBoolean  (*pfn_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    typedef const char *(*pfn_eglQueryString)(EGLDisplay, EGLint);
    typedef EGLBoolean  (*pfn_eglDestroySurface)(EGLDisplay, EGLSurface);
    typedef EGLBoolean  (*pfn_eglDestroyContext)(EGLDisplay, EGLContext);
    typedef EGLBoolean  (*pfn_eglTerminate)(EGLDisplay);

    typedef const GLubyte *(*pfn_glGetString)(GLenum);
    typedef void (*pfn_glViewport)(GLint, GLint, GLsizei, GLsizei);
    typedef void (*pfn_glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    typedef void (*pfn_glClear)(GLbitfield);
    typedef void (*pfn_glFinish)(void);
    typedef void (*pfn_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);

    pfn_eglGetDisplay fn_gd = (pfn_eglGetDisplay)dlsym(egl_so, "eglGetDisplay");
    pfn_eglInitialize fn_init = (pfn_eglInitialize)dlsym(egl_so, "eglInitialize");
    pfn_eglBindAPI fn_bapi = (pfn_eglBindAPI)dlsym(egl_so, "eglBindAPI");
    pfn_eglChooseConfig fn_cc = (pfn_eglChooseConfig)dlsym(egl_so, "eglChooseConfig");
    pfn_eglCreatePbufferSurface fn_pb = (pfn_eglCreatePbufferSurface)dlsym(egl_so, "eglCreatePbufferSurface");
    pfn_eglCreateContext fn_ctx = (pfn_eglCreateContext)dlsym(egl_so, "eglCreateContext");
    pfn_eglMakeCurrent fn_mc = (pfn_eglMakeCurrent)dlsym(egl_so, "eglMakeCurrent");
    pfn_eglQueryString fn_qs = (pfn_eglQueryString)dlsym(egl_so, "eglQueryString");
    pfn_eglDestroySurface fn_ds = (pfn_eglDestroySurface)dlsym(egl_so, "eglDestroySurface");
    pfn_eglDestroyContext fn_dc = (pfn_eglDestroyContext)dlsym(egl_so, "eglDestroyContext");
    pfn_eglTerminate fn_term = (pfn_eglTerminate)dlsym(egl_so, "eglTerminate");

    pfn_glGetString fn_gl_str = (pfn_glGetString)dlsym(gles_so, "glGetString");
    pfn_glViewport fn_gl_vp = (pfn_glViewport)dlsym(gles_so, "glViewport");
    pfn_glClearColor fn_gl_cc = (pfn_glClearColor)dlsym(gles_so, "glClearColor");
    pfn_glClear fn_gl_clr = (pfn_glClear)dlsym(gles_so, "glClear");
    pfn_glFinish fn_gl_fin = (pfn_glFinish)dlsym(gles_so, "glFinish");
    pfn_glReadPixels fn_gl_rp = (pfn_glReadPixels)dlsym(gles_so, "glReadPixels");

    if (!fn_gd || !fn_init || !fn_cc || !fn_pb || !fn_ctx || !fn_mc ||
        !fn_gl_str || !fn_gl_cc || !fn_gl_clr || !fn_gl_rp) {
        printf("%s=FAIL proc=%s missing_egl_or_gles_symbols\n", tag, proc);
        return 1;
    }

    EGLDisplay dpy = fn_gd(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (dpy == EGL_NO_DISPLAY || fn_init(dpy, &maj, &min) != EGL_TRUE) {
        printf("%s=FAIL proc=%s eglInitialize_failed\n", tag, proc);
        return 1;
    }
    if (fn_bapi) (void)fn_bapi(EGL_OPENGL_ES_API);

    const char *egl_vendor = fn_qs ? fn_qs(dpy, EGL_VENDOR) : "?";
    if (!egl_vendor) egl_vendor = "?";

    const EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg = NULL;
    EGLint ncfg = 0;
    if (fn_cc(dpy, cfg_attrs, &cfg, 1, &ncfg) != EGL_TRUE || ncfg < 1) {
        printf("%s=FAIL proc=%s eglChooseConfig_failed\n", tag, proc);
        if (fn_term) fn_term(dpy);
        return 1;
    }

    const EGLint pb_attrs[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
    EGLSurface surf = fn_pb(dpy, cfg, pb_attrs);
    const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext ctx = fn_ctx(dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || fn_mc(dpy, surf, surf, ctx) != EGL_TRUE) {
        printf("%s=FAIL proc=%s eglMakeCurrent_failed\n", tag, proc);
        if (fn_term) fn_term(dpy);
        return 1;
    }

    const char *gl_ren = (const char *)fn_gl_str(GL_RENDERER);
    const char *gl_ver = (const char *)fn_gl_str(GL_VERSION);
    if (!gl_ren) gl_ren = "?";
    if (!gl_ver) gl_ver = "?";

    if (fn_gl_vp) fn_gl_vp(0, 0, 64, 64);
    fn_gl_cc((GLfloat)exp_r / 255.0f, (GLfloat)exp_g / 255.0f, (GLfloat)exp_b / 255.0f, 1.0f);
    fn_gl_clr(GL_COLOR_BUFFER_BIT);
    if (fn_gl_fin) fn_gl_fin();

    uint8_t *pixels = (uint8_t *)calloc(64U * 64U, 4U);
    uint32_t verified = 0U;
    uint8_t center[4] = { 0, 0, 0, 0 };
    if (pixels) {
        fn_gl_rp(0, 0, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        for (size_t i = 0; i < 64U * 64U; ++i) {
            const uint8_t *p = pixels + i * 4U;
            if (p[0] == exp_r && p[1] == exp_g && p[2] == exp_b && p[3] == 255U) {
                verified++;
            }
        }
        memcpy(center, pixels + (32U * 64U + 32U) * 4U, 4U);
        free(pixels);
    }

    fn_mc(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (fn_dc) fn_dc(dpy, ctx);
    if (fn_ds) fn_ds(dpy, surf);
    if (fn_term) fn_term(dpy);

    int gl_engine_ok = expect_mali ? is_mali_proprietary_gl(egl_vendor, gl_ren, gl_ver)
                                   : is_panvk_zink_gl(egl_vendor, gl_ren, gl_ver);
    int px_ok = (verified == 4096U);

    char vk_dev[256];
    uint32_t vk_api = 0U, vk_drv = 0U;
    int vk_ok = run_vk_dlopen_check(vk_path, expect_mali, vk_dev, sizeof(vk_dev), &vk_api, &vk_drv);
    uint32_t api_maj = (vk_api >> 22) & 0x7fU;
    uint32_t api_min = (vk_api >> 12) & 0x3ffU;
    uint32_t api_pat = vk_api & 0xfffU;

    int all_ok = (gl_engine_ok && px_ok && vk_ok);
    printf("%s=%s proc=%s ld_library_path=unset expect=%s egl=%d.%d egl_vendor=\"%s\" "
           "gl_ren=\"%s\" gl_ver=\"%s\" px=(%u,%u,%u,%u) verified=%u/4096 "
           "vk_ok=%d vk_dev=\"%s\" vk_api=%u.%u.%u vk_drv=0x%x\n",
           tag, all_ok ? "PASS" : "FAIL", proc,
           expect_mali ? "mali_hybris" : "panvk_kbase",
           maj, min, egl_vendor, gl_ren, gl_ver,
           center[0], center[1], center[2], center[3], verified,
           vk_ok, vk_dev, api_maj, api_min, api_pat, vk_drv);
    return all_ok ? 0 : 1;
}

typedef struct env_kv {
    const char *key;
    const char *val;
} env_kv_t;

static int is_stripped_env(const char *entry, const env_kv_t *overrides, size_t ov_cnt) {
    if (!entry) return 1;
    if (strncmp(entry, "LD_LIBRARY_PATH=", 16) == 0) return 1;
    if (strncmp(entry, "DIJUN_GPU_ENGINE=", 17) == 0) return 1;
    if (strncmp(entry, "DIJUN_MALI_SO_PATH=", 19) == 0) return 1;
    if (strncmp(entry, "DIJUN_MALI_HYBRIS_SO_PATH=", 26) == 0) return 1;
    if (strncmp(entry, "DIJUN_EGL_FALLBACK_PATH=", 24) == 0) return 1;
    if (strncmp(entry, "DIJUN_GLESV2_FALLBACK_PATH=", 27) == 0) return 1;
    if (strncmp(entry, "DIJUN_GLESV3_FALLBACK_PATH=", 27) == 0) return 1;
    if (strncmp(entry, "DIJUN_VK_FALLBACK_PATH=", 23) == 0) return 1;
    for (size_t i = 0; i < ov_cnt; ++i) {
        size_t kl = strlen(overrides[i].key);
        if (strncmp(entry, overrides[i].key, kl) == 0 && entry[kl] == '=') {
            return 1;
        }
    }
    return 0;
}

static int spawn_clean_child(const char *self_exe,
                             const char *fake_argv0,
                             const char *child_mode,
                             const env_kv_t *overrides,
                             size_t ov_cnt) {
    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "[p3_probe] fork failed for %s: errno=%d\n", child_mode, errno);
        return 1;
    }
    if (pid == 0) {
        char *env_arr[256];
        char ov_bufs[16][512];
        size_t ec = 0U;
        if (environ) {
            for (size_t i = 0; environ[i] && ec < 230U; ++i) {
                if (!is_stripped_env(environ[i], overrides, ov_cnt)) {
                    env_arr[ec++] = environ[i];
                }
            }
        }
        for (size_t i = 0; i < ov_cnt && i < 16U && ec < 254U; ++i) {
            if (overrides[i].val != NULL) {
                snprintf(ov_bufs[i], sizeof(ov_bufs[i]), "%s=%s", overrides[i].key, overrides[i].val);
                env_arr[ec++] = ov_bufs[i];
            }
        }
        env_arr[ec] = NULL;

        char *const argv_child[] = {
            (char *)fake_argv0,
            (char *)"--child",
            (char *)child_mode,
            NULL
        };
        execve("/proc/self/exe", argv_child, env_arr);
        if (self_exe && self_exe[0]) {
            execve(self_exe, argv_child, env_arr);
        }
        fprintf(stderr, "[p3_probe] execve failed for %s: errno=%d\n", child_mode, errno);
        _exit(126);
    }

    int st = 0;
    if (waitpid(pid, &st, 0) < 0) {
        fprintf(stderr, "[p3_probe] waitpid failed for %s\n", child_mode);
        return 1;
    }
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        fprintf(stderr, "[p3_probe] child %s exited abnormally: status=0x%x\n", child_mode, st);
        return 1;
    }
    return 0;
}

static int file_contains_token(const char *path, const char *needle) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';
    return strstr(buf, needle) != NULL;
}

static void cleanup_dir_files(const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) continue;
        char full[640];
        snprintf(full, sizeof(full), "%s/%s", dir_path, ent->d_name);
        (void)unlink(full);
    }
    closedir(d);
    (void)rmdir(dir_path);
}

static int create_isolated_tmpdir(char *out_dir, size_t cap) {
    const char *bases[3] = { "/data/local/tmp", "/tmp", "." };
    long pid_l = (long)getpid();
    for (size_t i = 0; i < 3U; ++i) {
        struct stat st;
        if (stat(bases[i], &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        snprintf(out_dir, cap, "%s/dijun_p3_dlopen_%ld", bases[i], pid_l);
        if (mkdir(out_dir, 0755) == 0) {
            return 0;
        }
        if (errno == EEXIST) {
            return 0;
        }
    }
    return -1;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);

    if (argc >= 3 && strcmp(argv[1], "--child") == 0) {
        const char *cm = argv[2];
        if (strcmp(cm, "whitelist-mali") == 0) {
            return run_child_dlopen_case("P3_1_WHITELIST_MALI", 1, 0U, 255U, 0U);
        }
        if (strcmp(cm, "non-whitelist-panvk") == 0) {
            return run_child_dlopen_case("P3_2A_NON_WHITELIST_PANVK", 0, 0U, 0U, 255U);
        }
        if (strcmp(cm, "fallback-proc-panvk") == 0) {
            return run_child_dlopen_case("P3_2B_FALLBACK_PROC_PANVK", 0, 255U, 255U, 0U);
        }
        if (strcmp(cm, "autofb-trigger") == 0) {
            return run_child_dlopen_case("P3_3A_AUTOFB_TRIGGER", 0, 255U, 0U, 255U);
        }
        if (strcmp(cm, "autofb-downgrade") == 0) {
            return run_child_dlopen_case("P3_3B_AUTOFB_DOWNGRADE", 0, 0U, 255U, 255U);
        }
        if (strcmp(cm, "isolated-gpu-passthrough") == 0) {
            return run_child_dlopen_case("P3_4_ISOLATED_GPU_PASSTHROUGH", 0, 128U, 255U, 64U);
        }
        fprintf(stderr, "[p3_probe] unknown --child mode: %s\n", cm);
        return 2;
    }

    const char *mode = "all";
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--mode=", 7) == 0) {
            mode = argv[i] + 7;
        }
    }

    char tmpdir[384];
    if (create_isolated_tmpdir(tmpdir, sizeof(tmpdir)) != 0) {
        printf("STAGE_P3_DLOPEN_SUMMARY=FAIL err=create_tmpdir_failed\n");
        return 1;
    }

    char clean_list[448], clean_sent[448];
    char autofb_list[448], autofb_sent[448], fb_conf[448];
    snprintf(clean_list, sizeof(clean_list), "%s/clean_empty.list", tmpdir);
    snprintf(clean_sent, sizeof(clean_sent), "%s/clean_sentinels", tmpdir);
    snprintf(autofb_list, sizeof(autofb_list), "%s/gpu_auto_fallback.list", tmpdir);
    snprintf(autofb_sent, sizeof(autofb_sent), "%s/autofb_sentinels", tmpdir);
    snprintf(fb_conf, sizeof(fb_conf), "%s/gpu_engine_fb_test.conf", tmpdir);
    (void)mkdir(clean_sent, 0755);
    (void)mkdir(autofb_sent, 0755);
    (void)unlink(clean_list);
    (void)unlink(autofb_list);

    const char *self_exe = (argc > 0 && argv[0]) ? argv[0] : "/proc/self/exe";
    int rc = 0;

    /* Capability 1: Whitelisted primary_proc -> Mali-Hybris with ZERO LD_LIBRARY_PATH */
    if (strcmp(mode, "all") == 0 || strcmp(mode, "whitelist") == 0) {
        env_kv_t ov[2] = {
            { "DIJUN_GPU_AUTO_FALLBACK_LIST", clean_list },
            { "DIJUN_GPU_SENTINEL_DIR", clean_sent },
        };
        if (spawn_clean_child(self_exe, "dijun_mali_p3_dlopen_probe", "whitelist-mali", ov, 2U) != 0) {
            rc = 1;
        }
    }

    /* Capability 2: Disguised non-whitelist argv[0] + explicit fallback_proc -> PanVK fallback */
    if (strcmp(mode, "all") == 0 || strcmp(mode, "fallback") == 0) {
        env_kv_t ov_nonwl[2] = {
            { "DIJUN_GPU_AUTO_FALLBACK_LIST", clean_list },
            { "DIJUN_GPU_SENTINEL_DIR", clean_sent },
        };
        if (spawn_clean_child(self_exe, "dijun_p3_non_whitelist_app", "non-whitelist-panvk", ov_nonwl, 2U) != 0) {
            rc = 1;
        }

        int ffd = open(fb_conf, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (ffd < 0) {
            printf("P3_2B_FALLBACK_PROC_PANVK=FAIL write_fb_conf_failed\n");
            rc = 1;
        } else {
            const char *fb_txt =
                "default=mali\n"
                "auto_fallback=1\n"
                "trace=0\n"
                "fallback_proc=dijun_mali_p3_dlopen_probe\n"
                "primary_proc=dijun_mali_p3_dlopen_probe\n";
            ssize_t wr = write(ffd, fb_txt, strlen(fb_txt));
            close(ffd);
            if (wr != (ssize_t)strlen(fb_txt)) {
                printf("P3_2B_FALLBACK_PROC_PANVK=FAIL write_fb_conf_short\n");
                rc = 1;
            } else {
                env_kv_t ov_fb[3] = {
                    { "DIJUN_GPU_CONF", fb_conf },
                    { "DIJUN_GPU_AUTO_FALLBACK_LIST", clean_list },
                    { "DIJUN_GPU_SENTINEL_DIR", clean_sent },
                };
                if (spawn_clean_child(self_exe, "dijun_mali_p3_dlopen_probe", "fallback-proc-panvk", ov_fb, 3U) != 0) {
                    rc = 1;
                }
            }
        }
    }

    /* Capability 3: Isolated gpu_auto_fallback.list circuit-breaker trigger + next-launch downgrade */
    if (strcmp(mode, "all") == 0 || strcmp(mode, "autofb") == 0) {
        env_kv_t ov_trig[3] = {
            { "DIJUN_GPU_AUTO_FALLBACK_LIST", autofb_list },
            { "DIJUN_GPU_SENTINEL_DIR", autofb_sent },
            { "DIJUN_MALI_SO_PATH", "/nonexistent/dijun_p3_fault_mali.so" },
        };
        int trig_rc = spawn_clean_child(self_exe, "dijun_mali_p3_dlopen_probe", "autofb-trigger", ov_trig, 3U);
        int persisted = file_contains_token(autofb_list, "dijun_mali_p3_dlopen_probe");
        printf("P3_3A_AUTOFB_LIST_PERSISTED=%s list=\"%s\"\n",
               (trig_rc == 0 && persisted) ? "PASS" : "FAIL", autofb_list);
        if (trig_rc != 0 || !persisted) {
            rc = 1;
        } else {
            env_kv_t ov_down[2] = {
                { "DIJUN_GPU_AUTO_FALLBACK_LIST", autofb_list },
                { "DIJUN_GPU_SENTINEL_DIR", autofb_sent },
            };
            if (spawn_clean_child(self_exe, "dijun_mali_p3_dlopen_probe", "autofb-downgrade", ov_down, 2U) != 0) {
                rc = 1;
            }
        }
    }

    /* Capability 4: Simulate nwebspawn isolated_gpu sandbox (no /data/vendor, /dev/dijun_gpu_fb mirror) */
    if (strcmp(mode, "all") == 0 || strcmp(mode, "isolated-gpu") == 0) {
        env_kv_t ov_iso[4] = {
            { "DIJUN_MALI_HYBRIS_SO_PATH", "/nonexistent/isolated_gpu_no_data_vendor/libdijun_mali_hybris.so" },
            { "DIJUN_EGL_FALLBACK_PATH", "/dev/dijun_gpu_fb/libEGL_panvk_fallback.so" },
            { "DIJUN_GLESV2_FALLBACK_PATH", "/dev/dijun_gpu_fb/libGLESv2_panvk_fallback.so" },
            { "DIJUN_VK_FALLBACK_PATH", "/dev/dijun_gpu_fb/libvulkan_panfrost_fallback.so" },
        };
        if (spawn_clean_child(self_exe, "dijun_mali_p3_dlopen_probe", "isolated-gpu-passthrough", ov_iso, 4U) != 0) {
            rc = 1;
        }
    }

    /* Strict zero-residue cleanup of isolated temporary directory */
    cleanup_dir_files(clean_sent);
    cleanup_dir_files(autofb_sent);
    (void)unlink(clean_list);
    (void)unlink(autofb_list);
    (void)unlink(fb_conf);
    (void)rmdir(tmpdir);

    printf("STAGE_P3_DLOPEN_SUMMARY=%s\n", rc == 0 ? "ALL_PASS" : "FAIL");
    return rc;
}

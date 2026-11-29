/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "dijun_bionic_abi.h"
#include "dijun_bionic_loader.h"
#include "dijun_gpu_router.h"
#include "dijun_host_shim_abi.h"
#include "dijun_mali_trace.h"
#include "dijun_ohos_wsi_bridge.h"
#include "dijun_tcb.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void *dijun_bionic_bridge_resolve_unified(const char *name, void *user);

/* Minimal GL/EGL constants & typedefs for Phase 1 offscreen pbuffer test */
typedef unsigned int GLenum;
typedef int GLint;
typedef int GLsizei;
typedef float GLfloat;
typedef unsigned char GLubyte;
typedef unsigned int EGLBoolean;
typedef int EGLint;
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef void *EGLNativeDisplayType;

#define EGL_DEFAULT_DISPLAY ((EGLNativeDisplayType)0)
#define EGL_NO_DISPLAY      ((EGLDisplay)0)
#define EGL_NO_CONTEXT      ((EGLContext)0)
#define EGL_NO_SURFACE      ((EGLSurface)0)
#define EGL_FALSE           0
#define EGL_TRUE            1
#define EGL_SURFACE_TYPE    0x3033
#define EGL_PBUFFER_BIT     0x0001
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES3_BIT  0x0040
#define EGL_RED_SIZE        0x3024
#define EGL_GREEN_SIZE      0x3023
#define EGL_BLUE_SIZE       0x3022
#define EGL_ALPHA_SIZE      0x3021
#define EGL_WIDTH           0x3057
#define EGL_HEIGHT          0x3056
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_NONE            0x3038

#define GL_RENDERER         0x1F01
#define GL_VERSION          0x1F02
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_RGBA             0x1908
#define GL_UNSIGNED_BYTE    0x1401

static int g_tls_errors = 0;

static void *tls_worker_thread(void *arg) {
    int tid_idx = (int)(intptr_t)arg;
    /* Trigger TLSDESC access via loader-registered Bionic TCB + host nesting */
    uintptr_t prev_tp = 0;
    uintptr_t btp = dijun_tcb_enter_bionic_c(&prev_tp);
    if (!btp) {
        __atomic_fetch_add(&g_tls_errors, 1, __ATOMIC_RELAXED);
        return NULL;
    }
    dijun_tlsdesc_arg_t targ = { 0U, 0U, (uint64_t)(tid_idx * 8 & 0x38) };
    intptr_t off1 = dijun_tlsdesc_resolve_c(&targ);
    intptr_t off2 = dijun_tlsdesc_resolve_c(&targ);
    if (off1 != off2 || off1 == 0) {
        __atomic_fetch_add(&g_tls_errors, 1, __ATOMIC_RELAXED);
    }
    /* Nested host -> bionic check */
    uintptr_t prev_b = 0;
    (void)dijun_tcb_enter_host_c(&prev_b);
    dijun_tcb_leave_host_c(prev_b);
    dijun_tcb_leave_bionic_c(prev_tp);
    return NULL;
}

static void *probe_host_dlsym_resolver(const char *name, void *user) {
    (void)user;
    if (!name) return NULL;
    return dlsym(RTLD_DEFAULT, name);
}

static int run_closure_and_load(dijun_mali_runtime_t **out_rt) {
    char p_libz[512], p_libcpp[512], p_shim[512], mali_path[512];
    dijun_mali_resolve_dep_paths(p_libz, sizeof(p_libz),
                                 p_libcpp, sizeof(p_libcpp),
                                 p_shim, sizeof(p_shim),
                                 mali_path, sizeof(mali_path));

    const char *paths[4] = { p_libz, p_libcpp, p_shim, mali_path };
    dijun_closure_stats_t st;
    char err[256];
    if (dijun_loader_audit_elf_closure(paths, 4, dijun_bionic_bridge_resolve_unified,
                                       probe_host_dlsym_resolver, NULL, &st, err, sizeof(err)) != 0) {
        printf("PROBE_CLOSURE=FAIL unresolved=%u unknown_reloc=%llu err=%s\n",
               st.unresolved_strong, (unsigned long long)st.unknown_relocs, err);
        for (uint32_t i = 0; i < st.unresolved_strong && i < 16; ++i) {
            printf("  UNRESOLVED[%u]=%s\n", i, st.unresolved_names[i]);
        }
        return 1;
    }
    printf("PROBE_CLOSURE=PASS dso=%u relr=%llu android_rela=%llu tlsdesc=%llu imports=%u unresolved=0\n",
           st.dso_count, (unsigned long long)st.relr_relocs,
           (unsigned long long)st.android_rela_relocs, (unsigned long long)st.tlsdesc_relocs,
           st.total_imports);

    if (!out_rt) {
        return 0;
    }

    dijun_mali_runtime_t *rt = dijun_mali_runtime_acquire(err, sizeof(err));
    if (!rt) {
        printf("PROBE_LOAD=FAIL err=%s\n", err);
        return 1;
    }
    *out_rt = rt;
    return 0;
}

static int run_egl_pbuffer_test(dijun_bionic_namespace_t *ns, dijun_bionic_dso_t *mali) {
    typedef EGLDisplay (*pfn_GetDisplay)(EGLNativeDisplayType);
    typedef EGLBoolean (*pfn_Initialize)(EGLDisplay, EGLint *, EGLint *);
    typedef EGLBoolean (*pfn_ChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    typedef EGLSurface (*pfn_CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
    typedef EGLContext (*pfn_CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    typedef EGLBoolean (*pfn_MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    typedef void *(*pfn_GetProcAddress)(const char *);
    typedef void (*pfn_DestroyContext)(EGLDisplay, EGLContext);
    typedef void (*pfn_DestroySurface)(EGLDisplay, EGLSurface);
    typedef void (*pfn_Terminate)(EGLDisplay);

    pfn_GetDisplay fn_get_dpy = (pfn_GetDisplay)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglGetDisplay");
    pfn_Initialize fn_init = (pfn_Initialize)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglInitialize");
    pfn_ChooseConfig fn_cfg = (pfn_ChooseConfig)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglChooseConfig");
    pfn_CreatePbufferSurface fn_pbuf = (pfn_CreatePbufferSurface)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglCreatePbufferSurface");
    pfn_CreateContext fn_ctx = (pfn_CreateContext)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglCreateContext");
    pfn_MakeCurrent fn_cur = (pfn_MakeCurrent)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglMakeCurrent");
    pfn_GetProcAddress fn_gpa = (pfn_GetProcAddress)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglGetProcAddress");
    pfn_DestroyContext fn_dctx = (pfn_DestroyContext)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglDestroyContext");
    pfn_DestroySurface fn_dsurf = (pfn_DestroySurface)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglDestroySurface");
    pfn_Terminate fn_term = (pfn_Terminate)dijun_bionic_ns_dlsym_wrapped(ns, mali, "eglTerminate");

    if (!fn_get_dpy || !fn_init || !fn_cfg || !fn_pbuf || !fn_ctx || !fn_cur) {
        printf("PROBE_EGL_PBUFFER=FAIL missing_egl_symbols\n");
        return 1;
    }

    EGLDisplay dpy = fn_get_dpy(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (dpy == EGL_NO_DISPLAY || !fn_init(dpy, &maj, &min)) {
        printf("PROBE_EGL_PBUFFER=FAIL eglInitialize\n");
        return 1;
    }

    const EGLint cfg_attrs[] = {
        EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
        EGL_NONE
    };
    EGLConfig cfg = NULL;
    EGLint num_cfg = 0;
    if (!fn_cfg(dpy, cfg_attrs, &cfg, 1, &num_cfg) || num_cfg < 1) {
        printf("PROBE_EGL_PBUFFER=FAIL eglChooseConfig\n");
        fn_term(dpy);
        return 1;
    }
    const EGLint pb_attrs[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
    EGLSurface surf = fn_pbuf(dpy, cfg, pb_attrs);
    const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
    EGLContext ctx = fn_ctx(dpy, cfg, EGL_NO_CONTEXT, ctx_attrs);
    if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT || !fn_cur(dpy, surf, surf, ctx)) {
        printf("PROBE_EGL_PBUFFER=FAIL MakeCurrent\n");
        if (fn_term) fn_term(dpy);
        return 1;
    }

    typedef const GLubyte *(*pfn_glGetString)(GLenum);
    typedef void (*pfn_glClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
    typedef void (*pfn_glClear)(unsigned int);
    typedef void (*pfn_glFinish)(void);
    typedef void (*pfn_glReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);

    pfn_glGetString glGetString_fn = (pfn_glGetString)dijun_bionic_ns_dlsym_wrapped(ns, mali, "glGetString");
    pfn_glClearColor glClearColor_fn = (pfn_glClearColor)dijun_bionic_ns_dlsym_wrapped(ns, mali, "glClearColor");
    pfn_glClear glClear_fn = (pfn_glClear)dijun_bionic_ns_dlsym_wrapped(ns, mali, "glClear");
    pfn_glFinish glFinish_fn = (pfn_glFinish)dijun_bionic_ns_dlsym_wrapped(ns, mali, "glFinish");
    pfn_glReadPixels glReadPixels_fn = (pfn_glReadPixels)dijun_bionic_ns_dlsym_wrapped(ns, mali, "glReadPixels");
    if (!glGetString_fn && fn_gpa) {
        void *r = fn_gpa("glGetString");
        glGetString_fn = (pfn_glGetString)dijun_tramp_wrap_bionic_fn(r);
    }

    const char *renderer = glGetString_fn ? (const char *)glGetString_fn(GL_RENDERER) : "?";
    const char *ver = glGetString_fn ? (const char *)glGetString_fn(GL_VERSION) : "?";
    uint8_t px[4] = { 0, 0, 0, 0 };
    if (glClearColor_fn && glClear_fn && glReadPixels_fn) {
        glClearColor_fn(1.0f, 0.0f, 0.0f, 1.0f);
        glClear_fn(GL_COLOR_BUFFER_BIT);
        if (glFinish_fn) glFinish_fn();
        glReadPixels_fn(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    }

    fn_cur(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (fn_dctx) fn_dctx(dpy, ctx);
    if (fn_dsurf) fn_dsurf(dpy, surf);
    if (fn_term) fn_term(dpy);

    int ok = (px[0] == 255 && px[1] == 0 && px[2] == 0 && px[3] == 255);
    printf("PROBE_EGL_PBUFFER=%s egl=%d.%d renderer=\"%s\" gl=\"%s\" px=(%u,%u,%u,%u)\n",
           ok ? "PASS" : "FAIL", maj, min,
           renderer ? renderer : "?", ver ? ver : "?",
           px[0], px[1], px[2], px[3]);
    return ok ? 0 : 1;
}

static int run_vk_hmi_test(dijun_bionic_namespace_t *ns, dijun_bionic_dso_t *mali) {
    bionic_hwvulkan_module_t *hmi =
        (bionic_hwvulkan_module_t *)dijun_bionic_ns_dlsym_raw(ns, mali, "HMI");
    if (!hmi || hmi->tag != BIONIC_HWVULKAN_MODULE_TAG) {
        printf("PROBE_VK_HMI=FAIL invalid HMI tag=0x%x\n", hmi ? hmi->tag : 0U);
        return 1;
    }
    int (*wrapped_open)(const void *, const char *, void **) =
        (int (*)(const void *, const char *, void **))dijun_tramp_wrap_bionic_fn((void *)hmi->methods->open);
    bionic_hwvulkan_device_t *vkdev = NULL;
    int rc = wrapped_open ? wrapped_open(hmi, BIONIC_HWVULKAN_DEVICE_0, (void **)&vkdev) : -1;
    if (rc != 0 || !vkdev) {
        printf("PROBE_VK_HMI=FAIL open rc=%d\n", rc);
        return 1;
    }
    printf("PROBE_VK_HMI=PASS name=\"%s\" author=\"%s\" open=ok gipa=%p\n",
           hmi->name ? hmi->name : "?",
           hmi->author ? hmi->author : "?",
           (void *)vkdev->GetInstanceProcAddr);
    if (vkdev->common.close) {
        int (*wclose)(bionic_hw_device_t *) =
            (int (*)(bionic_hw_device_t *))dijun_tramp_wrap_bionic_fn((void *)vkdev->common.close);
        if (wclose) wclose(&vkdev->common);
    }
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *mode = "all";
    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--mode=", 7) == 0) {
            mode = argv[i] + 7;
        }
    }

    int rc = 0;
    if (strcmp(mode, "tls-stress") == 0 || strcmp(mode, "all") == 0) {
        pthread_t th[8];
        for (int i = 0; i < 8; ++i) {
            pthread_create(&th[i], NULL, tls_worker_thread, (void *)(intptr_t)(i + 1));
        }
        for (int i = 0; i < 8; ++i) {
            pthread_join(th[i], NULL);
        }
        printf("PROBE_TLS_STRESS=%s errors=%d\n", g_tls_errors == 0 ? "PASS" : "FAIL", g_tls_errors);
        if (g_tls_errors != 0) rc = 1;
    }

    if (strcmp(mode, "fallback") == 0 || strcmp(mode, "all") == 0) {
        setenv("DIJUN_GPU_ENGINE", "panvk", 1);
        dijun_router_decision_t dec;
        dijun_router_eval(NULL, "probe_test", &dec);
        int ok = (dec.selected_engine == DIJUN_ENGINE_PANVK_FALLBACK);
        unsetenv("DIJUN_GPU_ENGINE");
        printf("PROBE_FALLBACK_ROUTE=%s engine=%s\n", ok ? "PASS" : "FAIL",
               dijun_router_engine_name(dec.selected_engine));
        if (!ok) rc = 1;
    }

    if (strcmp(mode, "closure") == 0) {
        if (run_closure_and_load(NULL) != 0) rc = 1;
    } else if (strcmp(mode, "egl-pbuffer") == 0 || strcmp(mode, "vk-hmi") == 0 || strcmp(mode, "all") == 0) {
        dijun_mali_runtime_t *rt = NULL;
        if (run_closure_and_load(&rt) != 0) {
            return 1;
        }
        if (strcmp(mode, "egl-pbuffer") == 0 || strcmp(mode, "all") == 0) {
            if (run_egl_pbuffer_test(rt->ns, rt->mali_dso) != 0) rc = 1;
        }
        if (strcmp(mode, "vk-hmi") == 0 || strcmp(mode, "all") == 0) {
            if (run_vk_hmi_test(rt->ns, rt->mali_dso) != 0) rc = 1;
        }
        dijun_mali_runtime_release();
    }

    return rc;
}

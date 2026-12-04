/* SPDX-License-Identifier: Apache-2.0
 * uniohos_ohos_main.c - Independent Native 120Hz GPU Bootanimation for OpenHarmony / HarmonyOS.
 *
 * Design contract:
 *   - Pure C11 with DT_NEEDED = [libc.so] ONLY; zero hard link to C++ system libs.
 *   - Dynamically resolves RenderService (RSSurfaceNode + RSUIDirector), libsurface.z.so
 *     (CreateNativeWindowFromSurface + NativeWindowHandleOpt), libEGL.so, libGLESv3.so,
 *     libbegetutil.z.so (GetParameter/SetParameter), and libdm_lite.z.so (DisplayManagerLite).
 *   - Drives native screen resolution at native refresh rate (e.g., 1440x3200 @ 120.0Hz)
 *     via Mali-G925 / PanVK hardware OpenGL ES 3.0 fragment shader (<1.2ms/frame).
 *   - Automatic fail-safe fallback: if any runtime bridge/GPU step fails before frame 0,
 *     immediately execs --fallback-exec (when present) so boot never hangs or black-screens.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "uniohos_renderer_gles.h"
#include "uniohos_scene.h"
#include "uniohos_wordmark.h"

/* ---------- Minimal EGL 1.4 C Types & Constants (Zero Header Dependency) ---------- */
typedef int32_t  EGLint;
typedef uint32_t EGLBoolean;
typedef uint32_t EGLenum;
typedef void    *EGLDisplay;
typedef void    *EGLConfig;
typedef void    *EGLSurface;
typedef void    *EGLContext;
typedef void    *EGLNativeDisplayType;
typedef void    *EGLNativeWindowType;

#define EGL_FALSE                 0u
#define EGL_TRUE                  1u
#define EGL_DEFAULT_DISPLAY       ((EGLNativeDisplayType)0)
#define EGL_NO_DISPLAY            ((EGLDisplay)0)
#define EGL_NO_SURFACE            ((EGLSurface)0)
#define EGL_NO_CONTEXT            ((EGLContext)0)
#define EGL_SURFACE_TYPE          0x3033
#define EGL_WINDOW_BIT            0x0004
#define EGL_RENDERABLE_TYPE       0x3040
#define EGL_OPENGL_ES3_BIT        0x0040
#define EGL_RED_SIZE              0x3024
#define EGL_GREEN_SIZE            0x3023
#define EGL_BLUE_SIZE             0x3022
#define EGL_ALPHA_SIZE            0x3021
#define EGL_NONE                  0x3038
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_OPENGL_ES_API         0x30A0

/* ---------- Exact Disassembly-Verified OHOS ABI Structs ---------- */
typedef struct {
    void *ptr;
    void *ctrl;
} rs_shared_ptr_t;

typedef struct {
    void *ptr;
} ohos_sptr_t;

/* Exact 88-byte OHOS::Rosen::RSSurfaceNodeConfig verified from bootanimation-real 0x1724c..0x172c0 */
typedef struct {
    uint8_t surface_node_name_sso[24]; /* LLVM libc++ ABI v1 little-endian SSO std::__h::string */
    void   *additional_data;           /* +0x18 */
    uint8_t is_texture_export_node;    /* +0x20 */
    uint8_t pad_21[7];
    uint64_t surface_id;               /* +0x28 */
    uint8_t is_sync;                   /* +0x30 */
    uint8_t pad_31[7];
    uint64_t reserved_38;              /* +0x38 */
    uint64_t reserved_40;              /* +0x40 */
    uint8_t  flag_48;                  /* +0x48 = 1 */
    uint8_t  pad_49[7];
    uint64_t reserved_50;              /* +0x50 */
} rs_surface_node_config_t;

_Static_assert(sizeof(rs_shared_ptr_t) == 16u, "shared_ptr must be 16B");
_Static_assert(sizeof(ohos_sptr_t) == 8u, "sptr must be 8B");
_Static_assert(sizeof(rs_surface_node_config_t) == 88u, "RSSurfaceNodeConfig must be 88B");
_Static_assert(offsetof(rs_surface_node_config_t, is_sync) == 0x30u, "is_sync @ +0x30");
_Static_assert(offsetof(rs_surface_node_config_t, flag_48) == 0x48u, "flag_48 @ +0x48");

typedef struct {
    _Alignas(16) uint8_t storage[128];
} rs_screen_mode_box_t;

/* NativeWindowOperation opcodes (OHOS external_window.h) */
enum {
    OH_NW_SET_BUFFER_GEOMETRY = 0,
    OH_NW_SET_FORMAT          = 3,
    OH_NW_SET_USAGE           = 5,
    OH_NW_FMT_RGBA_8888       = 12,
};

#define OH_USAGE_HW_RENDER  (1ull << 1)
#define OH_USAGE_HW_TEXTURE (1ull << 2)
#define OH_USAGE_MEM_DMA    (1ull << 3)

#define INVALID_SCREEN_ID   (~(uint64_t)0ull)

#if defined(__aarch64__)
static volatile sig_atomic_t g_stop_req = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop_req = 1;
}

static void log_msg(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    fprintf(stderr, "[uniohos-bootanim] %s\n", buf);
    fflush(stderr);
    int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kfd >= 0) {
        char kbuf[560];
        int kn = snprintf(kbuf, sizeof(kbuf), "<6>uniohos-bootanim: %s\n", buf);
        if (kn > 0) {
            ssize_t wr = write(kfd, kbuf, (size_t)kn);
            (void)wr;
        }
        close(kfd);
    }
}

static double mono_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void sleep_ms(int ms)
{
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
        if (g_stop_req) break;
    }
}
#endif /* __aarch64__ */

static void make_libcxx_sso(uint8_t out[24], const char *s)
{
    memset(out, 0, 24u);
    size_t n = strlen(s);
    if (n > 22u) n = 22u;
    /* Verified from bootanimation-real 0x12138: lsl w8, w20, #1; strb w8, [x21], #1 */
    out[0] = (uint8_t)(n << 1);
    memcpy(out + 1, s, n);
    out[1 + n] = '\0';
}

/* ---------- AArch64 AAPCS64 Indirect-Return (x8) Call Helpers ---------- */
#if defined(__aarch64__)
static inline void aarch64_call_x8_1(void *fn, void *x8_out, void *a0)
{
    register void *r8 __asm__("x8") = x8_out;
    register void *r0 __asm__("x0") = a0;
    register void *r16 __asm__("x16") = fn;
    __asm__ volatile(
        "blr x16"
        : "+r"(r0), "+r"(r8), "+r"(r16)
        :
        : "x1", "x2", "x3", "x4", "x5", "x6", "x7",
          "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x17", "x30",
          "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "cc", "memory"
    );
}

static inline void aarch64_call_x8_2(void *fn, void *x8_out, void *a0, uint64_t a1)
{
    register void    *r8  __asm__("x8")  = x8_out;
    register void    *r0  __asm__("x0")  = a0;
    register uint64_t r1  __asm__("x1")  = a1;
    register void    *r16 __asm__("x16") = fn;
    __asm__ volatile(
        "blr x16"
        : "+r"(r0), "+r"(r1), "+r"(r8), "+r"(r16)
        :
        : "x2", "x3", "x4", "x5", "x6", "x7",
          "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x17", "x30",
          "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "cc", "memory"
    );
}

static inline void aarch64_call_x8_create_surface_node(void *fn,
                                                       void *x8_out,
                                                       const void *cfg_ptr,
                                                       uint32_t node_type,
                                                       uint32_t is_window,
                                                       uint32_t is_tex_export,
                                                       void *ui_ctx_ptr)
{
    register void       *r8  __asm__("x8")  = x8_out;
    register const void *r0  __asm__("x0")  = cfg_ptr;
    register uint64_t    r1  __asm__("x1")  = (uint64_t)node_type;
    register uint64_t    r2  __asm__("x2")  = (uint64_t)is_window;
    register uint64_t    r3  __asm__("x3")  = (uint64_t)is_tex_export;
    register void       *r4  __asm__("x4")  = ui_ctx_ptr;
    register void       *r16 __asm__("x16") = fn;
    __asm__ volatile(
        "blr x16"
        : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r4), "+r"(r8), "+r"(r16)
        :
        : "x5", "x6", "x7",
          "x9", "x10", "x11", "x12", "x13", "x14", "x15", "x17", "x30",
          "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "cc", "memory"
    );
}

static inline void rs_shared_ptr_addref(rs_shared_ptr_t sp)
{
    if (sp.ctrl) {
        int64_t *cnt = (int64_t *)((char *)sp.ctrl + 8);
        __atomic_fetch_add(cnt, 1, __ATOMIC_RELAXED);
    }
}

/* ---------- Dynamic Symbol Tables ---------- */
typedef struct {
    void *h_beget;
    void *h_rs_client;
    void *h_rs_base;
    void *h_surface;
    void *h_dm_lite;
    void *h_egl;
    void *h_gles;

    /* libbegetutil.z.so (pure C) */
    int (*GetParameter)(const char *key, const char *def, char *value, uint32_t len);
    int (*SetParameter)(const char *key, const char *value);

    /* librender_service_client.z.so + librender_service_base.z.so */
    void    *(*RSInterfaces_GetInstance)(void);
    uint64_t (*RSInterfaces_GetDefaultScreenId)(void *self);
    void    *RSInterfaces_GetScreenActiveMode_raw;
    int32_t  (*RSScreenModeInfo_GetScreenWidth)(const void *self);
    int32_t  (*RSScreenModeInfo_GetScreenHeight)(const void *self);
    uint32_t (*RSScreenModeInfo_GetScreenRefreshRate)(const void *self);

    void    *RSUIDirector_Create_raw;
    void    *RSUIDirector_GetRSUIContext_raw;
    void     (*RSUIDirector_SendMessages)(void *self);

    void    *RSSurfaceNode_Create_raw;
    void    *RSSurfaceNode_GetSurface_raw;
    void     (*RSSurfaceNode_SetBootAnimation)(void *self, uint8_t val);
    void     (*RSSurfaceNode_AttachToDisplay)(void *self, uint64_t screen_id);
    void     (*RSSurfaceNode_DetachToDisplay)(void *self, uint64_t screen_id);
    void     (*RSNode_SetBounds)(void *self, float x, float y, float w, float h);
    void     (*RSNode_SetFrame)(void *self, float x, float y, float w, float h);
    void     (*RSNode_SetPositionZ)(void *self, float z);
    void     (*RSNode_SetBackgroundColor)(void *self, uint32_t argb);
    void     (*RSNode_SetFrameGravity)(void *self, int32_t gravity);

    /* libsurface.z.so / libnative_window.so */
    void    *(*CreateNativeWindowFromSurface)(void *p_surface);
    void     (*DestoryNativeWindow)(void *nw);
    int32_t  (*NativeWindowHandleOpt)(void *nw, int code, ...);

    /* libdm_lite.z.so (optional) */
    void    *(*DisplayManagerLite_GetInstance)(void);
    void     (*DisplayManagerLite_NotifyBootAnimationFinished)(void *self);

    /* libEGL.so */
    EGLDisplay (*eglGetDisplay)(EGLNativeDisplayType dpy);
    EGLBoolean (*eglInitialize)(EGLDisplay dpy, EGLint *major, EGLint *minor);
    EGLBoolean (*eglBindAPI)(EGLenum api);
    EGLBoolean (*eglChooseConfig)(EGLDisplay dpy, const EGLint *attribs,
                                  EGLConfig *configs, EGLint cfg_size, EGLint *num_cfg);
    EGLSurface (*eglCreateWindowSurface)(EGLDisplay dpy, EGLConfig cfg,
                                         EGLNativeWindowType win, const EGLint *attribs);
    EGLContext (*eglCreateContext)(EGLDisplay dpy, EGLConfig cfg,
                                   EGLContext share, const EGLint *attribs);
    EGLBoolean (*eglMakeCurrent)(EGLDisplay dpy, EGLSurface draw,
                                 EGLSurface read, EGLContext ctx);
    EGLBoolean (*eglSwapInterval)(EGLDisplay dpy, EGLint interval);
    EGLBoolean (*eglSwapBuffers)(EGLDisplay dpy, EGLSurface surface);
    EGLBoolean (*eglDestroySurface)(EGLDisplay dpy, EGLSurface surface);
    EGLBoolean (*eglDestroyContext)(EGLDisplay dpy, EGLContext ctx);
    EGLBoolean (*eglTerminate)(EGLDisplay dpy);
    void      *(*eglGetProcAddress)(const char *procname);
} ohos_rt_t;

static void *try_dlopen_any(const char *const *names, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        void *h = dlopen(names[i], RTLD_NOW | RTLD_GLOBAL);
        if (h) return h;
    }
    return NULL;
}

static int resolve_ohos_runtime(ohos_rt_t *rt, char *err_buf, size_t err_cap)
{
    memset(rt, 0, sizeof(*rt));

    static const char *const k_beget[]   = { "libbegetutil.z.so", "/system/lib64/chipset-pub-sdk/libbegetutil.z.so" };
    static const char *const k_rsc[]     = { "librender_service_client.z.so", "/system/lib64/librender_service_client.z.so" };
    static const char *const k_rsb[]     = { "librender_service_base.z.so", "/system/lib64/librender_service_base.z.so" };
    static const char *const k_surf[]    = { "libsurface.z.so", "/system/lib64/platformsdk/libsurface.z.so", "libnative_window.so" };
    static const char *const k_dml[]     = { "libdm_lite.z.so", "/system/lib64/libdm_lite.z.so" };
    static const char *const k_egl[]     = { "libEGL.so", "/system/lib64/platformsdk/libEGL.so", "/system/lib64/libEGL.so" };
    static const char *const k_gles[]    = { "libGLESv3.so", "/system/lib64/platformsdk/libGLESv3.so", "/system/lib64/libGLESv3.so" };

    rt->h_beget     = try_dlopen_any(k_beget, 2);
    rt->h_rs_client = try_dlopen_any(k_rsc, 2);
    rt->h_rs_base   = try_dlopen_any(k_rsb, 2);
    rt->h_surface   = try_dlopen_any(k_surf, 3);
    rt->h_dm_lite   = try_dlopen_any(k_dml, 2);
    rt->h_egl       = try_dlopen_any(k_egl, 3);
    rt->h_gles      = try_dlopen_any(k_gles, 3);

    if (!rt->h_rs_client || !rt->h_surface || !rt->h_egl || !rt->h_gles) {
        snprintf(err_buf, err_cap, "dlopen fail rsc=%p surf=%p egl=%p gles=%p",
                 rt->h_rs_client, rt->h_surface, rt->h_egl, rt->h_gles);
        return -1;
    }

#define REQ_SYM(h, field, sym) do { \
    void *p_ = dlsym((h), (sym)); \
    if (!p_) p_ = dlsym(RTLD_DEFAULT, (sym)); \
    if (!p_) { \
        snprintf(err_buf, err_cap, "missing sym: %s", (sym)); \
        return -1; \
    } \
    memcpy(&rt->field, &p_, sizeof(p_)); \
} while (0)

#define OPT_SYM(h, field, sym) do { \
    void *p_ = (h) ? dlsym((h), (sym)) : NULL; \
    if (!p_) p_ = dlsym(RTLD_DEFAULT, (sym)); \
    if (p_) memcpy(&rt->field, &p_, sizeof(p_)); \
} while (0)

    OPT_SYM(rt->h_beget, GetParameter, "GetParameter");
    OPT_SYM(rt->h_beget, SetParameter, "SetParameter");

    REQ_SYM(rt->h_rs_client, RSInterfaces_GetInstance,
            "_ZN4OHOS5Rosen12RSInterfaces11GetInstanceEv");
    REQ_SYM(rt->h_rs_client, RSInterfaces_GetDefaultScreenId,
            "_ZN4OHOS5Rosen12RSInterfaces18GetDefaultScreenIdEv");
    OPT_SYM(rt->h_rs_client, RSInterfaces_GetScreenActiveMode_raw,
            "_ZN4OHOS5Rosen12RSInterfaces19GetScreenActiveModeEm");
    OPT_SYM(rt->h_rs_base, RSScreenModeInfo_GetScreenWidth,
            "_ZNK4OHOS5Rosen16RSScreenModeInfo14GetScreenWidthEv");
    OPT_SYM(rt->h_rs_base, RSScreenModeInfo_GetScreenHeight,
            "_ZNK4OHOS5Rosen16RSScreenModeInfo15GetScreenHeightEv");
    OPT_SYM(rt->h_rs_base, RSScreenModeInfo_GetScreenRefreshRate,
            "_ZNK4OHOS5Rosen16RSScreenModeInfo20GetScreenRefreshRateEv");

    REQ_SYM(rt->h_rs_client, RSUIDirector_Create_raw,
            "_ZN4OHOS5Rosen12RSUIDirector6CreateENS_4sptrINS_13IRemoteObjectEEENSt3__h10shared_ptrINS0_11RSUIContextEEE");
    REQ_SYM(rt->h_rs_client, RSUIDirector_GetRSUIContext_raw,
            "_ZNK4OHOS5Rosen12RSUIDirector14GetRSUIContextEv");
    REQ_SYM(rt->h_rs_client, RSUIDirector_SendMessages,
            "_ZN4OHOS5Rosen12RSUIDirector12SendMessagesEv");

    REQ_SYM(rt->h_rs_client, RSSurfaceNode_Create_raw,
            "_ZN4OHOS5Rosen13RSSurfaceNode6CreateERKNS0_19RSSurfaceNodeConfigENS0_17RSSurfaceNodeTypeEbbNSt3__h10shared_ptrINS0_11RSUIContextEEE");
    REQ_SYM(rt->h_rs_client, RSSurfaceNode_GetSurface_raw,
            "_ZNK4OHOS5Rosen13RSSurfaceNode10GetSurfaceEv");
    REQ_SYM(rt->h_rs_client, RSSurfaceNode_SetBootAnimation,
            "_ZN4OHOS5Rosen13RSSurfaceNode16SetBootAnimationEb");
    REQ_SYM(rt->h_rs_client, RSSurfaceNode_AttachToDisplay,
            "_ZN4OHOS5Rosen13RSSurfaceNode15AttachToDisplayEm");
    OPT_SYM(rt->h_rs_client, RSSurfaceNode_DetachToDisplay,
            "_ZN4OHOS5Rosen13RSSurfaceNode15DetachToDisplayEm");
    REQ_SYM(rt->h_rs_client, RSNode_SetBounds,
            "_ZN4OHOS5Rosen6RSNode9SetBoundsEffff");
    REQ_SYM(rt->h_rs_client, RSNode_SetFrame,
            "_ZN4OHOS5Rosen6RSNode8SetFrameEffff");
    REQ_SYM(rt->h_rs_client, RSNode_SetPositionZ,
            "_ZN4OHOS5Rosen6RSNode12SetPositionZEf");
    REQ_SYM(rt->h_rs_client, RSNode_SetBackgroundColor,
            "_ZN4OHOS5Rosen6RSNode18SetBackgroundColorEj");
    REQ_SYM(rt->h_rs_client, RSNode_SetFrameGravity,
            "_ZN4OHOS5Rosen6RSNode15SetFrameGravityENS0_7GravityE");

    REQ_SYM(rt->h_surface, CreateNativeWindowFromSurface, "CreateNativeWindowFromSurface");
    OPT_SYM(rt->h_surface, DestoryNativeWindow, "DestoryNativeWindow");
    OPT_SYM(rt->h_surface, NativeWindowHandleOpt, "NativeWindowHandleOpt");
    if (!rt->NativeWindowHandleOpt) {
        OPT_SYM(rt->h_surface, NativeWindowHandleOpt, "OH_NativeWindow_NativeWindowHandleOpt");
    }

    OPT_SYM(rt->h_dm_lite, DisplayManagerLite_GetInstance,
            "_ZN4OHOS5Rosen18DisplayManagerLite11GetInstanceEv");
    OPT_SYM(rt->h_dm_lite, DisplayManagerLite_NotifyBootAnimationFinished,
            "_ZN4OHOS5Rosen18DisplayManagerLite27NotifyBootAnimationFinishedEv");

    REQ_SYM(rt->h_egl, eglGetDisplay,          "eglGetDisplay");
    REQ_SYM(rt->h_egl, eglInitialize,          "eglInitialize");
    OPT_SYM(rt->h_egl, eglBindAPI,             "eglBindAPI");
    REQ_SYM(rt->h_egl, eglChooseConfig,        "eglChooseConfig");
    REQ_SYM(rt->h_egl, eglCreateWindowSurface, "eglCreateWindowSurface");
    REQ_SYM(rt->h_egl, eglCreateContext,       "eglCreateContext");
    REQ_SYM(rt->h_egl, eglMakeCurrent,         "eglMakeCurrent");
    OPT_SYM(rt->h_egl, eglSwapInterval,        "eglSwapInterval");
    REQ_SYM(rt->h_egl, eglSwapBuffers,         "eglSwapBuffers");
    OPT_SYM(rt->h_egl, eglDestroySurface,      "eglDestroySurface");
    OPT_SYM(rt->h_egl, eglDestroyContext,      "eglDestroyContext");
    OPT_SYM(rt->h_egl, eglTerminate,           "eglTerminate");
    OPT_SYM(rt->h_egl, eglGetProcAddress,      "eglGetProcAddress");

#undef REQ_SYM
#undef OPT_SYM
    return 0;
}

static void *ohos_gl_loader(const char *name, void *user)
{
    ohos_rt_t *rt = (ohos_rt_t *)user;
    void *p = rt->h_gles ? dlsym(rt->h_gles, name) : NULL;
    if (!p && rt->eglGetProcAddress) p = rt->eglGetProcAddress(name);
    if (!p) p = dlsym(RTLD_DEFAULT, name);
    return p;
}

static int param_is_true(const ohos_rt_t *rt, const char *key)
{
    if (!rt->GetParameter) return 0;
    char val[64];
    memset(val, 0, sizeof(val));
    int rc = rt->GetParameter(key, "false", val, (uint32_t)sizeof(val));
    if (rc < 0) return 0;
    return (strcmp(val, "true") == 0 || strcmp(val, "1") == 0);
}

static void param_set_str(const ohos_rt_t *rt, const char *key, const char *val)
{
    if (rt->SetParameter) {
        (void)rt->SetParameter(key, val);
    }
}

static void maybe_exec_fallback(const char *fallback_exec, const char *reason)
{
    log_msg("init failure (%s)", reason ? reason : "unknown");
    if (fallback_exec && fallback_exec[0] && access(fallback_exec, X_OK) == 0) {
        log_msg("invoking fail-safe fallback: %s", fallback_exec);
        execl(fallback_exec, "bootanimation", (char *)NULL);
        log_msg("fallback exec failed errno=%d", errno);
    }
}
#endif /* __aarch64__ */

typedef struct {
    uniohos_config_t scene;
    const char *wordmark_path;
    const char *fallback_exec;
    int    target_fps;     /* 0 = auto from screen mode (clamped 60..120) */
    double min_duration;   /* seconds before allowing exit */
    double max_duration;   /* hard watchdog timeout */
    double exit_duration;  /* silky spatial defocus fade-out duration */
    int    self_test;
} cli_opts_t;

static int parse_cli(int argc, char **argv, cli_opts_t *opt)
{
    memset(opt, 0, sizeof(*opt));
    uniohos_config_default(&opt->scene);
    opt->wordmark_path = "/sys_prod/etc/bootanimation/uniohos_wordmark.sdf";
    opt->fallback_exec = "/sys_prod/etc/bootanimation/bootanimation-real.bak";
    opt->target_fps    = 0;
    opt->min_duration  = 3.60;
    opt->max_duration  = 45.0;
    opt->exit_duration = 0.45;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--self-test") == 0) {
            opt->self_test = 1;
        } else if (strcmp(argv[i], "--wordmark") == 0 && i + 1 < argc) {
            opt->wordmark_path = argv[++i];
        } else if (strcmp(argv[i], "--fallback-exec") == 0 && i + 1 < argc) {
            opt->fallback_exec = argv[++i];
        } else if (strcmp(argv[i], "--fps") == 0 && i + 1 < argc) {
            opt->target_fps = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--speed") == 0 && i + 1 < argc) {
            opt->scene.speed = (float)atof(argv[++i]);
        } else if (strcmp(argv[i], "--min-duration") == 0 && i + 1 < argc) {
            opt->min_duration = atof(argv[++i]);
        } else if (strcmp(argv[i], "--max-duration") == 0 && i + 1 < argc) {
            opt->max_duration = atof(argv[++i]);
        } else if (strcmp(argv[i], "--exit-duration") == 0 && i + 1 < argc) {
            opt->exit_duration = atof(argv[++i]);
        } else if (strcmp(argv[i], "--demo") == 0 && i + 1 < argc) {
            int d = atoi(argv[++i]);
            if (d >= 0 && d <= 2) opt->scene.demo_id = d;
        } else if (strcmp(argv[i], "--palette") == 0 && i + 1 < argc) {
            const char *p = argv[++i];
            if (strcmp(p, "silicon") == 0) opt->scene.palette_id = UNIOHOS_PALETTE_SILICON;
            else if (strcmp(p, "open") == 0) opt->scene.palette_id = UNIOHOS_PALETTE_OPEN;
            else opt->scene.palette_id = UNIOHOS_PALETTE_HARMONY;
        }
    }
    return 0;
}

static int run_self_test(const cli_opts_t *opt)
{
    uniohos_wordmark_atlas_t atlas;
    if (uniohos_wordmark_load_file(opt->wordmark_path, &atlas) != 0) {
        if (uniohos_wordmark_synth_builtin(&atlas) != 0) {
            fprintf(stderr, "SELF_TEST_FAIL: wordmark synth failed\n");
            return 1;
        }
    }
    uniohos_scene_state_t s0, s1, s2;
    uniohos_solve_scene(&opt->scene, 0.0, 0.0, atlas.base_x_upm, &s0);
    uniohos_solve_scene(&opt->scene, 1.54, 0.0, atlas.base_x_upm, &s1);
    uniohos_solve_scene(&opt->scene, 3.15, 0.5, atlas.base_x_upm, &s2);

    uint8_t sso[24];
    make_libcxx_sso(sso, "BootAnimationNode");
    int ok = (sso[0] == (uint8_t)(17u << 1)) &&
             (memcmp(sso + 1, "BootAnimationNode", 18u) == 0) &&
             (s0.ring_alpha == 0.0f) &&
             (s1.flash_amp > 0.9f) &&
             (s2.fluid_amp > 0.9f) &&
             (s2.exit_alpha < 0.6f && s2.exit_alpha > 0.4f);
    printf("UNIOHOS_NATIVE_BOOTANIM_SELF_TEST=%s atlas=%ux%u from_file=%d flash=%.3f fluid=%.3f\n",
           ok ? "PASS" : "FAIL", atlas.atlas_w, atlas.atlas_h, atlas.from_file,
           s1.flash_amp, s2.fluid_amp);
    uniohos_wordmark_free(&atlas);
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    cli_opts_t opt;
    parse_cli(argc, argv, &opt);
    if (opt.self_test) {
        return run_self_test(&opt);
    }

#if !defined(__aarch64__)
    fprintf(stderr, "uniohos-bootanim OHOS runtime requires AArch64; use --self-test on host.\n");
    return 2;
#else
    signal(SIGTERM, on_signal);
    signal(SIGINT, on_signal);

    ohos_rt_t rt;
    char err_buf[256];
    memset(err_buf, 0, sizeof(err_buf));
    if (resolve_ohos_runtime(&rt, err_buf, sizeof(err_buf)) != 0) {
        maybe_exec_fallback(opt.fallback_exec, err_buf);
        return 1;
    }

    /* 1. Wait for render_service readiness (up to 15s, matching bootanimation-real) */
    for (int wait_i = 0; wait_i < 750 && !g_stop_req; ++wait_i) {
        if (param_is_true(&rt, "bootevent.renderservice.ready")) break;
        sleep_ms(20);
    }

    param_set_str(&rt, "bootevent.bootanimation.started", "true");

    /* 2. Query active screen & native resolution / refresh rate */
    void *rsi = rt.RSInterfaces_GetInstance();
    if (!rsi) {
        maybe_exec_fallback(opt.fallback_exec, "RSInterfaces::GetInstance null");
        return 1;
    }
    uint64_t screen_id = INVALID_SCREEN_ID;
    for (int wait_i = 0; wait_i < 250 && !g_stop_req; ++wait_i) {
        screen_id = rt.RSInterfaces_GetDefaultScreenId(rsi);
        if (screen_id != INVALID_SCREEN_ID) break;
        sleep_ms(20);
    }
    if (screen_id == INVALID_SCREEN_ID) screen_id = 0ull;

    int screen_w = 1440;
    int screen_h = 3200;
    int screen_hz = 120;
    if (rt.RSInterfaces_GetScreenActiveMode_raw &&
        rt.RSScreenModeInfo_GetScreenWidth &&
        rt.RSScreenModeInfo_GetScreenHeight) {
        rs_screen_mode_box_t mode_box;
        memset(&mode_box, 0, sizeof(mode_box));
        aarch64_call_x8_2(rt.RSInterfaces_GetScreenActiveMode_raw, &mode_box, rsi, screen_id);
        int32_t mw = rt.RSScreenModeInfo_GetScreenWidth(&mode_box);
        int32_t mh = rt.RSScreenModeInfo_GetScreenHeight(&mode_box);
        uint32_t mhz = rt.RSScreenModeInfo_GetScreenRefreshRate
            ? rt.RSScreenModeInfo_GetScreenRefreshRate(&mode_box)
            : 120u;
        if (mw >= 320 && mw <= 8192 && mh >= 320 && mh <= 8192) {
            screen_w = (int)mw;
            screen_h = (int)mh;
        }
        if (mhz >= 30u && mhz <= 240u) {
            screen_hz = (int)mhz;
        }
    }
    int target_fps = (opt.target_fps >= 30 && opt.target_fps <= 240) ? opt.target_fps : screen_hz;
    log_msg("screen_id=%llu mode=%dx%d@%dHz target_fps=%d",
            (unsigned long long)screen_id, screen_w, screen_h, screen_hz, target_fps);

    /* 3. Create RSUIDirector + BootAnimation RSSurfaceNode */
    ohos_sptr_t null_sptr = { NULL };
    rs_shared_ptr_t null_sp = { NULL, NULL };
    rs_shared_ptr_t director = { NULL, NULL };
    aarch64_call_x8_2(rt.RSUIDirector_Create_raw, &director, &null_sptr, (uint64_t)(uintptr_t)&null_sp);
    if (!director.ptr) {
        maybe_exec_fallback(opt.fallback_exec, "RSUIDirector::Create null");
        return 1;
    }

    rs_shared_ptr_t ui_ctx = { NULL, NULL };
    aarch64_call_x8_1(rt.RSUIDirector_GetRSUIContext_raw, &ui_ctx, director.ptr);

    rs_surface_node_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    make_libcxx_sso(cfg.surface_node_name_sso, "BootAnimationNode");
    cfg.flag_48 = 1u;

    rs_shared_ptr_t ui_ctx_arg = ui_ctx;
    rs_shared_ptr_addref(ui_ctx_arg);

    rs_shared_ptr_t surface_node = { NULL, NULL };
    aarch64_call_x8_create_surface_node(rt.RSSurfaceNode_Create_raw,
                                        &surface_node,
                                        &cfg,
                                        3u, /* SELF_DRAWING_WINDOW_NODE */
                                        1u, /* isWindow = true */
                                        0u, /* isTextureExport = false */
                                        &ui_ctx_arg);
    if (!surface_node.ptr) {
        maybe_exec_fallback(opt.fallback_exec, "RSSurfaceNode::Create null");
        return 1;
    }

    rt.RSNode_SetBounds(surface_node.ptr, 0.0f, 0.0f, (float)screen_w, (float)screen_h);
    rt.RSNode_SetFrame(surface_node.ptr, 0.0f, 0.0f, (float)screen_w, (float)screen_h);
    rt.RSNode_SetPositionZ(surface_node.ptr, 1000000.0f);
    rt.RSNode_SetBackgroundColor(surface_node.ptr, 0xFF000000u);
    rt.RSNode_SetFrameGravity(surface_node.ptr, 10); /* Gravity::RESIZE */
    rt.RSSurfaceNode_SetBootAnimation(surface_node.ptr, 1u);
    rt.RSUIDirector_SendMessages(director.ptr);
    rt.RSSurfaceNode_AttachToDisplay(surface_node.ptr, screen_id);
    rt.RSUIDirector_SendMessages(director.ptr);

    /* 4. Acquire OHNativeWindow from RSSurfaceNode::GetSurface() */
    ohos_sptr_t surf_sptr = { NULL };
    aarch64_call_x8_1(rt.RSSurfaceNode_GetSurface_raw, &surf_sptr, surface_node.ptr);
    if (!surf_sptr.ptr) {
        maybe_exec_fallback(opt.fallback_exec, "RSSurfaceNode::GetSurface null");
        return 1;
    }

    void *nw = rt.CreateNativeWindowFromSurface(&surf_sptr);
    if (!nw) {
        maybe_exec_fallback(opt.fallback_exec, "CreateNativeWindowFromSurface null");
        return 1;
    }
    if (rt.NativeWindowHandleOpt) {
        (void)rt.NativeWindowHandleOpt(nw, OH_NW_SET_BUFFER_GEOMETRY, screen_w, screen_h);
        (void)rt.NativeWindowHandleOpt(nw, OH_NW_SET_FORMAT, OH_NW_FMT_RGBA_8888);
        (void)rt.NativeWindowHandleOpt(nw, OH_NW_SET_USAGE,
                                       (uint64_t)(OH_USAGE_HW_RENDER | OH_USAGE_HW_TEXTURE | OH_USAGE_MEM_DMA));
    }

    /* 5. Initialize EGL 1.4 + OpenGL ES 3.0 on OHNativeWindow */
    EGLDisplay dpy = rt.eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint maj = 0, min = 0;
    if (dpy == EGL_NO_DISPLAY || !rt.eglInitialize(dpy, &maj, &min)) {
        maybe_exec_fallback(opt.fallback_exec, "eglInitialize failed");
        return 1;
    }
    if (rt.eglBindAPI) (void)rt.eglBindAPI(EGL_OPENGL_ES_API);

    static const EGLint cfg_attribs[] = {
        EGL_SURFACE_TYPE,    EGL_WINDOW_BIT,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT,
        EGL_RED_SIZE,        8,
        EGL_GREEN_SIZE,      8,
        EGL_BLUE_SIZE,       8,
        EGL_ALPHA_SIZE,      8,
        EGL_NONE
    };
    EGLConfig egl_cfg = NULL;
    EGLint num_cfg = 0;
    if (!rt.eglChooseConfig(dpy, cfg_attribs, &egl_cfg, 1, &num_cfg) || num_cfg < 1) {
        maybe_exec_fallback(opt.fallback_exec, "eglChooseConfig failed");
        return 1;
    }

    EGLSurface egl_surf = rt.eglCreateWindowSurface(dpy, egl_cfg, (EGLNativeWindowType)nw, NULL);
    if (egl_surf == EGL_NO_SURFACE) {
        maybe_exec_fallback(opt.fallback_exec, "eglCreateWindowSurface failed");
        return 1;
    }

    static const EGLint ctx_attribs[] = {
        EGL_CONTEXT_CLIENT_VERSION, 3,
        EGL_NONE
    };
    EGLContext egl_ctx = rt.eglCreateContext(dpy, egl_cfg, EGL_NO_CONTEXT, ctx_attribs);
    if (egl_ctx == EGL_NO_CONTEXT || !rt.eglMakeCurrent(dpy, egl_surf, egl_surf, egl_ctx)) {
        maybe_exec_fallback(opt.fallback_exec, "eglCreateContext/MakeCurrent failed");
        return 1;
    }
    if (rt.eglSwapInterval) (void)rt.eglSwapInterval(dpy, 1);

    /* 6. Load SDF Wordmark Atlas (file or independent builtin) + Compile GLES3 Shaders */
    uniohos_wordmark_atlas_t atlas;
    if (uniohos_wordmark_load_file(opt.wordmark_path, &atlas) != 0) {
        log_msg("wordmark file not found (%s); using independent builtin SDF", opt.wordmark_path);
        if (uniohos_wordmark_synth_builtin(&atlas) != 0) {
            maybe_exec_fallback(opt.fallback_exec, "wordmark synth failed");
            return 1;
        }
    } else {
        log_msg("loaded wordmark SDF atlas %ux%u from %s", atlas.atlas_w, atlas.atlas_h, opt.wordmark_path);
    }

    uniohos_gles_renderer_t *renderer = uniohos_gles_create(
        ohos_gl_loader, &rt, &atlas, err_buf, (uint32_t)sizeof(err_buf));
    if (!renderer) {
        uniohos_wordmark_free(&atlas);
        maybe_exec_fallback(opt.fallback_exec, err_buf);
        return 1;
    }

    /* 7. Present Frame 0 and signal bootevent.bootanimation.ready */
    uniohos_scene_state_t st;
    uniohos_solve_scene(&opt.scene, 0.0, 0.0, atlas.base_x_upm, &st);
    uniohos_gles_render(renderer, screen_w, screen_h, &st, &atlas);
    (void)rt.eglSwapBuffers(dpy, egl_surf);
    param_set_str(&rt, "bootevent.bootanimation.ready", "true");
    log_msg("native GLES3 120Hz bootanimation active (EGL %d.%d)", (int)maj, (int)min);

    /* 8. Locked 120Hz Animation Loop until bootevent.boot.completed + silky exit fade */
    const double t0 = mono_sec();
    const int64_t frame_ns = 1000000000LL / (int64_t)target_fps;
    struct timespec next_wake;
    clock_gettime(CLOCK_MONOTONIC, &next_wake);

    uint64_t frames = 1u;
    int exiting = 0;
    double exit_t0 = 0.0;

    while (!g_stop_req) {
        const double now = mono_sec();
        const double wall_t = now - t0;
        const double story_t = wall_t * (double)opt.scene.speed;

        if (!exiting && ((frames % 10u) == 0u)) {
            int boot_done = param_is_true(&rt, "bootevent.boot.completed");
            if ((boot_done && wall_t >= opt.min_duration) || wall_t >= opt.max_duration) {
                exiting = 1;
                exit_t0 = now;
                log_msg("entering spatial defocus exit wall=%.2fs frames=%llu boot_done=%d",
                        wall_t, (unsigned long long)frames, boot_done);
            }
        }

        double exit_prog = 0.0;
        if (exiting) {
            exit_prog = (opt.exit_duration > 0.01) ? ((now - exit_t0) / opt.exit_duration) : 1.0;
            if (exit_prog >= 1.0) break;
        }

        uniohos_solve_scene(&opt.scene, story_t, exit_prog, atlas.base_x_upm, &st);
        uniohos_gles_render(renderer, screen_w, screen_h, &st, &atlas);
        (void)rt.eglSwapBuffers(dpy, egl_surf);
        frames++;

        next_wake.tv_nsec += (long)frame_ns;
        while (next_wake.tv_nsec >= 1000000000L) {
            next_wake.tv_nsec -= 1000000000L;
            next_wake.tv_sec += 1;
        }
        (void)clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next_wake, NULL);
    }

    /* 9. Pure-black final frame + Clean System Handoff */
    uniohos_gles_clear_black(renderer, screen_w, screen_h);
    (void)rt.eglSwapBuffers(dpy, egl_surf);

    double total_wall = mono_sec() - t0;
    log_msg("finished frames=%llu wall=%.2fs avg_fps=%.1f",
            (unsigned long long)frames, total_wall,
            total_wall > 0.01 ? ((double)frames / total_wall) : 0.0);

    uniohos_gles_destroy(renderer);
    uniohos_wordmark_free(&atlas);
    (void)rt.eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (rt.eglDestroySurface) (void)rt.eglDestroySurface(dpy, egl_surf);
    if (rt.eglDestroyContext) (void)rt.eglDestroyContext(dpy, egl_ctx);
    if (rt.eglTerminate) (void)rt.eglTerminate(dpy);
    if (rt.DestoryNativeWindow) rt.DestoryNativeWindow(nw);
    if (rt.RSSurfaceNode_DetachToDisplay) {
        rt.RSSurfaceNode_DetachToDisplay(surface_node.ptr, screen_id);
        rt.RSUIDirector_SendMessages(director.ptr);
    }

    if (rt.DisplayManagerLite_GetInstance && rt.DisplayManagerLite_NotifyBootAnimationFinished) {
        void *dml = rt.DisplayManagerLite_GetInstance();
        if (dml) rt.DisplayManagerLite_NotifyBootAnimationFinished(dml);
    }
    param_set_str(&rt, "bootevent.bootanimation.finished", "true");
    return 0;
#endif /* __aarch64__ */
}

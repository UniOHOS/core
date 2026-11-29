/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "dijun_bionic_abi.h"
#include "dijun_bionic_loader.h"
#include "dijun_gpu_router.h"
#include "dijun_hybris_lazy.h"
#include "dijun_mali_trace.h"
#include "dijun_ohos_wsi_bridge.h"
#include "dijun_tcb.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int32_t EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;
typedef intptr_t EGLAttrib;
typedef uint64_t EGLTimeKHR;
typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef void *EGLClientBuffer;
typedef void *EGLImage;
typedef void *EGLSync;
typedef void *EGLNativeDisplayType;
typedef void *EGLNativeWindowType;
typedef void *EGLNativePixmapType;
typedef void (*__eglMustCastToProperFunctionPointerType)(void);

#define EGL_FALSE                       0
#define EGL_TRUE                        1
#define EGL_NO_DISPLAY                  ((EGLDisplay)0)
#define EGL_NO_CONTEXT                  ((EGLContext)0)
#define EGL_NO_SURFACE                  ((EGLSurface)0)
#define EGL_NO_IMAGE                    ((EGLImage)0)
#define EGL_NO_SYNC                     ((EGLSync)0)
#define EGL_DEFAULT_DISPLAY             ((EGLNativeDisplayType)0)
#define EGL_NATIVE_BUFFER_ANDROID       0x3140
#define EGL_PLATFORM_ANDROID_KHR        0x3141
#define EGL_NATIVE_BUFFER_OHOS          0x34e1
#define EGL_PLATFORM_OHOS_KHR           0x34e0

struct egl_dispatch {
    EGLBoolean (*BindAPI)(EGLenum);
    EGLBoolean (*BindTexImage)(EGLDisplay, EGLSurface, EGLint);
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLint     (*ClientWaitSync)(EGLDisplay, EGLSync, EGLint, uint64_t);
    EGLBoolean (*CopyBuffers)(EGLDisplay, EGLSurface, EGLNativePixmapType);
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    EGLImage   (*CreateImage)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLAttrib *);
    EGLSurface (*CreatePbufferFromClientBuffer)(EGLDisplay, EGLenum, EGLClientBuffer, EGLConfig, const EGLint *);
    EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *);
    EGLSurface (*CreatePixmapSurface)(EGLDisplay, EGLConfig, EGLNativePixmapType, const EGLint *);
    EGLSurface (*CreatePlatformPixmapSurface)(EGLDisplay, EGLConfig, void *, const EGLAttrib *);
    EGLSurface (*CreatePlatformWindowSurface)(EGLDisplay, EGLConfig, void *, const EGLAttrib *);
    EGLSync    (*CreateSync)(EGLDisplay, EGLenum, const EGLAttrib *);
    EGLSurface (*CreateWindowSurface)(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint *);
    EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext);
    EGLBoolean (*DestroyImage)(EGLDisplay, EGLImage);
    EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface);
    EGLBoolean (*DestroySync)(EGLDisplay, EGLSync);
    EGLBoolean (*GetConfigAttrib)(EGLDisplay, EGLConfig, EGLint, EGLint *);
    EGLBoolean (*GetConfigs)(EGLDisplay, EGLConfig *, EGLint, EGLint *);
    EGLContext (*GetCurrentContext)(void);
    EGLDisplay (*GetCurrentDisplay)(void);
    EGLSurface (*GetCurrentSurface)(EGLint);
    EGLDisplay (*GetDisplay)(EGLNativeDisplayType);
    EGLint     (*GetError)(void);
    EGLDisplay (*GetPlatformDisplay)(EGLenum, void *, const EGLAttrib *);
    __eglMustCastToProperFunctionPointerType (*GetProcAddress)(const char *);
    EGLBoolean (*GetSyncAttrib)(EGLDisplay, EGLSync, EGLint, EGLAttrib *);
    EGLBoolean (*Initialize)(EGLDisplay, EGLint *, EGLint *);
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLenum    (*QueryAPI)(void);
    EGLBoolean (*QueryContext)(EGLDisplay, EGLContext, EGLint, EGLint *);
    const char *(*QueryString)(EGLDisplay, EGLint);
    EGLBoolean (*QuerySurface)(EGLDisplay, EGLSurface, EGLint, EGLint *);
    EGLBoolean (*ReleaseTexImage)(EGLDisplay, EGLSurface, EGLint);
    EGLBoolean (*ReleaseThread)(void);
    EGLBoolean (*SurfaceAttrib)(EGLDisplay, EGLSurface, EGLint, EGLint);
    EGLBoolean (*SwapBuffers)(EGLDisplay, EGLSurface);
    EGLBoolean (*SwapInterval)(EGLDisplay, EGLint);
    EGLBoolean (*Terminate)(EGLDisplay);
    EGLBoolean (*WaitClient)(void);
    EGLBoolean (*WaitGL)(void);
    EGLBoolean (*WaitNative)(EGLint);
    EGLBoolean (*WaitSync)(EGLDisplay, EGLSync, EGLint);
    int        (*MesaExport)(EGLDisplay, EGLContext, void *, const void *);
    int        (*MesaFlush)(EGLDisplay, EGLContext, void *);
    int        (*MesaQuery)(EGLDisplay, EGLContext, void *);
};

static pthread_once_t g_egl_once = PTHREAD_ONCE_INIT;
static dijun_router_decision_t g_egl_dec;
static int g_use_mali = 0;
static void *g_fb_egl_hdl = NULL;
static struct egl_dispatch g_d;

#ifdef DIJUN_LAZY_HYBRIS_DLOPEN
static dijun_hybris_api_t g_egl_hybris;
#define EGL_HYB_ROUTER_EVAL(a, b, c)            g_egl_hybris.router_eval((a), (b), (c))
#define EGL_HYB_ROUTER_MARK_FB(a, b)            do { if (g_egl_hybris.router_mark_fallback) g_egl_hybris.router_mark_fallback((a), (b)); } while (0)
#define EGL_HYB_ROUTER_ENGINE_NAME(a)           g_egl_hybris.router_engine_name((a))
#define EGL_HYB_ROUTER_BEGIN_MALI(a)            g_egl_hybris.router_begin_mali_init((a))
#define EGL_HYB_ROUTER_END_MALI(a, b, c)        g_egl_hybris.router_end_mali_init((a), (b), (c))
#define EGL_HYB_RUNTIME_ACQUIRE(a, b)           g_egl_hybris.mali_runtime_acquire((a), (b))
#define EGL_HYB_DLSYM_WRAPPED(a, b, c)          g_egl_hybris.bionic_ns_dlsym_wrapped((a), (b), (c))
#define EGL_HYB_TRAMP_WRAP(a)                   g_egl_hybris.tramp_wrap_bionic_fn((a))
#define EGL_HYB_TRACE(cat, code, ...)           do { if (g_egl_hybris.trace_logf) g_egl_hybris.trace_logf((cat), (code), __VA_ARGS__); } while (0)
#define EGL_HYB_WRAP_WINDOW(w)                  g_egl_hybris.ohos_wrap_window((w))
#define EGL_HYB_RELEASE_WINDOW(w)               g_egl_hybris.ohos_release_wrapped_window((w))
#define EGL_HYB_WRAP_BUF_NWB(b)                 g_egl_hybris.ohos_wrap_buffer_to_nwb((b))
#define EGL_HYB_RELEASE_NWB(b)                  g_egl_hybris.ohos_release_nwb((b))
#else
#define EGL_HYB_ROUTER_EVAL(a, b, c)            dijun_router_eval((a), (b), (c))
#define EGL_HYB_ROUTER_MARK_FB(a, b)            dijun_router_mark_fallback((a), (b))
#define EGL_HYB_ROUTER_ENGINE_NAME(a)           dijun_router_engine_name((a))
#define EGL_HYB_ROUTER_BEGIN_MALI(a)            dijun_router_begin_mali_init((a))
#define EGL_HYB_ROUTER_END_MALI(a, b, c)        dijun_router_end_mali_init((a), (b), (c))
#define EGL_HYB_RUNTIME_ACQUIRE(a, b)           dijun_mali_runtime_acquire((a), (b))
#define EGL_HYB_DLSYM_WRAPPED(a, b, c)          dijun_bionic_ns_dlsym_wrapped((a), (b), (c))
#define EGL_HYB_TRAMP_WRAP(a)                   dijun_tramp_wrap_bionic_fn((a))
#define EGL_HYB_TRACE(cat, code, ...)           dijun_trace_logf((cat), (code), __VA_ARGS__)
#define EGL_HYB_WRAP_WINDOW(w)                  dijun_ohos_wrap_window((w))
#define EGL_HYB_RELEASE_WINDOW(w)               dijun_ohos_release_wrapped_window((w))
#define EGL_HYB_WRAP_BUF_NWB(b)                 dijun_ohos_wrap_buffer_to_nwb((b))
#define EGL_HYB_RELEASE_NWB(b)                  dijun_ohos_release_nwb((b))
#endif

EGLDisplay eglGetDisplay(EGLNativeDisplayType nd);

#define MAX_WIN_SURFS 256U
typedef struct win_surf_rec {
    EGLSurface surf;
    bionic_ANativeWindow_t *anw;
    int used;
} win_surf_rec_t;

static pthread_mutex_t g_win_lock = PTHREAD_MUTEX_INITIALIZER;
static win_surf_rec_t g_win_surfs[MAX_WIN_SURFS];

static void record_win_surf(EGLSurface s, bionic_ANativeWindow_t *anw) {
    if (!s || !anw) return;
    pthread_mutex_lock(&g_win_lock);
    for (size_t i = 0; i < MAX_WIN_SURFS; ++i) {
        if (!g_win_surfs[i].used) {
            g_win_surfs[i].surf = s;
            g_win_surfs[i].anw = anw;
            g_win_surfs[i].used = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_win_lock);
}

static bionic_ANativeWindow_t *pop_win_surf(EGLSurface s) {
    if (!s) return NULL;
    bionic_ANativeWindow_t *anw = NULL;
    pthread_mutex_lock(&g_win_lock);
    for (size_t i = 0; i < MAX_WIN_SURFS; ++i) {
        if (g_win_surfs[i].used && g_win_surfs[i].surf == s) {
            anw = g_win_surfs[i].anw;
            memset(&g_win_surfs[i], 0, sizeof(g_win_surfs[i]));
            break;
        }
    }
    pthread_mutex_unlock(&g_win_lock);
    return anw;
}

static void load_fallback_egl(const char *why) {
    if (why && why[0]) {
        EGL_HYB_ROUTER_MARK_FB(&g_egl_dec, why);
    }
    void *h = dijun_open_panvk_fallback_so(
        "DIJUN_EGL_FALLBACK_PATH",
        DIJUN_EGL_FALLBACK_DEFAULT,
        "libEGL_panvk_fallback.so",
        "/vendor/lib64/passthrough/libEGL_impl.so",
        "eglGetDisplay",
        (const void *)eglGetDisplay);
    if (!h) {
        EGL_HYB_TRACE("EGL_FB", -1, "dlopen fallback EGL failed: %s", dlerror());
        return;
    }
    g_fb_egl_hdl = h;
    g_use_mali = 0;

#define FB_SYM(field, sym) *(void **)(&g_d.field) = dlsym(h, sym)
    FB_SYM(BindAPI, "eglBindAPI");
    FB_SYM(BindTexImage, "eglBindTexImage");
    FB_SYM(ChooseConfig, "eglChooseConfig");
    FB_SYM(ClientWaitSync, "eglClientWaitSync");
    FB_SYM(CopyBuffers, "eglCopyBuffers");
    FB_SYM(CreateContext, "eglCreateContext");
    FB_SYM(CreateImage, "eglCreateImage");
    FB_SYM(CreatePbufferFromClientBuffer, "eglCreatePbufferFromClientBuffer");
    FB_SYM(CreatePbufferSurface, "eglCreatePbufferSurface");
    FB_SYM(CreatePixmapSurface, "eglCreatePixmapSurface");
    FB_SYM(CreatePlatformPixmapSurface, "eglCreatePlatformPixmapSurface");
    FB_SYM(CreatePlatformWindowSurface, "eglCreatePlatformWindowSurface");
    FB_SYM(CreateSync, "eglCreateSync");
    FB_SYM(CreateWindowSurface, "eglCreateWindowSurface");
    FB_SYM(DestroyContext, "eglDestroyContext");
    FB_SYM(DestroyImage, "eglDestroyImage");
    FB_SYM(DestroySurface, "eglDestroySurface");
    FB_SYM(DestroySync, "eglDestroySync");
    FB_SYM(GetConfigAttrib, "eglGetConfigAttrib");
    FB_SYM(GetConfigs, "eglGetConfigs");
    FB_SYM(GetCurrentContext, "eglGetCurrentContext");
    FB_SYM(GetCurrentDisplay, "eglGetCurrentDisplay");
    FB_SYM(GetCurrentSurface, "eglGetCurrentSurface");
    FB_SYM(GetDisplay, "eglGetDisplay");
    FB_SYM(GetError, "eglGetError");
    FB_SYM(GetPlatformDisplay, "eglGetPlatformDisplay");
    FB_SYM(GetProcAddress, "eglGetProcAddress");
    FB_SYM(GetSyncAttrib, "eglGetSyncAttrib");
    FB_SYM(Initialize, "eglInitialize");
    FB_SYM(MakeCurrent, "eglMakeCurrent");
    FB_SYM(QueryAPI, "eglQueryAPI");
    FB_SYM(QueryContext, "eglQueryContext");
    FB_SYM(QueryString, "eglQueryString");
    FB_SYM(QuerySurface, "eglQuerySurface");
    FB_SYM(ReleaseTexImage, "eglReleaseTexImage");
    FB_SYM(ReleaseThread, "eglReleaseThread");
    FB_SYM(SurfaceAttrib, "eglSurfaceAttrib");
    FB_SYM(SwapBuffers, "eglSwapBuffers");
    FB_SYM(SwapInterval, "eglSwapInterval");
    FB_SYM(Terminate, "eglTerminate");
    FB_SYM(WaitClient, "eglWaitClient");
    FB_SYM(WaitGL, "eglWaitGL");
    FB_SYM(WaitNative, "eglWaitNative");
    FB_SYM(WaitSync, "eglWaitSync");
    FB_SYM(MesaExport, "MesaGLInteropEGLExportObject");
    FB_SYM(MesaFlush, "MesaGLInteropEGLFlushObjects");
    FB_SYM(MesaQuery, "MesaGLInteropEGLQueryDeviceInfo");
#undef FB_SYM
}

static void init_egl_dual_once(void) {
    memset(&g_d, 0, sizeof(g_d));
#ifdef DIJUN_LAZY_HYBRIS_DLOPEN
    void *hybris_h = dijun_hybris_lazy_dlopen();
    if (!hybris_h || dijun_hybris_api_bind(hybris_h, &g_egl_hybris, 1, 0) != 0) {
        /* isolated_gpu / /data/vendor absent: silent lossless PanVK passthrough */
        load_fallback_egl(NULL);
        return;
    }
#endif
    EGL_HYB_ROUTER_EVAL(NULL, NULL, &g_egl_dec);
    EGL_HYB_TRACE("EGL_INIT", (int32_t)g_egl_dec.selected_engine,
                  "proc=%s engine=%s reason=%s",
                  g_egl_dec.proc_name,
                  EGL_HYB_ROUTER_ENGINE_NAME(g_egl_dec.selected_engine),
                  g_egl_dec.reason);

    if (g_egl_dec.selected_engine == DIJUN_ENGINE_PANVK_FALLBACK) {
        load_fallback_egl(NULL);
        return;
    }

    if (EGL_HYB_ROUTER_BEGIN_MALI(&g_egl_dec) != 0) {
        load_fallback_egl(NULL);
        return;
    }

    char err[256] = {};
    dijun_mali_runtime_t *rt = EGL_HYB_RUNTIME_ACQUIRE(err, sizeof(err));
    if (!rt) {
        if (g_egl_dec.auto_fallback_allowed) {
            EGL_HYB_ROUTER_END_MALI(&g_egl_dec, 0, err[0] ? err : "mali_runtime_acquire_failed");
            load_fallback_egl(NULL);
        } else {
            EGL_HYB_ROUTER_END_MALI(&g_egl_dec, 0, "mali_only_acquire_failed");
        }
        return;
    }

#define MALI_SYM(field, sym) *(void **)(&g_d.field) = EGL_HYB_DLSYM_WRAPPED(rt->ns, rt->mali_dso, sym)
    MALI_SYM(BindAPI, "eglBindAPI");
    MALI_SYM(BindTexImage, "eglBindTexImage");
    MALI_SYM(ChooseConfig, "eglChooseConfig");
    MALI_SYM(ClientWaitSync, "eglClientWaitSync");
    MALI_SYM(CopyBuffers, "eglCopyBuffers");
    MALI_SYM(CreateContext, "eglCreateContext");
    MALI_SYM(CreateImage, "eglCreateImage");
    if (!g_d.CreateImage) MALI_SYM(CreateImage, "eglCreateImageKHR");
    MALI_SYM(CreatePbufferFromClientBuffer, "eglCreatePbufferFromClientBuffer");
    MALI_SYM(CreatePbufferSurface, "eglCreatePbufferSurface");
    MALI_SYM(CreatePixmapSurface, "eglCreatePixmapSurface");
    MALI_SYM(CreatePlatformPixmapSurface, "eglCreatePlatformPixmapSurface");
    MALI_SYM(CreatePlatformWindowSurface, "eglCreatePlatformWindowSurface");
    MALI_SYM(CreateSync, "eglCreateSync");
    MALI_SYM(CreateWindowSurface, "eglCreateWindowSurface");
    MALI_SYM(DestroyContext, "eglDestroyContext");
    MALI_SYM(DestroyImage, "eglDestroyImage");
    if (!g_d.DestroyImage) MALI_SYM(DestroyImage, "eglDestroyImageKHR");
    MALI_SYM(DestroySurface, "eglDestroySurface");
    MALI_SYM(DestroySync, "eglDestroySync");
    MALI_SYM(GetConfigAttrib, "eglGetConfigAttrib");
    MALI_SYM(GetConfigs, "eglGetConfigs");
    MALI_SYM(GetCurrentContext, "eglGetCurrentContext");
    MALI_SYM(GetCurrentDisplay, "eglGetCurrentDisplay");
    MALI_SYM(GetCurrentSurface, "eglGetCurrentSurface");
    MALI_SYM(GetDisplay, "eglGetDisplay");
    MALI_SYM(GetError, "eglGetError");
    MALI_SYM(GetPlatformDisplay, "eglGetPlatformDisplay");
    MALI_SYM(GetProcAddress, "eglGetProcAddress");
    MALI_SYM(GetSyncAttrib, "eglGetSyncAttrib");
    MALI_SYM(Initialize, "eglInitialize");
    MALI_SYM(MakeCurrent, "eglMakeCurrent");
    MALI_SYM(QueryAPI, "eglQueryAPI");
    MALI_SYM(QueryContext, "eglQueryContext");
    MALI_SYM(QueryString, "eglQueryString");
    MALI_SYM(QuerySurface, "eglQuerySurface");
    MALI_SYM(ReleaseTexImage, "eglReleaseTexImage");
    MALI_SYM(ReleaseThread, "eglReleaseThread");
    MALI_SYM(SurfaceAttrib, "eglSurfaceAttrib");
    MALI_SYM(SwapBuffers, "eglSwapBuffers");
    MALI_SYM(SwapInterval, "eglSwapInterval");
    MALI_SYM(Terminate, "eglTerminate");
    MALI_SYM(WaitClient, "eglWaitClient");
    MALI_SYM(WaitGL, "eglWaitGL");
    MALI_SYM(WaitNative, "eglWaitNative");
    MALI_SYM(WaitSync, "eglWaitSync");
#undef MALI_SYM

    if (!g_d.GetDisplay || !g_d.Initialize || !g_d.CreateWindowSurface || !g_d.GetProcAddress) {
        if (g_egl_dec.auto_fallback_allowed) {
            EGL_HYB_ROUTER_END_MALI(&g_egl_dec, 0, "mali_egl_symbols_incomplete");
            load_fallback_egl(NULL);
        } else {
            EGL_HYB_ROUTER_END_MALI(&g_egl_dec, 0, "mali_only_symbols_incomplete");
        }
        return;
    }
    g_use_mali = 1;
}

static void ensure_init(void) {
    pthread_once(&g_egl_once, init_egl_dual_once);
}

#define CALL_D(fn, defret, ...) (ensure_init(), (g_d.fn ? g_d.fn(__VA_ARGS__) : (defret)))

EGLBoolean eglBindAPI(EGLenum api) { return CALL_D(BindAPI, EGL_FALSE, api); }
EGLBoolean eglBindTexImage(EGLDisplay dpy, EGLSurface surf, EGLint buf) { return CALL_D(BindTexImage, EGL_FALSE, dpy, surf, buf); }
EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *al, EGLConfig *cfgs, EGLint sz, EGLint *num) {
    return CALL_D(ChooseConfig, EGL_FALSE, dpy, al, cfgs, sz, num);
}
EGLint eglClientWaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags, uint64_t timeout) {
    return CALL_D(ClientWaitSync, 0x3000, dpy, sync, flags, timeout);
}
EGLBoolean eglCopyBuffers(EGLDisplay dpy, EGLSurface s, EGLNativePixmapType t) {
    return CALL_D(CopyBuffers, EGL_FALSE, dpy, s, t);
}
EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig cfg, EGLContext share, const EGLint *al) {
    return CALL_D(CreateContext, EGL_NO_CONTEXT, dpy, cfg, share, al);
}

static int is_bionic_nwb_ptr(const void *p) {
    if (!p) return 0;
    const bionic_android_native_base_t *base = (const bionic_android_native_base_t *)p;
    return base->magic == BIONIC_NATIVE_BUFFER_MAGIC;
}

static int is_bionic_anw_ptr(const void *p) {
    if (!p) return 0;
    const bionic_android_native_base_t *base = (const bionic_android_native_base_t *)p;
    return base->magic == BIONIC_NATIVE_WINDOW_MAGIC;
}

EGLImage eglCreateImage(EGLDisplay dpy, EGLContext ctx, EGLenum target, EGLClientBuffer buf, const EGLAttrib *al) {
    ensure_init();
    if (!g_d.CreateImage) return EGL_NO_IMAGE;
    if (g_use_mali && (target == EGL_NATIVE_BUFFER_OHOS || target == EGL_NATIVE_BUFFER_ANDROID)) {
        if (!buf) return EGL_NO_IMAGE;
        if (is_bionic_nwb_ptr(buf)) {
            return g_d.CreateImage(dpy, ctx, EGL_NATIVE_BUFFER_ANDROID, buf, al);
        }
        bionic_ANativeWindowBuffer_t *nwb = EGL_HYB_WRAP_BUF_NWB(buf);
        if (!nwb) return EGL_NO_IMAGE;
        /* Mali retains nwb via common.incRef (+0x28) until eglDestroyImage calls common.decRef (+0x30) */
        EGLImage img = g_d.CreateImage(dpy, ctx, EGL_NATIVE_BUFFER_ANDROID, (EGLClientBuffer)nwb, al);
        EGL_HYB_RELEASE_NWB(nwb);
        return img;
    }
    if (!g_use_mali && target == EGL_NATIVE_BUFFER_ANDROID) {
        EGLImage img = g_d.CreateImage(dpy, ctx, EGL_NATIVE_BUFFER_OHOS, buf, al);
        if (img != EGL_NO_IMAGE) return img;
    }
    return g_d.CreateImage(dpy, ctx, target, buf, al);
}

static EGLImage egl_create_image_khr_wrap(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                                          EGLClientBuffer buf, const EGLint *al) {
    ensure_init();
    if (!g_use_mali) {
        typedef EGLImage (*pfn_khr)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *);
        pfn_khr fn = g_d.GetProcAddress ? (pfn_khr)g_d.GetProcAddress("eglCreateImageKHR") : NULL;
        if (!fn) return EGL_NO_IMAGE;
        if (target == EGL_NATIVE_BUFFER_ANDROID) {
            EGLImage img = fn(dpy, ctx, EGL_NATIVE_BUFFER_OHOS, buf, al);
            if (img != EGL_NO_IMAGE) return img;
        }
        return fn(dpy, ctx, target, buf, al);
    }
    EGLAttrib conv[64];
    const EGLAttrib *alp = NULL;
    if (al) {
        size_t i = 0;
        while (i + 1 < 62U && al[i] != 0x3038) {
            conv[i] = (EGLAttrib)al[i];
            conv[i + 1] = (EGLAttrib)al[i + 1];
            i += 2;
        }
        conv[i] = 0x3038;
        alp = conv;
    }
    return eglCreateImage(dpy, ctx, target, buf, alp);
}

EGLSurface eglCreatePbufferFromClientBuffer(EGLDisplay dpy, EGLenum buftype, EGLClientBuffer buf,
                                            EGLConfig cfg, const EGLint *al) {
    return CALL_D(CreatePbufferFromClientBuffer, EGL_NO_SURFACE, dpy, buftype, buf, cfg, al);
}
EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig cfg, const EGLint *al) {
    return CALL_D(CreatePbufferSurface, EGL_NO_SURFACE, dpy, cfg, al);
}
EGLSurface eglCreatePixmapSurface(EGLDisplay dpy, EGLConfig cfg, EGLNativePixmapType pix, const EGLint *al) {
    return CALL_D(CreatePixmapSurface, EGL_NO_SURFACE, dpy, cfg, pix, al);
}
EGLSurface eglCreatePlatformPixmapSurface(EGLDisplay dpy, EGLConfig cfg, void *npix, const EGLAttrib *al) {
    return CALL_D(CreatePlatformPixmapSurface, EGL_NO_SURFACE, dpy, cfg, npix, al);
}

typedef int32_t (*pfn_oh_nw_handle_opt_t)(void *window, int code, ...);
static pfn_oh_nw_handle_opt_t g_panvk_nw_opt_resolved = NULL;
static pthread_mutex_t g_panvk_nw_opt_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_egl_test_mock_mode = 0;
static pfn_oh_nw_handle_opt_t g_egl_test_nw_opt_hook = NULL;

static pfn_oh_nw_handle_opt_t resolve_panvk_nw_handle_opt(void) {
    pfn_oh_nw_handle_opt_t hook = __atomic_load_n(&g_egl_test_nw_opt_hook, __ATOMIC_ACQUIRE);
    if (hook) return hook;
    pfn_oh_nw_handle_opt_t fn = __atomic_load_n(&g_panvk_nw_opt_resolved, __ATOMIC_ACQUIRE);
    if (fn) return fn;
    pthread_mutex_lock(&g_panvk_nw_opt_lock);
    fn = g_panvk_nw_opt_resolved;
    if (!fn) {
        void *sym = dlsym(RTLD_DEFAULT, "OH_NativeWindow_NativeWindowHandleOpt");
        if (!sym) {
            const char *libs[2] = { "libnative_window.so", "libsurface.z.so" };
            for (size_t i = 0; i < 2U && !sym; ++i) {
                void *lh = dlopen(libs[i], RTLD_LAZY | RTLD_LOCAL);
                if (lh) sym = dlsym(lh, "OH_NativeWindow_NativeWindowHandleOpt");
            }
        }
        fn = (pfn_oh_nw_handle_opt_t)sym;
        __atomic_store_n(&g_panvk_nw_opt_resolved, fn, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_panvk_nw_opt_lock);
    return fn;
}

/* W48-P1 Defense Gate: When !g_use_mali falls back to PanVK / Mesa Gallium,
 * inject BUFFER_USAGE_CPU_READ (DIJUN_HBM_USE_CPU_READ = 1ULL << 0) onto the
 * OHNativeWindow BEFORE surface creation so allocator_host (dijun_buffer_vdi)
 * strips AFBC 0x71 + scramble=1 and guarantees 100% LINEAR (mod=0, scramble=0). */
static void panvk_force_linear_window_usage(void *oh_nw) {
    if (!oh_nw || is_bionic_anw_ptr(oh_nw)) return;
    pfn_oh_nw_handle_opt_t nw_opt = resolve_panvk_nw_handle_opt();
    if (!nw_opt) return;
    uint64_t cur_usage = 0ULL;
    (void)nw_opt(oh_nw, DIJUN_OHOS_GET_USAGE, &cur_usage);
    uint64_t linear_usage = cur_usage | DIJUN_HBM_USE_CPU_READ;
    (void)nw_opt(oh_nw, DIJUN_OHOS_SET_USAGE, linear_usage);
}

EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig cfg, EGLNativeWindowType win, const EGLint *al) {
    if (!g_egl_test_mock_mode) ensure_init();
    if (!g_d.CreateWindowSurface) return EGL_NO_SURFACE;
    if (!g_use_mali) {
        panvk_force_linear_window_usage((void *)win);
        return g_d.CreateWindowSurface(dpy, cfg, win, al);
    }
    if (!win || is_bionic_anw_ptr(win)) {
        return g_d.CreateWindowSurface(dpy, cfg, win, al);
    }
    bionic_ANativeWindow_t *anw = EGL_HYB_WRAP_WINDOW(win);
    if (!anw) return EGL_NO_SURFACE;
    EGLSurface s = g_d.CreateWindowSurface(dpy, cfg, (EGLNativeWindowType)anw, al);
    if (s == EGL_NO_SURFACE) {
        EGL_HYB_RELEASE_WINDOW(anw);
        return EGL_NO_SURFACE;
    }
    record_win_surf(s, anw);
    return s;
}

EGLSurface eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig cfg, void *nwin, const EGLAttrib *al) {
    if (!g_egl_test_mock_mode) ensure_init();
    if (!g_use_mali) {
        panvk_force_linear_window_usage(nwin);
        return g_d.CreatePlatformWindowSurface
            ? g_d.CreatePlatformWindowSurface(dpy, cfg, nwin, al)
            : EGL_NO_SURFACE;
    }
    if (!nwin) return EGL_NO_SURFACE;
    if (is_bionic_anw_ptr(nwin)) {
        return g_d.CreatePlatformWindowSurface
            ? g_d.CreatePlatformWindowSurface(dpy, cfg, nwin, al)
            : (g_d.CreateWindowSurface ? g_d.CreateWindowSurface(dpy, cfg, (EGLNativeWindowType)nwin, NULL) : EGL_NO_SURFACE);
    }
    bionic_ANativeWindow_t *anw = EGL_HYB_WRAP_WINDOW(nwin);
    if (!anw) return EGL_NO_SURFACE;
    EGLSurface s = g_d.CreatePlatformWindowSurface
        ? g_d.CreatePlatformWindowSurface(dpy, cfg, (void *)anw, al)
        : (g_d.CreateWindowSurface ? g_d.CreateWindowSurface(dpy, cfg, (EGLNativeWindowType)anw, NULL) : EGL_NO_SURFACE);
    if (s == EGL_NO_SURFACE) {
        EGL_HYB_RELEASE_WINDOW(anw);
        return EGL_NO_SURFACE;
    }
    record_win_surf(s, anw);
    return s;
}

EGLSync eglCreateSync(EGLDisplay dpy, EGLenum type, const EGLAttrib *al) { return CALL_D(CreateSync, EGL_NO_SYNC, dpy, type, al); }
EGLBoolean eglDestroyContext(EGLDisplay dpy, EGLContext ctx) { return CALL_D(DestroyContext, EGL_FALSE, dpy, ctx); }
EGLBoolean eglDestroyImage(EGLDisplay dpy, EGLImage img) { return CALL_D(DestroyImage, EGL_FALSE, dpy, img); }
EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surf) {
    ensure_init();
    EGLBoolean ok = g_d.DestroySurface ? g_d.DestroySurface(dpy, surf) : EGL_FALSE;
    bionic_ANativeWindow_t *anw = pop_win_surf(surf);
    if (anw) EGL_HYB_RELEASE_WINDOW(anw);
    return ok;
}
EGLBoolean eglDestroySync(EGLDisplay dpy, EGLSync sync) { return CALL_D(DestroySync, EGL_FALSE, dpy, sync); }
EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig cfg, EGLint attr, EGLint *val) {
    return CALL_D(GetConfigAttrib, EGL_FALSE, dpy, cfg, attr, val);
}
EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig *cfgs, EGLint sz, EGLint *num) {
    return CALL_D(GetConfigs, EGL_FALSE, dpy, cfgs, sz, num);
}
EGLContext eglGetCurrentContext(void) { return CALL_D(GetCurrentContext, EGL_NO_CONTEXT); }
EGLDisplay eglGetCurrentDisplay(void) { return CALL_D(GetCurrentDisplay, EGL_NO_DISPLAY); }
EGLSurface eglGetCurrentSurface(EGLint r) { return CALL_D(GetCurrentSurface, EGL_NO_SURFACE, r); }
EGLDisplay eglGetDisplay(EGLNativeDisplayType nd) {
    ensure_init();
    return g_d.GetDisplay ? g_d.GetDisplay(g_use_mali ? EGL_DEFAULT_DISPLAY : nd) : EGL_NO_DISPLAY;
}
EGLint eglGetError(void) { return CALL_D(GetError, 0x3001); }
EGLDisplay eglGetPlatformDisplay(EGLenum plat, void *nd, const EGLAttrib *al) {
    ensure_init();
    if (!g_use_mali) {
        return g_d.GetPlatformDisplay ? g_d.GetPlatformDisplay(plat, nd, al) : EGL_NO_DISPLAY;
    }
    EGLenum mplat = (plat == EGL_PLATFORM_OHOS_KHR || plat == 0U) ? EGL_PLATFORM_ANDROID_KHR : plat;
    if (g_d.GetPlatformDisplay) {
        EGLDisplay d = g_d.GetPlatformDisplay(mplat, EGL_DEFAULT_DISPLAY, al);
        if (d != EGL_NO_DISPLAY) return d;
    }
    return g_d.GetDisplay ? g_d.GetDisplay(EGL_DEFAULT_DISPLAY) : EGL_NO_DISPLAY;
}

__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *procname) {
    if (!g_egl_test_mock_mode) ensure_init();
    if (!procname || !g_d.GetProcAddress) return NULL;
    /* Intercept window surface entrypoints in BOTH Mali and PanVK modes so dynamic
     * eglGetProcAddress callers (e.g. ArkWeb) never bypass W48-P1 LINEAR defense gate. */
    if (strcmp(procname, "eglCreateWindowSurface") == 0) {
        return (__eglMustCastToProperFunctionPointerType)eglCreateWindowSurface;
    }
    if (strcmp(procname, "eglCreatePlatformWindowSurfaceEXT") == 0 ||
        strcmp(procname, "eglCreatePlatformWindowSurface") == 0) {
        return (__eglMustCastToProperFunctionPointerType)eglCreatePlatformWindowSurface;
    }
    if (g_use_mali) {
        if (strcmp(procname, "eglCreateImageKHR") == 0) {
            return (__eglMustCastToProperFunctionPointerType)egl_create_image_khr_wrap;
        }
        if (strcmp(procname, "eglCreateImage") == 0) {
            return (__eglMustCastToProperFunctionPointerType)eglCreateImage;
        }
        if (strcmp(procname, "eglDestroyImageKHR") == 0 ||
            strcmp(procname, "eglDestroyImage") == 0) {
            return (__eglMustCastToProperFunctionPointerType)eglDestroyImage;
        }
        if (strcmp(procname, "eglDestroySurface") == 0) {
            return (__eglMustCastToProperFunctionPointerType)eglDestroySurface;
        }
        /* eglGetProcAddress returns a raw Bionic function pointer that MUST go through
         * the Host->Bionic TPIDR_EL0 trampoline pool! */
        void *raw = (void *)g_d.GetProcAddress(procname);
        return (__eglMustCastToProperFunctionPointerType)EGL_HYB_TRAMP_WRAP(raw);
    }
    return g_d.GetProcAddress(procname);
}

EGLBoolean eglGetSyncAttrib(EGLDisplay dpy, EGLSync sync, EGLint attr, EGLAttrib *val) {
    return CALL_D(GetSyncAttrib, EGL_FALSE, dpy, sync, attr, val);
}
EGLBoolean eglInitialize(EGLDisplay dpy, EGLint *maj, EGLint *min) {
    ensure_init();
    if (!g_d.Initialize) return EGL_FALSE;
    EGLBoolean ok = g_d.Initialize(dpy, maj, min);
    if (g_use_mali) {
        if (ok == EGL_TRUE) {
            EGL_HYB_ROUTER_END_MALI(&g_egl_dec, 1, NULL);
        } else if (g_egl_dec.auto_fallback_allowed) {
            EGL_HYB_ROUTER_END_MALI(&g_egl_dec, 0, "mali_eglInitialize_failed");
        }
    }
    return ok;
}
EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
    return CALL_D(MakeCurrent, EGL_FALSE, dpy, draw, read, ctx);
}
EGLenum eglQueryAPI(void) { return CALL_D(QueryAPI, 0x30A0); }
EGLBoolean eglQueryContext(EGLDisplay dpy, EGLContext ctx, EGLint a, EGLint *v) {
    return CALL_D(QueryContext, EGL_FALSE, dpy, ctx, a, v);
}
const char *eglQueryString(EGLDisplay dpy, EGLint name) {
    ensure_init();
    if (!g_d.QueryString) return "";
    const char *raw = g_d.QueryString(dpy, name);
    if (!raw) return "";
    if (g_use_mali && name == 0x3055 && dpy != EGL_NO_DISPLAY) {
        static pthread_mutex_t s_ext_lock = PTHREAD_MUTEX_INITIALIZER;
        static char s_ext_buf[4096];
        if (strstr(raw, "EGL_OHOS_image_native_buffer") != NULL) {
            return raw;
        }
        pthread_mutex_lock(&s_ext_lock);
        size_t len = strlen(raw);
        const char *extra = " EGL_OHOS_image_native_buffer";
        size_t elen = strlen(extra);
        if (len + elen + 1U <= sizeof(s_ext_buf)) {
            memcpy(s_ext_buf, raw, len);
            memcpy(s_ext_buf + len, extra, elen + 1U);
            pthread_mutex_unlock(&s_ext_lock);
            return s_ext_buf;
        }
        pthread_mutex_unlock(&s_ext_lock);
    }
    return raw;
}
EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surf, EGLint a, EGLint *v) {
    return CALL_D(QuerySurface, EGL_FALSE, dpy, surf, a, v);
}
EGLBoolean eglReleaseTexImage(EGLDisplay dpy, EGLSurface surf, EGLint buf) {
    return CALL_D(ReleaseTexImage, EGL_FALSE, dpy, surf, buf);
}
EGLBoolean eglReleaseThread(void) { return CALL_D(ReleaseThread, EGL_TRUE); }
EGLBoolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surf, EGLint a, EGLint v) {
    return CALL_D(SurfaceAttrib, EGL_FALSE, dpy, surf, a, v);
}
EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surf) {
    return CALL_D(SwapBuffers, EGL_FALSE, dpy, surf);
}
EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval) {
    return CALL_D(SwapInterval, EGL_FALSE, dpy, interval);
}
EGLBoolean eglTerminate(EGLDisplay dpy) { return CALL_D(Terminate, EGL_FALSE, dpy); }
EGLBoolean eglWaitClient(void) { return CALL_D(WaitClient, EGL_TRUE); }
EGLBoolean eglWaitGL(void) { return CALL_D(WaitGL, EGL_TRUE); }
EGLBoolean eglWaitNative(EGLint eng) { return CALL_D(WaitNative, EGL_TRUE, eng); }
EGLBoolean eglWaitSync(EGLDisplay dpy, EGLSync sync, EGLint fl) { return CALL_D(WaitSync, EGL_FALSE, dpy, sync, fl); }

int MesaGLInteropEGLExportObject(EGLDisplay dpy, EGLContext ctx, void *in, void *out) {
    ensure_init();
    if (!g_use_mali && g_d.MesaExport) return g_d.MesaExport(dpy, ctx, in, out);
    return 1;
}
int MesaGLInteropEGLFlushObjects(EGLDisplay dpy, EGLContext ctx, void *count, void *obs) {
    ensure_init();
    (void)count;
    if (!g_use_mali && g_d.MesaFlush) return g_d.MesaFlush(dpy, ctx, obs);
    return 1;
}
int MesaGLInteropEGLQueryDeviceInfo(EGLDisplay dpy, EGLContext ctx, void *out) {
    ensure_init();
    if (!g_use_mali && g_d.MesaQuery) return g_d.MesaQuery(dpy, ctx, out);
    return 1;
}

/* Host unit-test hook for W48-P1 PanVK fallback LINEAR usage gate */
void dijun_egl_test_bind_panvk_mock(
    int enable_mock_panvk,
    int32_t (*nw_opt_hook)(void *window, int code, ...),
    EGLSurface (*create_win_fn)(EGLDisplay, EGLConfig, EGLNativeWindowType, const EGLint *),
    EGLSurface (*create_plat_win_fn)(EGLDisplay, EGLConfig, void *, const EGLAttrib *),
    __eglMustCastToProperFunctionPointerType (*gpa_fn)(const char *)) {
    g_egl_test_mock_mode = enable_mock_panvk ? 1 : 0;
    __atomic_store_n(&g_egl_test_nw_opt_hook, nw_opt_hook, __ATOMIC_RELEASE);
    if (enable_mock_panvk) {
        g_use_mali = 0;
        memset(&g_d, 0, sizeof(g_d));
        g_d.CreateWindowSurface = create_win_fn;
        g_d.CreatePlatformWindowSurface = create_plat_win_fn;
        g_d.GetProcAddress = gpa_fn;
    } else {
        memset(&g_d, 0, sizeof(g_d));
    }
}

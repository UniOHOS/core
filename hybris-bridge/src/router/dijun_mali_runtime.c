/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "dijun_bionic_loader.h"
#include "dijun_gpu_router.h"
#include "dijun_host_shim_abi.h"
#include "dijun_mali_trace.h"
#include "dijun_tcb.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern void *dijun_bionic_bridge_resolve_unified(const char *name, void *user);

static pthread_mutex_t g_rt_lock = PTHREAD_MUTEX_INITIALIZER;
static dijun_mali_runtime_t g_mali_rt;
static int g_rt_refcount = 0;

/* Verify candidate DSO in shared /vendor/lib64 root is genuinely an Android Bionic ELF
 * (.note.android.ident "Android" or DT_NEEDED "libc.so") so an OHOS musl libc++.so / libz.so
 * in /vendor/lib64 is never loaded into the isolated Bionic linker. */
static int is_bionic_elf_file(const char *path) {
    if (!path || !path[0]) return 0;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    uint8_t buf[8192];
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n < 64) return 0;
    if (buf[0] != 0x7fU || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F') {
        return 0;
    }
    if (memmem(buf, (size_t)n, "ld-musl-", 8) != NULL) {
        return 0;
    }
    if (memmem(buf, (size_t)n, "Android\0", 8) != NULL ||
        memmem(buf, (size_t)n, "LIBC\0", 5) != NULL ||
        memmem(buf, (size_t)n, "libc.so\0", 8) != NULL) {
        return 1;
    }
    return 0;
}

/* Priority (W48-P1: hotbind /data/vendor first, solidified /vendor/lib64 second for isolated_gpu):
 *  1. DIJUN_MALI_SO_PATH environment override
 *  2. /data/vendor/dijun/mali_hybris/os4_lib64/libGLES_mali.so (or DIJUN_MALI_SO_STAGED_PATH)
 *  3. /data/vendor/dijun/mali_hybris/lib64/libGLES_mali.so
 *  4. /vendor/lib64/mali_hybris/os4_lib64/libGLES_mali.so (or DIJUN_MALI_VENDOR_DIR)
 *  5. /vendor/lib64/mali_hybris/libGLES_mali.so
 *  6. /vendor/lib64/egl/libGLES_mali.so
 *  7. /vendor/lib64/libGLES_mali.so
 *  8. /mnt/mali_drv/lib64/egl/libGLES_mali.so */
const char *dijun_mali_resolve_so_path(char *out_buf, size_t cap) {
    if (!out_buf || cap == 0) return DIJUN_MALI_SO_DEFAULT;
    const char *env_so = getenv("DIJUN_MALI_SO_PATH");
    if (env_so && env_so[0]) {
        snprintf(out_buf, cap, "%s", env_so);
        return out_buf;
    }
    const char *staged_so = getenv("DIJUN_MALI_SO_STAGED_PATH");
    if (!staged_so || !staged_so[0]) {
        staged_so = DIJUN_MALI_SO_STAGED;
    }
    if (access(staged_so, R_OK) == 0) {
        snprintf(out_buf, cap, "%s", staged_so);
        return out_buf;
    }
    const char *hyb_dir = getenv("DIJUN_MALI_HYBRIS_DIR");
    if (!hyb_dir || !hyb_dir[0]) hyb_dir = DIJUN_MALI_HYBRIS_DIR;
    char cand[512];
    snprintf(cand, sizeof(cand), "%s/libGLES_mali.so", hyb_dir);
    if (access(cand, R_OK) == 0) {
        snprintf(out_buf, cap, "%s", cand);
        return out_buf;
    }

    const char *vdir = getenv("DIJUN_MALI_VENDOR_DIR");
    if (!vdir || !vdir[0]) vdir = DIJUN_MALI_VENDOR_ROOT_DIR;
    if (strcmp(vdir, "none") != 0) {
        const char *rel_cands[4] = {
            "mali_hybris/os4_lib64/libGLES_mali.so",
            "mali_hybris/libGLES_mali.so",
            "egl/libGLES_mali.so",
            "libGLES_mali.so"
        };
        for (size_t i = 0; i < 4U; ++i) {
            snprintf(cand, sizeof(cand), "%s/%s", vdir, rel_cands[i]);
            if (access(cand, R_OK) == 0) {
                snprintf(out_buf, cap, "%s", cand);
                return out_buf;
            }
        }
    }
    snprintf(out_buf, cap, "%s", DIJUN_MALI_SO_DEFAULT);
    return out_buf;
}

static void pick_dep_file(const char *primary_dir, const char *os4_dir, const char *vendor_dir,
                          const char *fname, const char *bionic_alias, char *out_buf, size_t cap) {
    if (!out_buf || cap == 0) return;
    char cand[512];
    /* 1. /data/vendor/dijun/mali_hybris/lib64/<fname> */
    snprintf(cand, sizeof(cand), "%s/%s", primary_dir, fname);
    if (access(cand, R_OK) == 0) {
        snprintf(out_buf, cap, "%s", cand);
        return;
    }
    /* 2. /data/vendor/dijun/mali_hybris/os4_lib64/<fname> */
    snprintf(cand, sizeof(cand), "%s/%s", os4_dir, fname);
    if (access(cand, R_OK) == 0) {
        snprintf(out_buf, cap, "%s", cand);
        return;
    }
    /* 3. /vendor/lib64/mali_hybris/{os4_lib64/,}<fname> and /vendor/lib64/<bionic_alias|fname> */
    if (vendor_dir && vendor_dir[0] && strcmp(vendor_dir, "none") != 0) {
        snprintf(cand, sizeof(cand), "%s/mali_hybris/os4_lib64/%s", vendor_dir, fname);
        if (access(cand, R_OK) == 0) {
            snprintf(out_buf, cap, "%s", cand);
            return;
        }
        snprintf(cand, sizeof(cand), "%s/mali_hybris/%s", vendor_dir, fname);
        if (access(cand, R_OK) == 0) {
            snprintf(out_buf, cap, "%s", cand);
            return;
        }
        if (bionic_alias && bionic_alias[0]) {
            snprintf(cand, sizeof(cand), "%s/%s", vendor_dir, bionic_alias);
            if (access(cand, R_OK) == 0) {
                snprintf(out_buf, cap, "%s", cand);
                return;
            }
        }
        snprintf(cand, sizeof(cand), "%s/%s", vendor_dir, fname);
        if (access(cand, R_OK) == 0 && is_bionic_elf_file(cand)) {
            snprintf(out_buf, cap, "%s", cand);
            return;
        }
    }
    /* 4. /mnt/mali_drv/lib64/<fname> */
    snprintf(cand, sizeof(cand), "/mnt/mali_drv/lib64/%s", fname);
    if (access(cand, R_OK) == 0) {
        snprintf(out_buf, cap, "%s", cand);
        return;
    }
    snprintf(out_buf, cap, "%s/%s", primary_dir, fname);
}

static void pick_shim_file(const char *primary_dir, const char *vendor_dir,
                           char *out_buf, size_t cap) {
    if (!out_buf || cap == 0) return;
    char cand[512];
    snprintf(cand, sizeof(cand), "%s/libdijun_mali_bionic_shim.so", primary_dir);
    if (access(cand, R_OK) == 0) {
        snprintf(out_buf, cap, "%s", cand);
        return;
    }
    if (vendor_dir && vendor_dir[0] && strcmp(vendor_dir, "none") != 0) {
        snprintf(cand, sizeof(cand), "%s/mali_hybris/libdijun_mali_bionic_shim.so", vendor_dir);
        if (access(cand, R_OK) == 0) {
            snprintf(out_buf, cap, "%s", cand);
            return;
        }
        snprintf(cand, sizeof(cand), "%s/libdijun_mali_bionic_shim.so", vendor_dir);
        if (access(cand, R_OK) == 0) {
            snprintf(out_buf, cap, "%s", cand);
            return;
        }
    }
    snprintf(out_buf, cap, "%s/libdijun_mali_bionic_shim.so", primary_dir);
}

void dijun_mali_resolve_dep_paths(char *p_libz, size_t zcap,
                                  char *p_libcpp, size_t ccap,
                                  char *p_shim, size_t scap,
                                  char *p_mali, size_t mcap) {
    const char *dir = getenv("DIJUN_MALI_HYBRIS_DIR");
    if (!dir || !dir[0]) dir = DIJUN_MALI_HYBRIS_DIR;
    const char *os4_dir = getenv("DIJUN_MALI_OS4_DIR");
    if (!os4_dir || !os4_dir[0]) os4_dir = DIJUN_MALI_OS4_LIB_DIR;
    const char *vdir = getenv("DIJUN_MALI_VENDOR_DIR");
    if (!vdir || !vdir[0]) vdir = DIJUN_MALI_VENDOR_ROOT_DIR;

    pick_dep_file(dir, os4_dir, vdir, "libz.so", "libz_mali_bionic.so", p_libz, zcap);
    pick_dep_file(dir, os4_dir, vdir, "libc++.so", "libc++_mali_bionic.so", p_libcpp, ccap);
    pick_shim_file(dir, vdir, p_shim, scap);
    if (p_mali && mcap > 0) {
        dijun_mali_resolve_so_path(p_mali, mcap);
    }
}

static void bind_shim_callbacks_once(dijun_bionic_namespace_t *ns) {
    typedef int (*bind_fn_t)(const dijun_host_shim_callbacks_t *);
    bind_fn_t bind_fn =
        (bind_fn_t)dijun_bionic_ns_dlsym_wrapped(ns, NULL, "dijun_bionic_shim_bind_callbacks");
    if (!bind_fn) {
        dijun_trace_logf("RUNTIME", -1, "missing dijun_bionic_shim_bind_callbacks");
        return;
    }
    dijun_host_shim_callbacks_t wrapped = *dijun_host_get_shim_callbacks();
    wrapped.query_buffer_meta = (int (*)(const void *, dijun_shim_buffer_meta_t *))
        dijun_tramp_wrap_host_fn((void *)wrapped.query_buffer_meta);
    wrapped.import_native_handle = (int (*)(const void *, void **))
        dijun_tramp_wrap_host_fn((void *)wrapped.import_native_handle);
    wrapped.free_native_handle = (int (*)(void *))
        dijun_tramp_wrap_host_fn((void *)wrapped.free_native_handle);
    wrapped.lock_native_handle = (int (*)(void *, uint64_t, int32_t, int32_t, int32_t, int32_t, int32_t, void **))
        dijun_tramp_wrap_host_fn((void *)wrapped.lock_native_handle);
    wrapped.unlock_native_handle = (int (*)(void *, int32_t *))
        dijun_tramp_wrap_host_fn((void *)wrapped.unlock_native_handle);
    wrapped.alloc_native_handle = (int (*)(uint32_t, uint32_t, uint32_t, uint64_t, uint32_t, void **, uint32_t *))
        dijun_tramp_wrap_host_fn((void *)wrapped.alloc_native_handle);
    wrapped.get_system_prop = (int (*)(const char *, char *, size_t))
        dijun_tramp_wrap_host_fn((void *)wrapped.get_system_prop);
    wrapped.trace_msg = (void (*)(const char *, int32_t, const char *))
        dijun_tramp_wrap_host_fn((void *)wrapped.trace_msg);
    bind_fn(&wrapped);
}

dijun_mali_runtime_t *dijun_mali_runtime_acquire(char *err_buf, size_t err_cap) {
    pthread_mutex_lock(&g_rt_lock);
    if (g_mali_rt.initialized && g_mali_rt.ns && g_mali_rt.mali_dso) {
        g_rt_refcount++;
        pthread_mutex_unlock(&g_rt_lock);
        return &g_mali_rt;
    }

    char p_libz[512], p_libcpp[512], p_shim[512], mali_path[512];
    dijun_mali_resolve_dep_paths(p_libz, sizeof(p_libz),
                                 p_libcpp, sizeof(p_libcpp),
                                 p_shim, sizeof(p_shim),
                                 mali_path, sizeof(mali_path));

    dijun_bionic_namespace_t *ns =
        dijun_bionic_ns_create(dijun_bionic_bridge_resolve_unified, NULL, 1);
    if (!ns) {
        snprintf(g_mali_rt.last_err, sizeof(g_mali_rt.last_err), "ns_create failed");
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s", g_mali_rt.last_err);
        pthread_mutex_unlock(&g_rt_lock);
        return NULL;
    }

    const char *deps[3] = { p_libz, p_libcpp, p_shim };
    char err[256];
    err[0] = '\0';
    if (dijun_bionic_ns_load_live_batch(ns, deps, 3, NULL, err, sizeof(err)) != 0) {
        snprintf(g_mali_rt.last_err, sizeof(g_mali_rt.last_err), "load %s", err);
        dijun_bionic_ns_destroy(ns);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s", g_mali_rt.last_err);
        pthread_mutex_unlock(&g_rt_lock);
        return NULL;
    }

    bind_shim_callbacks_once(ns);

    err[0] = '\0';
    dijun_bionic_dso_t *mali = dijun_bionic_ns_load_live(ns, mali_path, err, sizeof(err));
    if (!mali) {
        snprintf(g_mali_rt.last_err, sizeof(g_mali_rt.last_err), "load %s", err);
        dijun_bionic_ns_destroy(ns);
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "%s", g_mali_rt.last_err);
        pthread_mutex_unlock(&g_rt_lock);
        return NULL;
    }

    g_mali_rt.ns = ns;
    g_mali_rt.mali_dso = mali;
    g_mali_rt.initialized = 1;
    g_mali_rt.last_err[0] = '\0';
    g_rt_refcount = 1;
    dijun_trace_logf("RUNTIME", 0, "loaded Mali primary runtime: %s", mali_path);
    pthread_mutex_unlock(&g_rt_lock);
    return &g_mali_rt;
}

void dijun_mali_runtime_release(void) {
    pthread_mutex_lock(&g_rt_lock);
    if (g_rt_refcount > 0) {
        g_rt_refcount--;
        if (g_rt_refcount == 0 && g_mali_rt.initialized) {
            dijun_bionic_ns_destroy(g_mali_rt.ns);
            g_mali_rt.ns = NULL;
            g_mali_rt.mali_dso = NULL;
            g_mali_rt.initialized = 0;
        }
    }
    pthread_mutex_unlock(&g_rt_lock);
}

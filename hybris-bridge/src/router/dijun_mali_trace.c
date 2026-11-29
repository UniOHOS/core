/* SPDX-License-Identifier: Apache-2.0 */
#include "dijun_mali_trace.h"

#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static pthread_once_t g_trace_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_trace_lock = PTHREAD_MUTEX_INITIALIZER;
static dijun_trace_event_t g_ring[DIJUN_TRACE_RING_CAP];
static size_t g_ring_head = 0;
static size_t g_ring_count = 0;
static uint64_t g_trace_seq = 0;
static int g_trace_enabled = 0;
static char g_trace_path[256] = "/data/vendor/dijun/mali_hybris_trace.log";

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint32_t cur_tid(void) {
#if defined(__linux__) && defined(SYS_gettid)
    return (uint32_t)syscall(SYS_gettid);
#else
    return 1U;
#endif
}

static void trace_do_init(void) {
    const char *e = getenv("DIJUN_MALI_TRACE");
    if (e && (strcmp(e, "1") == 0 || strcmp(e, "true") == 0)) {
        __atomic_store_n(&g_trace_enabled, 1, __ATOMIC_RELEASE);
    }
    const char *p = getenv("DIJUN_MALI_TRACE_PATH");
    if (p && p[0]) {
        snprintf(g_trace_path, sizeof(g_trace_path), "%s", p);
    }
}

void dijun_trace_init(void) {
    pthread_once(&g_trace_once, trace_do_init);
}

int dijun_trace_is_enabled(void) {
    dijun_trace_init();
    return __atomic_load_n(&g_trace_enabled, __ATOMIC_ACQUIRE);
}

void dijun_trace_set_enabled(int enabled) {
    dijun_trace_init();
    __atomic_store_n(&g_trace_enabled, enabled ? 1 : 0, __ATOMIC_RELEASE);
}

void dijun_trace_set_path(const char *path) {
    dijun_trace_init();
    pthread_mutex_lock(&g_trace_lock);
    if (path && path[0]) {
        snprintf(g_trace_path, sizeof(g_trace_path), "%s", path);
    }
    pthread_mutex_unlock(&g_trace_lock);
}

void dijun_trace_logf(const char *cat, int32_t code, const char *fmt, ...) {
    dijun_trace_init();
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt ? fmt : "", ap);
    va_end(ap);

    dijun_trace_event_t ev;
    ev.seq = 0;
    ev.ts_ns = now_ns();
    ev.tid = cur_tid();
    ev.code = code;
    snprintf(ev.cat, sizeof(ev.cat), "%s", cat ? cat : "GEN");
    snprintf(ev.msg, sizeof(ev.msg), "%s", msg);

    pthread_mutex_lock(&g_trace_lock);
    ev.seq = ++g_trace_seq;
    size_t idx = g_ring_head % DIJUN_TRACE_RING_CAP;
    g_ring[idx] = ev;
    g_ring_head = (g_ring_head + 1U) % DIJUN_TRACE_RING_CAP;
    if (g_ring_count < DIJUN_TRACE_RING_CAP) {
        g_ring_count++;
    }
    int enabled = __atomic_load_n(&g_trace_enabled, __ATOMIC_RELAXED);
    char path_copy[256];
    snprintf(path_copy, sizeof(path_copy), "%s", g_trace_path);
    pthread_mutex_unlock(&g_trace_lock);

    if (enabled && path_copy[0]) {
        int fd = open(path_copy, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) {
            char line[256];
            int n = snprintf(line, sizeof(line), "[%llu][t%u][%s][%d] %s\n",
                             (unsigned long long)ev.seq, ev.tid, ev.cat, ev.code, ev.msg);
            if (n > 0) {
                size_t wn = (size_t)n;
                if (wn > sizeof(line)) wn = sizeof(line);
                (void)write(fd, line, wn);
            }
            close(fd);
        }
    }
}

size_t dijun_trace_snapshot(dijun_trace_event_t *out_events, size_t max_events) {
    dijun_trace_init();
    pthread_mutex_lock(&g_trace_lock);
    size_t n = g_ring_count < max_events ? g_ring_count : max_events;
    if (out_events && n > 0) {
        size_t start = (g_ring_head + DIJUN_TRACE_RING_CAP - g_ring_count) % DIJUN_TRACE_RING_CAP;
        for (size_t i = 0; i < n; ++i) {
            size_t idx = (start + (g_ring_count - n) + i) % DIJUN_TRACE_RING_CAP;
            out_events[i] = g_ring[idx];
        }
    }
    pthread_mutex_unlock(&g_trace_lock);
    return n;
}

void dijun_trace_clear(void) {
    pthread_mutex_lock(&g_trace_lock);
    g_ring_head = 0;
    g_ring_count = 0;
    pthread_mutex_unlock(&g_trace_lock);
}

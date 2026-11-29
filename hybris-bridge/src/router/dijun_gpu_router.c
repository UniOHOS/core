/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "dijun_gpu_router.h"
#include "dijun_mali_trace.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <unistd.h>

static pthread_mutex_t g_autofb_lock = PTHREAD_MUTEX_INITIALIZER;

static void trim_ws(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) {
        s[--n] = '\0';
    }
    size_t start = 0;
    while (s[start] && isspace((unsigned char)s[start])) {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, n - start + 1U);
    }
}

static void read_cur_proc_name(char *out, size_t cap) {
    if (!out || cap == 0) return;
    snprintf(out, cap, "unknown");
    int fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        char buf[256];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            const char *base = strrchr(buf, '/');
            snprintf(out, cap, "%s", base ? base + 1 : buf);
            return;
        }
    }
    fd = open("/proc/self/comm", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        char buf[128];
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n > 0) {
            buf[n] = '\0';
            trim_ws(buf);
            snprintf(out, cap, "%s", buf);
        }
    }
}

static dijun_gpu_engine_t parse_engine_str(const char *s, int *out_auto) {
    if (out_auto) *out_auto = 1;
    if (!s) return DIJUN_ENGINE_MALI_HYBRIS;
    if (strcmp(s, "panvk") == 0 || strcmp(s, "panvk_kbase") == 0 || strcmp(s, "fallback") == 0) {
        if (out_auto) *out_auto = 0;
        return DIJUN_ENGINE_PANVK_FALLBACK;
    }
    if (strcmp(s, "mali") == 0 || strcmp(s, "mali_only") == 0 || strcmp(s, "mali_hybris") == 0) {
        if (strcmp(s, "mali_only") == 0 && out_auto) *out_auto = 0;
        return DIJUN_ENGINE_MALI_HYBRIS;
    }
    if (strcmp(s, "auto") == 0) {
        return DIJUN_ENGINE_MALI_HYBRIS;
    }
    return DIJUN_ENGINE_MALI_HYBRIS;
}

static int proc_matches_rule(const char *proc, const char *pattern) {
    if (!proc || !pattern || !pattern[0]) return 0;
    if (strcmp(pattern, "*") == 0) return 1;
    return strstr(proc, pattern) != NULL;
}

static const char *resolve_autofb_list_path(const char *opt_list_path) {
    if (opt_list_path && opt_list_path[0]) return opt_list_path;
    const char *ep = getenv("DIJUN_GPU_AUTO_FALLBACK_LIST");
    return (ep && ep[0]) ? ep : DIJUN_GPU_AUTO_FALLBACK_LIST_DEFAULT;
}

static const char *resolve_sentinel_dir(void) {
    const char *ep = getenv("DIJUN_GPU_SENTINEL_DIR");
    return (ep && ep[0]) ? ep : DIJUN_GPU_SENTINEL_DIR_DEFAULT;
}

static void sanitize_proc_token(const char *proc, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (!proc || !proc[0]) proc = "unknown";
    size_t j = 0;
    for (size_t i = 0; proc[i] && j + 1 < cap; ++i) {
        unsigned char c = (unsigned char)proc[i];
        if (isalnum(c) || c == '.' || c == '_' || c == '-') {
            out[j++] = (char)c;
        } else {
            out[j++] = '_';
        }
    }
    out[j] = '\0';
}

static int is_listed_unlocked(const char *list_path, const char *proc_name) {
    if (!list_path || !proc_name || !proc_name[0]) return 0;
    FILE *fp = fopen(list_path, "r");
    if (!fp) return 0;
    char line[256];
    int hit = 0;
    while (fgets(line, sizeof(line), fp)) {
        char *hash = strchr(line, '#');
        if (hash) *hash = '\0';
        /* Format allows optional "<proc_name> <reason>" or plain "<proc_name>" */
        trim_ws(line);
        if (line[0] == '\0') continue;
        char *sp = line;
        while (*sp && !isspace((unsigned char)*sp)) sp++;
        *sp = '\0';
        if (strcmp(line, proc_name) == 0) {
            hit = 1;
            break;
        }
    }
    fclose(fp);
    return hit;
}

int dijun_router_is_auto_fallback_listed(const char *opt_list_path, const char *proc_name) {
    const char *lp = resolve_autofb_list_path(opt_list_path);
    pthread_mutex_lock(&g_autofb_lock);
    int hit = is_listed_unlocked(lp, proc_name);
    pthread_mutex_unlock(&g_autofb_lock);
    return hit;
}

int dijun_router_record_auto_fallback(const char *opt_list_path,
                                      const char *proc_name,
                                      const char *why) {
    if (!proc_name || !proc_name[0]) return -EINVAL;
    const char *lp = resolve_autofb_list_path(opt_list_path);
    pthread_mutex_lock(&g_autofb_lock);
    if (is_listed_unlocked(lp, proc_name)) {
        pthread_mutex_unlock(&g_autofb_lock);
        return 0;
    }
    int fd = open(lp, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
    if (fd < 0) {
        int err = -errno;
        pthread_mutex_unlock(&g_autofb_lock);
        return err;
    }
    char rec[384];
    int n = snprintf(rec, sizeof(rec), "%s # %s\n", proc_name, (why && why[0]) ? why : "auto_fallback");
    if (n > 0) {
        size_t wn = (size_t)n < sizeof(rec) ? (size_t)n : sizeof(rec) - 1U;
        ssize_t wr = write(fd, rec, wn);
        (void)wr;
    }
    close(fd);
    pthread_mutex_unlock(&g_autofb_lock);
    dijun_trace_logf("ROUTER_AUTOFB", 0, "persisted proc=%s list=%s reason=%s",
                     proc_name, lp, (why && why[0]) ? why : "auto_fallback");
    return 0;
}

void dijun_router_eval(const char *opt_conf_path,
                       const char *opt_proc_override,
                       dijun_router_decision_t *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->configured_mode = DIJUN_ENGINE_AUTO;
    out->selected_engine = DIJUN_ENGINE_MALI_HYBRIS;
    out->auto_fallback_allowed = 1;

    if (opt_proc_override && opt_proc_override[0]) {
        snprintf(out->proc_name, sizeof(out->proc_name), "%s", opt_proc_override);
    } else {
        read_cur_proc_name(out->proc_name, sizeof(out->proc_name));
    }

    const char *conf_path = opt_conf_path;
    int explicit_conf = (opt_conf_path && opt_conf_path[0]) ? 1 : 0;
    if (!explicit_conf) {
        const char *ep = getenv("DIJUN_GPU_CONF");
        if (ep && ep[0]) {
            conf_path = ep;
            explicit_conf = 1;
        } else {
            conf_path = DIJUN_GPU_CONF_DEFAULT;
        }
    }
    snprintf(out->config_path, sizeof(out->config_path), "%s", conf_path);
    snprintf(out->reason, sizeof(out->reason), "default_mali_primary");

    /* Explicit DIJUN_MALI_TRACE env var takes precedence over gpu_engine.conf */
    const char *env_trace = getenv("DIJUN_MALI_TRACE");
    if (env_trace != NULL) {
        dijun_trace_set_enabled(strcmp(env_trace, "1") == 0 || strcmp(env_trace, "true") == 0);
    }

    /* Environment variable has highest priority */
    const char *env_eng = getenv("DIJUN_GPU_ENGINE");
    if (env_eng && env_eng[0]) {
        int allow_fb = 1;
        dijun_gpu_engine_t eng = parse_engine_str(env_eng, &allow_fb);
        out->configured_mode = (strcmp(env_eng, "auto") == 0) ? DIJUN_ENGINE_AUTO : eng;
        out->selected_engine = eng;
        out->auto_fallback_allowed = allow_fb;
        snprintf(out->reason, sizeof(out->reason), "env_DIJUN_GPU_ENGINE=%s", env_eng);
        return;
    }

    /* Config file parsing: default=mali|mali_only|panvk|auto, auto_fallback=0|1,
     * fallback_proc=..., primary_proc=..., trace=0|1 */
    FILE *fp = fopen(conf_path, "r");
    if (!fp && !explicit_conf) {
        fp = fopen(DIJUN_GPU_CONF_VENDOR, "r");
        if (fp) {
            snprintf(out->config_path, sizeof(out->config_path), "%s", DIJUN_GPU_CONF_VENDOR);
        }
    }
    if (fp) {
        char line[256];
        int proc_matched = 0;
        int fallback_matched = 0;
        int conf_auto_fallback = 1;
        int default_mali_only = 0;
        while (fgets(line, sizeof(line), fp)) {
            char *hash = strchr(line, '#');
            if (hash) *hash = '\0';
            trim_ws(line);
            if (line[0] == '\0') continue;
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            char *key = line;
            char *val = eq + 1;
            trim_ws(key);
            trim_ws(val);

            if (strcmp(key, "trace") == 0) {
                if (getenv("DIJUN_MALI_TRACE") == NULL) {
                    dijun_trace_set_enabled(strcmp(val, "1") == 0 || strcmp(val, "true") == 0);
                }
            } else if (strcmp(key, "auto_fallback") == 0) {
                conf_auto_fallback = (strcmp(val, "0") != 0 && strcmp(val, "false") != 0);
                if (out->selected_engine == DIJUN_ENGINE_MALI_HYBRIS &&
                    (proc_matched || !default_mali_only)) {
                    out->auto_fallback_allowed = conf_auto_fallback;
                }
            } else if (strcmp(key, "default") == 0 && !proc_matched) {
                int allow_fb = conf_auto_fallback;
                dijun_gpu_engine_t eng = parse_engine_str(val, &allow_fb);
                default_mali_only = (strcmp(val, "mali_only") == 0);
                out->configured_mode = (strcmp(val, "auto") == 0) ? DIJUN_ENGINE_AUTO : eng;
                out->selected_engine = eng;
                if (eng == DIJUN_ENGINE_PANVK_FALLBACK || default_mali_only) {
                    out->auto_fallback_allowed = 0;
                } else {
                    out->auto_fallback_allowed = conf_auto_fallback;
                }
                snprintf(out->reason, sizeof(out->reason), "conf_default=%s", val);
            } else if (strcmp(key, "fallback_proc") == 0 && proc_matches_rule(out->proc_name, val)) {
                out->configured_mode = DIJUN_ENGINE_PANVK_FALLBACK;
                out->selected_engine = DIJUN_ENGINE_PANVK_FALLBACK;
                out->auto_fallback_allowed = 0;
                proc_matched = 1;
                fallback_matched = 1;
                snprintf(out->reason, sizeof(out->reason), "conf_fallback_proc=%s", val);
            } else if (strcmp(key, "primary_proc") == 0 && !fallback_matched &&
                       proc_matches_rule(out->proc_name, val)) {
                out->configured_mode = DIJUN_ENGINE_MALI_HYBRIS;
                out->selected_engine = DIJUN_ENGINE_MALI_HYBRIS;
                out->auto_fallback_allowed = conf_auto_fallback;
                proc_matched = 1;
                snprintf(out->reason, sizeof(out->reason), "conf_primary_proc=%s", val);
            }
        }
        fclose(fp);
    }

    /* Check persistent auto-fallback list when auto_fallback is permitted */
    if (out->selected_engine == DIJUN_ENGINE_MALI_HYBRIS &&
        out->auto_fallback_allowed &&
        dijun_router_is_auto_fallback_listed(NULL, out->proc_name)) {
        out->selected_engine = DIJUN_ENGINE_PANVK_FALLBACK;
        out->fallback_triggered = 1;
        snprintf(out->reason, sizeof(out->reason), "auto_fallback_list");
    }
}

void dijun_router_mark_fallback(dijun_router_decision_t *decision, const char *why) {
    if (!decision) return;
    decision->selected_engine = DIJUN_ENGINE_PANVK_FALLBACK;
    decision->fallback_triggered = 1;
    snprintf(decision->reason, sizeof(decision->reason), "fallback:%s", why ? why : "mali_err");
    dijun_trace_logf("ROUTER_FB", -1, "proc=%s reason=%s",
                     decision->proc_name, decision->reason);
    if (decision->auto_fallback_allowed && decision->proc_name[0]) {
        (void)dijun_router_record_auto_fallback(NULL, decision->proc_name, why ? why : "mali_err");
    }
}

int dijun_router_begin_mali_init(dijun_router_decision_t *decision) {
    if (!decision || !decision->auto_fallback_allowed || !decision->proc_name[0]) {
        return 0;
    }
    const char *sdir = resolve_sentinel_dir();
    (void)mkdir(sdir, 0755);

    char tok[128];
    char spath[512];
    sanitize_proc_token(decision->proc_name, tok, sizeof(tok));
    snprintf(spath, sizeof(spath), "%s/%s.pending", sdir, tok);

    pthread_mutex_lock(&g_autofb_lock);
    int prev_crashes = 0;
    int rfd = open(spath, O_RDONLY | O_CLOEXEC);
    if (rfd >= 0) {
        char cbuf[32];
        ssize_t n = read(rfd, cbuf, sizeof(cbuf) - 1);
        close(rfd);
        if (n > 0) {
            cbuf[n] = '\0';
            prev_crashes = atoi(cbuf);
            if (prev_crashes < 0) prev_crashes = 0;
        }
    }
    if (prev_crashes >= 2) {
        (void)unlink(spath);
        pthread_mutex_unlock(&g_autofb_lock);
        dijun_router_mark_fallback(decision, "crash_sentinel_2x");
        return 1;
    }
    int wfd = open(spath, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (wfd >= 0) {
        char wbuf[32];
        int len = snprintf(wbuf, sizeof(wbuf), "%d\n", prev_crashes + 1);
        if (len > 0) {
            ssize_t wr = write(wfd, wbuf, (size_t)len);
            (void)wr;
        }
        close(wfd);
    }
    pthread_mutex_unlock(&g_autofb_lock);
    return 0;
}

void dijun_router_end_mali_init(dijun_router_decision_t *decision, int success, const char *why) {
    if (!decision) return;
    if (decision->proc_name[0]) {
        const char *sdir = resolve_sentinel_dir();
        char tok[128];
        char spath[512];
        sanitize_proc_token(decision->proc_name, tok, sizeof(tok));
        snprintf(spath, sizeof(spath), "%s/%s.pending", sdir, tok);
        pthread_mutex_lock(&g_autofb_lock);
        (void)unlink(spath);
        pthread_mutex_unlock(&g_autofb_lock);
    }
    if (!success) {
        dijun_router_mark_fallback(decision, why ? why : "mali_init_failed");
    }
}

const char *dijun_router_engine_name(dijun_gpu_engine_t eng) {
    switch (eng) {
    case DIJUN_ENGINE_MALI_HYBRIS:    return "mali_hybris";
    case DIJUN_ENGINE_PANVK_FALLBACK: return "panvk_kbase";
    default:                          return "auto";
    }
}

/* =========================================================================
 * VkSemaphore 1024-slot open-addressing + 16-bucket fine-grained state ledger
 * Prevents hangs when OHOS apps export an unsubmitted binary semaphore fd.
 * ========================================================================= */

#define SEM_LEDGER_BUCKETS 16U
#define SEM_BUCKET_SLOTS   64U /* 16 * 64 = 1024 total slots */

enum sem_slot_tag {
    SEM_SLOT_EMPTY     = 0,
    SEM_SLOT_OCCUPIED  = 1,
    SEM_SLOT_TOMBSTONE = 2
};

typedef struct sem_ledger_slot {
    uint64_t          handle;
    dijun_sem_state_t state;
    int               exportable;
    uint8_t           tag;
} sem_ledger_slot_t;

typedef struct sem_ledger_bucket {
    pthread_mutex_t   lock;
    sem_ledger_slot_t slots[SEM_BUCKET_SLOTS];
} sem_ledger_bucket_t;

static sem_ledger_bucket_t g_sem_buckets[SEM_LEDGER_BUCKETS] = {
    { PTHREAD_MUTEX_INITIALIZER, {{0}} }, { PTHREAD_MUTEX_INITIALIZER, {{0}} },
    { PTHREAD_MUTEX_INITIALIZER, {{0}} }, { PTHREAD_MUTEX_INITIALIZER, {{0}} },
    { PTHREAD_MUTEX_INITIALIZER, {{0}} }, { PTHREAD_MUTEX_INITIALIZER, {{0}} },
    { PTHREAD_MUTEX_INITIALIZER, {{0}} }, { PTHREAD_MUTEX_INITIALIZER, {{0}} },
    { PTHREAD_MUTEX_INITIALIZER, {{0}} }, { PTHREAD_MUTEX_INITIALIZER, {{0}} },
    { PTHREAD_MUTEX_INITIALIZER, {{0}} }, { PTHREAD_MUTEX_INITIALIZER, {{0}} },
    { PTHREAD_MUTEX_INITIALIZER, {{0}} }, { PTHREAD_MUTEX_INITIALIZER, {{0}} },
    { PTHREAD_MUTEX_INITIALIZER, {{0}} }, { PTHREAD_MUTEX_INITIALIZER, {{0}} },
};

static inline uint64_t sem_mix64(uint64_t h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    h ^= h >> 33;
    return h;
}

static sem_ledger_slot_t *bucket_find_unlocked(sem_ledger_bucket_t *b, uint64_t h, uint32_t start) {
    for (uint32_t step = 0; step < SEM_BUCKET_SLOTS; ++step) {
        uint32_t idx = (start + step) & (SEM_BUCKET_SLOTS - 1U);
        uint8_t tag = b->slots[idx].tag;
        if (tag == SEM_SLOT_EMPTY) {
            return NULL;
        }
        if (tag == SEM_SLOT_OCCUPIED && b->slots[idx].handle == h) {
            return &b->slots[idx];
        }
    }
    return NULL;
}

void dijun_sem_ledger_reset_all(void) {
    for (size_t i = 0; i < SEM_LEDGER_BUCKETS; ++i) {
        pthread_mutex_lock(&g_sem_buckets[i].lock);
        memset(g_sem_buckets[i].slots, 0, sizeof(g_sem_buckets[i].slots));
        pthread_mutex_unlock(&g_sem_buckets[i].lock);
    }
}

void dijun_sem_ledger_track_create(uint64_t sem_handle, int exportable_sync_fd) {
    if (sem_handle == 0ULL) return;
    uint64_t hv = sem_mix64(sem_handle);
    uint32_t bidx = (uint32_t)(hv & (SEM_LEDGER_BUCKETS - 1U));
    uint32_t start = (uint32_t)((hv >> 4) & (SEM_BUCKET_SLOTS - 1U));
    sem_ledger_bucket_t *b = &g_sem_buckets[bidx];

    pthread_mutex_lock(&b->lock);
    int free_idx = -1;
    for (uint32_t step = 0; step < SEM_BUCKET_SLOTS; ++step) {
        uint32_t idx = (start + step) & (SEM_BUCKET_SLOTS - 1U);
        uint8_t tag = b->slots[idx].tag;
        if (tag == SEM_SLOT_OCCUPIED && b->slots[idx].handle == sem_handle) {
            b->slots[idx].state = DIJUN_SEM_RESET;
            b->slots[idx].exportable = exportable_sync_fd ? 1 : 0;
            pthread_mutex_unlock(&b->lock);
            return;
        }
        if (tag != SEM_SLOT_OCCUPIED && free_idx < 0) {
            free_idx = (int)idx;
            if (tag == SEM_SLOT_EMPTY) {
                break;
            }
        }
    }
    uint32_t dst = (free_idx >= 0) ? (uint32_t)free_idx : start;
    b->slots[dst].handle = sem_handle;
    b->slots[dst].state = DIJUN_SEM_RESET;
    b->slots[dst].exportable = exportable_sync_fd ? 1 : 0;
    b->slots[dst].tag = SEM_SLOT_OCCUPIED;
    pthread_mutex_unlock(&b->lock);
}

void dijun_sem_ledger_track_destroy(uint64_t sem_handle) {
    if (sem_handle == 0ULL) return;
    uint64_t hv = sem_mix64(sem_handle);
    uint32_t bidx = (uint32_t)(hv & (SEM_LEDGER_BUCKETS - 1U));
    uint32_t start = (uint32_t)((hv >> 4) & (SEM_BUCKET_SLOTS - 1U));
    sem_ledger_bucket_t *b = &g_sem_buckets[bidx];

    pthread_mutex_lock(&b->lock);
    sem_ledger_slot_t *s = bucket_find_unlocked(b, sem_handle, start);
    if (s) {
        s->handle = 0ULL;
        s->state = DIJUN_SEM_RESET;
        s->exportable = 0;
        s->tag = SEM_SLOT_TOMBSTONE;
    }
    pthread_mutex_unlock(&b->lock);
}

static void sem_ledger_set_state(uint64_t sem_handle, dijun_sem_state_t st) {
    if (sem_handle == 0ULL) return;
    uint64_t hv = sem_mix64(sem_handle);
    uint32_t bidx = (uint32_t)(hv & (SEM_LEDGER_BUCKETS - 1U));
    uint32_t start = (uint32_t)((hv >> 4) & (SEM_BUCKET_SLOTS - 1U));
    sem_ledger_bucket_t *b = &g_sem_buckets[bidx];

    pthread_mutex_lock(&b->lock);
    sem_ledger_slot_t *s = bucket_find_unlocked(b, sem_handle, start);
    if (s) {
        s->state = st;
    }
    pthread_mutex_unlock(&b->lock);
}

void dijun_sem_ledger_on_submit(const uint64_t *wait_sems, uint32_t wait_count,
                                const uint64_t *signal_sems, uint32_t signal_count) {
    for (uint32_t w = 0; wait_sems && w < wait_count; ++w) {
        sem_ledger_set_state(wait_sems[w], DIJUN_SEM_RESET);
    }
    for (uint32_t s = 0; signal_sems && s < signal_count; ++s) {
        sem_ledger_set_state(signal_sems[s], DIJUN_SEM_SIGNALED);
    }
}

dijun_sem_state_t dijun_sem_ledger_query(uint64_t sem_handle, int *out_exportable) {
    if (out_exportable) *out_exportable = 0;
    if (sem_handle == 0ULL) return DIJUN_SEM_RESET;
    uint64_t hv = sem_mix64(sem_handle);
    uint32_t bidx = (uint32_t)(hv & (SEM_LEDGER_BUCKETS - 1U));
    uint32_t start = (uint32_t)((hv >> 4) & (SEM_BUCKET_SLOTS - 1U));
    sem_ledger_bucket_t *b = &g_sem_buckets[bidx];

    pthread_mutex_lock(&b->lock);
    sem_ledger_slot_t *s = bucket_find_unlocked(b, sem_handle, start);
    dijun_sem_state_t st = DIJUN_SEM_RESET;
    if (s) {
        st = s->state;
        if (out_exportable) *out_exportable = s->exportable;
    }
    pthread_mutex_unlock(&b->lock);
    return st;
}

int dijun_sem_ledger_export_or_synth_fd(uint64_t sem_handle,
                                        int (*driver_get_fd)(uint64_t sem, int *out_fd, void *ctx),
                                        void *ctx,
                                        int *out_fd,
                                        int *out_was_synthesized) {
    if (!out_fd) return -EINVAL;
    *out_fd = -1;
    if (out_was_synthesized) *out_was_synthesized = 0;

    int exp = 0;
    dijun_sem_state_t st = dijun_sem_ledger_query(sem_handle, &exp);
    if (st == DIJUN_SEM_RESET) {
        int sfd = eventfd(1U, EFD_CLOEXEC | EFD_NONBLOCK);
        *out_fd = sfd;
        if (out_was_synthesized) *out_was_synthesized = 1;
        dijun_trace_logf("SEM_LEDGER", 0, "RESET sem=%llu -> synth ready fd=%d",
                         (unsigned long long)sem_handle, sfd);
        return 0;
    }

    int fd = -1;
    int rc = driver_get_fd ? driver_get_fd(sem_handle, &fd, ctx) : -ENOSYS;
    if (rc == 0) {
        *out_fd = fd;
        sem_ledger_set_state(sem_handle, DIJUN_SEM_RESET);
        return 0;
    }
    return rc;
}

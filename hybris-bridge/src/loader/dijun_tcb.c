/* SPDX-License-Identifier: Apache-2.0 */
#include "dijun_tcb.h"

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) || defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif

_Static_assert(offsetof(dijun_bionic_tcb_t, musl_tp) == 0x080, "musl_tp offset");
_Static_assert(offsetof(dijun_bionic_tcb_t, bionic_tp) == 0x088, "bionic_tp offset");
_Static_assert(offsetof(dijun_bionic_tcb_t, magic) == 0x090, "magic offset");
_Static_assert(offsetof(dijun_bionic_tcb_t, depth) == 0x098, "depth offset");
_Static_assert(offsetof(dijun_bionic_tcb_t, bionic_errno) == 0x09c, "bionic_errno offset");
_Static_assert(offsetof(dijun_bionic_tcb_t, ret_lr) == 0x0a0, "ret_lr offset");
_Static_assert(offsetof(dijun_bionic_tcb_t, ret_tp) == 0x2a0, "ret_tp offset");
_Static_assert(offsetof(dijun_bionic_tcb_t, mod_tls) == 0x4a0, "mod_tls offset");
_Static_assert(sizeof(dijun_tcb_map_slot_t) == 16, "tcb_map_slot size");

dijun_tcb_map_slot_t g_dijun_tcb_map[DIJUN_TCB_MAP_CAP];
void *g_dijun_bionic_targets[DIJUN_BIONIC_TRAMP_CAP];
void *g_dijun_host_targets[DIJUN_HOST_TRAMP_CAP];

static pthread_once_t g_tcb_once = PTHREAD_ONCE_INIT;
static int g_tcb_inited = 0;
static int g_process_exiting = 0;
static pthread_key_t g_tcb_key;
static pthread_mutex_t g_tcb_map_lock = PTHREAD_MUTEX_INITIALIZER;
static size_t g_active_tcb_count = 0;

static pthread_mutex_t g_tramp_alloc_lock = PTHREAD_MUTEX_INITIALIZER;
static size_t g_bionic_tramp_next = 0;
static size_t g_host_tramp_next = 0;

static dijun_tls_template_cb_t g_tls_provider = NULL;

#if defined(__aarch64__)
extern void *const g_dijun_bionic_tramp_stubs[DIJUN_BIONIC_TRAMP_CAP];
extern void *const g_dijun_host_tramp_stubs[DIJUN_HOST_TRAMP_CAP];

uintptr_t dijun_tcb_read_tp(void) {
    uintptr_t tp = 0;
    __asm__ __volatile__("mrs %0, tpidr_el0" : "=r"(tp));
    return tp;
}

void dijun_tcb_write_tp(uintptr_t tp) {
    __asm__ __volatile__("msr tpidr_el0, %0\nisb" : : "r"(tp) : "memory");
}
#else
/* Host simulation fallback: allows full ASan/LSan/TSan unit testing on x86_64.
 * Zero-heap static per-thread TLS block prevents exit-order leaks in LSan. */
static __thread uintptr_t g_sim_cur_tp = 0;
static __thread dijun_tcb_block_t g_sim_host_dummy __attribute__((aligned(16)));

uintptr_t dijun_tcb_read_tp(void) {
    if (g_sim_cur_tp == 0) {
        g_sim_cur_tp = (uintptr_t)&g_sim_host_dummy + DIJUN_TCB_SHADOW_BYTES;
    }
    return g_sim_cur_tp;
}

void dijun_tcb_write_tp(uintptr_t tp) {
    g_sim_cur_tp = tp;
}
#endif

static uint32_t tcb_hash_tp(uintptr_t tp) {
    uint64_t x = (uint64_t)tp;
    return (uint32_t)(((x >> 4) ^ (x >> 15)) & (DIJUN_TCB_MAP_CAP - 1U));
}

static void tcb_map_insert_locked(uintptr_t key_tp, uintptr_t bionic_tp) {
    uint32_t idx = tcb_hash_tp(key_tp);
    uint32_t first_tomb = UINT32_MAX;
    for (uint32_t i = 0; i < DIJUN_TCB_MAP_CAP; ++i) {
        uint32_t pos = (idx + i) & (DIJUN_TCB_MAP_CAP - 1U);
        uintptr_t cur = __atomic_load_n(&g_dijun_tcb_map[pos].key_tp, __ATOMIC_RELAXED);
        if (cur == key_tp) {
            __atomic_store_n(&g_dijun_tcb_map[pos].bionic_tp, bionic_tp, __ATOMIC_RELAXED);
            return;
        }
        if (cur == DIJUN_TCB_MAP_TOMBSTONE && first_tomb == UINT32_MAX) {
            first_tomb = pos;
        } else if (cur == 0) {
            uint32_t target = (first_tomb != UINT32_MAX) ? first_tomb : pos;
            __atomic_store_n(&g_dijun_tcb_map[target].bionic_tp, bionic_tp, __ATOMIC_RELAXED);
            __atomic_store_n(&g_dijun_tcb_map[target].key_tp, key_tp, __ATOMIC_RELEASE);
            return;
        }
    }
    if (first_tomb != UINT32_MAX) {
        __atomic_store_n(&g_dijun_tcb_map[first_tomb].bionic_tp, bionic_tp, __ATOMIC_RELAXED);
        __atomic_store_n(&g_dijun_tcb_map[first_tomb].key_tp, key_tp, __ATOMIC_RELEASE);
    }
}

static void tcb_map_remove_locked(uintptr_t key_tp) {
    uint32_t idx = tcb_hash_tp(key_tp);
    for (uint32_t i = 0; i < DIJUN_TCB_MAP_CAP; ++i) {
        uint32_t pos = (idx + i) & (DIJUN_TCB_MAP_CAP - 1U);
        uintptr_t cur = __atomic_load_n(&g_dijun_tcb_map[pos].key_tp, __ATOMIC_RELAXED);
        if (cur == 0) {
            return;
        }
        if (cur == key_tp) {
            /* Clear bionic_tp BEFORE publishing TOMBSTONE so concurrent lock-free readers
             * either see NULL (0) or miss, never a stale pointer after free(blk). */
            __atomic_store_n(&g_dijun_tcb_map[pos].bionic_tp, 0, __ATOMIC_RELEASE);
            __atomic_store_n(&g_dijun_tcb_map[pos].key_tp, DIJUN_TCB_MAP_TOMBSTONE, __ATOMIC_RELEASE);
            return;
        }
    }
}

static uintptr_t tcb_map_lookup_fast(uintptr_t cur_tp) {
    uint32_t idx = tcb_hash_tp(cur_tp);
    for (uint32_t i = 0; i < 32U; ++i) {
        uint32_t pos = (idx + i) & (DIJUN_TCB_MAP_CAP - 1U);
        uintptr_t k = __atomic_load_n(&g_dijun_tcb_map[pos].key_tp, __ATOMIC_ACQUIRE);
        if (k == 0) {
            return 0;
        }
        if (k == cur_tp) {
            uintptr_t v = __atomic_load_n(&g_dijun_tcb_map[pos].bionic_tp, __ATOMIC_ACQUIRE);
            return (v >= 0x10000ULL) ? v : 0;
        }
    }
    return 0;
}

void dijun_tcb_notify_process_exiting(void) {
    __atomic_store_n(&g_process_exiting, 1, __ATOMIC_RELEASE);
}

int dijun_tcb_is_process_exiting(void) {
    return __atomic_load_n(&g_process_exiting, __ATOMIC_ACQUIRE);
}

void dijun_tcb_set_process_exiting_for_test(int val) {
    __atomic_store_n(&g_process_exiting, val ? 1 : 0, __ATOMIC_RELEASE);
}

static void tcb_atexit_mark(void) {
    dijun_tcb_notify_process_exiting();
}

void dijun_tcb_prepare_thread_exit(void) {
    uintptr_t cur = dijun_tcb_read_tp();
    uintptr_t btp = tcb_map_lookup_fast(cur);
    if (!btp && __atomic_load_n(&g_tcb_inited, __ATOMIC_ACQUIRE)) {
        dijun_tcb_block_t *blk = (dijun_tcb_block_t *)pthread_getspecific(g_tcb_key);
        if (blk && blk->bionic.magic == DIJUN_TCB_MAGIC) {
            btp = blk->bionic.bionic_tp;
        }
    }
    if (!btp) {
        return;
    }
    dijun_bionic_tcb_t *tcb = (dijun_bionic_tcb_t *)btp;
    if (tcb->magic != DIJUN_TCB_MAGIC) {
        return;
    }
    tcb->depth = 0;
    if (cur == btp && tcb->musl_tp != 0) {
        dijun_tcb_write_tp(tcb->musl_tp);
    }
}

static void tcb_thread_dtor(void *ptr) {
    dijun_tcb_block_t *blk = (dijun_tcb_block_t *)ptr;
    if (!blk) {
        return;
    }
    /* Ensure musl sees musl_tp before cleanup if destructor fired unexpectedly */
    uintptr_t musl_tp = blk->bionic.musl_tp;
    uintptr_t bionic_tp = blk->bionic.bionic_tp;
    blk->bionic.depth = 0;
    if (dijun_tcb_read_tp() == bionic_tp && musl_tp != 0) {
        dijun_tcb_write_tp(musl_tp);
    }

    /* W48-P6a: During process exit (atexit / exit_group), detached Mali worker threads
     * (e.g. mali-event-hand) may still be returning from syscalls; do not free TCB backing
     * blocks while the kernel is about to tear down the whole address space. */
    if (dijun_tcb_is_process_exiting()) {
        return;
    }

    pthread_mutex_lock(&g_tcb_map_lock);
    if (musl_tp) {
        tcb_map_remove_locked(musl_tp);
    }
    if (bionic_tp) {
        tcb_map_remove_locked(bionic_tp);
    }
    pthread_mutex_unlock(&g_tcb_map_lock);

    __atomic_store_n(&blk->bionic.magic, 0ULL, __ATOMIC_RELEASE);

    for (uint32_t i = 0; i < DIJUN_TCB_MAX_MOD_TLS; ++i) {
        if (blk->bionic.mod_tls[i]) {
            free(blk->bionic.mod_tls[i]);
            blk->bionic.mod_tls[i] = NULL;
        }
    }
    __atomic_fetch_sub(&g_active_tcb_count, 1, __ATOMIC_RELAXED);
    free(blk);
}

static void tcb_do_init(void) {
    pthread_key_create(&g_tcb_key, tcb_thread_dtor);
    atexit(tcb_atexit_mark);
    __atomic_store_n(&g_tcb_inited, 1, __ATOMIC_RELEASE);
}

void dijun_tcb_init_once(void) {
    pthread_once(&g_tcb_once, tcb_do_init);
}

void dijun_tcb_register_tls_provider(dijun_tls_template_cb_t cb) {
    __atomic_store_n(&g_tls_provider, cb, __ATOMIC_RELEASE);
}

static uint64_t compute_stack_guard(uintptr_t seed) {
    uint64_t v = ((uint64_t)seed * 0x9e3779b97f4a7c15ULL) ^ 0x517cc1b727220a95ULL;
    v &= ~0xffULL; /* keep zero low byte like standard Bionic canary */
    if (v == 0) {
        v = 0x44494a554e353100ULL;
    }
    return v;
}

uintptr_t dijun_tcb_ensure_current(void) {
    dijun_tcb_init_once();
    uintptr_t cur_tp = dijun_tcb_read_tp();
    uintptr_t mapped = tcb_map_lookup_fast(cur_tp);
    if (mapped != 0) {
        return mapped;
    }

    dijun_tcb_block_t *existing = (dijun_tcb_block_t *)pthread_getspecific(g_tcb_key);
    if (existing && existing->bionic.magic == DIJUN_TCB_MAGIC) {
        return existing->bionic.bionic_tp;
    }

    void *raw = NULL;
    if (posix_memalign(&raw, 16, sizeof(dijun_tcb_block_t)) != 0 || !raw) {
        return 0;
    }
    dijun_tcb_block_t *blk = (dijun_tcb_block_t *)raw;
    memset(blk, 0, sizeof(*blk));

    /* Copy musl pthread header + dtv immediately preceding cur_tp so any host/musl
     * helper or async signal reading [TPIDR_EL0 - 0x188 .. -0x8] keeps working. */
#if defined(__aarch64__)
    if (cur_tp > DIJUN_TCB_SHADOW_BYTES) {
        memcpy(blk->musl_pthread_shadow,
               (const void *)(cur_tp - DIJUN_TCB_SHADOW_BYTES),
               DIJUN_TCB_SHADOW_BYTES);
    }
#endif

    uintptr_t bionic_tp = (uintptr_t)&blk->bionic;
    uintptr_t guard = compute_stack_guard(bionic_tp ^ cur_tp);
    long tid = 1;
#if defined(__linux__) && defined(SYS_gettid)
    tid = syscall(SYS_gettid);
#endif

    blk->bionic.musl_tp = cur_tp;
    blk->bionic.bionic_tp = bionic_tp;
    blk->bionic.magic = DIJUN_TCB_MAGIC;
    blk->bionic.depth = 0;
    blk->bionic.bionic_errno = 0;
    blk->bionic.host_stack_guard = guard;

    blk->bionic.slots[DIJUN_BIONIC_SLOT_SELF] = (void *)bionic_tp;
    blk->bionic.slots[DIJUN_BIONIC_SLOT_THREAD_ID] = (void *)(uintptr_t)tid;
    blk->bionic.slots[DIJUN_BIONIC_SLOT_ERRNO] = (void *)&blk->bionic.bionic_errno;
    blk->bionic.slots[DIJUN_BIONIC_SLOT_OPENGL] = NULL;
    blk->bionic.slots[DIJUN_BIONIC_SLOT_OPENGL_API] = NULL;
    blk->bionic.slots[DIJUN_BIONIC_SLOT_STACK_GUARD] = (void *)guard;
    blk->bionic.slots[DIJUN_BIONIC_SLOT_TSAN] = NULL;
    blk->bionic.slots[7] = (void *)blk->bionic.dlerror_buf;

    pthread_mutex_lock(&g_tcb_map_lock);
    tcb_map_insert_locked(cur_tp, bionic_tp);
    tcb_map_insert_locked(bionic_tp, bionic_tp);
    pthread_mutex_unlock(&g_tcb_map_lock);

    if (pthread_setspecific(g_tcb_key, blk) != 0) {
        tcb_thread_dtor(blk);
        return 0;
    }
    __atomic_fetch_add(&g_active_tcb_count, 1, __ATOMIC_RELAXED);
    return bionic_tp;
}

dijun_bionic_tcb_t *dijun_tcb_lookup_current(void) {
    uintptr_t btp = dijun_tcb_ensure_current();
    return (dijun_bionic_tcb_t *)(uintptr_t)btp;
}

uintptr_t dijun_tcb_enter_bionic_c(uintptr_t *out_prev_tp) {
    uintptr_t cur = dijun_tcb_read_tp();
    uintptr_t btp = tcb_map_lookup_fast(cur);
    if (!btp) {
        btp = dijun_tcb_ensure_current();
    }
    if (out_prev_tp) {
        *out_prev_tp = cur;
    }
    if (btp && cur != btp) {
        dijun_bionic_tcb_t *tcb = (dijun_bionic_tcb_t *)btp;
        if (tcb->depth < DIJUN_TCB_MAX_DEPTH) {
            tcb->ret_tp[tcb->depth] = cur;
            tcb->depth++;
        }
        dijun_tcb_write_tp(btp);
    }
    return btp;
}

void dijun_tcb_leave_bionic_c(uintptr_t prev_tp) {
    uintptr_t cur = dijun_tcb_read_tp();
    uintptr_t btp = tcb_map_lookup_fast(cur);
    if (!btp) {
        return;
    }
    dijun_bionic_tcb_t *tcb = (dijun_bionic_tcb_t *)btp;
    if (prev_tp != btp && cur == btp) {
        if (tcb->depth > 0) {
            tcb->depth--;
            dijun_tcb_write_tp(tcb->ret_tp[tcb->depth]);
        } else if (prev_tp) {
            dijun_tcb_write_tp(prev_tp);
        }
    }
}

uintptr_t dijun_tcb_enter_host_c(uintptr_t *out_prev_tp) {
    uintptr_t cur = dijun_tcb_read_tp();
    uintptr_t btp = tcb_map_lookup_fast(cur);
    if (out_prev_tp) {
        *out_prev_tp = cur;
    }
    if (btp && cur == btp) {
        dijun_bionic_tcb_t *tcb = (dijun_bionic_tcb_t *)btp;
        if (tcb->depth < DIJUN_TCB_MAX_DEPTH) {
            tcb->ret_tp[tcb->depth] = cur;
            tcb->depth++;
        }
        dijun_tcb_write_tp(tcb->musl_tp);
        return tcb->musl_tp;
    }
    return cur;
}

void dijun_tcb_leave_host_c(uintptr_t prev_tp) {
    uintptr_t cur = dijun_tcb_read_tp();
    uintptr_t btp = tcb_map_lookup_fast(cur);
    if (!btp) {
        return;
    }
    dijun_bionic_tcb_t *tcb = (dijun_bionic_tcb_t *)btp;
    if (prev_tp == btp && cur != btp) {
        if (tcb->depth > 0) {
            tcb->depth--;
            dijun_tcb_write_tp(tcb->ret_tp[tcb->depth]);
        } else {
            dijun_tcb_write_tp(btp);
        }
    }
}

intptr_t dijun_tlsdesc_resolve_c(const dijun_tlsdesc_arg_t *arg) {
    if (!arg || arg->mod_id >= DIJUN_TCB_MAX_MOD_TLS) {
        return 0;
    }
    uintptr_t cur_tp = dijun_tcb_read_tp();
    uintptr_t btp = tcb_map_lookup_fast(cur_tp);
    if (!btp) {
        btp = dijun_tcb_ensure_current();
    }
    if (!btp) {
        return 0;
    }
    dijun_bionic_tcb_t *tcb = (dijun_bionic_tcb_t *)btp;
    void *blk = tcb->mod_tls[arg->mod_id];
    if (!blk) {
        const void *init_img = NULL;
        size_t filesz = 0, memsz = 0, align = 16;
        dijun_tls_template_cb_t cb = __atomic_load_n(&g_tls_provider, __ATOMIC_ACQUIRE);
        if (cb) {
            cb(arg->mod_id, &init_img, &filesz, &memsz, &align);
        }
        if (memsz < 64U) {
            memsz = 64U;
        }
        if (align < 16U) {
            align = 16U;
        }
        if ((align & (align - 1U)) != 0) {
            align = 16U;
        }

        /* Temporarily switch back to musl_tp when invoking libc allocator */
        int swapped = 0;
        if (cur_tp == btp && tcb->musl_tp != 0) {
            dijun_tcb_write_tp(tcb->musl_tp);
            swapped = 1;
        }
        void *allocated = NULL;
        if (posix_memalign(&allocated, align, memsz) == 0 && allocated) {
            memset(allocated, 0, memsz);
            if (init_img && filesz > 0) {
                size_t copy_n = filesz <= memsz ? filesz : memsz;
                memcpy(allocated, init_img, copy_n);
            }
        }
        if (swapped) {
            dijun_tcb_write_tp(btp);
        }
        if (!allocated) {
            return 0;
        }
        tcb->mod_tls[arg->mod_id] = allocated;
        tcb->mod_tls_sizes[arg->mod_id] = memsz;
        tcb->tlsdesc_alloc_count++;
        blk = allocated;
    }
    uintptr_t target_addr = (uintptr_t)blk + (uintptr_t)arg->offset;
    uintptr_t rel_base = (cur_tp == btp) ? btp : cur_tp;
    return (intptr_t)(target_addr - rel_base);
}

size_t dijun_tcb_active_count(void) {
    return __atomic_load_n(&g_active_tcb_count, __ATOMIC_RELAXED);
}

void dijun_tcb_reset_for_test(void) {
#if !defined(__aarch64__)
    g_sim_cur_tp = 0;
#endif
}

void *dijun_tramp_wrap_bionic_fn(void *raw_bionic_fn) {
    if (!raw_bionic_fn) {
        return NULL;
    }
    pthread_mutex_lock(&g_tramp_alloc_lock);
    for (size_t i = 0; i < g_bionic_tramp_next; ++i) {
        if (g_dijun_bionic_targets[i] == raw_bionic_fn) {
            pthread_mutex_unlock(&g_tramp_alloc_lock);
#if defined(__aarch64__)
            return g_dijun_bionic_tramp_stubs[i];
#else
            return raw_bionic_fn;
#endif
        }
    }
    if (g_bionic_tramp_next >= DIJUN_BIONIC_TRAMP_CAP) {
        pthread_mutex_unlock(&g_tramp_alloc_lock);
        return raw_bionic_fn;
    }
    size_t idx = g_bionic_tramp_next++;
    __atomic_store_n(&g_dijun_bionic_targets[idx], raw_bionic_fn, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_tramp_alloc_lock);
#if defined(__aarch64__)
    return g_dijun_bionic_tramp_stubs[idx];
#else
    return raw_bionic_fn;
#endif
}

void *dijun_tramp_wrap_host_fn(void *raw_host_fn) {
    if (!raw_host_fn) {
        return NULL;
    }
    pthread_mutex_lock(&g_tramp_alloc_lock);
    for (size_t i = 0; i < g_host_tramp_next; ++i) {
        if (g_dijun_host_targets[i] == raw_host_fn) {
            pthread_mutex_unlock(&g_tramp_alloc_lock);
#if defined(__aarch64__)
            return g_dijun_host_tramp_stubs[i];
#else
            return raw_host_fn;
#endif
        }
    }
    if (g_host_tramp_next >= DIJUN_HOST_TRAMP_CAP) {
        pthread_mutex_unlock(&g_tramp_alloc_lock);
        return raw_host_fn;
    }
    size_t idx = g_host_tramp_next++;
    __atomic_store_n(&g_dijun_host_targets[idx], raw_host_fn, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&g_tramp_alloc_lock);
#if defined(__aarch64__)
    return g_dijun_host_tramp_stubs[idx];
#else
    return raw_host_fn;
#endif
}

size_t dijun_tramp_bionic_used(void) {
    size_t v;
    pthread_mutex_lock(&g_tramp_alloc_lock);
    v = g_bionic_tramp_next;
    pthread_mutex_unlock(&g_tramp_alloc_lock);
    return v;
}

size_t dijun_tramp_host_used(void) {
    size_t v;
    pthread_mutex_lock(&g_tramp_alloc_lock);
    v = g_host_tramp_next;
    pthread_mutex_unlock(&g_tramp_alloc_lock);
    return v;
}

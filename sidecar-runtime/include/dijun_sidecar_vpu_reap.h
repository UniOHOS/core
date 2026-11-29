/* SPDX-License-Identifier: Apache-2.0
 * dijun_sidecar_vpu_reap.h - R2-Bug #2 Lock-Aware VPU Bridge Reap & Respawn Guard
 *
 * Shared between dijun_sidecar_init.c (static AArch64 supervisor) and host
 * Normal + ASan unit tests (test_w44_sidecar_vpu_watchdog.c) so the exact
 * production lock probe and reap/quota logic is directly unit-tested!
 */
#ifndef DIJUN_SIDECAR_VPU_REAP_H
#define DIJUN_SIDECAR_VPU_REAP_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

static inline bool dijun_sidecar_vpu_lock_is_held(const char *lock_path)
{
    if (!lock_path || !lock_path[0]) return false;
    int lfd = open(lock_path, O_RDWR | O_CLOEXEC);
    if (lfd < 0 && (errno == EACCES || errno == EROFS)) {
        lfd = open(lock_path, O_RDONLY | O_CLOEXEC);
    }
    if (lfd < 0) return false;

    bool held = false;
    if (flock(lfd, LOCK_EX | LOCK_NB) != 0) {
        if (errno == EWOULDBLOCK || errno == EAGAIN) {
            held = true;
        }
    } else {
        (void)flock(lfd, LOCK_UN);
    }
    close(lfd);
    return held;
}

/* Decide whether to unlink SIDECAR_VPU_SOCK_PATH and how to update vpu_restarts
 * when reaping lst.vpu_pid.
 *
 * R2-Bug #2 contract:
 *   1. If child exited cleanly with status 0 (e.g. flock instance_locked exit),
 *      NEVER unlink vpu.v1 and refund any restart budget consumed at spawn time!
 *   2. If non-blocking flock(LOCK_EX | LOCK_NB) on vpu.v1.lock reports
 *      EWOULDBLOCK/EAGAIN (another live daemon holds the socket), NEVER unlink
 *      vpu.v1!
 *   3. Only when !clean_exit && !lock_held may the stale socket inode be unlinked.
 */
static inline void dijun_sidecar_vpu_reap_decide(
    int wstatus,
    const char *lock_path,
    int *io_vpu_restarts,
    uint64_t up_ms,
    uint64_t stable_ms,
    bool *out_should_unlink,
    bool *out_clean_exit,
    bool *out_lock_held)
{
    bool clean_exit = (WIFEXITED(wstatus) && WEXITSTATUS(wstatus) == 0);
    bool lock_held = dijun_sidecar_vpu_lock_is_held(lock_path);

    if (io_vpu_restarts) {
        if (up_ms >= stable_ms) {
            *io_vpu_restarts = 0;
        } else if (clean_exit && *io_vpu_restarts > 0) {
            (*io_vpu_restarts)--;
        }
    }

    if (out_clean_exit) *out_clean_exit = clean_exit;
    if (out_lock_held) *out_lock_held = lock_held;
    if (out_should_unlink) *out_should_unlink = (!clean_exit && !lock_held);
}

#endif /* DIJUN_SIDECAR_VPU_REAP_H */

/* SPDX-License-Identifier: Apache-2.0
 * stage1_router.h - Dijun init_boot_b Stage-1 Smart Router (PID 1)
 * Implements:
 *   1. /dev umask-proof explicit chmod 0755 directory setup
 *   2. Dual-slot (/proc/cmdline + /proc/bootconfig) fail-closed gate
 *   3. Topological early .ko loader (dw_wdt independent load + hwid project= + skip xhci/kmod_protect)
 *   4. 15s ttyACM0 rescue window + Type-C unplug 0ms fast-path
 *   5. t=0.5s 3-way router (misc+0x1000 'DJBC' / KEY_VOLUMEUP / bootconfig)
 *   6. Pure C11 ANDROID! v4 + LZ4-legacy (02214c18) + newc cpio unpacker with automatic fallback
 */
#ifndef DIJUN_STAGE1_ROUTER_H
#define DIJUN_STAGE1_ROUTER_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    STAGE1_SLOT_UNKNOWN = 0,
    STAGE1_SLOT_A       = 1,
    STAGE1_SLOT_B       = 2
} stage1_slot_t;

typedef enum {
    STAGE1_ROUTE_FAIL_CLOSED_HOLD    = 0,
    STAGE1_ROUTE_STOCK_A_PASSTHROUGH = 1,
    STAGE1_ROUTE_HMOS_MAIN           = 2,
    STAGE1_ROUTE_RECOVERY_UI         = 3,
    STAGE1_ROUTE_RECOVERY_AUTO_OTA   = 4,
    STAGE1_ROUTE_FASTBOOTD           = 5
} stage1_route_t;

typedef struct {
    uint32_t attempted;
    uint32_t loaded;
    uint32_t skipped_forbidden;
    int dw_wdt_loaded;
    int hwid_param_injected;
} stage1_mod_stats_t;

typedef struct {
    stage1_slot_t active_slot;
    stage1_route_t route;
    int usb_partner_attached;
    int djbc_consumed;
    int fallback_from_corrupt_recovery;
    char ota_pkg_path[64];
    char reason[64];
} stage1_route_plan_t;

/* Create early /dev hierarchy under root_prefix and force 0755 mode regardless of umask */
int stage1_prepare_early_devfs(const char *root_prefix);

/* Parse active slot from BOTH /proc/cmdline and /proc/bootconfig */
stage1_slot_t stage1_detect_active_slot(const char *cmdline, const char *bootconfig);

/* Check whether Type-C host/cable partner is attached (0 = unplugged fast-path) */
int stage1_is_typec_partner_attached(const char *sysfs_root);

/* Load early kernel modules (supports dry_run_fn != NULL for host unit tests) */
typedef int (*stage1_ko_load_hook_t)(const char *ko_name, const char *params, void *user_ctx);
int stage1_load_early_modules(const char *mod_root, const char *board_id,
                              stage1_ko_load_hook_t test_hook, void *user_ctx,
                              stage1_mod_stats_t *out_stats);

/* Evaluate t=0.5s 3-way routing decision */
int stage1_decide_route(const char *misc_path, int volup_pressed,
                        const char *cmdline, const char *bootconfig,
                        int usb_attached,
                        stage1_route_plan_t *out_plan);

/* Unpack ANDROID! v4 (kernel_size=0, LZ4-legacy 02214c18, newc cpio) recovery_b image */
int stage1_unpack_recovery_bootimg(const char *recovery_img_path,
                                   const char *dest_root_dir,
                                   uint32_t *out_files_unpacked,
                                   char *err_buf, size_t err_cap);

/* Execute recovery unpack + fail-safe fallback check (updates plan->route to HMOS_MAIN on error) */
int stage1_prepare_recovery_or_fallback(const char *recovery_img_path,
                                        const char *dest_root_dir,
                                        stage1_route_plan_t *io_plan,
                                        char *err_buf, size_t err_cap);

#endif

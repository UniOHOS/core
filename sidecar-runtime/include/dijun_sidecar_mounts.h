/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_SIDECAR_MOUNTS_H
#define DIJUN_SIDECAR_MOUNTS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define DIJUN_DEFAULT_NPU_EROFS_PATH "/data/dijun-ext/npu_runtime.erofs"
#define DIJUN_SIDECAR_NPU_MOUNTPOINT "/mnt/vendor/npu_runtime"
#define DIJUN_DEFAULT_UWB_EROFS_PATH "/data/dijun-ext/uwb_fw.erofs"
#define DIJUN_SIDECAR_UWB_MOUNTPOINT "/mnt/vendor/uwb_fw"

enum dijun_sidecar_stage {
    DIJUN_STAGE_S0 = 0,
    DIJUN_STAGE_S1 = 1,
    DIJUN_STAGE_W3 = 2,
    DIJUN_STAGE_TIER1 = 3,
    DIJUN_STAGE_TIER2 = 4,
};

struct dijun_init_opts {
    enum dijun_sidecar_stage stage;
    const char *core_erofs;
    const char *cam_erofs;
    const char *modem_erofs;
    const char *npu_erofs;
    const char *uwb_erofs;
    bool allow_fastcharge_auth;
    bool enable_nfc_bridge;
    bool dry_run;
    bool show_version;
};

typedef int (*dijun_mount_fn_t)(const char *source, const char *target,
                                const char *filesystemtype,
                                unsigned long mountflags, const void *data);

/* Parses CLI flags for dijun_sidecar_init (--stage, --erofs, --cam-erofs, --modem-erofs, etc.). */
int dijun_parse_init_args(int argc, char **argv, struct dijun_init_opts *opts);

/* Returns true if host /dev path must NEVER be materialized inside Sidecar (e.g. /dev/dri/card0, rpmb0). */
bool dijun_is_forbidden_dev_path(const char *path);

/* Returns true if /dev node name/path is an approved camera/ISP/Modem selective bind target. */
bool dijun_is_cam_modem_bind_candidate(const char *host_path);

/* Returns true if partition/path refers to UFS baseband/calibration/firmware storage subject to RO redline. */
bool dijun_is_ufs_baseband_part(const char *part_or_path);

/* Validates mount flags/options for protected UFS baseband partitions; returns -EPERM/-EINVAL on violation. */
int dijun_validate_ufs_mount_request(const char *part_or_path, const char *fstype,
                                     unsigned long flags, const void *data);

/* Calls mount_fn ONLY if dijun_validate_ufs_mount_request passes (for policy enforcement & unit tests). */
int dijun_checked_mount_raw(const char *src_dev, const char *target_dir,
                            const char *part_name, const char *fstype,
                            unsigned long flags, const void *data,
                            dijun_mount_fn_t mount_fn);

/* Enforces MS_RDONLY | MS_NOSUID | MS_NODEV (+ "noload" for ext4/f2fs) then calls mount_fn. */
int dijun_mount_ufs_ro_checked(const char *src_dev, const char *target_dir,
                               const char *part_name, const char *fstype,
                               const char *extra_data, dijun_mount_fn_t mount_fn);

/* Copies bounded regular files, symlinks, and dirs (preserving uid/gid/mode) from RO UFS mount to isolated tmpfs workspace (skips lost+found). */
int dijun_copy_tree_bounded(const char *src_dir, const char *dst_dir,
                            size_t max_total_bytes, size_t max_file_bytes);

/* Opens src_path strictly O_RDONLY and mirrors it to a sparse file at dst_path (skips 4K zero blocks, sets exact logical size). */
int dijun_copy_ro_block_to_sparse_file(const char *src_path, const char *dst_path,
                                       size_t max_bytes, uint64_t *out_bytes);

/* Parses `/proc/devices` text under Character devices for an exact driver name and extracts major. */
int dijun_parse_proc_devices_major(const char *proc_devices_text,
                                   const char *driver_name,
                                   uint32_t *out_major);

/* Parses sysfs `dev` content ("major:minor\n") into validated non-zero major and minor. */
int dijun_parse_sys_dev_major_minor(const char *sys_dev_text,
                                    uint32_t *out_major,
                                    uint32_t *out_minor);

/* Returns true iff dijun_ril_bridge must be MS_BINDed from modem EROFS (skipped when built into sidecar root). */
bool dijun_should_bind_modem_ril_bridge(bool has_in_sidecar_root, bool has_in_modem_erofs);

/* Builds colon-separated overlayfs "lowerdir=..." option string from existing directory layers (core_dir first). */
int dijun_build_overlay_lowerdir_opts(const char *const *candidate_dirs, size_t candidate_cnt,
                                      char *out_opts, size_t out_cap, size_t *out_layer_cnt);

/* Mounts read-only multi-lower overlayfs (or MS_BIND|MS_REC when 1 layer or on overlay mount fallback). */
int dijun_mount_readonly_overlay_or_bind(const char *const *candidate_dirs, size_t candidate_cnt,
                                         const char *target_dir, dijun_mount_fn_t mount_fn,
                                         size_t *out_layer_cnt);

#endif /* DIJUN_SIDECAR_MOUNTS_H */

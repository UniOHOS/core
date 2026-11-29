/* SPDX-License-Identifier: Apache-2.0
 * rec_rescue_box.h - System Self-Healing, Calibration Read-Only Backup,
 * 6.18.32-hmos-opt3 F2FS /data Spec Helper & Fault Log Exporter.
 */
#ifndef DIJUN_REC_RESCUE_BOX_H
#define DIJUN_REC_RESCUE_BOX_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t removed_files;
    uint32_t removed_dirs;
    uint32_t cleared_flags;
} rec_hotbind_clean_stats_t;

/* 1. Safely remove faulty /data/vendor/dijun/w*_stage hotbind staging trees
 *    and .enable_hotbind markers via opendir/unlink/rmdir (ZERO recursive-force-remove).
 */
int rec_rescue_clean_hotbind_stages(const char *dijun_vendor_dir,
                                    rec_hotbind_clean_stats_t *out_stats);

/* 2. In-place reset /data/vendor/dijun/gpu_engine.conf to safe PanVK fallback
 *    ("default=panvk\nhybris_hotbind=0\n") preserving inode + fsync.
 */
int rec_rescue_reset_gpu_panvk(const char *dijun_vendor_dir);

/* 3. Read-only backup of calibration partitions (persist, nvdata, nvcfg, metadata)
 *    from by_name_dir into dst_backup_dir with SHA256SUMS manifest.
 */
int rec_rescue_backup_calibration_ro(const char *by_name_dir,
                                     const char *dst_backup_dir,
                                     uint32_t *out_backed_up);

/* 4. Build Topic-11 v2.0 (postw48-fs-v2) Step 5 Zero-Compression F2FS mkfs & mount option strings
 *    (nat_bits, -b 4096 -w 4096 -s 1, -C utf8, -E db,db-wal,db-shm, VFS-separated fs_data_options).
 */
int rec_rescue_build_f2fs_userdata_spec(const char *userdata_blk,
                                        char *mkfs_cmd_out, size_t mkfs_cap,
                                        char *mount_opts_out, size_t opts_cap);

/* 5. Toggle emergency USB ACM + Root HDC flag in /data/vendor/dijun/usb_debug.conf */
int rec_rescue_set_emergency_acm_hdc(const char *dijun_vendor_dir, int enable);

/* 6. Export /sys/fs/pstore crash logs into dst_log_dir */
int rec_rescue_export_pstore_logs(const char *pstore_dir,
                                  const char *dst_log_dir,
                                  uint32_t *out_exported);

#endif

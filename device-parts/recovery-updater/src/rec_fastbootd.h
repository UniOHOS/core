/* SPDX-License-Identifier: Apache-2.0
 * rec_fastbootd.h - Clean-Room Open-Source Userspace Fastbootd Engine
 * (FunctionFS v2 ffs.fastboot + Streaming Sparse 0xed26ff3a + Ironclad Guard)
 */
#ifndef DIJUN_REC_FASTBOOTD_H
#define DIJUN_REC_FASTBOOTD_H

#include <stddef.h>
#include <stdint.h>

#define FB_SPARSE_HEADER_MAGIC  0xED26FF3AU
#define FB_CHUNK_TYPE_RAW       0xCAC1U
#define FB_CHUNK_TYPE_FILL      0xCAC2U
#define FB_CHUNK_TYPE_DONT_CARE 0xCAC3U
#define FB_CHUNK_TYPE_CRC32     0xCAC4U

#define FB_MAX_DOWNLOAD_BYTES   (256U * 1024U * 1024U)
#define FB_RESP_CAP             128U

typedef struct {
    char dev_by_name_dir[256]; /* e.g. "/dev/block/by-name" or mock test dir */
    char mapper_dir[256];      /* e.g. "/dev/block/mapper" or mock test dir */
    uint8_t *dl_buf;
    size_t dl_cap;
    size_t dl_size;
    size_t pending_dl_expect;
    uint64_t total_flashed_bytes;
    uint32_t flash_ok_count;
    uint32_t flash_blocked_count;
    int request_exit_mode;     /* 0=stay, 1=reboot-system, 2=reboot-recovery */
} rec_fastbootd_ctx_t;

int rec_fastbootd_init(rec_fastbootd_ctx_t *ctx, size_t max_dl_cap,
                       const char *by_name_dir, const char *mapper_dir);
void rec_fastbootd_free(rec_fastbootd_ctx_t *ctx);

/* Partition safety gate: returns 1 if allowed for userspace fastbootd flash, 0 if blocked */
int rec_fastbootd_is_flash_allowed(const char *part_name, int *out_is_logical);

/* Stream-write either Android Sparse v1.0 (0xed26ff3a) or raw image into target_fd */
int rec_fastbootd_write_image_fd(int target_fd, const uint8_t *img, size_t img_len,
                                 uint64_t *out_written_bytes,
                                 char *err_buf, size_t err_cap);

/* Process a single fastboot wire command (e.g. "getvar:product", "download:00001000",
 * "flash:recovery_b"). Writes protocol response ("OKAY...", "FAIL...", "DATA...") to resp_out.
 */
int rec_fastbootd_handle_cmd(rec_fastbootd_ctx_t *ctx, const char *cmd,
                             char resp_out[FB_RESP_CAP]);

/* Feed downloaded payload bytes after DATA response */
int rec_fastbootd_feed_download(rec_fastbootd_ctx_t *ctx, const uint8_t *data, size_t len,
                                char resp_out[FB_RESP_CAP]);

/* Build FunctionFS v2 descriptor blob for ffs.fastboot (FS/HS/SS bulk IN+OUT) */
size_t rec_fastbootd_build_ffs_descriptors(uint8_t *out_buf, size_t cap);
size_t rec_fastbootd_build_ffs_strings(uint8_t *out_buf, size_t cap);

/* Compose ConfigFS gadget & run FunctionFS fastbootd daemon loop on real device */
int rec_fastbootd_run_usb_daemon(const char *ffs_mount_dir, uint32_t max_idle_sec);

#endif

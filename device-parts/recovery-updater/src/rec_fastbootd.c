#ifndef UNIOHOS_FASTBOOT_PRODUCT
#define UNIOHOS_FASTBOOT_PRODUCT "generic"
#endif
/* SPDX-License-Identifier: Apache-2.0
 * rec_fastbootd.c - Clean-Room Open-Source Userspace Fastbootd Engine
 */
#define _GNU_SOURCE
#include "rec_fastbootd.h"
#include "../common/ota_engine.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static uint16_t rd_le16(const uint8_t p[2]) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t p[4]) {
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr_le16(uint8_t p[2], uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void wr_le32(uint8_t p[4], uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static int pwrite_all(int fd, const uint8_t *buf, size_t len, off_t off) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = pwrite(fd, buf + sent, len - sent, off + (off_t)sent);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) return -1;
        sent += (size_t)w;
    }
    return 0;
}

int rec_fastbootd_init(rec_fastbootd_ctx_t *ctx, size_t max_dl_cap,
                       const char *by_name_dir, const char *mapper_dir) {
    if (!ctx) return -1;
    memset(ctx, 0, sizeof(*ctx));
    size_t cap = (max_dl_cap > 0 && max_dl_cap <= FB_MAX_DOWNLOAD_BYTES)
                     ? max_dl_cap
                     : (16U * 1024U * 1024U);
    ctx->dl_buf = (uint8_t *)malloc(cap);
    if (!ctx->dl_buf) return -2;
    ctx->dl_cap = cap;
    snprintf(ctx->dev_by_name_dir, sizeof(ctx->dev_by_name_dir), "%s",
             (by_name_dir && by_name_dir[0]) ? by_name_dir : "/dev/block/by-name");
    snprintf(ctx->mapper_dir, sizeof(ctx->mapper_dir), "%s",
             (mapper_dir && mapper_dir[0]) ? mapper_dir : "/dev/block/mapper");
    return 0;
}

void rec_fastbootd_free(rec_fastbootd_ctx_t *ctx) {
    if (!ctx) return;
    free(ctx->dl_buf);
    ctx->dl_buf = NULL;
    ctx->dl_cap = 0;
    ctx->dl_size = 0;
}

int rec_fastbootd_is_flash_allowed(const char *part_name, int *out_is_logical) {
    if (out_is_logical) *out_is_logical = 0;
    if (!part_name || part_name[0] == '\0') return 0;
    if (strchr(part_name, '/') != NULL || strstr(part_name, "..") != NULL) return 0;

    /* Reuse DSOT ironclad blacklist (blocks *_a, L2 bootchain, GPT, sda..sdf, userdata, calibration) */
    if (ota_is_partition_blacklisted(part_name)) return 0;

    if (strcmp(part_name, "super") == 0) {
        return 1;
    }

    static const char *const kPhysB[] = {
        "boot_b", "init_boot_b", "vendor_boot_b", "recovery_b",
        "dtbo_b", "vbmeta_b", "vbmeta_system_b", "vbmeta_vendor_b"
    };
    for (size_t i = 0; i < sizeof(kPhysB) / sizeof(kPhysB[0]); ++i) {
        if (strcmp(part_name, kPhysB[i]) == 0) return 1;
    }

    static const char *const kLogicalB[] = {
        "system_b", "vendor_b", "sys_prod_b", "chip_prod_b",
        "product_b", "system_ext_b", "odm_b"
    };
    for (size_t i = 0; i < sizeof(kLogicalB) / sizeof(kLogicalB[0]); ++i) {
        if (strcmp(part_name, kLogicalB[i]) == 0) {
            if (out_is_logical) *out_is_logical = 1;
            return 1;
        }
    }
    return 0;
}

int rec_fastbootd_write_image_fd(int target_fd, const uint8_t *img, size_t img_len,
                                 uint64_t *out_written_bytes,
                                 char *err_buf, size_t err_cap) {
    if (target_fd < 0 || (!img && img_len > 0)) return -1;
    if (img_len < 28U || rd_le32(img) != FB_SPARSE_HEADER_MAGIC) {
        /* Raw linear image write */
        if (img_len > 0 && pwrite_all(target_fd, img, img_len, 0) != 0) {
            if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "raw pwrite failed");
            return -2;
        }
        (void)fsync(target_fd);
        if (out_written_bytes) *out_written_bytes = img_len;
        return 0;
    }

    /* Android Sparse Image v1.0 (28-byte header) */
    uint16_t major_ver = rd_le16(img + 4);
    uint16_t file_hdr_sz = rd_le16(img + 8);
    uint16_t chunk_hdr_sz = rd_le16(img + 10);
    uint32_t blk_sz = rd_le32(img + 12);
    uint32_t total_blks = rd_le32(img + 16);
    uint32_t total_chunks = rd_le32(img + 20);

    if (major_ver != 1U || file_hdr_sz < 28U || chunk_hdr_sz < 12U ||
        blk_sz == 0 || (blk_sz % 4096U) != 0 || file_hdr_sz > img_len) {
        if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "invalid sparse header");
        return -3;
    }

    size_t pos = file_hdr_sz;
    uint64_t out_off = 0;
    uint64_t written = 0;
    uint32_t seen_blks = 0;

    uint8_t *fill_buf = (uint8_t *)malloc(blk_sz);
    if (!fill_buf) return -4;

    for (uint32_t c = 0; c < total_chunks; ++c) {
        if (pos + chunk_hdr_sz > img_len) {
            free(fill_buf);
            if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "truncated sparse chunk header");
            return -5;
        }
        const uint8_t *ch = img + pos;
        uint16_t ctype = rd_le16(ch + 0);
        uint32_t cblks = rd_le32(ch + 4);
        uint32_t total_sz = rd_le32(ch + 8);

        if (total_sz < chunk_hdr_sz || total_sz > img_len - pos) {
            free(fill_buf);
            if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "sparse chunk size out of bounds");
            return -6;
        }
        size_t payload_sz = (size_t)total_sz - (size_t)chunk_hdr_sz;
        const uint8_t *payload = ch + chunk_hdr_sz;
        uint64_t span_bytes = (uint64_t)cblks * (uint64_t)blk_sz;

        if (ctype == FB_CHUNK_TYPE_RAW) {
            if (payload_sz != span_bytes) {
                free(fill_buf);
                if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "RAW chunk payload mismatch");
                return -7;
            }
            if (span_bytes > 0 && pwrite_all(target_fd, payload, (size_t)span_bytes, (off_t)out_off) != 0) {
                free(fill_buf);
                if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "RAW chunk write failed");
                return -8;
            }
            out_off += span_bytes;
            written += span_bytes;
            seen_blks += cblks;
        } else if (ctype == FB_CHUNK_TYPE_FILL) {
            if (payload_sz != 4U) {
                free(fill_buf);
                if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "FILL chunk payload != 4");
                return -9;
            }
            for (uint32_t off = 0; off < blk_sz; off += 4U) {
                memcpy(fill_buf + off, payload, 4U);
            }
            for (uint32_t b = 0; b < cblks; ++b) {
                if (pwrite_all(target_fd, fill_buf, blk_sz, (off_t)out_off) != 0) {
                    free(fill_buf);
                    if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "FILL chunk write failed");
                    return -10;
                }
                out_off += blk_sz;
                written += blk_sz;
            }
            seen_blks += cblks;
        } else if (ctype == FB_CHUNK_TYPE_DONT_CARE) {
            out_off += span_bytes;
            seen_blks += cblks;
        } else if (ctype == FB_CHUNK_TYPE_CRC32) {
            if (payload_sz != 4U) {
                free(fill_buf);
                return -11;
            }
        } else {
            free(fill_buf);
            if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "unknown sparse chunk type");
            return -12;
        }
        pos += total_sz;
    }

    free(fill_buf);
    if (seen_blks != total_blks) {
        if (err_buf && err_cap > 0) snprintf(err_buf, err_cap, "sparse total_blks mismatch");
        return -13;
    }
    (void)fsync(target_fd);
    if (out_written_bytes) *out_written_bytes = written;
    return 0;
}

int rec_fastbootd_handle_cmd(rec_fastbootd_ctx_t *ctx, const char *cmd,
                             char resp_out[FB_RESP_CAP]) {
    if (!ctx || !cmd || !resp_out) return -1;
    resp_out[0] = '\0';

    if (strncmp(cmd, "getvar:", 7) == 0) {
        const char *var = cmd + 7;
        if (strcmp(var, "product") == 0) {
            snprintf(resp_out, FB_RESP_CAP, "OKAY" UNIOHOS_FASTBOOT_PRODUCT);
        } else if (strcmp(var, "is-userspace") == 0) {
            snprintf(resp_out, FB_RESP_CAP, "OKAYyes");
        } else if (strcmp(var, "current-slot") == 0) {
            snprintf(resp_out, FB_RESP_CAP, "OKAYb");
        } else if (strcmp(var, "slot-count") == 0) {
            snprintf(resp_out, FB_RESP_CAP, "OKAY2");
        } else if (strcmp(var, "version") == 0) {
            snprintf(resp_out, FB_RESP_CAP, "OKAY0.4");
        } else if (strcmp(var, "max-download-size") == 0) {
            snprintf(resp_out, FB_RESP_CAP, "OKAY0x%08zx", ctx->dl_cap);
        } else if (strncmp(var, "is-logical:", 11) == 0) {
            int is_log = 0;
            int ok = rec_fastbootd_is_flash_allowed(var + 11, &is_log);
            snprintf(resp_out, FB_RESP_CAP, "OKAY%s", (ok && is_log) ? "yes" : "no");
        } else if (strncmp(var, "has-slot:", 9) == 0) {
            const char *base = var + 9;
            int no_slot = (strcmp(base, "super") == 0 || strcmp(base, "userdata") == 0);
            snprintf(resp_out, FB_RESP_CAP, "OKAY%s", no_slot ? "no" : "yes");
        } else {
            snprintf(resp_out, FB_RESP_CAP, "FAILUnknown variable");
            return -1;
        }
        return 0;
    }

    if (strncmp(cmd, "download:", 9) == 0) {
        const char *hex = cmd + 9;
        if (strlen(hex) != 8U) {
            snprintf(resp_out, FB_RESP_CAP, "FAILMalformed download size");
            return -1;
        }
        char *endp = NULL;
        unsigned long sz = strtoul(hex, &endp, 16);
        if (!endp || *endp != '\0' || sz == 0 || sz > ctx->dl_cap) {
            snprintf(resp_out, FB_RESP_CAP, "FAILDownload size exceeds buffer");
            return -1;
        }
        ctx->dl_size = 0;
        ctx->pending_dl_expect = (size_t)sz;
        snprintf(resp_out, FB_RESP_CAP, "DATA%08lx", sz);
        return 0;
    }

    if (strncmp(cmd, "flash:", 6) == 0) {
        const char *part = cmd + 6;
        int is_logical = 0;
        if (!rec_fastbootd_is_flash_allowed(part, &is_logical)) {
            ctx->flash_blocked_count++;
            snprintf(resp_out, FB_RESP_CAP, "FAILBlocked by Dijun Sovereign Partition Guard");
            return -2;
        }
        if (ctx->dl_size == 0 || ctx->pending_dl_expect != 0) {
            snprintf(resp_out, FB_RESP_CAP, "FAILNo downloaded image ready");
            return -3;
        }
        char target_path[512];
        snprintf(target_path, sizeof(target_path), "%s/%s",
                 is_logical ? ctx->mapper_dir : ctx->dev_by_name_dir, part);
        int fd = open(target_path, O_WRONLY);
        if (fd < 0) {
            snprintf(resp_out, FB_RESP_CAP, "FAILCannot open target block device");
            return -4;
        }
        char err[64] = "";
        uint64_t wr = 0;
        int wrc = rec_fastbootd_write_image_fd(fd, ctx->dl_buf, ctx->dl_size, &wr, err, sizeof(err));
        close(fd);
        if (wrc != 0) {
            snprintf(resp_out, FB_RESP_CAP, "FAILFlash error: %s", err[0] ? err : "io");
            return -5;
        }
        ctx->total_flashed_bytes += wr;
        ctx->flash_ok_count++;
        snprintf(resp_out, FB_RESP_CAP, "OKAY");
        return 0;
    }

    if (strcmp(cmd, "reboot") == 0) {
        ctx->request_exit_mode = 1;
        snprintf(resp_out, FB_RESP_CAP, "OKAY");
        return 0;
    }
    if (strcmp(cmd, "reboot-recovery") == 0 || strcmp(cmd, "reboot-fastboot") == 0) {
        ctx->request_exit_mode = 2;
        snprintf(resp_out, FB_RESP_CAP, "OKAY");
        return 0;
    }

    snprintf(resp_out, FB_RESP_CAP, "FAILUnsupported command");
    return -1;
}

int rec_fastbootd_feed_download(rec_fastbootd_ctx_t *ctx, const uint8_t *data, size_t len,
                                char resp_out[FB_RESP_CAP]) {
    if (!ctx || (!data && len > 0) || !resp_out) return -1;
    if (ctx->pending_dl_expect == 0 || len > ctx->pending_dl_expect) {
        snprintf(resp_out, FB_RESP_CAP, "FAILUnexpected download chunk");
        return -1;
    }
    memcpy(ctx->dl_buf + ctx->dl_size, data, len);
    ctx->dl_size += len;
    ctx->pending_dl_expect -= len;
    if (ctx->pending_dl_expect == 0) {
        snprintf(resp_out, FB_RESP_CAP, "OKAY");
        return 1;
    }
    resp_out[0] = '\0';
    return 0;
}

/* FunctionFS v2 binary descriptor layout (FS + HS + SS Fastboot Interface) */
size_t rec_fastbootd_build_ffs_descriptors(uint8_t *out_buf, size_t cap) {
    /* Interface(9) + EP_IN(7) + EP_OUT(7) = 23B for FS/HS;
     * Interface(9) + EP_IN(7)+SS_COMP(6) + EP_OUT(7)+SS_COMP(6) = 35B for SS;
     * Header = 16 + 12 = 28B -> Total = 28 + 23 + 23 + 35 = 109B.
     */
    const size_t total = 109U;
    if (!out_buf || cap < total) return 0;
    memset(out_buf, 0, total);

    static const uint8_t kFsHsBlock[23] = {
        /* Interface descriptor: class=0xFF, subclass=0x42, proto=0x03 (Fastboot) */
        9, 0x04, 0, 0, 2, 0xFF, 0x42, 0x03, 1,
        /* Bulk IN endpoint (ep1) */
        7, 0x05, 0x81, 0x02, 0x40, 0x00, 0,
        /* Bulk OUT endpoint (ep2) */
        7, 0x05, 0x02, 0x02, 0x40, 0x00, 0
    };
    uint8_t hs_block[23];
    memcpy(hs_block, kFsHsBlock, sizeof(hs_block));
    hs_block[13] = 0x00; hs_block[14] = 0x02; /* 512B maxpacket */
    hs_block[20] = 0x00; hs_block[21] = 0x02;

    static const uint8_t kSsBlock[35] = {
        9, 0x04, 0, 0, 2, 0xFF, 0x42, 0x03, 1,
        7, 0x05, 0x81, 0x02, 0x00, 0x04, 0,
        6, 0x30, 0x0F, 0x00, 0x00, 0x00,
        7, 0x05, 0x02, 0x02, 0x00, 0x04, 0,
        6, 0x30, 0x0F, 0x00, 0x00, 0x00
    };

    wr_le32(out_buf + 0, 3U);     /* FUNCTIONFS_DESCRIPTORS_MAGIC_V2 */
    wr_le32(out_buf + 4, (uint32_t)total);
    wr_le32(out_buf + 8, 0x07U);  /* FS | HS | SS_DESC */
    wr_le32(out_buf + 12, 3U);    /* fs_count */
    wr_le32(out_buf + 16, 3U);    /* hs_count */
    wr_le32(out_buf + 20, 5U);    /* ss_count */
    /* Wait: V2 header with FS|HS|SS (3 counts) is 4+4+4 + 3*4 = 24 bytes! Let's pack exact 24B header: */
    const size_t exact_total = 24U + 23U + 23U + 35U; /* 105 bytes */
    wr_le32(out_buf + 4, (uint32_t)exact_total);
    memcpy(out_buf + 24U, kFsHsBlock, 23U);
    memcpy(out_buf + 47U, hs_block, 23U);
    memcpy(out_buf + 70U, kSsBlock, 35U);
    return exact_total;
}

size_t rec_fastbootd_build_ffs_strings(uint8_t *out_buf, size_t cap) {
    static const char kIfaceStr[] = "fastbootd";
    const size_t str_bytes = sizeof(kIfaceStr); /* includes NUL */
    const size_t total = 16U + 2U + str_bytes;
    if (!out_buf || cap < total) return 0;
    wr_le32(out_buf + 0, 2U); /* FUNCTIONFS_STRINGS_MAGIC */
    wr_le32(out_buf + 4, (uint32_t)total);
    wr_le32(out_buf + 8, 1U); /* str_count */
    wr_le32(out_buf + 12, 1U); /* lang_count */
    wr_le16(out_buf + 16, 0x0409U);
    memcpy(out_buf + 18, kIfaceStr, str_bytes);
    return total;
}

static void write_sysfs_str(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t wr = write(fd, val, strlen(val));
    (void)wr;
    close(fd);
}

int rec_fastbootd_run_usb_daemon(const char *ffs_mount_dir, uint32_t max_idle_sec) {
    const char *dir = (ffs_mount_dir && ffs_mount_dir[0]) ? ffs_mount_dir : "/dev/usb-ffs/fastboot";
    char ep0_p[256], ep1_p[256], ep2_p[256];
    snprintf(ep0_p, sizeof(ep0_p), "%s/ep0", dir);
    snprintf(ep1_p, sizeof(ep1_p), "%s/ep1", dir);
    snprintf(ep2_p, sizeof(ep2_p), "%s/ep2", dir);

    int ep0 = open(ep0_p, O_RDWR | O_CLOEXEC);
    if (ep0 < 0) return -1;

    uint8_t dblob[128], sblob[64];
    size_t dlen = rec_fastbootd_build_ffs_descriptors(dblob, sizeof(dblob));
    size_t slen = rec_fastbootd_build_ffs_strings(sblob, sizeof(sblob));
    if (write(ep0, dblob, dlen) != (ssize_t)dlen ||
        write(ep0, sblob, slen) != (ssize_t)slen) {
        close(ep0);
        return -2;
    }

    /* Bind XRing DWC3 UDC + force device role */
    write_sysfs_str("/sys/devices/platform/e1ac0000.xr_usb/force_role", "2");
    write_sysfs_str("/config/usb_gadget/g1/UDC", "e1ac0000.dwc3");

    int ep_in = open(ep1_p, O_WRONLY | O_CLOEXEC);
    int ep_out = open(ep2_p, O_RDONLY | O_CLOEXEC);
    if (ep_in < 0 || ep_out < 0) {
        if (ep_in >= 0) close(ep_in);
        if (ep_out >= 0) close(ep_out);
        close(ep0);
        return -3;
    }

    rec_fastbootd_ctx_t ctx;
    if (rec_fastbootd_init(&ctx, 64U * 1024U * 1024U, NULL, NULL) != 0) {
        close(ep_out);
        close(ep_in);
        close(ep0);
        return -4;
    }

    time_t start_ts = time(NULL);
    uint8_t rx[16384];
    char resp[FB_RESP_CAP];
    while (ctx.request_exit_mode == 0) {
        if (max_idle_sec > 0 && (uint32_t)(time(NULL) - start_ts) > max_idle_sec) break;
        ssize_t n = read(ep_out, rx, sizeof(rx) - 1U);
        if (n <= 0) {
            usleep(10000);
            continue;
        }
        start_ts = time(NULL);
        if (ctx.pending_dl_expect > 0) {
            int drc = rec_fastbootd_feed_download(&ctx, rx, (size_t)n, resp);
            if (drc != 0 && resp[0]) {
                ssize_t wr = write(ep_in, resp, strlen(resp));
                (void)wr;
            }
        } else {
            rx[n] = '\0';
            (void)rec_fastbootd_handle_cmd(&ctx, (const char *)rx, resp);
            if (resp[0]) {
                ssize_t wr = write(ep_in, resp, strlen(resp));
                (void)wr;
            }
        }
    }

    int exit_mode = ctx.request_exit_mode;
    rec_fastbootd_free(&ctx);
    close(ep_out);
    close(ep_in);
    close(ep0);
    return exit_mode;
}

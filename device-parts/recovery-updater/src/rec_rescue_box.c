/* SPDX-License-Identifier: Apache-2.0
 * rec_rescue_box.c - System Self-Healing & Calibration Protection Box
 */
#define _GNU_SOURCE
#include "rec_rescue_box.h"
#include "../common/sha256_hmac.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static int mkdir_p_local(const char *path, mode_t mode) {
    char tmp[384];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return -1;
    memcpy(tmp, path, len + 1U);
    for (size_t i = 1; i < len; ++i) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) return -1;
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) return -1;
    return 0;
}

static int inplace_write_conf(const char *path, const char *content) {
    int fd = open(path, O_WRONLY | O_CREAT, 0644);
    if (fd < 0) return -1;
    size_t len = strlen(content);
    size_t sent = 0;
    while (sent < len) {
        ssize_t w = write(fd, content + sent, len - sent);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            close(fd);
            return -2;
        }
        sent += (size_t)w;
    }
    if (ftruncate(fd, (off_t)len) != 0 || fsync(fd) != 0) {
        close(fd);
        return -3;
    }
    close(fd);
    return 0;
}

static int remove_stage_tree_bounded(const char *dir_path, int depth,
                                     rec_hotbind_clean_stats_t *st) {
    if (depth > 8) return -1;
    DIR *d = opendir(dir_path);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char child[512];
        int n = snprintf(child, sizeof(child), "%s/%s", dir_path, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(child)) continue;

        struct stat sb;
        if (lstat(child, &sb) != 0) continue;
        if (S_ISDIR(sb.st_mode) && !S_ISLNK(sb.st_mode)) {
            (void)remove_stage_tree_bounded(child, depth + 1, st);
        } else {
            if (unlink(child) == 0 && st) st->removed_files++;
        }
    }
    closedir(d);
    if (rmdir(dir_path) == 0 && st) st->removed_dirs++;
    return 0;
}

static int is_stage_dir_name(const char *name) {
    if (!name || name[0] != 'w') return 0;
    return strstr(name, "_stage") != NULL;
}

int rec_rescue_clean_hotbind_stages(const char *dijun_vendor_dir,
                                    rec_hotbind_clean_stats_t *out_stats) {
    const char *base = (dijun_vendor_dir && dijun_vendor_dir[0])
                           ? dijun_vendor_dir
                           : "/data/vendor/dijun";
    rec_hotbind_clean_stats_t st;
    memset(&st, 0, sizeof(st));

    DIR *d = opendir(base);
    if (!d) {
        if (out_stats) *out_stats = st;
        return (errno == ENOENT) ? 0 : -1;
    }

    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char full[512];
        int n = snprintf(full, sizeof(full), "%s/%s", base, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;

        struct stat sb;
        if (lstat(full, &sb) != 0) continue;

        if (S_ISDIR(sb.st_mode) && is_stage_dir_name(de->d_name)) {
            (void)remove_stage_tree_bounded(full, 0, &st);
        } else if (S_ISREG(sb.st_mode) &&
                   (strcmp(de->d_name, ".enable_hotbind") == 0 ||
                    strcmp(de->d_name, "hotbind_active.flag") == 0)) {
            if (unlink(full) == 0) st.cleared_flags++;
        }
    }
    closedir(d);
    if (out_stats) *out_stats = st;
    return 0;
}

int rec_rescue_reset_gpu_panvk(const char *dijun_vendor_dir) {
    const char *base = (dijun_vendor_dir && dijun_vendor_dir[0])
                           ? dijun_vendor_dir
                           : "/data/vendor/dijun";
    if (mkdir_p_local(base, 0755) != 0) return -1;
    char conf[512];
    snprintf(conf, sizeof(conf), "%s/gpu_engine.conf", base);
    return inplace_write_conf(conf, "default=panvk\nhybris_hotbind=0\n");
}

static int copy_file_with_sha256(const char *src_path, const char *dst_path,
                                 char hex_sha[65]) {
    int sfd = open(src_path, O_RDONLY | O_CLOEXEC);
    if (sfd < 0) return -1;
    int dfd = open(dst_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (dfd < 0) {
        close(sfd);
        return -2;
    }

    dijun_sha256_ctx_t ctx;
    dijun_sha256_init(&ctx);
    uint8_t buf[65536];
    for (;;) {
        ssize_t r = read(sfd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            close(dfd);
            close(sfd);
            return -3;
        }
        if (r == 0) break;
        dijun_sha256_update(&ctx, buf, (size_t)r);
        size_t sent = 0;
        while (sent < (size_t)r) {
            ssize_t w = write(dfd, buf + sent, (size_t)r - sent);
            if (w <= 0) {
                close(dfd);
                close(sfd);
                return -4;
            }
            sent += (size_t)w;
        }
    }
    (void)fsync(dfd);
    close(dfd);
    close(sfd);

    uint8_t digest[32];
    dijun_sha256_final(&ctx, digest);
    dijun_hex_encode(digest, 32U, hex_sha);
    return 0;
}

int rec_rescue_backup_calibration_ro(const char *by_name_dir,
                                     const char *dst_backup_dir,
                                     uint32_t *out_backed_up) {
    if (!dst_backup_dir || !dst_backup_dir[0]) return -1;
    const char *src_dir = (by_name_dir && by_name_dir[0])
                              ? by_name_dir
                              : "/dev/block/by-name";
    if (mkdir_p_local(dst_backup_dir, 0700) != 0) return -2;

    static const char *const kCalParts[] = {
        "persist", "nvdata", "nvcfg", "metadata"
    };

    char manifest_path[512];
    snprintf(manifest_path, sizeof(manifest_path), "%s/SHA256SUMS", dst_backup_dir);
    int mfd = open(manifest_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (mfd < 0) return -3;

    uint32_t count = 0;
    for (size_t i = 0; i < sizeof(kCalParts) / sizeof(kCalParts[0]); ++i) {
        char sp[512], dp[512], hex[65];
        snprintf(sp, sizeof(sp), "%s/%s", src_dir, kCalParts[i]);
        snprintf(dp, sizeof(dp), "%s/%s.img", dst_backup_dir, kCalParts[i]);
        if (copy_file_with_sha256(sp, dp, hex) == 0) {
            char line[160];
            int ln = snprintf(line, sizeof(line), "%s  %s.img\n", hex, kCalParts[i]);
            if (ln > 0) {
                ssize_t wr = write(mfd, line, (size_t)ln);
                (void)wr;
            }
            count++;
        }
    }
    (void)fsync(mfd);
    close(mfd);
    if (out_backed_up) *out_backed_up = count;
    return (count > 0) ? 0 : -4;
}

int rec_rescue_build_f2fs_userdata_spec(const char *userdata_blk,
                                        char *mkfs_cmd_out, size_t mkfs_cap,
                                        char *mount_opts_out, size_t opts_cap) {
    const char *blk = (userdata_blk && userdata_blk[0])
                          ? userdata_blk
                          : "/dev/block/by-name/userdata";
    if (!mkfs_cmd_out || !mount_opts_out || mkfs_cap < 128U || opts_cap < 192U) {
        return -1;
    }
    /* Reject any accidental non-userdata block device */
    if (strstr(blk, "userdata") == NULL) return -2;

    /* Aligned 100% with Post-Wave 4.8 Topic 11 v2.0 (postw48-fs-v2 Step 5 Fresh Zero-Compression):
     * - Rebuild from sector 1 with 4096B block/sector, UFS section alignment (-s 1), and nat_bits enabled
     * - Strictly NO compression feature -> 100% zero-copy xr_fbe inlinecrypt DMA at 4.2 GB/s
     * - UTF-8 casefold (-C utf8) + hot database segment pinning (-E db,db-wal,db-shm)
     * - Strict mainline 6.18 VFS flag separation: NO rw/noatime/nosuid/nodev inside fs_data_options!
     */
    snprintf(mkfs_cmd_out, mkfs_cap,
             "mkfs.f2fs -f -g android -b 4096 -w 4096 -s 1 "
             "-O extra_attr,inode_checksum,sb_checksum,project_quota,verity,casefold,encrypt "
             "-C utf8 -E db,db-wal,db-shm %s", blk);

    snprintf(mount_opts_out, opts_cap,
             "discard,inlinecrypt,nat_bits,atgc,gc_merge,age_extent_cache,"
             "checkpoint_merge,fsync_mode=nobarrier,memory=normal");
    return 0;
}

int rec_rescue_set_emergency_acm_hdc(const char *dijun_vendor_dir, int enable) {
    const char *base = (dijun_vendor_dir && dijun_vendor_dir[0])
                           ? dijun_vendor_dir
                           : "/data/vendor/dijun";
    if (mkdir_p_local(base, 0755) != 0) return -1;
    char conf[512];
    snprintf(conf, sizeof(conf), "%s/usb_debug.conf", base);
    return inplace_write_conf(conf,
                              enable ? "acm_rescue=1\nusb_hdc=1\n"
                                     : "acm_rescue=1\nusb_hdc=0\n");
}

int rec_rescue_export_pstore_logs(const char *pstore_dir,
                                  const char *dst_log_dir,
                                  uint32_t *out_exported) {
    const char *src = (pstore_dir && pstore_dir[0]) ? pstore_dir : "/sys/fs/pstore";
    if (!dst_log_dir || !dst_log_dir[0]) return -1;
    if (mkdir_p_local(dst_log_dir, 0755) != 0) return -2;

    DIR *d = opendir(src);
    if (!d) {
        if (out_exported) *out_exported = 0;
        return 0;
    }
    uint32_t cnt = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char sp[512], dp[512], hex[65];
        snprintf(sp, sizeof(sp), "%s/%s", src, de->d_name);
        snprintf(dp, sizeof(dp), "%s/%s", dst_log_dir, de->d_name);
        if (copy_file_with_sha256(sp, dp, hex) == 0) cnt++;
    }
    closedir(d);
    if (out_exported) *out_exported = cnt;
    return 0;
}

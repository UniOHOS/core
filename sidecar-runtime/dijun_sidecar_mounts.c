/* SPDX-License-Identifier: Apache-2.0 */
#define _GNU_SOURCE
#include "../include/dijun_sidecar_mounts.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static bool has_prefix(const char *s, const char *pfx)
{
    return s && pfx && strncmp(s, pfx, strlen(pfx)) == 0;
}

static bool is_digits_only(const char *s)
{
    if (!s || !*s) return false;
    for (const char *p = s; *p; p++) {
        if (*p < '0' || *p > '9') return false;
    }
    return true;
}

int dijun_parse_init_args(int argc, char **argv, struct dijun_init_opts *opts)
{
    if (!opts) return -EINVAL;
    opts->stage = DIJUN_STAGE_S0;
    opts->core_erofs = "/data/dijun-sidecar/sidecar_core.erofs";
    opts->cam_erofs = "/data/hmos_cam/camera_os4050_assets.erofs";
    opts->modem_erofs = "/data/hmos_modem/hmos_modem_m6.erofs";
    opts->npu_erofs = DIJUN_DEFAULT_NPU_EROFS_PATH;
    opts->uwb_erofs = DIJUN_DEFAULT_UWB_EROFS_PATH;
    opts->allow_fastcharge_auth = false;
    opts->enable_nfc_bridge = false;
    opts->dry_run = false;
    opts->show_version = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!arg) continue;
        if (strncmp(arg, "--stage=", 8) == 0) {
            const char *s = arg + 8;
            if (strcmp(s, "s0") == 0) opts->stage = DIJUN_STAGE_S0;
            else if (strcmp(s, "s1") == 0) opts->stage = DIJUN_STAGE_S1;
            else if (strcmp(s, "w3") == 0) opts->stage = DIJUN_STAGE_W3;
            else if (strcmp(s, "tier1") == 0) opts->stage = DIJUN_STAGE_TIER1;
            else if (strcmp(s, "tier2") == 0) opts->stage = DIJUN_STAGE_TIER2;
            else return -EINVAL;
        } else if (strncmp(arg, "--erofs=", 8) == 0) {
            opts->core_erofs = arg + 8;
        } else if (strncmp(arg, "--cam-erofs=", 12) == 0) {
            const char *v = arg + 12;
            opts->cam_erofs = (v[0] == '\0' || strcmp(v, "none") == 0) ? NULL : v;
        } else if (strncmp(arg, "--modem-erofs=", 14) == 0) {
            const char *v = arg + 14;
            opts->modem_erofs = (v[0] == '\0' || strcmp(v, "none") == 0) ? NULL : v;
        } else if (strncmp(arg, "--npu-erofs=", 12) == 0) {
            const char *v = arg + 12;
            opts->npu_erofs = (v[0] == '\0' || strcmp(v, "none") == 0) ? NULL : v;
        } else if (strncmp(arg, "--uwb-erofs=", 12) == 0) {
            const char *v = arg + 12;
            opts->uwb_erofs = (v[0] == '\0' || strcmp(v, "none") == 0) ? NULL : v;
        } else if (strcmp(arg, "--allow-fastcharge-auth") == 0) {
            opts->allow_fastcharge_auth = true;
        } else if (strcmp(arg, "--enable-nfc-bridge") == 0) {
            opts->enable_nfc_bridge = true;
        } else if (strcmp(arg, "--dry-run") == 0) {
            opts->dry_run = true;
        } else if (strcmp(arg, "--version") == 0) {
            opts->show_version = true;
        } else {
            return -EINVAL;
        }
    }
    return 0;
}

bool dijun_is_forbidden_dev_path(const char *path)
{
    if (!path || path[0] == '\0') return true;
    if (strstr(path, "/dri/card0") != NULL) return true;
    if (strcmp(path, "/dev/dri") == 0 || has_prefix(path, "/dev/dri/")) return true;
    if (strstr(path, "/rpmb0") != NULL || strstr(path, "rpmb") != NULL) return true;
    if (strcmp(path, "/dev/mem") == 0 || strcmp(path, "/dev/kmem") == 0) return true;
    return false;
}

bool dijun_is_cam_modem_bind_candidate(const char *host_path)
{
    if (dijun_is_forbidden_dev_path(host_path)) return false;
    if (!has_prefix(host_path, "/dev/")) return false;
    const char *base = host_path + 5;

    if (has_prefix(base, "video") && is_digits_only(base + 5)) return true;
    if (has_prefix(base, "media") && is_digits_only(base + 5)) return true;
    if (strcmp(base, "vi530x") == 0) return true;
    if (strcmp(base, "stmvl53l8") == 0) return true;
    if (strcmp(base, "xr_dmabuf_helper") == 0) return true;
    if (strcmp(base, "xring_vdec") == 0) return true;
    if (strcmp(base, "xring_venc") == 0) return true;
    if (strcmp(base, "xring_vpu_memmap") == 0) return true;
    if (strcmp(base, "memalloc") == 0) return true;
    if (strcmp(base, "xrisp-reg") == 0) return true;
    if (strcmp(base, "xrisp-rproc") == 0) return true;
    if (strcmp(base, "xrisp_ramlog") == 0) return true;
    if (strcmp(base, "xvp_queue") == 0) return true;
    if (strcmp(base, "xvp") == 0) return true;
    if (strcmp(base, "mali0") == 0) return true;
    if (has_prefix(base, "hpc-") && base[4] != '\0' && strchr(base + 4, '/') == NULL) return true;
    if (strcmp(base, "ocm-buf") == 0) return true;
    if (strcmp(base, "npu_freq_qos_min") == 0) return true;
    if (strcmp(base, "npu_freq_qos_max") == 0) return true;
    if (strcmp(base, "xiaomi-nfcese") == 0) return true;
    if (strcmp(base, "sr200") == 0) return true;
    if (strcmp(base, "xr_meminfo") == 0) return true;
    if (strcmp(base, "graphics/dpu_iommu") == 0) return true;
    if (has_prefix(base, "dma_heap/") && base[9] != '\0' && strchr(base + 9, '/') == NULL) {
        return true;
    }
    if (strcmp(base, "wwan_pwrctl") == 0) return true;
    if (has_prefix(base, "wwanD0") && strchr(base, '/') == NULL) return true;
    if (has_prefix(base, "wwan") && strchr(base, '/') == NULL) return true;
    return false;
}

static void normalize_part_name(const char *part_or_path, char *out, size_t cap)
{
    if (!part_or_path || cap == 0) {
        if (cap > 0) out[0] = '\0';
        return;
    }
    const char *slash = strrchr(part_or_path, '/');
    const char *base = slash ? slash + 1 : part_or_path;
    snprintf(out, cap, "%s", base);
    size_t len = strlen(out);
    if (len > 2 && (strcmp(out + len - 2, "_a") == 0 || strcmp(out + len - 2, "_b") == 0)) {
        out[len - 2] = '\0';
    }
}

bool dijun_is_ufs_baseband_part(const char *part_or_path)
{
    static const char *const protected_parts[] = {
        "nvdata", "nvcfg", "protect_f", "protect_s",
        "persist", "modem", "sap", "mcf_ota"
    };
    char norm[64];
    normalize_part_name(part_or_path, norm, sizeof(norm));
    for (size_t i = 0; i < sizeof(protected_parts) / sizeof(protected_parts[0]); i++) {
        if (strcmp(norm, protected_parts[i]) == 0) return true;
    }
    return false;
}

static bool mount_opts_contain_token(const char *opts, const char *token)
{
    if (!opts || !token) return false;
    size_t tlen = strlen(token);
    const char *p = opts;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t flen = comma ? (size_t)(comma - p) : strlen(p);
        if (flen == tlen && strncmp(p, token, tlen) == 0) return true;
        if (!comma) break;
        p = comma + 1;
    }
    return false;
}

static bool fs_requires_noload(const char *fstype)
{
    if (!fstype) return false;
    return strcmp(fstype, "ext4") == 0 || strcmp(fstype, "f2fs") == 0;
}

int dijun_validate_ufs_mount_request(const char *part_or_path, const char *fstype,
                                     unsigned long flags, const void *data)
{
    if (!dijun_is_ufs_baseband_part(part_or_path)) return 0;

    const unsigned long req = MS_RDONLY | MS_NOSUID | MS_NODEV;
    if ((flags & req) != req) {
        return -EPERM;
    }
    if (fs_requires_noload(fstype)) {
        const char *opt_str = (const char *)data;
        if (!mount_opts_contain_token(opt_str, "noload")) {
            return -EINVAL;
        }
    }
    return 0;
}

int dijun_checked_mount_raw(const char *src_dev, const char *target_dir,
                            const char *part_name, const char *fstype,
                            unsigned long flags, const void *data,
                            dijun_mount_fn_t mount_fn)
{
    if (!src_dev || !target_dir || !fstype) return -EINVAL;
    int vrc = dijun_validate_ufs_mount_request(part_name ? part_name : src_dev, fstype, flags, data);
    if (vrc != 0) return vrc;

    dijun_mount_fn_t fn = mount_fn ? mount_fn : mount;
    if (fn(src_dev, target_dir, fstype, flags, data) != 0) {
        return -errno;
    }
    return 0;
}

int dijun_mount_ufs_ro_checked(const char *src_dev, const char *target_dir,
                               const char *part_name, const char *fstype,
                               const char *extra_data, dijun_mount_fn_t mount_fn)
{
    if (!src_dev || !target_dir || !fstype) return -EINVAL;
    unsigned long safe_flags = MS_RDONLY | MS_NOSUID | MS_NODEV;
    char opt_buf[256];
    const void *data_arg = extra_data;

    if (fs_requires_noload(fstype)) {
        if (extra_data && extra_data[0] != '\0') {
            if (mount_opts_contain_token(extra_data, "noload")) {
                snprintf(opt_buf, sizeof(opt_buf), "%s", extra_data);
            } else {
                snprintf(opt_buf, sizeof(opt_buf), "noload,%s", extra_data);
            }
        } else {
            snprintf(opt_buf, sizeof(opt_buf), "noload");
        }
        data_arg = opt_buf;
    }

    return dijun_checked_mount_raw(src_dev, target_dir, part_name, fstype,
                                   safe_flags, data_arg, mount_fn);
}

static int mkdir_single(const char *path, mode_t mode)
{
    if (mkdir(path, mode) != 0 && errno != EEXIST) return -errno;
    return 0;
}

static void apply_owner_and_mode_path(const char *path, uid_t uid, gid_t gid, mode_t mode, bool follow)
{
    if (follow) {
        if (chown(path, uid, gid) != 0) {
            /* Ignore EPERM under unprivileged host tests. */
        }
        (void)chmod(path, mode & 07777);
    } else {
        if (lchown(path, uid, gid) != 0) {
            /* Ignore EPERM under unprivileged host tests. */
        }
    }
}

static int copy_one_reg_file(const char *src, const char *dst, const struct stat *st,
                             size_t max_file_bytes, size_t *rem_total)
{
    if (!S_ISREG(st->st_mode)) return 0;
    if (st->st_size < 0 || (size_t)st->st_size > max_file_bytes) return -EFBIG;
    if ((size_t)st->st_size > *rem_total) return -ENOSPC;

    int in_fd = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (in_fd < 0) return -errno;
    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out_fd < 0) {
        int err = -errno;
        close(in_fd);
        return err;
    }

    char buf[16384];
    ssize_t n;
    int rc = 0;
    while ((n = read(in_fd, buf, sizeof(buf))) > 0) {
        size_t off = 0;
        while (off < (size_t)n) {
            ssize_t w = write(out_fd, buf + off, (size_t)n - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                rc = -errno;
                break;
            }
            off += (size_t)w;
        }
        if (rc != 0) break;
        *rem_total -= (size_t)n;
    }
    if (n < 0 && rc == 0) rc = -errno;
    close(out_fd);
    close(in_fd);
    if (rc == 0) {
        apply_owner_and_mode_path(dst, st->st_uid, st->st_gid, st->st_mode, true);
    }
    return rc;
}

static int copy_one_symlink(const char *src, const char *dst, const struct stat *st)
{
    char target[1024];
    ssize_t tlen = readlink(src, target, sizeof(target) - 1);
    if (tlen < 0) return -errno;
    target[tlen] = '\0';
    (void)unlink(dst);
    if (symlink(target, dst) != 0) return -errno;
    apply_owner_and_mode_path(dst, st->st_uid, st->st_gid, st->st_mode, false);
    return 0;
}

static void mounts_diag_emit(const char *msg)
{
    if (!msg) return;
    size_t len = strlen(msg);
    if (len == 0) return;
    (void)write(STDERR_FILENO, msg, len);
    int kfd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kfd >= 0) {
        char kbuf[560];
        int kn = snprintf(kbuf, sizeof(kbuf), "<4>dijun_sidecar_mounts: %s", msg);
        if (kn > 0) {
            size_t klen = ((size_t)kn < sizeof(kbuf)) ? (size_t)kn : (sizeof(kbuf) - 1);
            (void)write(kfd, kbuf, klen);
        }
        close(kfd);
    }
}

static int copy_tree_rec(const char *src_dir, const char *dst_dir, int depth,
                         size_t max_file_bytes, size_t *rem_total)
{
    if (depth > 24) return -ELOOP;
    DIR *d = opendir(src_dir);
    if (!d) return -errno;

    struct stat dir_st;
    bool have_dir_st = (lstat(src_dir, &dir_st) == 0 && S_ISDIR(dir_st.st_mode));

    int rc = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0 ||
            strcmp(de->d_name, "lost+found") == 0) {
            continue;
        }
        char sp[1024], dp[1024];
        int sn = snprintf(sp, sizeof(sp), "%s/%s", src_dir, de->d_name);
        int dn = snprintf(dp, sizeof(dp), "%s/%s", dst_dir, de->d_name);
        if (sn < 0 || (size_t)sn >= sizeof(sp) || dn < 0 || (size_t)dn >= sizeof(dp)) {
            rc = -ENAMETOOLONG;
            continue;
        }
        struct stat st;
        if (lstat(sp, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (mkdir_single(dp, 0700) == 0) {
                int sub_rc = copy_tree_rec(sp, dp, depth + 1, max_file_bytes, rem_total);
                if (sub_rc != 0 && rc == 0) rc = sub_rc;
                apply_owner_and_mode_path(dp, st.st_uid, st.st_gid, st.st_mode, true);
            }
        } else if (S_ISLNK(st.st_mode)) {
            int lrc = copy_one_symlink(sp, dp, &st);
            if (lrc != 0 && rc == 0) rc = lrc;
        } else if (S_ISREG(st.st_mode)) {
            int frc = copy_one_reg_file(sp, dp, &st, max_file_bytes, rem_total);
            if (frc == -ENOSPC) {
                char dmsg[512];
                (void)snprintf(dmsg, sizeof(dmsg),
                               "copy_tree_rec ENOSPC path=%s size=%lld rem_total=%zu\n",
                               sp, (long long)st.st_size, *rem_total);
                mounts_diag_emit(dmsg);
                rc = frc;
                break;
            }
            if (frc != 0) {
                char dmsg[512];
                if (frc == -EFBIG) {
                    (void)snprintf(dmsg, sizeof(dmsg),
                                   "copy_tree_rec EFBIG path=%s size=%lld max_file=%zu (propagating -EFBIG)\n",
                                   sp, (long long)st.st_size, max_file_bytes);
                } else {
                    (void)snprintf(dmsg, sizeof(dmsg),
                                   "copy_tree_rec err path=%s size=%lld rc=%d\n",
                                   sp, (long long)st.st_size, frc);
                }
                mounts_diag_emit(dmsg);
                if (rc == 0) rc = frc;
            }
        }
    }
    closedir(d);
    if (have_dir_st && depth == 0) {
        apply_owner_and_mode_path(dst_dir, dir_st.st_uid, dir_st.st_gid, dir_st.st_mode, true);
    }
    return rc;
}

static bool is_buf_all_zero(const uint8_t *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (buf[i] != 0) return false;
    }
    return true;
}

int dijun_copy_ro_block_to_sparse_file(const char *src_path, const char *dst_path,
                                       size_t max_bytes, uint64_t *out_bytes)
{
    if (!src_path || !dst_path || max_bytes == 0) return -EINVAL;
    if (out_bytes) *out_bytes = 0;

    int in_fd = open(src_path, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) return -errno;

    struct stat st;
    if (fstat(in_fd, &st) != 0) {
        int err = -errno;
        close(in_fd);
        return err;
    }

    uint64_t total_size = 0;
    if (S_ISBLK(st.st_mode)) {
        if (ioctl(in_fd, BLKGETSIZE64, &total_size) != 0) {
            off_t end_off = lseek(in_fd, 0, SEEK_END);
            if (end_off <= 0) {
                int err = (end_off < 0) ? -errno : -EINVAL;
                close(in_fd);
                return err;
            }
            (void)lseek(in_fd, 0, SEEK_SET);
            total_size = (uint64_t)end_off;
        }
    } else if (S_ISREG(st.st_mode)) {
        if (st.st_size < 0) {
            close(in_fd);
            return -EINVAL;
        }
        total_size = (uint64_t)st.st_size;
    } else {
        close(in_fd);
        return -EINVAL;
    }

    if (total_size == 0 || total_size > (uint64_t)max_bytes) {
        close(in_fd);
        return (total_size == 0) ? -EINVAL : -EFBIG;
    }

    int out_fd = open(dst_path, O_RDWR | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (out_fd < 0) {
        int err = -errno;
        close(in_fd);
        return err;
    }

    uint8_t page[4096];
    uint64_t off = 0;
    int rc = 0;
    while (off < total_size) {
        size_t chunk = (size_t)((total_size - off > sizeof(page)) ? sizeof(page) : (total_size - off));
        ssize_t nr = pread(in_fd, page, chunk, (off_t)off);
        if (nr < 0) {
            if (errno == EINTR) continue;
            rc = -errno;
            break;
        }
        if (nr == 0) break;
        if (!is_buf_all_zero(page, (size_t)nr)) {
            size_t woff = 0;
            while (woff < (size_t)nr) {
                ssize_t nw = pwrite(out_fd, page + woff, (size_t)nr - woff, (off_t)(off + woff));
                if (nw < 0) {
                    if (errno == EINTR) continue;
                    rc = -errno;
                    break;
                }
                woff += (size_t)nw;
            }
            if (rc != 0) break;
        }
        off += (uint64_t)nr;
    }

    if (rc == 0 && ftruncate(out_fd, (off_t)total_size) != 0) {
        rc = -errno;
    }
    close(out_fd);
    close(in_fd);
    if (rc == 0) {
        (void)chmod(dst_path, 0660);
        if (out_bytes) *out_bytes = total_size;
    }
    if (rc != 0) (void)unlink(dst_path);
    return rc;
}

int dijun_copy_tree_bounded(const char *src_dir, const char *dst_dir,
                            size_t max_total_bytes, size_t max_file_bytes)
{
    if (!src_dir || !dst_dir) return -EINVAL;
    size_t rem = max_total_bytes;
    (void)mkdir_single(dst_dir, 0771);
    return copy_tree_rec(src_dir, dst_dir, 0, max_file_bytes, &rem);
}

int dijun_parse_proc_devices_major(const char *proc_devices_text,
                                   const char *driver_name,
                                   uint32_t *out_major)
{
    if (!proc_devices_text || !driver_name || !driver_name[0] || !out_major) {
        return -EINVAL;
    }
    *out_major = 0;
    size_t dlen = strlen(driver_name);
    bool in_char_section = false;
    const char *p = proc_devices_text;

    while (*p != '\0') {
        const char *eol = strchr(p, '\n');
        size_t len = eol ? (size_t)(eol - p) : strlen(p);
        while (len > 0 && (p[len - 1] == '\r' || p[len - 1] == ' ' || p[len - 1] == '\t')) {
            len--;
        }
        if (len >= 18 && strncmp(p, "Character devices:", 18) == 0) {
            in_char_section = true;
        } else if (len >= 14 && strncmp(p, "Block devices:", 14) == 0) {
            in_char_section = false;
        } else if (in_char_section && len > 0) {
            size_t i = 0;
            while (i < len && (p[i] == ' ' || p[i] == '\t')) i++;
            if (i < len && p[i] >= '0' && p[i] <= '9') {
                unsigned long maj = 0;
                while (i < len && p[i] >= '0' && p[i] <= '9') {
                    maj = maj * 10ul + (unsigned long)(p[i] - '0');
                    if (maj > 65535ul) break;
                    i++;
                }
                if (maj > 0ul && maj <= 65535ul && i < len && (p[i] == ' ' || p[i] == '\t')) {
                    while (i < len && (p[i] == ' ' || p[i] == '\t')) i++;
                    if (len - i == dlen && memcmp(p + i, driver_name, dlen) == 0) {
                        *out_major = (uint32_t)maj;
                        return 0;
                    }
                }
            }
        }
        if (!eol) break;
        p = eol + 1;
    }
    return -ENOENT;
}

int dijun_parse_sys_dev_major_minor(const char *sys_dev_text,
                                    uint32_t *out_major,
                                    uint32_t *out_minor)
{
    if (!sys_dev_text || !out_major || !out_minor) {
        return -EINVAL;
    }
    *out_major = 0;
    *out_minor = 0;

    const char *p = sys_dev_text;
    while (*p == ' ' || *p == '\t') p++;
    if (*p < '0' || *p > '9') return -EINVAL;

    char *end1 = NULL;
    unsigned long maj = strtoul(p, &end1, 10);
    if (!end1 || end1 == p || *end1 != ':' || maj == 0ul || maj > 65535ul) {
        return -EINVAL;
    }

    const char *q = end1 + 1;
    if (*q < '0' || *q > '9') return -EINVAL;
    char *end2 = NULL;
    unsigned long min = strtoul(q, &end2, 10);
    if (!end2 || end2 == q || min > 1048575ul) {
        return -EINVAL;
    }
    while (*end2 == ' ' || *end2 == '\t' || *end2 == '\r' || *end2 == '\n') {
        end2++;
    }
    if (*end2 != '\0') return -EINVAL;

    *out_major = (uint32_t)maj;
    *out_minor = (uint32_t)min;
    return 0;
}

bool dijun_should_bind_modem_ril_bridge(bool has_in_sidecar_root, bool has_in_modem_erofs)
{
    return has_in_modem_erofs && !has_in_sidecar_root;
}

int dijun_build_overlay_lowerdir_opts(const char *const *candidate_dirs, size_t candidate_cnt,
                                      char *out_opts, size_t out_cap, size_t *out_layer_cnt)
{
    if (out_layer_cnt) *out_layer_cnt = 0;
    if (!candidate_dirs || candidate_cnt == 0 || !out_opts || out_cap < 16) {
        return -EINVAL;
    }
    out_opts[0] = '\0';

    const char *core_dir = candidate_dirs[0];
    struct stat core_st;
    if (!core_dir || !core_dir[0] || stat(core_dir, &core_st) != 0 || !S_ISDIR(core_st.st_mode)) {
        return -ENOENT;
    }

    const char *accepted[12];
    size_t nl = 0;
    for (size_t i = 0; i < candidate_cnt && nl < 12; i++) {
        const char *cand = candidate_dirs[i];
        if (!cand || cand[0] == '\0') continue;
        if (strchr(cand, ':') != NULL || strchr(cand, ',') != NULL) {
            return -EINVAL;
        }
        struct stat st;
        if (stat(cand, &st) != 0 || !S_ISDIR(st.st_mode)) {
            continue;
        }
        bool dup = false;
        for (size_t k = 0; k < nl; k++) {
            if (strcmp(accepted[k], cand) == 0) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            accepted[nl++] = cand;
        }
    }
    if (nl == 0) return -ENOENT;

    int n0 = snprintf(out_opts, out_cap, "lowerdir=");
    if (n0 < 0 || (size_t)n0 >= out_cap) return -ENOSPC;
    size_t pos = (size_t)n0;
    for (size_t j = 0; j < nl; j++) {
        int nw = snprintf(out_opts + pos, out_cap - pos, "%s%s",
                          accepted[j], (j + 1 < nl) ? ":" : "");
        if (nw < 0 || (size_t)nw >= (out_cap - pos)) {
            out_opts[0] = '\0';
            return -ENOSPC;
        }
        pos += (size_t)nw;
    }
    if (out_layer_cnt) *out_layer_cnt = nl;
    return 0;
}

int dijun_mount_readonly_overlay_or_bind(const char *const *candidate_dirs, size_t candidate_cnt,
                                         const char *target_dir, dijun_mount_fn_t mount_fn,
                                         size_t *out_layer_cnt)
{
    if (out_layer_cnt) *out_layer_cnt = 0;
    if (!candidate_dirs || candidate_cnt == 0 || !target_dir || !target_dir[0]) {
        return -EINVAL;
    }
    char opts_str[1536];
    size_t nl = 0;
    int brc = dijun_build_overlay_lowerdir_opts(candidate_dirs, candidate_cnt,
                                                opts_str, sizeof(opts_str), &nl);
    if (brc != 0) return brc;

    dijun_mount_fn_t fn = mount_fn ? mount_fn : mount;
    const char *core_dir = candidate_dirs[0];
    if (nl == 1) {
        if (fn(core_dir, target_dir, NULL, MS_BIND | MS_REC, NULL) != 0) {
            return -errno;
        }
        if (out_layer_cnt) *out_layer_cnt = 1;
        return 0;
    }

    if (fn("overlay", target_dir, "overlay", MS_RDONLY | MS_NODEV, opts_str) == 0) {
        if (out_layer_cnt) *out_layer_cnt = nl;
        return 0;
    }

    /* Graceful fallback to core MS_BIND|MS_REC if kernel overlayfs mount is unavailable */
    if (fn(core_dir, target_dir, NULL, MS_BIND | MS_REC, NULL) == 0) {
        if (out_layer_cnt) *out_layer_cnt = 1;
        return 0;
    }
    return -errno;
}

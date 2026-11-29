/* SPDX-License-Identifier: Apache-2.0
 * pkg_direct_core.c - On-Demand Smart Direct Package Inspector, 4096B .so
 * Store-Aligner, v3.2 Sovereign Signer & Multi-Runtime (.hap/.hsp/.app/.apk)
 * Dispatcher (Zero Resident Background Daemon, Zero abort/fchmod/emutls).
 */
#define _GNU_SOURCE
#include "pkg_direct_core.h"

#include "hap-signer/cms_pkcs7.h"
#include "hap-signer/codesign_block.h"
#include "hap-signer/profile_gen.h"
#include "hap-signer/sha256_p256.h"
#include "hap-signer/zip_inflate_hap.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PKG_MAX_ARCHIVE_BYTES  (768UL * 1024UL * 1024UL)
#define PKG_MAX_SINGLE_ENTRY   (256UL * 1024UL * 1024UL)
#define PKG_MAX_ZIP_ENTRIES    4096U

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void wr_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

static uint32_t crc32_ieee(const uint8_t *data, size_t len) {
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0U; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1U);
            crc = (crc >> 1) ^ (0xEDB88320U & mask);
        }
    }
    return ~crc;
}

static void set_err(char *buf, size_t cap, const char *msg) {
    if (buf && cap > 0U) {
        snprintf(buf, cap, "%s", msg ? msg : "error");
    }
}

static int mkdir_p_mode(const char *dir_path, mode_t mode) {
    char tmp[384];
    size_t len = strlen(dir_path);
    if (len == 0U || len >= sizeof(tmp)) return -1;
    memcpy(tmp, dir_path, len + 1U);
    for (size_t i = 1U; i < len; ++i) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp, mode) != 0 && errno != EEXIST) return -1;
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) return -1;
    return 0;
}

static int read_file_alloc(const char *path, uint8_t **out_buf, size_t *out_len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 22 || (size_t)st.st_size > PKG_MAX_ARCHIVE_BYTES) {
        close(fd);
        return -2;
    }
    size_t sz = (size_t)st.st_size;
    uint8_t *buf = (uint8_t *)malloc(sz);
    if (!buf) {
        close(fd);
        return -3;
    }
    size_t got = 0U;
    while (got < sz) {
        ssize_t r = read(fd, buf + got, sz - got);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            free(buf);
            close(fd);
            return -4;
        }
        got += (size_t)r;
    }
    close(fd);
    *out_buf = buf;
    *out_len = sz;
    return 0;
}

static int write_file_atomic_bytes(const char *path, const uint8_t *data, size_t len) {
    char tmp_p[416];
    int tn = snprintf(tmp_p, sizeof(tmp_p), "%s.tmp.%d", path, (int)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp_p)) return -1;
    int fd = open(tmp_p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    size_t off = 0U;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            close(fd);
            (void)unlink(tmp_p);
            return -2;
        }
        off += (size_t)w;
    }
    (void)fsync(fd);
    close(fd);
    if (rename(tmp_p, path) != 0) {
        (void)unlink(tmp_p);
        return -3;
    }
    return 0;
}

static int is_safe_zip_entry_name(const char *name, size_t nlen) {
    if (!name || nlen == 0U || nlen >= 240U) return 0;
    if (name[0] == '/' || name[0] == '\\') return 0;
    for (size_t i = 0U; i < nlen; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (c < 0x20U || c == '\\') return 0;
        if (name[i] == '.' && i + 1U < nlen && name[i + 1U] == '.') {
            if ((i == 0U || name[i - 1U] == '/') &&
                (i + 2U == nlen || name[i + 2U] == '/')) {
                return 0; /* Reject ZipSlip '..' segment */
            }
        }
    }
    return 1;
}

static int has_suffix_icase(const char *s, const char *sfx) {
    size_t sl = strlen(s), xl = strlen(sfx);
    if (sl < xl) return 0;
    for (size_t i = 0U; i < xl; ++i) {
        if (tolower((unsigned char)s[sl - xl + i]) != tolower((unsigned char)sfx[i])) {
            return 0;
        }
    }
    return 1;
}

static void extract_json_str_field(const char *json, size_t jlen, const char *key,
                                   char *out, size_t out_cap) {
    if (!out || out_cap == 0U) return;
    out[0] = '\0';
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    size_t plen = strlen(pat);
    for (size_t i = 0U; i + plen < jlen; ++i) {
        if (memcmp(json + i, pat, plen) == 0) {
            size_t k = i + plen;
            while (k < jlen && (json[k] == ' ' || json[k] == '\t' || json[k] == '\n' || json[k] == '\r')) ++k;
            if (k >= jlen || json[k] != ':') continue;
            ++k;
            while (k < jlen && (json[k] == ' ' || json[k] == '\t' || json[k] == '\n' || json[k] == '\r')) ++k;
            if (k >= jlen || json[k] != '"') continue;
            ++k;
            size_t w = 0U;
            while (k < jlen && json[k] != '"' && w + 1U < out_cap) {
                out[w++] = json[k++];
            }
            out[w] = '\0';
            if (w > 0U) return;
        }
    }
}

/* Scan binary or text AndroidManifest.xml (UTF-8 or UTF-16LE string pool) for Java package identifier */
static void extract_apk_package_name(const uint8_t *axml, size_t alen,
                                     char *out, size_t out_cap) {
    snprintf(out, out_cap, "com.android.sideload.app");
    if (!axml || alen < 8U) return;

    /* 1. Try UTF-8 text / raw string pool scan for "package=" or reverse-DNS com.xxx.yyy */
    const char *pkg_attr = "package=\"";
    for (size_t i = 0U; i + 12U < alen; ++i) {
        if (memcmp(axml + i, pkg_attr, 9U) == 0) {
            size_t k = i + 9U, w = 0U;
            while (k < alen && axml[k] != '"' && w + 1U < out_cap) {
                unsigned char ch = axml[k++];
                if (isalnum(ch) || ch == '.' || ch == '_') out[w++] = (char)ch;
                else break;
            }
            out[w] = '\0';
            if (w >= 5U && strchr(out, '.') != NULL) return;
        }
    }

    /* 2. Scan UTF-16LE or UTF-8 string pool for first valid reverse-domain package name (not android.*) */
    for (size_t step = 1U; step <= 2U; ++step) {
        for (size_t i = 0U; i + 10U * step < alen; ++i) {
            if (step == 2U && axml[i + 1U] != 0U) continue;
            char cand[192];
            size_t w = 0U, k = i;
            int dots = 0;
            while (k + (step - 1U) < alen && w + 1U < sizeof(cand)) {
                unsigned char lo = axml[k];
                if (step == 2U && axml[k + 1U] != 0U) break;
                if (isalnum(lo) || lo == '.' || lo == '_') {
                    if (lo == '.') dots++;
                    cand[w++] = (char)lo;
                    k += step;
                } else {
                    break;
                }
            }
            cand[w] = '\0';
            if (dots >= 2 && w >= 7U && cand[0] >= 'a' && cand[0] <= 'z' &&
                cand[w - 1U] != '.' &&
                strncmp(cand, "android.", 8) != 0 &&
                strstr(cand, "..") == NULL &&
                strstr(cand, ".permission.") == NULL &&
                strstr(cand, ".intent.") == NULL) {
                snprintf(out, out_cap, "%s", cand);
                return;
            }
        }
    }
}

typedef struct {
    char     name[240];
    uint16_t method;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t lfh_off;
    uint32_t data_off;
} zip_cd_item_t;

static int parse_cd_items(const uint8_t *data, size_t len, const hap_layout_t *lay,
                          zip_cd_item_t **out_items, size_t *out_count,
                          char *err_buf, size_t err_cap) {
    size_t pos = lay->cd_off;
    size_t end = lay->cd_off + lay->cd_size;
    if (end > len) {
        set_err(err_buf, err_cap, "corrupt ZIP central directory bounds");
        return -1;
    }
    zip_cd_item_t *arr = (zip_cd_item_t *)calloc(PKG_MAX_ZIP_ENTRIES, sizeof(zip_cd_item_t));
    if (!arr) return -2;

    size_t cnt = 0U;
    while (pos + 46U <= end) {
        if (rd_le32(data + pos) != 0x02014B50U) {
            free(arr);
            set_err(err_buf, err_cap, "invalid central directory signature");
            return -3;
        }
        uint16_t method = rd_le16(data + pos + 10U);
        uint32_t csz = rd_le32(data + pos + 20U);
        uint32_t usz = rd_le32(data + pos + 24U);
        uint16_t fn_len = rd_le16(data + pos + 28U);
        uint16_t ex_len = rd_le16(data + pos + 30U);
        uint16_t cm_len = rd_le16(data + pos + 32U);
        uint32_t lfh_off = rd_le32(data + pos + 42U);

        if (pos + 46U + fn_len + ex_len + cm_len > end || cnt >= PKG_MAX_ZIP_ENTRIES) {
            free(arr);
            set_err(err_buf, err_cap, "ZIP central directory overflow");
            return -4;
        }
        const char *fn_ptr = (const char *)(data + pos + 46U);
        if (!is_safe_zip_entry_name(fn_ptr, fn_len)) {
            free(arr);
            set_err(err_buf, err_cap, "unsafe ZipSlip entry path rejected");
            return -5;
        }
        if (lfh_off + 30U > lay->sb_start || rd_le32(data + lfh_off) != 0x04034B50U) {
            free(arr);
            set_err(err_buf, err_cap, "invalid ZIP local file header");
            return -6;
        }
        uint16_t l_fn = rd_le16(data + lfh_off + 26U);
        uint16_t l_ex = rd_le16(data + lfh_off + 28U);
        size_t data_off = (size_t)lfh_off + 30U + l_fn + l_ex;
        if (data_off + csz > lay->sb_start || usz > PKG_MAX_SINGLE_ENTRY) {
            free(arr);
            set_err(err_buf, err_cap, "ZIP entry payload out of bounds");
            return -7;
        }

        memcpy(arr[cnt].name, fn_ptr, fn_len);
        arr[cnt].name[fn_len] = '\0';
        arr[cnt].method = method;
        arr[cnt].comp_size = csz;
        arr[cnt].uncomp_size = usz;
        arr[cnt].lfh_off = lfh_off;
        arr[cnt].data_off = (uint32_t)data_off;
        cnt++;
        pos += 46U + fn_len + ex_len + cm_len;
    }
    *out_items = arr;
    *out_count = cnt;
    return 0;
}

int pkg_direct_inspect(const char *pkg_path, const char *cert_dir_opt,
                       pkg_direct_info_t *out_info,
                       char *err_buf, size_t err_cap) {
    if (!pkg_path || !out_info) return -1;
    memset(out_info, 0, sizeof(*out_info));

    uint8_t *data = NULL;
    size_t len = 0U;
    if (read_file_alloc(pkg_path, &data, &len) != 0) {
        set_err(err_buf, err_cap, "cannot read package file");
        return -2;
    }

    hap_layout_t lay;
    if (hap_parse_layout(data, len, &lay) != 0) {
        free(data);
        set_err(err_buf, err_cap, "not a valid ZIP/HAP/APP/APK archive");
        return -3;
    }

    zip_cd_item_t *items = NULL;
    size_t item_cnt = 0U;
    if (parse_cd_items(data, len, &lay, &items, &item_cnt, err_buf, err_cap) != 0) {
        free(data);
        return -4;
    }
    out_info->entry_count = (uint32_t)item_cnt;

    int has_module_json = 0, has_pack_info = 0, has_android_manifest = 0, has_dex = 0;
    for (size_t i = 0U; i < item_cnt; ++i) {
        const char *nm = items[i].name;
        if (strcmp(nm, "module.json") == 0 || strcmp(nm, "config.json") == 0) {
            has_module_json = 1;
        } else if (strcmp(nm, "pack.info") == 0) {
            has_pack_info = 1;
        } else if (strcmp(nm, "AndroidManifest.xml") == 0) {
            has_android_manifest = 1;
        } else if (strcmp(nm, "classes.dex") == 0) {
            has_dex = 1;
        }
        if (has_suffix_icase(nm, ".so")) {
            out_info->so_count++;
            if (items[i].method != 0U || (items[i].data_off % 4096U) != 0U) {
                out_info->unaligned_or_compressed_so_count++;
            }
        } else if (strcmp(nm, "ets/modules.abc") == 0) {
            if (items[i].method != 0U || (items[i].data_off % 4096U) != 0U) {
                out_info->unaligned_or_compressed_so_count++;
            }
        }
        if (!has_module_json && has_suffix_icase(nm, ".hap")) {
            out_info->child_hap_count++;
        } else if (!has_module_json && has_suffix_icase(nm, ".hsp")) {
            out_info->child_hsp_count++;
        }
    }

    /* Case A: Multi-module .app archive */
    if (!has_module_json && (out_info->child_hap_count > 0U || out_info->child_hsp_count > 0U)) {
        out_info->kind = PKG_KIND_HMOS_MULTI_APP;
        snprintf(out_info->module_type, sizeof(out_info->module_type), "multi");
        if (has_pack_info) {
            uint8_t *pinfo = NULL;
            size_t plen = 0U;
            if (hap_extract_entry(data, &lay, "pack.info", 2U * 1024U * 1024U, &pinfo, &plen) == 0) {
                extract_json_str_field((const char *)pinfo, plen, "bundleName",
                                       out_info->bundle_or_pkg, sizeof(out_info->bundle_or_pkg));
                free(pinfo);
            }
        }
        if (!out_info->bundle_or_pkg[0]) {
            snprintf(out_info->bundle_or_pkg, sizeof(out_info->bundle_or_pkg), "com.ohos.app.bundle");
        }
        free(items);
        free(data);
        return 0;
    }

    /* Case B: Android .apk archive */
    if (has_android_manifest && (has_dex || has_suffix_icase(pkg_path, ".apk"))) {
        out_info->kind = PKG_KIND_ANDROID_APK;
        snprintf(out_info->module_type, sizeof(out_info->module_type), "apk");
        uint8_t *axml = NULL;
        size_t alen = 0U;
        if (hap_extract_entry(data, &lay, "AndroidManifest.xml", 4U * 1024U * 1024U, &axml, &alen) == 0) {
            extract_apk_package_name(axml, alen, out_info->bundle_or_pkg, sizeof(out_info->bundle_or_pkg));
            free(axml);
        } else {
            snprintf(out_info->bundle_or_pkg, sizeof(out_info->bundle_or_pkg), "com.android.sideload.app");
        }
        free(items);
        free(data);
        return 0;
    }

    /* Case C: Single .hap / .hsp module */
    if (has_module_json) {
        uint8_t *mjson = NULL;
        size_t mlen = 0U;
        if (hap_extract_entry(data, &lay, "module.json", 4U * 1024U * 1024U, &mjson, &mlen) == 0 ||
            hap_extract_entry(data, &lay, "config.json", 4U * 1024U * 1024U, &mjson, &mlen) == 0) {
            hap_module_meta_t meta;
            if (parse_module_json_meta((const char *)mjson, mlen, &meta) == 0) {
                snprintf(out_info->bundle_or_pkg, sizeof(out_info->bundle_or_pkg), "%s", meta.bundle_name);
            }
            extract_json_str_field((const char *)mjson, mlen, "type",
                                   out_info->module_type, sizeof(out_info->module_type));
            free(mjson);
        }
        int is_hsp = (strcmp(out_info->module_type, "shared") == 0 || has_suffix_icase(pkg_path, ".hsp"));

        /* Check if it already carries a valid v3.2 CodeSign + PKCS7 block */
        if (lay.has_sb) {
            const hap_subblock_desc_t *prof_sub = hap_find_subblock(&lay, HAP_SUBBLOCK_PROFILE);
            const hap_subblock_desc_t *sig_sub  = hap_find_subblock(&lay, HAP_SUBBLOCK_APP_SIG);
            const hap_subblock_desc_t *cs_sub   = hap_find_subblock(&lay, HAP_SUBBLOCK_CODESIGN);
            if (prof_sub && sig_sub && cs_sub) {
                const uint8_t *cs_der = data + lay.sb_start + cs_sub->offset;
                const uint8_t *app_der = data + lay.sb_start + sig_sub->offset;
                size_t cs_libs = 0U;
                uint8_t *ec = NULL;
                size_t ec_len = 0U;
                if (codesign_verify_block(data, &lay, cs_der, cs_sub->length, 1, NULL, &cs_libs) == 0 &&
                    cms_verify_signed_data(app_der, sig_sub->length, NULL, &ec, &ec_len) == 0) {
                    free(ec);
                    out_info->has_valid_codesign = 1U;
                    if (cert_dir_opt && cert_dir_opt[0]) {
                        char rca_p[384];
                        x509_cert_info_t rca = {0};
                        snprintf(rca_p, sizeof(rca_p), "%s/dijun_root_ca.cert.pem", cert_dir_opt);
                        if (x509_load_cert_pem(rca_p, &rca) == 0) {
                            uint8_t *ec2 = NULL;
                            size_t ec2_len = 0U;
                            if (cms_verify_signed_data(app_der, sig_sub->length, &rca, &ec2, &ec2_len) == 0) {
                                out_info->signed_by_dijun_ca = 1U;
                                free(ec2);
                            }
                            x509_cert_info_free(&rca);
                        }
                    }
                }
            }
        }

        if (!is_hsp && out_info->has_valid_codesign && !out_info->signed_by_dijun_ca &&
            out_info->unaligned_or_compressed_so_count == 0U) {
            out_info->kind = PKG_KIND_HMOS_COMMERCIAL_HAP;
        } else if (is_hsp) {
            out_info->kind = PKG_KIND_HMOS_SIDELOAD_HSP;
        } else {
            out_info->kind = PKG_KIND_HMOS_SIDELOAD_HAP;
        }
        free(items);
        free(data);
        return 0;
    }

    free(items);
    free(data);
    set_err(err_buf, err_cap, "unrecognized archive content (no module.json or AndroidManifest.xml)");
    return -5;
}

typedef struct {
    uint8_t *buf;
    size_t   len;
    size_t   cap;
} mem_sink_t;

static int sink_append(mem_sink_t *s, const void *src, size_t n) {
    if (n == 0U) return 0;
    if (s->len + n > s->cap) {
        size_t ncap = (s->cap == 0U) ? 65536U : (s->cap * 2U);
        while (ncap < s->len + n) ncap *= 2U;
        uint8_t *nb = (uint8_t *)realloc(s->buf, ncap);
        if (!nb) return -1;
        s->buf = nb;
        s->cap = ncap;
    }
    memcpy(s->buf + s->len, src, n);
    s->len += n;
    return 0;
}

int pkg_direct_repack_align_4k(const char *in_zip_path, const char *out_zip_path,
                               uint32_t *out_realigned_count,
                               char *err_buf, size_t err_cap) {
    uint8_t *data = NULL;
    size_t len = 0U;
    if (read_file_alloc(in_zip_path, &data, &len) != 0) {
        set_err(err_buf, err_cap, "cannot open input HAP/HSP for 4K alignment");
        return -1;
    }
    hap_layout_t lay;
    if (hap_parse_layout(data, len, &lay) != 0) {
        free(data);
        set_err(err_buf, err_cap, "invalid ZIP layout in repack");
        return -2;
    }
    zip_cd_item_t *items = NULL;
    size_t item_cnt = 0U;
    if (parse_cd_items(data, len, &lay, &items, &item_cnt, err_buf, err_cap) != 0) {
        free(data);
        return -3;
    }

    mem_sink_t body = {0};
    mem_sink_t cd = {0};
    uint32_t realigned = 0U;

    for (size_t i = 0U; i < item_cnt; ++i) {
        const char *nm = items[i].name;
        size_t fn_len = strlen(nm);
        int need_4k_store = (has_suffix_icase(nm, ".so") || strcmp(nm, "ets/modules.abc") == 0);
        int need_4b_store = (strcmp(nm, "resources.index") == 0);

        uint8_t *extracted = NULL;
        size_t extracted_len = 0U;
        const uint8_t *payload = NULL;
        size_t payload_len = 0U;
        uint16_t out_method = items[i].method;
        uint32_t out_crc = rd_le32(data + items[i].lfh_off + 14U);
        uint32_t out_usz = items[i].uncomp_size;

        if ((need_4k_store || need_4b_store) && items[i].method != 0U) {
            if (hap_extract_entry(data, &lay, nm, PKG_MAX_SINGLE_ENTRY, &extracted, &extracted_len) != 0) {
                free(body.buf); free(cd.buf); free(items); free(data);
                set_err(err_buf, err_cap, "failed to inflate compressed native lib/.abc");
                return -4;
            }
            payload = extracted;
            payload_len = extracted_len;
            out_method = 0U;
            out_usz = (uint32_t)extracted_len;
            out_crc = crc32_ieee(extracted, extracted_len);
            realigned++;
        } else {
            payload = data + items[i].data_off;
            payload_len = items[i].comp_size;
            if (out_method == 0U && out_crc == 0U && payload_len > 0U) {
                out_crc = crc32_ieee(payload, payload_len);
            }
        }

        uint32_t align = need_4k_store ? 4096U : (need_4b_store ? 4U : 1U);
        uint8_t extra_buf[4112];
        uint16_t ex_len = 0U;
        uint32_t lfh_off = (uint32_t)body.len;
        if (align > 1U) {
            size_t base_off = body.len + 30U + fn_len;
            size_t rem = base_off % align;
            if (rem != 0U) {
                size_t pad = align - rem;
                if (pad < 4U) pad += align;
                wr_le16(extra_buf + 0, 0xD190U);
                wr_le16(extra_buf + 2, (uint16_t)(pad - 4U));
                memset(extra_buf + 4, 0, pad - 4U);
                ex_len = (uint16_t)pad;
                if ((items[i].data_off % align) != 0U) realigned++;
            }
        }

        uint8_t lfh[30];
        memset(lfh, 0, sizeof(lfh));
        wr_le32(lfh + 0, 0x04034B50U);
        wr_le16(lfh + 4, 20U);
        wr_le16(lfh + 6, 0U); /* clear data-descriptor bit 3 */
        wr_le16(lfh + 8, out_method);
        wr_le16(lfh + 10, 0U);
        wr_le16(lfh + 12, 0x577CU); /* deterministic 2026-11-28 */
        wr_le32(lfh + 14, out_crc);
        wr_le32(lfh + 18, (uint32_t)payload_len);
        wr_le32(lfh + 22, out_usz);
        wr_le16(lfh + 26, (uint16_t)fn_len);
        wr_le16(lfh + 28, ex_len);

        if (sink_append(&body, lfh, 30U) != 0 ||
            sink_append(&body, nm, fn_len) != 0 ||
            sink_append(&body, extra_buf, ex_len) != 0 ||
            sink_append(&body, payload, payload_len) != 0) {
            free(extracted); free(body.buf); free(cd.buf); free(items); free(data);
            return -5;
        }
        free(extracted);

        uint8_t cdh[46];
        memset(cdh, 0, sizeof(cdh));
        wr_le32(cdh + 0, 0x02014B50U);
        wr_le16(cdh + 4, (3U << 8) | 20U);
        wr_le16(cdh + 6, 20U);
        wr_le16(cdh + 8, 0U);
        wr_le16(cdh + 10, out_method);
        wr_le16(cdh + 12, 0U);
        wr_le16(cdh + 14, 0x577CU);
        wr_le32(cdh + 16, out_crc);
        wr_le32(cdh + 20, (uint32_t)payload_len);
        wr_le32(cdh + 24, out_usz);
        wr_le16(cdh + 28, (uint16_t)fn_len);
        wr_le16(cdh + 30, 0U);
        wr_le16(cdh + 32, 0U);
        wr_le32(cdh + 38, (uint32_t)0644 << 16);
        wr_le32(cdh + 42, lfh_off);

        if (sink_append(&cd, cdh, 46U) != 0 ||
            sink_append(&cd, nm, fn_len) != 0) {
            free(body.buf); free(cd.buf); free(items); free(data);
            return -6;
        }
    }

    /* Pad central directory offset to 4 bytes per HAP v3 requirement */
    while ((body.len % 4U) != 0U) {
        uint8_t z = 0U;
        (void)sink_append(&body, &z, 1U);
    }

    uint32_t cd_off = (uint32_t)body.len;
    uint32_t cd_sz  = (uint32_t)cd.len;
    uint8_t eocd[22];
    memset(eocd, 0, sizeof(eocd));
    wr_le32(eocd + 0, 0x06054B50U);
    wr_le16(eocd + 8, (uint16_t)item_cnt);
    wr_le16(eocd + 10, (uint16_t)item_cnt);
    wr_le32(eocd + 12, cd_sz);
    wr_le32(eocd + 16, cd_off);

    if (sink_append(&body, cd.buf, cd.len) != 0 ||
        sink_append(&body, eocd, sizeof(eocd)) != 0) {
        free(body.buf); free(cd.buf); free(items); free(data);
        return -7;
    }

    int wrc = write_file_atomic_bytes(out_zip_path, body.buf, body.len);
    free(body.buf);
    free(cd.buf);
    free(items);
    free(data);
    if (wrc != 0) {
        set_err(err_buf, err_cap, "failed writing aligned ZIP");
        return -8;
    }
    if (out_realigned_count) *out_realigned_count = realigned;
    return 0;
}

static void resolve_signing_time(const char *override_utc, char out[14]) {
    if (override_utc && strlen(override_utc) == 13U && override_utc[12] == 'Z') {
        memcpy(out, override_utc, 14U);
        return;
    }
    time_t now = time(NULL);
    if (now < 1735689600L) {
        snprintf(out, 14U, "261128000000Z");
        return;
    }
    struct tm tmb;
    struct tm *p = gmtime_r(&now, &tmb);
    if (!p) {
        snprintf(out, 14U, "261128000000Z");
        return;
    }
    snprintf(out, 14U, "%02d%02d%02d%02d%02d%02dZ",
             p->tm_year % 100, p->tm_mon + 1, p->tm_mday,
             p->tm_hour, p->tm_min, p->tm_sec);
}

int pkg_direct_sign_hmos_module(const char *aligned_in_path, const char *signed_out_path,
                                const char *cert_dir, const char *bundle_override,
                                const char *signing_time_utc,
                                char *err_buf, size_t err_cap) {
    uint8_t *data = NULL;
    size_t len = 0U;
    if (read_file_alloc(aligned_in_path, &data, &len) != 0) {
        set_err(err_buf, err_cap, "cannot read aligned module for signing");
        return -1;
    }
    hap_layout_t lay;
    if (hap_parse_layout(data, len, &lay) != 0) {
        free(data);
        set_err(err_buf, err_cap, "invalid HAP layout before signing");
        return -2;
    }

    uint8_t *mod_json = NULL;
    size_t mod_json_len = 0U;
    if (hap_extract_entry(data, &lay, "module.json", 4U * 1024U * 1024U, &mod_json, &mod_json_len) != 0 &&
        hap_extract_entry(data, &lay, "config.json", 4U * 1024U * 1024U, &mod_json, &mod_json_len) != 0) {
        free(data);
        set_err(err_buf, err_cap, "missing module.json/config.json");
        return -3;
    }

    hap_module_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    if (parse_module_json_meta((const char *)mod_json, mod_json_len, &meta) != 0 &&
        (!bundle_override || !bundle_override[0])) {
        free(mod_json);
        free(data);
        set_err(err_buf, err_cap, "failed parsing bundleName from module.json");
        return -4;
    }
    if (bundle_override && bundle_override[0]) {
        snprintf(meta.bundle_name, sizeof(meta.bundle_name), "%s", bundle_override);
    }
    free(mod_json);

    char p_sub[384], p_app[384], p_akey[384], p_prof[384], p_pkey[384];
    snprintf(p_sub,  sizeof(p_sub),  "%s/dijun_sub_ca.cert.pem", cert_dir);
    snprintf(p_app,  sizeof(p_app),  "%s/dijun_app_signing.cert.pem", cert_dir);
    snprintf(p_akey, sizeof(p_akey), "%s/dijun_app_signing.key.pem", cert_dir);
    snprintf(p_prof, sizeof(p_prof), "%s/dijun_profile_signing.cert.pem", cert_dir);
    snprintf(p_pkey, sizeof(p_pkey), "%s/dijun_profile_signing.key.pem", cert_dir);

    x509_cert_info_t sub_cert = {0}, app_cert = {0}, prof_cert = {0};
    uint8_t app_priv[32], prof_priv[32];
    if (x509_load_cert_pem(p_sub, &sub_cert) != 0 ||
        x509_load_cert_pem(p_app, &app_cert) != 0 ||
        x509_load_cert_pem(p_prof, &prof_cert) != 0 ||
        ec_load_private_key_pem(p_akey, app_priv) != 0 ||
        ec_load_private_key_pem(p_pkey, prof_priv) != 0) {
        x509_cert_info_free(&sub_cert);
        x509_cert_info_free(&app_cert);
        x509_cert_info_free(&prof_cert);
        free(data);
        set_err(err_buf, err_cap, "failed loading sovereign signing certs/keys");
        return -5;
    }

    char sig_time[14];
    resolve_signing_time(signing_time_utc, sig_time);

    char *p7b_json = NULL;
    size_t p7b_json_len = 0U;
    if (generate_provision_profile_json_ex(&meta, p_app, &app_cert, "normal",
                                           "enterprise_normal", "release",
                                           &p7b_json, &p7b_json_len) != 0) {
        x509_cert_info_free(&sub_cert); x509_cert_info_free(&app_cert); x509_cert_info_free(&prof_cert);
        free(data);
        set_err(err_buf, err_cap, "failed generating provision profile");
        return -6;
    }

    uint8_t *p7b_der = NULL, *cs_der = NULL, *appsig_der = NULL;
    size_t p7b_len = 0U, cs_len = 0U, appsig_len = 0U, cs_libs = 0U;
    int rc = 0;

    if (cms_build_signed_data((const uint8_t *)p7b_json, p7b_json_len,
                              &prof_cert, &sub_cert, 1U, prof_priv, sig_time,
                              &p7b_der, &p7b_len) != 0) {
        rc = -7;
        goto cleanup;
    }
    if (codesign_build_block(data, &lay, (uint32_t)(lay.sb_start + 48U),
                             &app_cert, &sub_cert, app_priv, sig_time,
                             &cs_der, &cs_len, &cs_libs) != 0) {
        rc = -8;
        goto cleanup;
    }
    {
        uint8_t hap_digest[32], econtent[52];
        if (hap_compute_merkle_sha256_ex(data, &lay, cs_der, cs_len,
                                         p7b_der, p7b_len, hap_digest) != 0) {
            rc = -9;
            goto cleanup;
        }
        hap_encode_econtent_52(hap_digest, econtent);
        if (cms_build_signed_data(econtent, sizeof(econtent),
                                  &app_cert, &sub_cert, 1U, app_priv, sig_time,
                                  &appsig_der, &appsig_len) != 0) {
            rc = -10;
            goto cleanup;
        }
        if (hap_write_signed_ex(signed_out_path, data, &lay,
                                cs_der, cs_len, p7b_der, p7b_len,
                                appsig_der, appsig_len) != 0) {
            rc = -11;
            goto cleanup;
        }
    }

cleanup:
    free(p7b_json);
    free(p7b_der);
    free(cs_der);
    free(appsig_der);
    x509_cert_info_free(&sub_cert);
    x509_cert_info_free(&app_cert);
    x509_cert_info_free(&prof_cert);
    free(data);
    if (rc != 0) {
        set_err(err_buf, err_cap, "v3.2 sovereign signing failed");
    }
    return rc;
}

static int run_subproc_cmd(const pkg_direct_cfg_t *cfg, const char *const argv[]) {
    if (cfg && cfg->exec_hook) {
        return cfg->exec_hook(argv, cfg->exec_user);
    }
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -2;
    }
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -3;
}

int pkg_direct_install_file(const pkg_direct_cfg_t *cfg, const char *pkg_path,
                            pkg_direct_result_t *out_res,
                            char *err_buf, size_t err_cap) {
    if (!cfg || !pkg_path || !out_res) return -1;
    memset(out_res, 0, sizeof(*out_res));

    const char *cert_dir = (cfg->cert_dir && cfg->cert_dir[0])
                               ? cfg->cert_dir
                               : "/data/service/el1/public/dijun_hap_installd/certs";
    const char *work_root = (cfg->work_root && cfg->work_root[0])
                                ? cfg->work_root
                                : "/data/service/el1/public/dijun_pkg_stage";

    pkg_direct_info_t info;
    if (pkg_direct_inspect(pkg_path, cert_dir, &info, err_buf, err_cap) != 0) {
        return -2;
    }
    out_res->kind = info.kind;
    snprintf(out_res->bundle_or_pkg, sizeof(out_res->bundle_or_pkg), "%s", info.bundle_or_pkg);

    if (mkdir_p_mode(work_root, 0755) != 0) {
        set_err(err_buf, err_cap, "cannot create staging directory");
        return -3;
    }

    /* Route 1: Commercial signed .hap -> direct bm install without re-signing */
    if (info.kind == PKG_KIND_HMOS_COMMERCIAL_HAP) {
        const char *argv[] = { "/system/bin/bm", "install", "-r", "-p", pkg_path, "-u", "100", NULL };
        if (run_subproc_cmd(cfg, argv) != 0) {
            set_err(err_buf, err_cap, "bm install commercial HAP failed");
            return -10;
        }
        out_res->bm_invocations = 1U;
        snprintf(out_res->staged_output_path, sizeof(out_res->staged_output_path), "%s", pkg_path);
        return 0;
    }

    /* Route 2 & 3: Open-source / unsigned / unaligned .hap or .hsp */
    if (info.kind == PKG_KIND_HMOS_SIDELOAD_HAP || info.kind == PKG_KIND_HMOS_SIDELOAD_HSP) {
        const char *ext = (info.kind == PKG_KIND_HMOS_SIDELOAD_HSP) ? "hsp" : "hap";
        char aligned_p[384], signed_p[384];
        snprintf(aligned_p, sizeof(aligned_p), "%s/aligned_single.%s", work_root, ext);
        snprintf(signed_p,  sizeof(signed_p),  "%s/signed_single.%s", work_root, ext);

        uint32_t realigned = 0U;
        if (pkg_direct_repack_align_4k(pkg_path, aligned_p, &realigned, err_buf, err_cap) != 0) {
            return -11;
        }
        if (pkg_direct_sign_hmos_module(aligned_p, signed_p, cert_dir, info.bundle_or_pkg,
                                        cfg->signing_time_utc, err_buf, err_cap) != 0) {
            (void)unlink(aligned_p);
            return -12;
        }
        (void)unlink(aligned_p);
        out_res->realigned_entries = realigned;
        out_res->signed_modules = 1U;
        snprintf(out_res->staged_output_path, sizeof(out_res->staged_output_path), "%s", signed_p);

        if (info.kind == PKG_KIND_HMOS_SIDELOAD_HSP) {
            const char *argv[] = { "/system/bin/bm", "install", "-r", "-s", signed_p, "-u", "100", NULL };
            if (run_subproc_cmd(cfg, argv) != 0) {
                set_err(err_buf, err_cap, "bm install -s HSP failed");
                return -13;
            }
        } else {
            const char *argv[] = { "/system/bin/bm", "install", "-r", "-p", signed_p, "-u", "100", NULL };
            if (run_subproc_cmd(cfg, argv) != 0) {
                set_err(err_buf, err_cap, "bm install signed HAP failed");
                return -14;
            }
        }
        out_res->bm_invocations = 1U;
        return 0;
    }

    /* Route 4: Multi-module .app archive (.hsp shared modules + .hap entry/feature modules) */
    if (info.kind == PKG_KIND_HMOS_MULTI_APP) {
        uint8_t *adata = NULL;
        size_t alen = 0U;
        if (read_file_alloc(pkg_path, &adata, &alen) != 0) return -20;
        hap_layout_t lay;
        if (hap_parse_layout(adata, alen, &lay) != 0) { free(adata); return -21; }
        zip_cd_item_t *items = NULL;
        size_t item_cnt = 0U;
        if (parse_cd_items(adata, alen, &lay, &items, &item_cnt, err_buf, err_cap) != 0) {
            free(adata);
            return -22;
        }

        char bundle_dir[384], hsp_dir[384];
        snprintf(bundle_dir, sizeof(bundle_dir), "%s/app_haps", work_root);
        snprintf(hsp_dir, sizeof(hsp_dir), "%s/app_hsps", work_root);
        (void)mkdir_p_mode(bundle_dir, 0755);
        (void)mkdir_p_mode(hsp_dir, 0755);

        uint32_t mod_idx = 0U;
        for (size_t i = 0U; i < item_cnt; ++i) {
            int is_hap = has_suffix_icase(items[i].name, ".hap");
            int is_hsp = has_suffix_icase(items[i].name, ".hsp");
            if (!is_hap && !is_hsp) continue;

            uint8_t *child_buf = NULL;
            size_t child_len = 0U;
            if (hap_extract_entry(adata, &lay, items[i].name, PKG_MAX_SINGLE_ENTRY, &child_buf, &child_len) != 0) {
                free(items); free(adata);
                set_err(err_buf, err_cap, "failed extracting child module from .app");
                return -23;
            }

            char raw_p[416], aln_p[416], sig_p[416];
            const char *ext = is_hsp ? "hsp" : "hap";
            snprintf(raw_p, sizeof(raw_p), "%s/raw_%u.%s", work_root, mod_idx, ext);
            snprintf(aln_p, sizeof(aln_p), "%s/aln_%u.%s", work_root, mod_idx, ext);
            snprintf(sig_p, sizeof(sig_p), "%s/mod_%u.%s", is_hsp ? hsp_dir : bundle_dir, mod_idx, ext);
            (void)write_file_atomic_bytes(raw_p, child_buf, child_len);
            free(child_buf);

            uint32_t realn = 0U;
            int r1 = pkg_direct_repack_align_4k(raw_p, aln_p, &realn, err_buf, err_cap);
            (void)unlink(raw_p);
            if (r1 != 0) { free(items); free(adata); return -24; }

            int r2 = pkg_direct_sign_hmos_module(aln_p, sig_p, cert_dir, info.bundle_or_pkg,
                                                 cfg->signing_time_utc, err_buf, err_cap);
            (void)unlink(aln_p);
            if (r2 != 0) { free(items); free(adata); return -25; }

            out_res->realigned_entries += realn;
            out_res->signed_modules++;
            if (is_hsp) {
                const char *hsp_argv[] = { "/system/bin/bm", "install", "-r", "-s", sig_p, "-u", "100", NULL };
                if (run_subproc_cmd(cfg, hsp_argv) != 0) {
                    free(items); free(adata);
                    set_err(err_buf, err_cap, "bm install -s child HSP failed");
                    return -26;
                }
                out_res->bm_invocations++;
            }
            mod_idx++;
        }
        free(items);
        free(adata);

        if (info.child_hap_count > 0U) {
            const char *hap_argv[] = { "/system/bin/bm", "install", "-r", "-p", bundle_dir, "-u", "100", NULL };
            if (run_subproc_cmd(cfg, hap_argv) != 0) {
                set_err(err_buf, err_cap, "bm install multi-HAP directory failed");
                return -27;
            }
            out_res->bm_invocations++;
        }
        snprintf(out_res->staged_output_path, sizeof(out_res->staged_output_path), "%s", bundle_dir);
        return 0;
    }

    /* Route 5: Android .apk -> wake frozen Android 17 container + pm install + SA 66816 desktop sync */
    if (info.kind == PKG_KIND_ANDROID_APK) {
        const char *frz_p = (cfg->anco_freezer_path && cfg->anco_freezer_path[0])
                                ? cfg->anco_freezer_path
                                : "/sys/fs/cgroup/freezer/anco/cgroup.freeze";
        int ffd = open(frz_p, O_RDWR | O_CLOEXEC);
        if (ffd >= 0) {
            char fbuf[8] = {0};
            if (read(ffd, fbuf, sizeof(fbuf) - 1U) > 0 && fbuf[0] == '1') {
                (void)lseek(ffd, 0, SEEK_SET);
                if (write(ffd, "0\n", 2U) == 2) {
                    out_res->anco_unfrozen = 1U;
                }
            }
            close(ffd);
        }

        uint8_t *apk_bytes = NULL;
        size_t apk_len = 0U;
        if (read_file_alloc(pkg_path, &apk_bytes, &apk_len) != 0) return -30;
        char staged_apk[384];
        snprintf(staged_apk, sizeof(staged_apk), "%s/%s.apk", work_root, info.bundle_or_pkg);
        if (write_file_atomic_bytes(staged_apk, apk_bytes, apk_len) != 0) {
            free(apk_bytes);
            return -31;
        }
        free(apk_bytes);
        snprintf(out_res->staged_output_path, sizeof(out_res->staged_output_path), "%s", staged_apk);

        const char *pm_argv[] = {
            "/vendor/bin/dijun_anco_ns_init", "--exec-pm-install", staged_apk, NULL
        };
        if (run_subproc_cmd(cfg, pm_argv) != 0) {
            set_err(err_buf, err_cap, "Android 17 container pm install failed");
            return -32;
        }
        out_res->pm_invocations = 1U;

        const char *sync_dir = (cfg->sa66816_sync_dir && cfg->sa66816_sync_dir[0])
                                   ? cfg->sa66816_sync_dir
                                   : "/data/service/el1/public/bms_broker/anco_sync_66816";
        if (mkdir_p_mode(sync_dir, 0755) == 0) {
            char rec_p[384], rec_json[512];
            snprintf(rec_p, sizeof(rec_p), "%s/%s.json", sync_dir, info.bundle_or_pkg);
            int rlen = snprintf(rec_json, sizeof(rec_json),
                                "{\"saId\":66816,\"operation\":\"SyncAncoNewData\","
                                "\"packageName\":\"%s\",\"userId\":100,\"createDesktopIcon\":true}\n",
                                info.bundle_or_pkg);
            if (rlen > 0 && write_file_atomic_bytes(rec_p, (const uint8_t *)rec_json, (size_t)rlen) == 0) {
                out_res->sa66816_synced = 1U;
                snprintf(out_res->sa66816_record_path, sizeof(out_res->sa66816_record_path), "%s", rec_p);
            }
        }
        return 0;
    }

    set_err(err_buf, err_cap, "unsupported package kind");
    return -40;
}

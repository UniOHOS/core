/* SPDX-License-Identifier: Apache-2.0 */
#include "codesign_block.h"
#include "cms_pkcs7.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p) {
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static void wr_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void wr_le64(uint8_t *p, uint64_t v) {
    wr_le32(p, (uint32_t)(v & 0xffffffffULL));
    wr_le32(p + 4, (uint32_t)((v >> 32) & 0xffffffffULL));
}

static size_t align4(size_t v) {
    return (v + 3U) & ~3U;
}

static int hash_merkle_level(const uint8_t *in, size_t in_len,
                             uint8_t **out_hashes, size_t *out_count) {
    size_t nblocks = (in_len + 4095U) / 4096U;
    uint8_t *res = (uint8_t *)malloc(nblocks * 32U);
    if (!res) return -1;

    uint8_t page[4096];
    for (size_t i = 0; i < nblocks; ++i) {
        size_t off = i * 4096U;
        size_t rem = in_len - off;
        if (rem >= 4096U) {
            sha256_oneshot(in + off, 4096U, res + i * 32U);
        } else {
            memcpy(page, in + off, rem);
            memset(page + rem, 0, 4096U - rem);
            sha256_oneshot(page, 4096U, res + i * 32U);
        }
    }
    *out_hashes = res;
    *out_count = nblocks;
    return 0;
}

int fsverity_compute_formatted_digest(const uint8_t *data, size_t data_len,
                                      uint8_t formatted_out[44]) {
    if (!formatted_out || (!data && data_len > 0)) return -1;

    uint8_t root_hash[32];
    memset(root_hash, 0, sizeof(root_hash));

    if (data_len > 0) {
        uint8_t *cur = NULL;
        size_t count = 0;
        if (hash_merkle_level(data, data_len, &cur, &count) != 0) return -1;
        while (count > 1U) {
            uint8_t *next = NULL;
            size_t next_count = 0;
            if (hash_merkle_level(cur, count * 32U, &next, &next_count) != 0) {
                free(cur);
                return -1;
            }
            free(cur);
            cur = next;
            count = next_count;
        }
        memcpy(root_hash, cur, 32U);
        free(cur);
    }

    uint8_t desc[256];
    memset(desc, 0, sizeof(desc));
    desc[0] = 1U;  /* version = 1 */
    desc[1] = 1U;  /* hash_algorithm = FS_VERITY_HASH_ALG_SHA256 */
    desc[2] = 12U; /* log_blocksize = 12 (4096B) */
    desc[3] = 0U;  /* salt_size = 0 */
    wr_le64(desc + 8, (uint64_t)data_len);
    memcpy(desc + 16, root_hash, 32U);

    uint8_t desc_digest[32];
    sha256_oneshot(desc, sizeof(desc), desc_digest);

    memcpy(formatted_out, "FSVerity", 8U);
    wr_le16(formatted_out + 8, 1U);   /* SHA-256 */
    wr_le16(formatted_out + 10, 32U); /* digest_size */
    memcpy(formatted_out + 12, desc_digest, 32U);
    return 0;
}

typedef struct {
    char *name;
    size_t name_len;
    uint64_t data_size;
    uint8_t *sig_der;
    size_t sig_len;
} native_lib_sig_t;

static void free_native_libs(native_lib_sig_t *libs, size_t n) {
    if (!libs) return;
    for (size_t i = 0; i < n; ++i) {
        free(libs[i].name);
        free(libs[i].sig_der);
    }
    free(libs);
}

static int is_native_lib_entry(const char *name, size_t len) {
    if (len < 9U) return 0; /* "libs/a.so" */
    if (memcmp(name, "libs/", 5U) != 0) return 0;
    if (memcmp(name + len - 3U, ".so", 3U) != 0) return 0;
    return 1;
}

/* Write a packed 60-byte SignInfo header + signature + 4B alignment padding */
static size_t write_sign_info(uint8_t *dst, uint64_t data_size,
                              const uint8_t *sig_der, size_t sig_len) {
    size_t padded_sig = align4(sig_len);
    size_t total = 60U + padded_sig;
    memset(dst, 0, total);
    wr_le32(dst + 0, 0U);                 /* saltSize = 0 */
    wr_le32(dst + 4, (uint32_t)sig_len);  /* sigSize */
    wr_le32(dst + 8, 0U);                 /* flags = 0 (no inline merkle ext) */
    wr_le64(dst + 12, data_size);         /* dataSize */
    /* +20..+51: salt[32] = 0 */
    wr_le32(dst + 52, 0U);                /* extensionNum = 0 */
    wr_le32(dst + 56, (uint32_t)total);   /* extensionOffset = 60 + align4(sigLen) */
    if (sig_len > 0) memcpy(dst + 60, sig_der, sig_len);
    return total;
}

static int collect_zip_native_libs(const uint8_t *data, const hap_layout_t *lay,
                                   char ***names_out, size_t *count_out) {
    *names_out = NULL;
    *count_out = 0;
    size_t pos = lay->cd_off;
    size_t end = lay->cd_off + lay->cd_size;

    char **names = NULL;
    size_t cnt = 0, cap = 0;

    while (pos + 46U <= end) {
        const uint8_t *cd = data + pos;
        if (rd_le32(cd) != 0x02014b50U) {
            for (size_t i = 0; i < cnt; ++i) free(names[i]);
            free(names);
            return -1;
        }
        uint16_t fn_len = rd_le16(cd + 28);
        uint16_t ex_len = rd_le16(cd + 30);
        uint16_t cm_len = rd_le16(cd + 32);
        size_t next = pos + 46U + (size_t)fn_len + (size_t)ex_len + (size_t)cm_len;
        if (next > end) {
            for (size_t i = 0; i < cnt; ++i) free(names[i]);
            free(names);
            return -1;
        }
        const char *fn = (const char *)(cd + 46U);
        if (is_native_lib_entry(fn, fn_len)) {
            if (cnt >= CSB_MAX_NATIVE_LIBS) {
                for (size_t i = 0; i < cnt; ++i) free(names[i]);
                free(names);
                return -1;
            }
            if (cnt == cap) {
                size_t ncap = cap ? cap * 2U : 16U;
                char **nn = (char **)realloc(names, ncap * sizeof(char *));
                if (!nn) {
                    for (size_t i = 0; i < cnt; ++i) free(names[i]);
                    free(names);
                    return -1;
                }
                names = nn;
                cap = ncap;
            }
            char *dup = (char *)malloc((size_t)fn_len + 1U);
            if (!dup) {
                for (size_t i = 0; i < cnt; ++i) free(names[i]);
                free(names);
                return -1;
            }
            memcpy(dup, fn, fn_len);
            dup[fn_len] = '\0';
            names[cnt++] = dup;
        }
        pos = next;
    }

    *names_out = names;
    *count_out = cnt;
    return 0;
}

int codesign_build_block(const uint8_t *orig_data, const hap_layout_t *lay,
                         uint32_t csb_file_off_hint,
                         const x509_cert_info_t *app_cert,
                         const x509_cert_info_t *sub_cert,
                         const uint8_t app_priv[32],
                         const char *signing_time_utc13,
                         uint8_t **block_out, size_t *block_len_out,
                         size_t *native_lib_count_out) {
    if (!orig_data || !lay || !app_cert || !sub_cert || !app_priv ||
        !signing_time_utc13 || !block_out || !block_len_out) {
        return -1;
    }
    *block_out = NULL;
    *block_len_out = 0;
    if (native_lib_count_out) *native_lib_count_out = 0;

    /* 1. Sign HAP itself (data = [0 .. lay->sb_start)) */
    uint8_t hap_fsv[44];
    if (fsverity_compute_formatted_digest(orig_data, lay->sb_start, hap_fsv) != 0) {
        return -1;
    }
    uint8_t *hap_sig = NULL;
    size_t hap_sig_len = 0;
    if (cms_build_detached_signed_data(hap_fsv, sizeof(hap_fsv),
                                       app_cert, sub_cert, 1U, app_priv, signing_time_utc13,
                                       &hap_sig, &hap_sig_len) != 0) {
        return -1;
    }

    /* 2. Enumerate & sign all native .so files under libs/ */
    char **lib_names = NULL;
    size_t nlibs = 0;
    if (collect_zip_native_libs(orig_data, lay, &lib_names, &nlibs) != 0) {
        free(hap_sig);
        return -1;
    }

    native_lib_sig_t *libs = NULL;
    if (nlibs > 0) {
        libs = (native_lib_sig_t *)calloc(nlibs, sizeof(native_lib_sig_t));
        if (!libs) {
            for (size_t i = 0; i < nlibs; ++i) free(lib_names[i]);
            free(lib_names);
            free(hap_sig);
            return -1;
        }
        for (size_t i = 0; i < nlibs; ++i) {
            libs[i].name = lib_names[i];
            libs[i].name_len = strlen(lib_names[i]);
            lib_names[i] = NULL;

            uint8_t *so_buf = NULL;
            size_t so_len = 0;
            if (hap_extract_entry(orig_data, lay, libs[i].name,
                                  256U * 1024U * 1024U, &so_buf, &so_len) != 0) {
                for (size_t j = i + 1; j < nlibs; ++j) free(lib_names[j]);
                free(lib_names);
                free_native_libs(libs, nlibs);
                free(hap_sig);
                return -1;
            }
            uint8_t so_fsv[44];
            int drc = fsverity_compute_formatted_digest(so_buf, so_len, so_fsv);
            free(so_buf);
            if (drc != 0 ||
                cms_build_detached_signed_data(so_fsv, sizeof(so_fsv),
                                               app_cert, sub_cert, 1U, app_priv,
                                               signing_time_utc13,
                                               &libs[i].sig_der, &libs[i].sig_len) != 0) {
                for (size_t j = i + 1; j < nlibs; ++j) free(lib_names[j]);
                free(lib_names);
                free_native_libs(libs, nlibs);
                free(hap_sig);
                return -1;
            }
            libs[i].data_size = (uint64_t)so_len;
        }
    }
    free(lib_names);

    /* 3. Compute exact segment sizes and offsets */
    const size_t csb_hdr_size = 32U + 3U * 12U; /* 68 bytes (4B aligned) */
    const size_t seg0_off = csb_hdr_size;
    const size_t seg0_size = 64U;

    const size_t seg1_off = seg0_off + seg0_size;
    const size_t seg1_size = 4U + 60U + align4(hap_sig_len);

    const size_t seg2_off = seg1_off + seg1_size;
    size_t seg2_names_off = 12U + nlibs * 16U;
    size_t seg2_names_bytes = 0;
    for (size_t i = 0; i < nlibs; ++i) seg2_names_bytes += libs[i].name_len;
    size_t seg2_si_base = align4(seg2_names_off + seg2_names_bytes);
    size_t seg2_si_bytes = 0;
    for (size_t i = 0; i < nlibs; ++i) seg2_si_bytes += 60U + align4(libs[i].sig_len);
    const size_t seg2_size = (nlibs == 0) ? 12U : (seg2_si_base + seg2_si_bytes);

    const size_t csb_total = seg2_off + seg2_size;
    const size_t tlv_total = 12U + csb_total;

    uint8_t *buf = (uint8_t *)calloc(1U, tlv_total);
    if (!buf) {
        free_native_libs(libs, nlibs);
        free(hap_sig);
        return -1;
    }

    /* Outer 12B PropertyBlobHeader */
    wr_le32(buf + 0, CSB_TLV_TYPE_CODESIGN);
    wr_le32(buf + 4, (uint32_t)csb_total);
    wr_le32(buf + 8, csb_file_off_hint);

    uint8_t *csb = buf + 12U;

    /* CodeSignBlockHeader (32B) */
    wr_le64(csb + 0, CSB_HEADER_MAGIC);
    wr_le32(csb + 8, CSB_VERSION_1);
    wr_le32(csb + 12, (uint32_t)csb_total);
    wr_le32(csb + 16, 3U); /* segmentNum = 3 */
    wr_le32(csb + 20, (nlibs > 0) ? CSB_FLAG_NATIVE_LIB : 0U);
    wr_le64(csb + 24, 0ULL);

    /* 3 SegmentHeaders (36B) */
    wr_le32(csb + 32, CSB_SEG_FSVERITY);
    wr_le32(csb + 36, (uint32_t)seg0_off);
    wr_le32(csb + 40, (uint32_t)seg0_size);

    wr_le32(csb + 44, CSB_SEG_HAP_INFO);
    wr_le32(csb + 48, (uint32_t)seg1_off);
    wr_le32(csb + 52, (uint32_t)seg1_size);

    wr_le32(csb + 56, CSB_SEG_NATIVE_LIB);
    wr_le32(csb + 60, (uint32_t)seg2_off);
    wr_le32(csb + 64, (uint32_t)seg2_size);

    /* Segment 0: FsVerityInfoSegment (64B) */
    uint8_t *s0 = csb + seg0_off;
    wr_le32(s0 + 0, CSB_FSVERITY_MAGIC);
    s0[4] = 1U;  /* version = 1 */
    s0[5] = 1U;  /* hashAlgorithm = SHA-256 */
    s0[6] = 12U; /* log2BlockSize = 12 (4096) */

    /* Segment 1: HapInfoSegment */
    uint8_t *s1 = csb + seg1_off;
    wr_le32(s1 + 0, CSB_HAP_INFO_MAGIC);
    (void)write_sign_info(s1 + 4, (uint64_t)lay->sb_start, hap_sig, hap_sig_len);

    /* Segment 2: NativeLibInfoSegment */
    uint8_t *s2 = csb + seg2_off;
    wr_le32(s2 + 0, CSB_NATIVE_LIB_MAGIC);
    wr_le32(s2 + 4, (uint32_t)seg2_size);
    wr_le32(s2 + 8, (uint32_t)nlibs);

    size_t cur_fn = seg2_names_off;
    size_t cur_si = seg2_si_base;
    for (size_t i = 0; i < nlibs; ++i) {
        size_t si_sz = 60U + align4(libs[i].sig_len);
        uint8_t *ent = s2 + 12U + i * 16U;
        wr_le32(ent + 0, (uint32_t)cur_fn);
        wr_le32(ent + 4, (uint32_t)libs[i].name_len);
        wr_le32(ent + 8, (uint32_t)cur_si);
        wr_le32(ent + 12, (uint32_t)si_sz);

        memcpy(s2 + cur_fn, libs[i].name, libs[i].name_len);
        (void)write_sign_info(s2 + cur_si, libs[i].data_size,
                              libs[i].sig_der, libs[i].sig_len);
        cur_fn += libs[i].name_len;
        cur_si += si_sz;
    }

    free_native_libs(libs, nlibs);
    free(hap_sig);

    *block_out = buf;
    *block_len_out = tlv_total;
    if (native_lib_count_out) *native_lib_count_out = nlibs;
    return 0;
}

int codesign_verify_block(const uint8_t *hap_data, const hap_layout_t *lay,
                          const uint8_t *blk, size_t blk_len,
                          int verify_crypto,
                          const x509_cert_info_t *trusted_root,
                          size_t *native_lib_count_out) {
    if (!hap_data || !lay || !blk || blk_len < 13U) return -1;

    /* 1. Locate outer TLV 0x30000001 (mirrors CodeSignBlock::GetCodeSignBlockBuffer) */
    const uint8_t *csb = NULL;
    uint32_t csb_len = 0;
    size_t pos = 0;
    while (pos + 12U <= blk_len) {
        uint32_t t = rd_le32(blk + pos);
        uint32_t l = rd_le32(blk + pos + 4);
        if (l > blk_len - (pos + 12U)) return -2;
        if (t == CSB_TLV_TYPE_CODESIGN) {
            if (l == 0) return -3;
            csb = blk + pos + 12U;
            csb_len = l;
            break;
        }
        pos += 12U + (size_t)l;
    }
    if (!csb || csb_len < 68U) return -4;

    /* 2. CodeSignBlockHeader (mirrors ParseCodeSignBlockBaseInfo) */
    if (rd_le64(csb + 0) != CSB_HEADER_MAGIC) return -5;
    if (rd_le32(csb + 8) != CSB_VERSION_1) return -6;
    if (rd_le32(csb + 12) != csb_len) return -7;
    uint32_t seg_num = rd_le32(csb + 16);
    if (seg_num != 3U) return -8;
    uint32_t csb_flags = rd_le32(csb + 20);

    /* Seg 0: FsVerityInfoSegment */
    if (rd_le32(csb + 32) != CSB_SEG_FSVERITY) return -9;
    uint32_t s0_off = rd_le32(csb + 36);
    if (s0_off >= csb_len || csb_len - s0_off < 9U) return -10;
    const uint8_t *s0 = csb + s0_off;
    if (rd_le32(s0 + 0) != CSB_FSVERITY_MAGIC) return -11;
    if (s0[4] != 1U || s0[5] != 1U || s0[6] != 12U) return -12;

    /* Seg 1: HapInfoSegment */
    if (rd_le32(csb + 44) != CSB_SEG_HAP_INFO) return -13;
    uint32_t s1_off = rd_le32(csb + 48);
    if (s1_off >= csb_len || csb_len - s1_off < 65U) return -14;
    const uint8_t *s1 = csb + s1_off;
    if (rd_le32(s1 + 0) != CSB_HAP_INFO_MAGIC) return -15;
    if ((csb_flags & CSB_FLAG_MERKLE_INLINED) != 0) {
        uint32_t ext_off = rd_le32(s1 + 60);
        if (ext_off >= csb_len) return -16;
    }

    const uint8_t *hap_si = s1 + 4;
    uint32_t hap_sig_sz = rd_le32(hap_si + 4);
    uint64_t hap_data_sz = rd_le64(hap_si + 12);
    if ((size_t)s1_off + 64U + (size_t)hap_sig_sz > (size_t)csb_len) return -17;
    if (verify_crypto) {
        if (hap_data_sz != (uint64_t)lay->sb_start) return -18;
        uint8_t hap_fsv[44];
        if (fsverity_compute_formatted_digest(hap_data, lay->sb_start, hap_fsv) != 0) return -19;
        if (cms_verify_detached_signed_data(hap_si + 60, hap_sig_sz,
                                            hap_fsv, sizeof(hap_fsv),
                                            trusted_root) != 0) {
            return -20;
        }
    }

    /* Seg 2: NativeLibInfoSegment */
    if (rd_le32(csb + 56) != CSB_SEG_NATIVE_LIB) return -21;
    uint32_t s2_off = rd_le32(csb + 60);
    if (s2_off >= csb_len || csb_len - s2_off < 12U) return -22;
    const uint8_t *s2 = csb + s2_off;
    if (rd_le32(s2 + 0) != CSB_NATIVE_LIB_MAGIC) return -23;
    uint32_t s2_seg_sz = rd_le32(s2 + 4);
    uint32_t sec_num = rd_le32(s2 + 8);
    if (s2_seg_sz < 12U || s2_seg_sz > csb_len - s2_off) return -24;
    if ((csb_flags & CSB_FLAG_NATIVE_LIB) != 0 && sec_num == 0U) return -25;
    if (12U + (size_t)sec_num * 16U > (size_t)s2_seg_sz) return -26;

    /* Enumerate ZIP native .so entries under libs/ to verify 100% coverage */
    char **zip_libs = NULL;
    size_t zip_nlibs = 0;
    if (collect_zip_native_libs(hap_data, lay, &zip_libs, &zip_nlibs) != 0) return -27;
    uint8_t *matched = zip_nlibs ? (uint8_t *)calloc(zip_nlibs, 1U) : NULL;
    if (zip_nlibs && !matched) {
        for (size_t i = 0; i < zip_nlibs; ++i) free(zip_libs[i]);
        free(zip_libs);
        return -28;
    }

    int rc = 0;
    for (uint32_t i = 0; i < sec_num; ++i) {
        const uint8_t *ent = s2 + 12U + (size_t)i * 16U;
        uint32_t fn_off = rd_le32(ent + 0);
        uint32_t fn_sz  = rd_le32(ent + 4);
        uint32_t si_off = rd_le32(ent + 8);
        uint32_t si_sz  = rd_le32(ent + 12);

        /* Mirrors ParseNativeLibSignInfo: fn_off < segSz && fn_sz < segSz - fn_off */
        if (fn_off >= s2_seg_sz || fn_sz >= s2_seg_sz - fn_off) { rc = -29; break; }
        /* Mirrors ParseNativeLibSignInfo: si_off < segSz && si_sz < segSz && si_off <= segSz - si_sz */
        if (si_off >= s2_seg_sz || si_sz < 60U || si_sz >= s2_seg_sz || si_off > s2_seg_sz - si_sz) {
            rc = -30;
            break;
        }
        const char *fn = (const char *)(s2 + fn_off);
        const uint8_t *si = s2 + si_off;
        uint32_t sig_sz = rd_le32(si + 4);
        if (60U + (size_t)sig_sz > (size_t)si_sz) { rc = -31; break; }

        for (size_t j = 0; j < zip_nlibs; ++j) {
            if (!matched[j] && strlen(zip_libs[j]) == (size_t)fn_sz &&
                memcmp(zip_libs[j], fn, fn_sz) == 0) {
                matched[j] = 1U;
                if (verify_crypto) {
                    uint8_t *so_buf = NULL;
                    size_t so_len = 0;
                    if (hap_extract_entry(hap_data, lay, zip_libs[j],
                                          256U * 1024U * 1024U, &so_buf, &so_len) != 0) {
                        rc = -32;
                        break;
                    }
                    if (rd_le64(si + 12) != (uint64_t)so_len) {
                        free(so_buf);
                        rc = -33;
                        break;
                    }
                    uint8_t so_fsv[44];
                    int drc = fsverity_compute_formatted_digest(so_buf, so_len, so_fsv);
                    free(so_buf);
                    if (drc != 0 ||
                        cms_verify_detached_signed_data(si + 60, sig_sz,
                                                        so_fsv, sizeof(so_fsv),
                                                        trusted_root) != 0) {
                        rc = -34;
                        break;
                    }
                }
                break;
            }
        }
        if (rc != 0) break;
    }

    if (rc == 0) {
        for (size_t j = 0; j < zip_nlibs; ++j) {
            if (!matched[j]) {
                rc = -35; /* ZIP native .so missing from NativeLibInfoSegment */
                break;
            }
        }
    }

    free(matched);
    for (size_t i = 0; i < zip_nlibs; ++i) free(zip_libs[i]);
    free(zip_libs);

    if (rc == 0 && native_lib_count_out) *native_lib_count_out = (size_t)sec_num;
    return rc;
}

/* SPDX-License-Identifier: Apache-2.0 */
#include "zip_inflate_hap.h"
#include "sha256_p256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p) {
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}

static void wr_le64(uint8_t *p, uint64_t v) {
    wr_le32(p, (uint32_t)(v & 0xffffffffU));
    wr_le32(p + 4, (uint32_t)(v >> 32));
}

/* ---------- Pure C11 RFC 1951 Inflate ---------- */

typedef struct {
    const uint8_t *src;
    size_t len;
    size_t byte_pos;
    uint32_t bit_buf;
    int bit_cnt;
} bit_reader_t;

static int br_ensure(bit_reader_t *br, int n) {
    while (br->bit_cnt < n) {
        if (br->byte_pos >= br->len) return -1;
        br->bit_buf |= ((uint32_t)br->src[br->byte_pos++]) << br->bit_cnt;
        br->bit_cnt += 8;
    }
    return 0;
}

static int br_read(bit_reader_t *br, int n, uint32_t *out) {
    if (n == 0) { *out = 0; return 0; }
    if (br_ensure(br, n) != 0) return -1;
    *out = br->bit_buf & ((1U << n) - 1U);
    br->bit_buf >>= n;
    br->bit_cnt -= n;
    return 0;
}

static void br_align(bit_reader_t *br) {
    int drop = br->bit_cnt & 7;
    br->bit_buf >>= drop;
    br->bit_cnt -= drop;
}

static int br_read_bytes(bit_reader_t *br, uint8_t *dst, size_t n) {
    br_align(br);
    while (n > 0 && br->bit_cnt >= 8) {
        *dst++ = (uint8_t)(br->bit_buf & 0xffU);
        br->bit_buf >>= 8;
        br->bit_cnt -= 8;
        n--;
    }
    if (n > 0) {
        if (br->byte_pos + n > br->len) return -1;
        memcpy(dst, br->src + br->byte_pos, n);
        br->byte_pos += n;
    }
    return 0;
}

#define HUFF_MAXBITS 15
#define HUFF_MAXSYMS 320

typedef struct {
    int count[HUFF_MAXBITS + 1];
    int symbol[HUFF_MAXSYMS];
    int max_sym;
} huff_tree_t;

static int huff_build(huff_tree_t *t, const int *lengths, int num_syms) {
    if (num_syms <= 0 || num_syms > HUFF_MAXSYMS) return -1;
    memset(t, 0, sizeof(*t));
    t->max_sym = num_syms;

    int offs[HUFF_MAXBITS + 1];
    for (int i = 0; i < num_syms; ++i) {
        if (lengths[i] < 0 || lengths[i] > HUFF_MAXBITS) return -1;
        t->count[lengths[i]]++;
    }
    if (t->count[0] == num_syms) return 0;

    int left = 1;
    for (int len = 1; len <= HUFF_MAXBITS; ++len) {
        left <<= 1;
        left -= t->count[len];
        if (left < 0) return -1;
    }

    offs[1] = 0;
    for (int len = 1; len < HUFF_MAXBITS; ++len) {
        offs[len + 1] = offs[len] + t->count[len];
    }
    for (int sym = 0; sym < num_syms; ++sym) {
        if (lengths[sym] != 0) {
            t->symbol[offs[lengths[sym]]++] = sym;
        }
    }
    return 0;
}

static int huff_decode(bit_reader_t *br, const huff_tree_t *t, int *sym_out) {
    int code = 0;
    int first = 0;
    int index = 0;
    for (int len = 1; len <= HUFF_MAXBITS; ++len) {
        uint32_t bit = 0;
        if (br_read(br, 1, &bit) != 0) return -1;
        code |= (int)bit;
        int count = t->count[len];
        if (code - count < first) {
            int pos = index + (code - first);
            if (pos < 0 || pos >= t->max_sym) return -1;
            *sym_out = t->symbol[pos];
            return 0;
        }
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

typedef struct {
    uint8_t *buf;
    size_t len;
    size_t cap;
    size_t max_cap;
} out_vec_t;

static int out_push(out_vec_t *v, uint8_t b) {
    if (v->len >= v->max_cap) return -1;
    if (v->len == v->cap) {
        size_t ncap = v->cap ? v->cap * 2U : 4096U;
        if (ncap > v->max_cap) ncap = v->max_cap;
        if (ncap <= v->len) return -1;
        uint8_t *nb = (uint8_t *)realloc(v->buf, ncap);
        if (!nb) return -1;
        v->buf = nb;
        v->cap = ncap;
    }
    v->buf[v->len++] = b;
    return 0;
}

static int inflate_huffman_block(bit_reader_t *br, const huff_tree_t *lt,
                                 const huff_tree_t *dt, out_vec_t *out) {
    static const int len_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const int len_extra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const int dist_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const int dist_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };

    for (;;) {
        int sym = 0;
        if (huff_decode(br, lt, &sym) != 0) return -1;
        if (sym < 256) {
            if (out_push(out, (uint8_t)sym) != 0) return -1;
        } else if (sym == 256) {
            return 0;
        } else {
            int lidx = sym - 257;
            if (lidx < 0 || lidx >= 29) return -1;
            uint32_t ex = 0;
            if (br_read(br, len_extra[lidx], &ex) != 0) return -1;
            size_t match_len = (size_t)len_base[lidx] + (size_t)ex;

            int dsym = 0;
            if (huff_decode(br, dt, &dsym) != 0) return -1;
            if (dsym < 0 || dsym >= 30) return -1;
            uint32_t dex = 0;
            if (br_read(br, dist_extra[dsym], &dex) != 0) return -1;
            size_t dist = (size_t)dist_base[dsym] + (size_t)dex;
            if (dist == 0 || dist > out->len) return -1;

            for (size_t k = 0; k < match_len; ++k) {
                uint8_t b = out->buf[out->len - dist];
                if (out_push(out, b) != 0) return -1;
            }
        }
    }
}

int rfc1951_inflate(const uint8_t *src, size_t src_len, size_t expected_or_max,
                    uint8_t **dst_out, size_t *dst_len_out) {
    if (!src && src_len > 0) return -1;
    bit_reader_t br = { src, src_len, 0, 0, 0 };
    out_vec_t out = { NULL, 0, 0, expected_or_max ? expected_or_max : (16U * 1024U * 1024U) };

    uint32_t bfinal = 0;
    do {
        uint32_t btype = 0;
        if (br_read(&br, 1, &bfinal) != 0 || br_read(&br, 2, &btype) != 0) {
            free(out.buf); return -1;
        }
        if (btype == 0U) {
            uint8_t hdr[4];
            if (br_read_bytes(&br, hdr, 4) != 0) { free(out.buf); return -1; }
            uint16_t len = rd_le16(hdr);
            uint16_t nlen = rd_le16(hdr + 2);
            if ((uint16_t)(len ^ 0xffffU) != nlen) { free(out.buf); return -1; }
            for (uint16_t i = 0; i < len; ++i) {
                uint8_t b = 0;
                if (br_read_bytes(&br, &b, 1) != 0 || out_push(&out, b) != 0) {
                    free(out.buf); return -1;
                }
            }
        } else if (btype == 1U) {
            int l_lens[288], d_lens[32];
            for (int i = 0; i <= 143; ++i) l_lens[i] = 8;
            for (int i = 144; i <= 255; ++i) l_lens[i] = 9;
            for (int i = 256; i <= 279; ++i) l_lens[i] = 7;
            for (int i = 280; i <= 287; ++i) l_lens[i] = 8;
            for (int i = 0; i < 32; ++i) d_lens[i] = 5;
            huff_tree_t lt, dt;
            if (huff_build(&lt, l_lens, 288) != 0 || huff_build(&dt, d_lens, 32) != 0 ||
                inflate_huffman_block(&br, &lt, &dt, &out) != 0) {
                free(out.buf); return -1;
            }
        } else if (btype == 2U) {
            static const int cl_order[19] = {
                16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
            };
            uint32_t hlit_r = 0, hdist_r = 0, hclen_r = 0;
            if (br_read(&br, 5, &hlit_r) != 0 ||
                br_read(&br, 5, &hdist_r) != 0 ||
                br_read(&br, 4, &hclen_r) != 0) {
                free(out.buf); return -1;
            }
            int hlit = 257 + (int)hlit_r;
            int hdist = 1 + (int)hdist_r;
            int hclen = 4 + (int)hclen_r;
            if (hlit > 286 || hdist > 30) { free(out.buf); return -1; }

            int cl_lens[19];
            memset(cl_lens, 0, sizeof(cl_lens));
            for (int i = 0; i < hclen; ++i) {
                uint32_t v = 0;
                if (br_read(&br, 3, &v) != 0) { free(out.buf); return -1; }
                cl_lens[cl_order[i]] = (int)v;
            }
            huff_tree_t ct;
            if (huff_build(&ct, cl_lens, 19) != 0) { free(out.buf); return -1; }

            int lens[320];
            memset(lens, 0, sizeof(lens));
            int total = hlit + hdist;
            int idx = 0;
            while (idx < total) {
                int sym = 0;
                if (huff_decode(&br, &ct, &sym) != 0) { free(out.buf); return -1; }
                if (sym < 16) {
                    lens[idx++] = sym;
                } else {
                    int rep = 0, fill = 0;
                    uint32_t ex = 0;
                    if (sym == 16) {
                        if (idx == 0 || br_read(&br, 2, &ex) != 0) { free(out.buf); return -1; }
                        fill = lens[idx - 1];
                        rep = 3 + (int)ex;
                    } else if (sym == 17) {
                        if (br_read(&br, 3, &ex) != 0) { free(out.buf); return -1; }
                        fill = 0;
                        rep = 3 + (int)ex;
                    } else if (sym == 18) {
                        if (br_read(&br, 7, &ex) != 0) { free(out.buf); return -1; }
                        fill = 0;
                        rep = 11 + (int)ex;
                    } else {
                        free(out.buf); return -1;
                    }
                    if (idx + rep > total) { free(out.buf); return -1; }
                    for (int r = 0; r < rep; ++r) lens[idx++] = fill;
                }
            }
            if (lens[256] == 0) { free(out.buf); return -1; }

            huff_tree_t lt, dt;
            if (huff_build(&lt, lens, hlit) != 0 ||
                huff_build(&dt, lens + hlit, hdist) != 0 ||
                inflate_huffman_block(&br, &lt, &dt, &out) != 0) {
                free(out.buf); return -1;
            }
        } else {
            free(out.buf); return -1;
        }
    } while (!bfinal);

    if (!out.buf) {
        out.buf = (uint8_t *)calloc(1, 1);
        if (!out.buf) return -1;
    }
    *dst_out = out.buf;
    *dst_len_out = out.len;
    return 0;
}

/* ---------- ZIP & HAP Signing Block Layout ---------- */

int hap_parse_layout(const uint8_t *data, size_t len, hap_layout_t *out) {
    if (!data || !out || len < 22U) return -1;
    memset(out, 0, sizeof(*out));
    out->file_size = len;

    size_t min_scan = (len > 65557U) ? (len - 65557U) : 0U;
    int found_eocd = 0;
    for (size_t pos = len - 22U; ; --pos) {
        if (data[pos] == 0x50U && data[pos + 1] == 0x4bU &&
            data[pos + 2] == 0x05U && data[pos + 3] == 0x06U) {
            uint16_t clen = rd_le16(data + pos + 20);
            if (pos + 22U + (size_t)clen == len) {
                out->eocd_off = pos;
                out->eocd_size = len - pos;
                found_eocd = 1;
                break;
            }
        }
        if (pos == min_scan) break;
    }
    if (!found_eocd) return -1;

    uint16_t disk_num = rd_le16(data + out->eocd_off + 4);
    uint16_t cd_disk  = rd_le16(data + out->eocd_off + 6);
    if (disk_num != 0 || cd_disk != 0) return -1;

    uint32_t cd_size = rd_le32(data + out->eocd_off + 12);
    uint32_t cd_off  = rd_le32(data + out->eocd_off + 16);
    if ((size_t)cd_off > out->eocd_off || (size_t)cd_size > out->eocd_off - (size_t)cd_off) {
        return -1;
    }
    out->cd_off = (size_t)cd_off;
    out->cd_size = (size_t)cd_size;
    out->sb_start = out->cd_off;

    static const uint8_t MAGIC[16] = { '<','h','a','p',' ','s','i','g','n',' ','b','l','o','c','k','>' };
    if (out->cd_off >= 32U) {
        const uint8_t *ftr = data + out->cd_off - 32U;
        if (memcmp(ftr + 12, MAGIC, 16) == 0) {
            uint32_t cnt = rd_le32(ftr);
            uint64_t total_sz = rd_le64(ftr + 4);
            uint32_t ver = rd_le32(ftr + 28);
            if ((ver == 2U || ver == 3U) && cnt <= HAP_MAX_SUBBLOCKS &&
                total_sz >= 32ULL + (uint64_t)cnt * 12ULL &&
                total_sz <= (uint64_t)out->cd_off) {
                size_t sb_start = out->cd_off - (size_t)total_sz;
                int valid = 1;
                for (uint32_t i = 0; i < cnt; ++i) {
                    const uint8_t *hd = data + sb_start + (size_t)i * 12U;
                    uint32_t stype = rd_le32(hd);
                    uint32_t slen  = rd_le32(hd + 4);
                    uint32_t soff  = rd_le32(hd + 8);
                    if (soff < cnt * 12U || (uint64_t)soff + (uint64_t)slen > total_sz - 32ULL) {
                        valid = 0;
                        break;
                    }
                    out->subs[i].type = stype;
                    out->subs[i].length = slen;
                    out->subs[i].offset = soff;
                }
                if (valid) {
                    out->has_sb = 1;
                    out->sb_start = sb_start;
                    out->sb_version = ver;
                    out->sub_count = cnt;
                }
            }
        }
    }
    return 0;
}

const hap_subblock_desc_t *hap_find_subblock(const hap_layout_t *lay, uint32_t type) {
    if (!lay || !lay->has_sb) return NULL;
    for (uint32_t i = 0; i < lay->sub_count; ++i) {
        if (lay->subs[i].type == type) return &lay->subs[i];
    }
    return NULL;
}

int hap_extract_entry(const uint8_t *data, const hap_layout_t *lay,
                      const char *entry_name, size_t max_uncomp,
                      uint8_t **out_buf, size_t *out_len) {
    if (!data || !lay || !entry_name || !out_buf || !out_len) return -1;
    size_t target_len = strlen(entry_name);
    size_t pos = lay->cd_off;
    size_t end = lay->cd_off + lay->cd_size;

    while (pos + 46U <= end) {
        const uint8_t *cd = data + pos;
        if (rd_le32(cd) != 0x02014b50U) return -1;
        uint16_t method = rd_le16(cd + 10);
        uint32_t comp_sz = rd_le32(cd + 20);
        uint32_t uncomp_sz = rd_le32(cd + 24);
        uint16_t fn_len = rd_le16(cd + 28);
        uint16_t ex_len = rd_le16(cd + 30);
        uint16_t cm_len = rd_le16(cd + 32);
        uint32_t loc_off = rd_le32(cd + 42);

        size_t next = pos + 46U + (size_t)fn_len + (size_t)ex_len + (size_t)cm_len;
        if (next > end) return -1;

        if ((size_t)fn_len == target_len && memcmp(cd + 46U, entry_name, target_len) == 0) {
            if ((size_t)loc_off + 30U > lay->sb_start) return -1;
            const uint8_t *lh = data + loc_off;
            if (rd_le32(lh) != 0x04034b50U) return -1;
            uint16_t lfn = rd_le16(lh + 26);
            uint16_t lex = rd_le16(lh + 28);
            size_t data_off = (size_t)loc_off + 30U + (size_t)lfn + (size_t)lex;
            if (data_off > lay->sb_start || (size_t)comp_sz > lay->sb_start - data_off) return -1;
            if ((size_t)uncomp_sz > max_uncomp) return -1;

            const uint8_t *comp = data + data_off;
            if (method == 0U) {
                if (comp_sz != uncomp_sz) return -1;
                uint8_t *buf = (uint8_t *)malloc((size_t)uncomp_sz + 1U);
                if (!buf) return -1;
                if (uncomp_sz > 0) memcpy(buf, comp, uncomp_sz);
                buf[uncomp_sz] = '\0';
                *out_buf = buf;
                *out_len = uncomp_sz;
                return 0;
            } else if (method == 8U) {
                uint8_t *inf = NULL;
                size_t inf_len = 0;
                if (rfc1951_inflate(comp, comp_sz, max_uncomp, &inf, &inf_len) != 0) return -1;
                if (uncomp_sz != 0 && inf_len != (size_t)uncomp_sz) {
                    free(inf);
                    return -1;
                }
                uint8_t *buf = (uint8_t *)realloc(inf, inf_len + 1U);
                if (!buf) { free(inf); return -1; }
                buf[inf_len] = '\0';
                *out_buf = buf;
                *out_len = inf_len;
                return 0;
            }
            return -1;
        }
        pos = next;
    }
    return -1;
}

static int append_segment_chunks(const uint8_t *seg, size_t seg_len,
                                 uint8_t **chunk_hashes, uint32_t *num_chunks, uint32_t *cap_chunks) {
    size_t off = 0;
    while (off < seg_len) {
        size_t remain = seg_len - off;
        size_t chunk_len = remain > 1048576U ? 1048576U : remain;
        if (*num_chunks == *cap_chunks) {
            uint32_t ncap = (*cap_chunks == 0U) ? 64U : (*cap_chunks * 2U);
            uint8_t *nb = (uint8_t *)realloc(*chunk_hashes, (size_t)ncap * 32U);
            if (!nb) return -1;
            *chunk_hashes = nb;
            *cap_chunks = ncap;
        }
        uint8_t hdr[5];
        hdr[0] = 0xa5U;
        wr_le32(hdr + 1, (uint32_t)chunk_len);
        sha256_ctx_t ctx;
        sha256_init(&ctx);
        sha256_update(&ctx, hdr, 5U);
        sha256_update(&ctx, seg + off, chunk_len);
        sha256_final(&ctx, *chunk_hashes + (size_t)(*num_chunks) * 32U);
        (*num_chunks)++;
        off += chunk_len;
    }
    return 0;
}

int hap_compute_merkle_sha256_ex(const uint8_t *data, const hap_layout_t *lay,
                                 const uint8_t *codesign_bytes, size_t codesign_len,
                                 const uint8_t *p7b_bytes, size_t p7b_len,
                                 uint8_t digest_out[32]) {
    if (!data || !lay || lay->eocd_size < 22U || lay->eocd_size > 65557U) return -1;

    uint8_t *mod_eocd = (uint8_t *)malloc(lay->eocd_size);
    if (!mod_eocd) return -1;
    memcpy(mod_eocd, data + lay->eocd_off, lay->eocd_size);
    wr_le32(mod_eocd + 16, (uint32_t)lay->sb_start);

    uint8_t *chunk_hashes = NULL;
    uint32_t num_chunks = 0, cap_chunks = 0;

    int rc = -1;
    if (append_segment_chunks(data, lay->sb_start, &chunk_hashes, &num_chunks, &cap_chunks) != 0 ||
        append_segment_chunks(data + lay->cd_off, lay->eocd_off - lay->cd_off,
                              &chunk_hashes, &num_chunks, &cap_chunks) != 0 ||
        append_segment_chunks(mod_eocd, lay->eocd_size, &chunk_hashes, &num_chunks, &cap_chunks) != 0) {
        goto done;
    }

    uint8_t top_hdr[5];
    top_hdr[0] = 0x5aU;
    wr_le32(top_hdr + 1, num_chunks);

    sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, top_hdr, 5U);
    if (num_chunks > 0) sha256_update(&ctx, chunk_hashes, (size_t)num_chunks * 32U);
    if (codesign_bytes && codesign_len > 0) sha256_update(&ctx, codesign_bytes, codesign_len);
    if (p7b_bytes && p7b_len > 0) sha256_update(&ctx, p7b_bytes, p7b_len);
    sha256_final(&ctx, digest_out);
    rc = 0;

done:
    free(chunk_hashes);
    free(mod_eocd);
    return rc;
}

int hap_compute_merkle_sha256(const uint8_t *data, const hap_layout_t *lay,
                              const uint8_t *p7b_bytes, size_t p7b_len,
                              uint8_t digest_out[32]) {
    return hap_compute_merkle_sha256_ex(data, lay, NULL, 0, p7b_bytes, p7b_len, digest_out);
}

void hap_encode_econtent_52(const uint8_t digest[32], uint8_t out[52]) {
    wr_le32(out + 0, 2U);      /* version = 2 */
    wr_le32(out + 4, 1U);      /* blockCount = 1 */
    wr_le32(out + 8, 40U);     /* size = 4 + 4 + 32 = 40 */
    wr_le32(out + 12, 0x0201U);/* signAlg = SHA256withECDSA */
    wr_le32(out + 16, 32U);    /* digest len */
    memcpy(out + 20, digest, 32U);
}

int hap_decode_econtent_52(const uint8_t *buf, size_t len, uint8_t digest_out[32]) {
    if (!buf || len != 52U) return -1;
    uint32_t ver = rd_le32(buf + 0);
    uint32_t cnt = rd_le32(buf + 4);
    uint32_t sz  = rd_le32(buf + 8);
    uint32_t alg = rd_le32(buf + 12);
    uint32_t dlen = rd_le32(buf + 16);
    if (ver != 2U || cnt != 1U || sz != 40U || dlen != 32U) return -1;
    (void)alg;
    memcpy(digest_out, buf + 20, 32U);
    return 0;
}

static int write_all(FILE *fp, const void *buf, size_t len) {
    if (len == 0) return 0;
    return fwrite(buf, 1, len, fp) == len ? 0 : -1;
}

int hap_write_signed_ex(const char *out_path,
                        const uint8_t *orig_data, const hap_layout_t *lay,
                        const uint8_t *codesign_der, size_t codesign_len,
                        const uint8_t *p7b_der, size_t p7b_len,
                        const uint8_t *appsig_der, size_t appsig_len) {
    if (!out_path || !orig_data || !lay || !p7b_der || !appsig_der) return -1;
    if (codesign_len > 0x10000000ULL || p7b_len > 0x10000000ULL || appsig_len > 0x10000000ULL) return -1;

    int has_cs = (codesign_der != NULL && codesign_len > 0);
    uint32_t sub_cnt = has_cs ? 3U : 2U;

    size_t tmp_len = strlen(out_path) + 32U;
    char *tmp_path = (char *)malloc(tmp_len);
    if (!tmp_path) return -1;
    snprintf(tmp_path, tmp_len, "%s.tmp_sign", out_path);

    FILE *fp = fopen(tmp_path, "wb");
    if (!fp) { free(tmp_path); return -1; }

    size_t hdr_bytes = (size_t)sub_cnt * 12U;
    uint64_t total_sb = (uint64_t)hdr_bytes + (has_cs ? (uint64_t)codesign_len : 0ULL) +
                        (uint64_t)p7b_len + (uint64_t)appsig_len + 32ULL;

    uint8_t sub_hdr[36];
    size_t cur_off = hdr_bytes;
    size_t idx = 0;
    if (has_cs) {
        wr_le32(sub_hdr + idx * 12U + 0, HAP_SUBBLOCK_CODESIGN);
        wr_le32(sub_hdr + idx * 12U + 4, (uint32_t)codesign_len);
        wr_le32(sub_hdr + idx * 12U + 8, (uint32_t)cur_off);
        cur_off += codesign_len;
        idx++;
    }
    wr_le32(sub_hdr + idx * 12U + 0, HAP_SUBBLOCK_PROFILE);
    wr_le32(sub_hdr + idx * 12U + 4, (uint32_t)p7b_len);
    wr_le32(sub_hdr + idx * 12U + 8, (uint32_t)cur_off);
    cur_off += p7b_len;
    idx++;

    wr_le32(sub_hdr + idx * 12U + 0, HAP_SUBBLOCK_APP_SIG);
    wr_le32(sub_hdr + idx * 12U + 4, (uint32_t)appsig_len);
    wr_le32(sub_hdr + idx * 12U + 8, (uint32_t)cur_off);

    uint8_t footer[32];
    wr_le32(footer + 0, sub_cnt);
    wr_le64(footer + 4, total_sb);
    memcpy(footer + 12, "<hap sign block>", 16);
    wr_le32(footer + 28, 3U);

    uint8_t *mod_eocd = (uint8_t *)malloc(lay->eocd_size);
    if (!mod_eocd) {
        fclose(fp); remove(tmp_path); free(tmp_path); return -1;
    }
    memcpy(mod_eocd, orig_data + lay->eocd_off, lay->eocd_size);
    wr_le32(mod_eocd + 16, (uint32_t)(lay->sb_start + (size_t)total_sb));

    int err = 0;
    if (write_all(fp, orig_data, lay->sb_start) != 0 ||
        write_all(fp, sub_hdr, hdr_bytes) != 0 ||
        (has_cs && write_all(fp, codesign_der, codesign_len) != 0) ||
        write_all(fp, p7b_der, p7b_len) != 0 ||
        write_all(fp, appsig_der, appsig_len) != 0 ||
        write_all(fp, footer, sizeof(footer)) != 0 ||
        write_all(fp, orig_data + lay->cd_off, lay->eocd_off - lay->cd_off) != 0 ||
        write_all(fp, mod_eocd, lay->eocd_size) != 0) {
        err = -1;
    }
    free(mod_eocd);
    if (fflush(fp) != 0) err = -1;
    if (fclose(fp) != 0) err = -1;

    if (err == 0 && rename(tmp_path, out_path) != 0) err = -1;
    if (err != 0) remove(tmp_path);
    free(tmp_path);
    return err;
}

int hap_write_signed(const char *out_path,
                     const uint8_t *orig_data, const hap_layout_t *lay,
                     const uint8_t *p7b_der, size_t p7b_len,
                     const uint8_t *appsig_der, size_t appsig_len) {
    return hap_write_signed_ex(out_path, orig_data, lay, NULL, 0,
                               p7b_der, p7b_len, appsig_der, appsig_len);
}

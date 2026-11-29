/* SPDX-License-Identifier: Apache-2.0
 * rsa4096_verify.c - Pure C11 zero-dependency RSA-4096 PKCS#1 v1.5 & PSS
 * (SHA-256 / MGF1-SHA256) signature verifier.
 * Zero external crypto libraries, zero heap allocations, zero abort/fchmod/emutls.
 */
#include "rsa4096_verify.h"
#include "sha256_hmac.h"

#include <string.h>

#define NLIMBS DIJUN_RSA4096_LIMBS

static uint32_t mont_n0_inv(uint32_t a) {
    uint32_t x = 1;
    for (int i = 0; i < 5; ++i) {
        x = x * (2U - a * x);
    }
    return 0U - x;
}

static int bn_gte(const uint32_t a[NLIMBS], const uint32_t b[NLIMBS]) {
    for (int i = NLIMBS - 1; i >= 0; --i) {
        if (a[i] > b[i]) return 1;
        if (a[i] < b[i]) return 0;
    }
    return 1;
}

static void bn_sub(uint32_t a[NLIMBS], const uint32_t b[NLIMBS]) {
    uint64_t borrow = 0;
    for (int i = 0; i < NLIMBS; ++i) {
        uint64_t diff = (uint64_t)a[i] - (uint64_t)b[i] - borrow;
        a[i] = (uint32_t)diff;
        borrow = (diff >> 63) & 1U;
    }
}

static void compute_rr(const uint32_t n[NLIMBS], uint32_t rr[NLIMBS]) {
    uint64_t borrow = 0;
    for (int i = 0; i < NLIMBS; ++i) {
        uint64_t diff = 0ULL - (uint64_t)n[i] - borrow;
        rr[i] = (uint32_t)diff;
        borrow = (diff >> 63) & 1U;
    }
    for (int bit = 0; bit < 4096; ++bit) {
        uint32_t carry = 0;
        for (int i = 0; i < NLIMBS; ++i) {
            uint32_t next_carry = rr[i] >> 31;
            rr[i] = (rr[i] << 1) | carry;
            carry = next_carry;
        }
        if (carry || bn_gte(rr, n)) {
            bn_sub(rr, n);
        }
    }
}

static void mont_mul(uint32_t out[NLIMBS],
                     const uint32_t a[NLIMBS],
                     const uint32_t b[NLIMBS],
                     const uint32_t n[NLIMBS],
                     uint32_t n0_inv) {
    uint32_t t[NLIMBS + 2];
    memset(t, 0, sizeof(t));

    for (int i = 0; i < NLIMBS; ++i) {
        uint64_t carry = 0;
        uint64_t ai = a[i];
        for (int j = 0; j < NLIMBS; ++j) {
            uint64_t prod = (uint64_t)t[j] + ai * (uint64_t)b[j] + carry;
            t[j] = (uint32_t)prod;
            carry = prod >> 32;
        }
        uint64_t sum = (uint64_t)t[NLIMBS] + carry;
        t[NLIMBS] = (uint32_t)sum;
        t[NLIMBS + 1] = (uint32_t)(sum >> 32);

        uint32_t m = t[0] * n0_inv;
        carry = ((uint64_t)t[0] + (uint64_t)m * (uint64_t)n[0]) >> 32;
        for (int j = 1; j < NLIMBS; ++j) {
            uint64_t prod = (uint64_t)t[j] + (uint64_t)m * (uint64_t)n[j] + carry;
            t[j - 1] = (uint32_t)prod;
            carry = prod >> 32;
        }
        sum = (uint64_t)t[NLIMBS] + carry;
        t[NLIMBS - 1] = (uint32_t)sum;
        t[NLIMBS] = t[NLIMBS + 1] + (uint32_t)(sum >> 32);
        t[NLIMBS + 1] = 0;
    }

    if (t[NLIMBS] != 0 || bn_gte(t, n)) {
        bn_sub(t, n);
    }
    memcpy(out, t, NLIMBS * sizeof(uint32_t));
}

static void be_bytes_to_limbs(const uint8_t in[DIJUN_RSA4096_BYTES], uint32_t out[NLIMBS]) {
    for (int i = 0; i < NLIMBS; ++i) {
        size_t off = (size_t)(NLIMBS - 1 - i) * 4U;
        out[i] = ((uint32_t)in[off] << 24) |
                 ((uint32_t)in[off + 1] << 16) |
                 ((uint32_t)in[off + 2] << 8) |
                 ((uint32_t)in[off + 3]);
    }
}

static void limbs_to_be_bytes(const uint32_t in[NLIMBS], uint8_t out[DIJUN_RSA4096_BYTES]) {
    for (int i = 0; i < NLIMBS; ++i) {
        size_t off = (size_t)(NLIMBS - 1 - i) * 4U;
        out[off]     = (uint8_t)(in[i] >> 24);
        out[off + 1] = (uint8_t)(in[i] >> 16);
        out[off + 2] = (uint8_t)(in[i] >> 8);
        out[off + 3] = (uint8_t)(in[i]);
    }
}

static int rsa4096_public_op(const dijun_rsa4096_pub_t *pub,
                             const uint8_t sig[DIJUN_RSA4096_BYTES],
                             uint8_t em[DIJUN_RSA4096_BYTES]) {
    uint32_t s[NLIMBS];
    be_bytes_to_limbs(sig, s);
    if (bn_gte(s, pub->n)) return -1;

    uint32_t base[NLIMBS], acc[NLIMBS], one[NLIMBS], tmp[NLIMBS];
    memset(one, 0, sizeof(one));
    one[0] = 1U;

    mont_mul(base, s, pub->rr, pub->n, pub->n0_inv);
    mont_mul(acc, one, pub->rr, pub->n, pub->n0_inv);

    uint32_t exp = pub->e;
    int top_bit = 31;
    while (top_bit > 0 && ((exp >> top_bit) & 1U) == 0) --top_bit;

    for (int bit = top_bit; bit >= 0; --bit) {
        mont_mul(tmp, acc, acc, pub->n, pub->n0_inv);
        memcpy(acc, tmp, sizeof(acc));
        if ((exp >> bit) & 1U) {
            mont_mul(tmp, acc, base, pub->n, pub->n0_inv);
            memcpy(acc, tmp, sizeof(acc));
        }
    }

    mont_mul(tmp, acc, one, pub->n, pub->n0_inv);
    limbs_to_be_bytes(tmp, em);
    return 0;
}

static int der_read_tlv(const uint8_t *buf, size_t len, size_t *pos,
                        uint8_t want_tag, const uint8_t **val, size_t *vlen) {
    if (*pos + 2 > len) return -1;
    uint8_t tag = buf[(*pos)++];
    if (tag != want_tag) return -1;
    uint8_t lb = buf[(*pos)++];
    size_t out_len = 0;
    if ((lb & 0x80U) == 0) {
        out_len = lb;
    } else {
        size_t nbytes = (size_t)(lb & 0x7FU);
        if (nbytes == 0 || nbytes > 4 || *pos + nbytes > len) return -1;
        for (size_t i = 0; i < nbytes; ++i) {
            out_len = (out_len << 8) | buf[(*pos)++];
        }
    }
    if (out_len > len - *pos) return -1;
    *val = buf + *pos;
    *vlen = out_len;
    *pos += out_len;
    return 0;
}

static int parse_pkcs1_pubkey(const uint8_t *seq, size_t seq_len, dijun_rsa4096_pub_t *out) {
    size_t pos = 0;
    const uint8_t *n_bytes = NULL, *e_bytes = NULL;
    size_t n_len = 0, e_len = 0;
    if (der_read_tlv(seq, seq_len, &pos, 0x02, &n_bytes, &n_len) != 0) return -1;
    if (der_read_tlv(seq, seq_len, &pos, 0x02, &e_bytes, &e_len) != 0) return -1;
    if (pos != seq_len) return -1;

    if (n_len == DIJUN_RSA4096_BYTES + 1U && n_bytes[0] == 0x00) {
        n_bytes++;
        n_len--;
    }
    if (n_len != DIJUN_RSA4096_BYTES) return -2;
    if ((n_bytes[0] & 0x80U) == 0) return -3;
    if ((n_bytes[n_len - 1U] & 1U) == 0) return -4;

    while (e_len > 1U && e_bytes[0] == 0x00) {
        e_bytes++;
        e_len--;
    }
    if (e_len == 0 || e_len > 4U) return -5;
    uint32_t e = 0;
    for (size_t i = 0; i < e_len; ++i) e = (e << 8) | e_bytes[i];
    if (e < 3U || (e & 1U) == 0) return -6;

    memset(out, 0, sizeof(*out));
    be_bytes_to_limbs(n_bytes, out->n);
    out->e = e;
    out->n0_inv = mont_n0_inv(out->n[0]);
    compute_rr(out->n, out->rr);
    return 0;
}

int dijun_rsa4096_parse_pub_der(const uint8_t *der, size_t der_len,
                                dijun_rsa4096_pub_t *out) {
    if (!der || der_len < 64U || !out) return -1;
    size_t pos = 0;
    const uint8_t *outer = NULL;
    size_t outer_len = 0;
    if (der_read_tlv(der, der_len, &pos, 0x30, &outer, &outer_len) != 0) return -1;
    if (pos != der_len || outer_len < 16U) return -1;

    if (outer[0] == 0x02) {
        return parse_pkcs1_pubkey(outer, outer_len, out);
    }

    static const uint8_t kRsaOid[] = {
        0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01
    };
    size_t spos = 0;
    const uint8_t *alg = NULL, *bitstr = NULL;
    size_t alg_len = 0, bitstr_len = 0;
    if (der_read_tlv(outer, outer_len, &spos, 0x30, &alg, &alg_len) != 0) return -2;
    if (der_read_tlv(outer, outer_len, &spos, 0x03, &bitstr, &bitstr_len) != 0) return -3;
    if (spos != outer_len) return -4;
    if (alg_len < sizeof(kRsaOid) || memcmp(alg, kRsaOid, sizeof(kRsaOid)) != 0) return -5;
    if (bitstr_len < 32U || bitstr[0] != 0x00) return -6;

    size_t kpos = 0;
    const uint8_t *inner = NULL;
    size_t inner_len = 0;
    if (der_read_tlv(bitstr + 1, bitstr_len - 1U, &kpos, 0x30, &inner, &inner_len) != 0) return -7;
    if (kpos != bitstr_len - 1U) return -8;
    return parse_pkcs1_pubkey(inner, inner_len, out);
}

int dijun_rsa4096_verify_pkcs1v15_sha256(const dijun_rsa4096_pub_t *pub,
                                         const uint8_t digest[32],
                                         const uint8_t sig[DIJUN_RSA4096_BYTES]) {
    if (!pub || !digest || !sig) return -1;
    uint8_t em[DIJUN_RSA4096_BYTES];
    if (rsa4096_public_op(pub, sig, em) != 0) return -2;

    static const uint8_t kDigestInfoSha256[19] = {
        0x30, 0x31, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01,
        0x65, 0x03, 0x04, 0x02, 0x01, 0x05, 0x00, 0x04, 0x20
    };
    uint8_t expected[DIJUN_RSA4096_BYTES];
    size_t ps_len = DIJUN_RSA4096_BYTES - 3U - sizeof(kDigestInfoSha256) - 32U;
    expected[0] = 0x00;
    expected[1] = 0x01;
    memset(expected + 2, 0xFF, ps_len);
    expected[2 + ps_len] = 0x00;
    memcpy(expected + 3 + ps_len, kDigestInfoSha256, sizeof(kDigestInfoSha256));
    memcpy(expected + 3 + ps_len + sizeof(kDigestInfoSha256), digest, 32U);

    return dijun_ct_memeq(em, expected, DIJUN_RSA4096_BYTES) ? 0 : -3;
}

static void mgf1_sha256(const uint8_t *seed, size_t seed_len, uint8_t *mask, size_t mask_len) {
    uint8_t ctr[4];
    uint8_t hash[32];
    size_t out_off = 0;
    uint32_t counter = 0;
    while (out_off < mask_len) {
        ctr[0] = (uint8_t)(counter >> 24);
        ctr[1] = (uint8_t)(counter >> 16);
        ctr[2] = (uint8_t)(counter >> 8);
        ctr[3] = (uint8_t)(counter);
        dijun_sha256_ctx_t ctx;
        dijun_sha256_init(&ctx);
        dijun_sha256_update(&ctx, seed, seed_len);
        dijun_sha256_update(&ctx, ctr, 4U);
        dijun_sha256_final(&ctx, hash);
        size_t take = (mask_len - out_off < 32U) ? (mask_len - out_off) : 32U;
        memcpy(mask + out_off, hash, take);
        out_off += take;
        counter++;
    }
}

int dijun_rsa4096_verify_pss_sha256(const dijun_rsa4096_pub_t *pub,
                                    const uint8_t digest[32],
                                    const uint8_t sig[DIJUN_RSA4096_BYTES]) {
    if (!pub || !digest || !sig) return -1;
    uint8_t em[DIJUN_RSA4096_BYTES];
    if (rsa4096_public_op(pub, sig, em) != 0) return -2;

    const size_t hlen = 32U;
    const size_t slen = 32U;
    const size_t em_len = DIJUN_RSA4096_BYTES;
    const size_t db_len = em_len - hlen - 1U;

    if (em[em_len - 1U] != 0xBCU) return -3;
    if ((em[0] & 0x80U) != 0) return -4;

    const uint8_t *h = em + db_len;
    uint8_t db_mask[DIJUN_RSA4096_BYTES];
    mgf1_sha256(h, hlen, db_mask, db_len);

    uint8_t db[DIJUN_RSA4096_BYTES];
    for (size_t i = 0; i < db_len; ++i) {
        db[i] = (uint8_t)(em[i] ^ db_mask[i]);
    }
    db[0] &= 0x7FU;

    size_t ps_len = db_len - slen - 1U;
    uint8_t bad = 0;
    for (size_t i = 0; i < ps_len; ++i) bad |= db[i];
    bad |= (uint8_t)(db[ps_len] ^ 0x01U);
    if (bad != 0) return -5;

    const uint8_t *salt = db + ps_len + 1U;
    uint8_t m_prime[8 + 32 + 32];
    memset(m_prime, 0, 8U);
    memcpy(m_prime + 8U, digest, 32U);
    memcpy(m_prime + 40U, salt, 32U);

    uint8_t h_prime[32];
    dijun_sha256_oneshot(m_prime, sizeof(m_prime), h_prime);
    return dijun_ct_memeq(h, h_prime, hlen) ? 0 : -6;
}

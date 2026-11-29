/* SPDX-License-Identifier: Apache-2.0 */
#include "sha256_p256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------- SHA-256 & HMAC-SHA256 ---------- */

static const uint32_t SHA256_K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

static uint32_t rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32U - n));
}

static uint32_t load_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void sha256_transform(uint32_t state[8], const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = load_be32(block + (size_t)i * 4);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + SHA256_K[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;

        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }

    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
    state[4] += e; state[5] += f; state[6] += g; state[7] += h;
}

void sha256_init(sha256_ctx_t *ctx) {
    ctx->state[0] = 0x6a09e667U; ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U; ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU; ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU; ctx->state[7] = 0x5be0cd19U;
    ctx->total_len = 0;
    ctx->buf_len = 0;
}

void sha256_update(sha256_ctx_t *ctx, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    if (len == 0) return;
    ctx->total_len += (uint64_t)len;

    if (ctx->buf_len > 0) {
        size_t take = 64U - ctx->buf_len;
        if (take > len) take = len;
        memcpy(ctx->buf + ctx->buf_len, p, take);
        ctx->buf_len += take;
        p += take;
        len -= take;
        if (ctx->buf_len == 64U) {
            sha256_transform(ctx->state, ctx->buf);
            ctx->buf_len = 0;
        }
    }
    while (len >= 64U) {
        sha256_transform(ctx->state, p);
        p += 64U;
        len -= 64U;
    }
    if (len > 0) {
        memcpy(ctx->buf, p, len);
        ctx->buf_len = len;
    }
}

void sha256_final(sha256_ctx_t *ctx, uint8_t out[32]) {
    uint64_t bit_len = ctx->total_len * 8ULL;
    uint8_t pad = 0x80U;
    sha256_update(ctx, &pad, 1);
    pad = 0x00U;
    while (ctx->buf_len != 56U) {
        sha256_update(ctx, &pad, 1);
    }
    uint8_t len_be[8];
    for (int i = 0; i < 8; ++i) {
        len_be[i] = (uint8_t)((bit_len >> (56 - i * 8)) & 0xffU);
    }
    memcpy(ctx->buf + 56, len_be, 8);
    sha256_transform(ctx->state, ctx->buf);

    for (int i = 0; i < 8; ++i) {
        out[i * 4 + 0] = (uint8_t)((ctx->state[i] >> 24) & 0xffU);
        out[i * 4 + 1] = (uint8_t)((ctx->state[i] >> 16) & 0xffU);
        out[i * 4 + 2] = (uint8_t)((ctx->state[i] >> 8) & 0xffU);
        out[i * 4 + 3] = (uint8_t)(ctx->state[i] & 0xffU);
    }
}

void sha256_oneshot(const void *data, size_t len, uint8_t out[32]) {
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, data, len);
    sha256_final(&ctx, out);
}

void hmac_sha256(const uint8_t *key, size_t key_len,
                 const uint8_t *msg, size_t msg_len,
                 uint8_t out[32]) {
    uint8_t k_pad[64];
    uint8_t ipad[64], opad[64];
    uint8_t inner[32];
    memset(k_pad, 0, sizeof(k_pad));
    if (key_len > 64U) {
        sha256_oneshot(key, key_len, k_pad);
    } else if (key_len > 0U) {
        memcpy(k_pad, key, key_len);
    }
    for (size_t i = 0; i < 64U; ++i) {
        ipad[i] = (uint8_t)(k_pad[i] ^ 0x36U);
        opad[i] = (uint8_t)(k_pad[i] ^ 0x5cU);
    }
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, ipad, 64);
    if (msg_len > 0) sha256_update(&ctx, msg, msg_len);
    sha256_final(&ctx, inner);

    sha256_init(&ctx);
    sha256_update(&ctx, opad, 64);
    sha256_update(&ctx, inner, 32);
    sha256_final(&ctx, out);
}

/* ---------- 256-bit unsigned integer & NIST P-256 arithmetic ---------- */

typedef struct {
    uint32_t w[8]; /* little-endian 32-bit limbs */
} u256_t;

static const u256_t P256_P = {{
    0xffffffffU, 0xffffffffU, 0xffffffffU, 0x00000000U,
    0x00000000U, 0x00000000U, 0x00000001U, 0xffffffffU
}};

static const u256_t P256_B = {{
    0x27d2604bU, 0x3bce3c3eU, 0xcc53b0f6U, 0x651d06b0U,
    0x769886bcU, 0xb3ebbd55U, 0xaa3a93e7U, 0x5ac635d8U
}};

static const u256_t P256_N = {{
    0xfc632551U, 0xf3b9cac2U, 0xa7179e84U, 0xbce6faadU,
    0xffffffffU, 0xffffffffU, 0x00000000U, 0xffffffffU
}};

static const u256_t P256_N_HALF = {{
    0x7e3192a8U, 0x79dce561U, 0xd38bcf42U, 0xde737d56U,
    0xffffffffU, 0x7fffffffU, 0x80000000U, 0x7fffffffU
}};

static const u256_t P256_GX = {{
    0xd898c296U, 0xf4a13945U, 0x2deb33a0U, 0x77037d81U,
    0x63a440f2U, 0xf8bce6e5U, 0xe12c4247U, 0x6b17d1f2U
}};

static const u256_t P256_GY = {{
    0x37bf51f5U, 0xcbb64068U, 0x6b315eceU, 0x2bce3357U,
    0x7c0f9e16U, 0x8ee7eb4aU, 0xfe1a7f9bU, 0x4fe342e2U
}};

static void u256_zero(u256_t *r) {
    memset(r, 0, sizeof(*r));
}

static void u256_set_one(u256_t *r) {
    u256_zero(r);
    r->w[0] = 1U;
}

static int u256_is_zero(const u256_t *a) {
    uint32_t acc = 0;
    for (int i = 0; i < 8; ++i) acc |= a->w[i];
    return acc == 0;
}

static int u256_cmp(const u256_t *a, const u256_t *b) {
    for (int i = 7; i >= 0; --i) {
        if (a->w[i] > b->w[i]) return 1;
        if (a->w[i] < b->w[i]) return -1;
    }
    return 0;
}

static uint32_t u256_add_raw(u256_t *r, const u256_t *a, const u256_t *b) {
    uint64_t carry = 0;
    for (int i = 0; i < 8; ++i) {
        uint64_t sum = (uint64_t)a->w[i] + (uint64_t)b->w[i] + carry;
        r->w[i] = (uint32_t)(sum & 0xffffffffU);
        carry = sum >> 32;
    }
    return (uint32_t)carry;
}

static uint32_t u256_sub_raw(u256_t *r, const u256_t *a, const u256_t *b) {
    uint64_t borrow = 0;
    for (int i = 0; i < 8; ++i) {
        uint64_t av = (uint64_t)a->w[i];
        uint64_t bv = (uint64_t)b->w[i] + borrow;
        if (av >= bv) {
            r->w[i] = (uint32_t)(av - bv);
            borrow = 0;
        } else {
            r->w[i] = (uint32_t)((1ULL << 32) + av - bv);
            borrow = 1;
        }
    }
    return (uint32_t)borrow;
}

static void u256_add_mod(u256_t *r, const u256_t *a, const u256_t *b, const u256_t *m) {
    uint32_t carry = u256_add_raw(r, a, b);
    if (carry || u256_cmp(r, m) >= 0) {
        u256_sub_raw(r, r, m);
    }
}

static void u256_sub_mod(u256_t *r, const u256_t *a, const u256_t *b, const u256_t *m) {
    if (u256_sub_raw(r, a, b)) {
        u256_add_raw(r, r, m);
    }
}

static void u256_mul_mod(u256_t *r, const u256_t *a, const u256_t *b, const u256_t *m) {
    u256_t acc;
    u256_t b_red = *b;
    if (u256_cmp(&b_red, m) >= 0) {
        /* Reduce once if called with raw limb >= m */
        while (u256_cmp(&b_red, m) >= 0) {
            u256_sub_raw(&b_red, &b_red, m);
        }
    }
    u256_zero(&acc);
    for (int bit = 255; bit >= 0; --bit) {
        u256_add_mod(&acc, &acc, &acc, m);
        uint32_t word = a->w[bit >> 5];
        if ((word >> (bit & 31)) & 1U) {
            u256_add_mod(&acc, &acc, &b_red, m);
        }
    }
    *r = acc;
}

static void u256_pow_mod(u256_t *r, const u256_t *base, const u256_t *exp, const u256_t *m) {
    u256_t acc, cur;
    u256_set_one(&acc);
    cur = *base;
    for (int bit = 0; bit < 256; ++bit) {
        if ((exp->w[bit >> 5] >> (bit & 31)) & 1U) {
            u256_mul_mod(&acc, &acc, &cur, m);
        }
        if (bit < 255) {
            u256_mul_mod(&cur, &cur, &cur, m);
        }
    }
    *r = acc;
}

static void u256_inv_mod(u256_t *r, const u256_t *a, const u256_t *m) {
    u256_t two, exp;
    u256_zero(&two);
    two.w[0] = 2U;
    u256_sub_raw(&exp, m, &two);
    u256_pow_mod(r, a, &exp, m);
}

static void u256_from_be(u256_t *r, const uint8_t be[32]) {
    for (int i = 0; i < 8; ++i) {
        int off = (7 - i) * 4;
        r->w[i] = load_be32(be + off);
    }
}

static void u256_to_be(const u256_t *a, uint8_t be[32]) {
    for (int i = 0; i < 8; ++i) {
        int off = (7 - i) * 4;
        uint32_t v = a->w[i];
        be[off + 0] = (uint8_t)((v >> 24) & 0xffU);
        be[off + 1] = (uint8_t)((v >> 16) & 0xffU);
        be[off + 2] = (uint8_t)((v >> 8) & 0xffU);
        be[off + 3] = (uint8_t)(v & 0xffU);
    }
}

/* Field shortcuts mod P256_P */
static void fp_add(u256_t *r, const u256_t *a, const u256_t *b) { u256_add_mod(r, a, b, &P256_P); }
static void fp_sub(u256_t *r, const u256_t *a, const u256_t *b) { u256_sub_mod(r, a, b, &P256_P); }
static void fp_mul(u256_t *r, const u256_t *a, const u256_t *b) { u256_mul_mod(r, a, b, &P256_P); }
static void fp_sqr(u256_t *r, const u256_t *a) { u256_mul_mod(r, a, a, &P256_P); }

typedef struct {
    u256_t x;
    u256_t y;
    u256_t z;
} jpoint_t;

static void jpoint_inf(jpoint_t *p) {
    u256_zero(&p->x);
    u256_set_one(&p->y);
    u256_zero(&p->z);
}

static void jpoint_double(jpoint_t *r, const jpoint_t *p) {
    if (u256_is_zero(&p->z) || u256_is_zero(&p->y)) {
        jpoint_inf(r);
        return;
    }
    u256_t z2, t1, t2, m, y2, s, x3, y3, z3, two_s, y4, eight_y4, t3;
    fp_sqr(&z2, &p->z);
    fp_sub(&t1, &p->x, &z2);
    fp_add(&t2, &p->x, &z2);
    fp_mul(&m, &t1, &t2);
    fp_add(&t1, &m, &m);
    fp_add(&m, &t1, &m); /* 3*(x-z^2)*(x+z^2) since a=-3 */

    fp_sqr(&y2, &p->y);
    fp_mul(&s, &p->x, &y2);
    fp_add(&s, &s, &s);
    fp_add(&s, &s, &s); /* 4*x*y^2 */

    fp_sqr(&x3, &m);
    fp_add(&two_s, &s, &s);
    fp_sub(&x3, &x3, &two_s);

    fp_sqr(&y4, &y2);
    fp_add(&eight_y4, &y4, &y4);
    fp_add(&eight_y4, &eight_y4, &eight_y4);
    fp_add(&eight_y4, &eight_y4, &eight_y4);
    fp_sub(&t3, &s, &x3);
    fp_mul(&y3, &m, &t3);
    fp_sub(&y3, &y3, &eight_y4);

    fp_mul(&z3, &p->y, &p->z);
    fp_add(&z3, &z3, &z3);

    r->x = x3;
    r->y = y3;
    r->z = z3;
}

static void jpoint_add(jpoint_t *r, const jpoint_t *p, const jpoint_t *q) {
    if (u256_is_zero(&p->z)) { *r = *q; return; }
    if (u256_is_zero(&q->z)) { *r = *p; return; }

    u256_t z1_2, z2_2, z1_3, z2_3, u1, u2, s1, s2;
    fp_sqr(&z1_2, &p->z);
    fp_sqr(&z2_2, &q->z);
    fp_mul(&z1_3, &z1_2, &p->z);
    fp_mul(&z2_3, &z2_2, &q->z);

    fp_mul(&u1, &p->x, &z2_2);
    fp_mul(&u2, &q->x, &z1_2);
    fp_mul(&s1, &p->y, &z2_3);
    fp_mul(&s2, &q->y, &z1_3);

    if (u256_cmp(&u1, &u2) == 0) {
        if (u256_cmp(&s1, &s2) == 0) {
            jpoint_double(r, p);
        } else {
            jpoint_inf(r);
        }
        return;
    }

    u256_t h, rr, h2, h3, u1h2, x3, y3, z3, t1, t2;
    fp_sub(&h, &u2, &u1);
    fp_sub(&rr, &s2, &s1);
    fp_sqr(&h2, &h);
    fp_mul(&h3, &h, &h2);
    fp_mul(&u1h2, &u1, &h2);

    fp_sqr(&x3, &rr);
    fp_sub(&x3, &x3, &h3);
    fp_add(&t1, &u1h2, &u1h2);
    fp_sub(&x3, &x3, &t1);

    fp_sub(&t1, &u1h2, &x3);
    fp_mul(&y3, &rr, &t1);
    fp_mul(&t2, &s1, &h3);
    fp_sub(&y3, &y3, &t2);

    fp_mul(&z3, &h, &p->z);
    fp_mul(&z3, &z3, &q->z);

    r->x = x3;
    r->y = y3;
    r->z = z3;
}

static void jpoint_mul(jpoint_t *r, const u256_t *k, const jpoint_t *base) {
    jpoint_t acc;
    jpoint_inf(&acc);
    for (int bit = 255; bit >= 0; --bit) {
        jpoint_double(&acc, &acc);
        if ((k->w[bit >> 5] >> (bit & 31)) & 1U) {
            jpoint_add(&acc, &acc, base);
        }
    }
    *r = acc;
}

static int jpoint_to_affine(const jpoint_t *p, u256_t *ax, u256_t *ay) {
    if (u256_is_zero(&p->z)) return -1;
    u256_t zi, zi2, zi3;
    u256_inv_mod(&zi, &p->z, &P256_P);
    fp_sqr(&zi2, &zi);
    fp_mul(&zi3, &zi2, &zi);
    fp_mul(ax, &p->x, &zi2);
    fp_mul(ay, &p->y, &zi3);
    return 0;
}

static int p256_point_on_curve(const u256_t *x, const u256_t *y) {
    if (u256_cmp(x, &P256_P) >= 0 || u256_cmp(y, &P256_P) >= 0) return -1;
    u256_t y2, x2, x3, three_x, rhs;
    fp_sqr(&y2, y);
    fp_sqr(&x2, x);
    fp_mul(&x3, &x2, x);
    fp_add(&three_x, x, x);
    fp_add(&three_x, &three_x, x);
    fp_sub(&rhs, &x3, &three_x);
    fp_add(&rhs, &rhs, &P256_B);
    return u256_cmp(&y2, &rhs) == 0 ? 0 : -1;
}

int p256_derive_pubkey(const uint8_t priv[32], uint8_t pub_xy[64]) {
    u256_t d;
    u256_from_be(&d, priv);
    if (u256_is_zero(&d) || u256_cmp(&d, &P256_N) >= 0) return -1;
    jpoint_t G, Q;
    G.x = P256_GX; G.y = P256_GY; u256_set_one(&G.z);
    jpoint_mul(&Q, &d, &G);
    u256_t qx, qy;
    if (jpoint_to_affine(&Q, &qx, &qy) != 0) return -1;
    u256_to_be(&qx, pub_xy);
    u256_to_be(&qy, pub_xy + 32);
    return 0;
}

static size_t encode_der_uint256(const u256_t *v, uint8_t out[35]) {
    uint8_t be[32];
    u256_to_be(v, be);
    size_t i = 0;
    while (i < 31 && be[i] == 0) ++i;
    size_t n = 32 - i;
    int need_zero = (be[i] & 0x80U) ? 1 : 0;
    out[0] = 0x02U;
    out[1] = (uint8_t)(n + (size_t)need_zero);
    size_t pos = 2;
    if (need_zero) out[pos++] = 0x00U;
    memcpy(out + pos, be + i, n);
    return pos + n;
}

int p256_ecdsa_sign_rfc6979(const uint8_t priv[32], const uint8_t digest[32],
                            uint8_t sig_der[80], size_t *sig_der_len) {
    u256_t d, z;
    u256_from_be(&d, priv);
    if (u256_is_zero(&d) || u256_cmp(&d, &P256_N) >= 0) return -1;

    u256_from_be(&z, digest);
    while (u256_cmp(&z, &P256_N) >= 0) {
        u256_sub_raw(&z, &z, &P256_N);
    }

    uint8_t h1[32], V[32], K[32];
    u256_to_be(&z, h1);
    memset(V, 0x01, 32);
    memset(K, 0x00, 32);

    uint8_t msg[97];
    memcpy(msg, V, 32);
    msg[32] = 0x00;
    memcpy(msg + 33, priv, 32);
    memcpy(msg + 65, h1, 32);
    hmac_sha256(K, 32, msg, 97, K);
    hmac_sha256(K, 32, V, 32, V);

    memcpy(msg, V, 32);
    msg[32] = 0x01;
    memcpy(msg + 33, priv, 32);
    memcpy(msg + 65, h1, 32);
    hmac_sha256(K, 32, msg, 97, K);
    hmac_sha256(K, 32, V, 32, V);

    jpoint_t G;
    G.x = P256_GX; G.y = P256_GY; u256_set_one(&G.z);

    for (int attempt = 0; attempt < 64; ++attempt) {
        hmac_sha256(K, 32, V, 32, V);
        u256_t k;
        u256_from_be(&k, V);
        if (!u256_is_zero(&k) && u256_cmp(&k, &P256_N) < 0) {
            jpoint_t R;
            u256_t rx, ry, r, s, rd, z_rd, kinv;
            jpoint_mul(&R, &k, &G);
            if (jpoint_to_affine(&R, &rx, &ry) == 0) {
                r = rx;
                while (u256_cmp(&r, &P256_N) >= 0) {
                    u256_sub_raw(&r, &r, &P256_N);
                }
                if (!u256_is_zero(&r)) {
                    u256_mul_mod(&rd, &r, &d, &P256_N);
                    u256_add_mod(&z_rd, &z, &rd, &P256_N);
                    u256_inv_mod(&kinv, &k, &P256_N);
                    u256_mul_mod(&s, &kinv, &z_rd, &P256_N);
                    if (!u256_is_zero(&s)) {
                        if (u256_cmp(&s, &P256_N_HALF) > 0) {
                            u256_sub_raw(&s, &P256_N, &s);
                        }
                        uint8_t r_der[35], s_der[35];
                        size_t rlen = encode_der_uint256(&r, r_der);
                        size_t slen = encode_der_uint256(&s, s_der);
                        sig_der[0] = 0x30U;
                        sig_der[1] = (uint8_t)(rlen + slen);
                        memcpy(sig_der + 2, r_der, rlen);
                        memcpy(sig_der + 2 + rlen, s_der, slen);
                        *sig_der_len = 2 + rlen + slen;
                        return 0;
                    }
                }
            }
        }
        uint8_t retry[33];
        memcpy(retry, V, 32);
        retry[32] = 0x00;
        hmac_sha256(K, 32, retry, 33, K);
        hmac_sha256(K, 32, V, 32, V);
    }
    return -1;
}

/* ---------- ASN.1 DER Reader & ECDSA Verify ---------- */

int der_read_tlv(const uint8_t *buf, size_t len, size_t *pos,
                 uint8_t *tag_out, size_t *tlv_start_out,
                 const uint8_t **val_out, size_t *vlen_out) {
    if (!buf || !pos || *pos >= len) return -1;
    size_t start = *pos;
    uint8_t tag = buf[start];
    if ((tag & 0x1fU) == 0x1fU) return -1; /* multi-byte tag not expected */
    size_t idx = start + 1;
    if (idx >= len) return -1;
    uint8_t l0 = buf[idx++];
    size_t vlen = 0;
    if ((l0 & 0x80U) == 0) {
        vlen = l0;
    } else {
        uint8_t nbytes = (uint8_t)(l0 & 0x7fU);
        if (nbytes == 0 || nbytes > 4 || idx + nbytes > len) return -1;
        for (uint8_t i = 0; i < nbytes; ++i) {
            vlen = (vlen << 8) | buf[idx++];
        }
        if (vlen < 128U) return -1; /* non-canonical DER */
    }
    if (vlen > len - idx) return -1;
    if (tag_out) *tag_out = tag;
    if (tlv_start_out) *tlv_start_out = start;
    if (val_out) *val_out = buf + idx;
    if (vlen_out) *vlen_out = vlen;
    *pos = idx + vlen;
    return 0;
}

static int parse_der_positive_uint256(const uint8_t *val, size_t vlen, u256_t *out) {
    if (vlen == 0 || vlen > 33) return -1;
    if (val[0] & 0x80U) return -1; /* negative */
    if (vlen > 1 && val[0] == 0x00U && (val[1] & 0x80U) == 0) return -1; /* non-minimal */
    if (vlen == 33 && val[0] != 0x00U) return -1;
    uint8_t be[32];
    memset(be, 0, sizeof(be));
    if (vlen == 33) {
        memcpy(be, val + 1, 32);
    } else {
        memcpy(be + (32 - vlen), val, vlen);
    }
    u256_from_be(out, be);
    return 0;
}

int p256_ecdsa_verify(const uint8_t pub_xy[64], const uint8_t digest[32],
                      const uint8_t *sig_der, size_t sig_der_len) {
    u256_t qx, qy;
    u256_from_be(&qx, pub_xy);
    u256_from_be(&qy, pub_xy + 32);
    if (p256_point_on_curve(&qx, &qy) != 0) return -1;

    size_t pos = 0;
    uint8_t tag = 0;
    const uint8_t *seq = NULL, *rv = NULL, *sv = NULL;
    size_t seq_len = 0, rlen = 0, slen = 0;
    if (der_read_tlv(sig_der, sig_der_len, &pos, &tag, NULL, &seq, &seq_len) != 0) return -1;
    if (tag != 0x30U || pos != sig_der_len) return -1;

    size_t spos = 0;
    if (der_read_tlv(seq, seq_len, &spos, &tag, NULL, &rv, &rlen) != 0 || tag != 0x02U) return -1;
    if (der_read_tlv(seq, seq_len, &spos, &tag, NULL, &sv, &slen) != 0 || tag != 0x02U) return -1;
    if (spos != seq_len) return -1;

    u256_t r, s;
    if (parse_der_positive_uint256(rv, rlen, &r) != 0) return -1;
    if (parse_der_positive_uint256(sv, slen, &s) != 0) return -1;
    if (u256_is_zero(&r) || u256_cmp(&r, &P256_N) >= 0) return -1;
    if (u256_is_zero(&s) || u256_cmp(&s, &P256_N) >= 0) return -1;

    u256_t z, w, u1, u2;
    u256_from_be(&z, digest);
    while (u256_cmp(&z, &P256_N) >= 0) {
        u256_sub_raw(&z, &z, &P256_N);
    }
    u256_inv_mod(&w, &s, &P256_N);
    u256_mul_mod(&u1, &z, &w, &P256_N);
    u256_mul_mod(&u2, &r, &w, &P256_N);

    jpoint_t G, Q, P1, P2, R;
    G.x = P256_GX; G.y = P256_GY; u256_set_one(&G.z);
    Q.x = qx; Q.y = qy; u256_set_one(&Q.z);
    jpoint_mul(&P1, &u1, &G);
    jpoint_mul(&P2, &u2, &Q);
    jpoint_add(&R, &P1, &P2);

    u256_t rx, ry;
    if (jpoint_to_affine(&R, &rx, &ry) != 0) return -1;
    while (u256_cmp(&rx, &P256_N) >= 0) {
        u256_sub_raw(&rx, &rx, &P256_N);
    }
    return u256_cmp(&rx, &r) == 0 ? 0 : -1;
}

/* ---------- PEM Base64 + Key / X.509 Loaders ---------- */

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int base64_decode(const char *src, size_t len, uint8_t **out, size_t *out_len) {
    uint8_t *buf = (uint8_t *)malloc((len * 3U) / 4U + 4U);
    if (!buf) return -1;
    size_t pos = 0;
    uint32_t acc = 0;
    int bits = 0;
    int seen_pad = 0;

    for (size_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)src[i];
        if (c == '\r' || c == '\n' || c == ' ' || c == '\t') continue;
        if (c == '=') {
            seen_pad = 1;
            continue;
        }
        if (seen_pad) {
            free(buf);
            return -1;
        }
        int v = b64_val(c);
        if (v < 0) {
            free(buf);
            return -1;
        }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            buf[pos++] = (uint8_t)((acc >> bits) & 0xffU);
        }
    }
    *out = buf;
    *out_len = pos;
    return 0;
}

int pem_load_file(const char *path, const char *label,
                  uint8_t **der_out, size_t *der_len_out) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return -1; }
    long fsz = ftell(fp);
    if (fsz <= 0 || fsz > 1048576L) { fclose(fp); return -1; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return -1; }

    char *txt = (char *)malloc((size_t)fsz + 1U);
    if (!txt) { fclose(fp); return -1; }
    if (fread(txt, 1, (size_t)fsz, fp) != (size_t)fsz) {
        free(txt); fclose(fp); return -1;
    }
    fclose(fp);
    txt[fsz] = '\0';

    char begin_hdr[96], end_hdr[96];
    snprintf(begin_hdr, sizeof(begin_hdr), "-----BEGIN %s-----", label);
    snprintf(end_hdr, sizeof(end_hdr), "-----END %s-----", label);

    const char *b = strstr(txt, begin_hdr);
    if (!b) { free(txt); return -1; }
    b += strlen(begin_hdr);
    const char *e = strstr(b, end_hdr);
    if (!e || e <= b) { free(txt); return -1; }

    int rc = base64_decode(b, (size_t)(e - b), der_out, der_len_out);
    free(txt);
    return rc;
}

static int parse_ec_private_sec1(const uint8_t *der, size_t len, uint8_t priv_out[32]) {
    size_t pos = 0;
    uint8_t tag = 0;
    const uint8_t *seq = NULL, *ver = NULL, *oct = NULL;
    size_t seq_len = 0, ver_len = 0, oct_len = 0;
    if (der_read_tlv(der, len, &pos, &tag, NULL, &seq, &seq_len) != 0 || tag != 0x30U) return -1;

    size_t spos = 0;
    if (der_read_tlv(seq, seq_len, &spos, &tag, NULL, &ver, &ver_len) != 0 || tag != 0x02U) return -1;
    if (ver_len != 1 || ver[0] != 1U) return -1;
    if (der_read_tlv(seq, seq_len, &spos, &tag, NULL, &oct, &oct_len) != 0 || tag != 0x04U) return -1;
    if (oct_len == 0 || oct_len > 32) return -1;
    memset(priv_out, 0, 32);
    memcpy(priv_out + (32 - oct_len), oct, oct_len);
    return 0;
}

int ec_load_private_key_pem(const char *path, uint8_t priv_out[32]) {
    uint8_t *der = NULL;
    size_t der_len = 0;
    if (pem_load_file(path, "PRIVATE KEY", &der, &der_len) == 0) {
        size_t pos = 0;
        uint8_t tag = 0;
        const uint8_t *seq = NULL, *ver = NULL, *alg = NULL, *oct = NULL;
        size_t seq_len = 0, ver_len = 0, alg_len = 0, oct_len = 0;
        int rc = -1;
        if (der_read_tlv(der, der_len, &pos, &tag, NULL, &seq, &seq_len) == 0 && tag == 0x30U) {
            size_t spos = 0;
            if (der_read_tlv(seq, seq_len, &spos, &tag, NULL, &ver, &ver_len) == 0 && tag == 0x02U &&
                der_read_tlv(seq, seq_len, &spos, &tag, NULL, &alg, &alg_len) == 0 && tag == 0x30U &&
                der_read_tlv(seq, seq_len, &spos, &tag, NULL, &oct, &oct_len) == 0 && tag == 0x04U) {
                (void)ver; (void)alg;
                rc = parse_ec_private_sec1(oct, oct_len, priv_out);
            }
        }
        free(der);
        return rc;
    }
    if (pem_load_file(path, "EC PRIVATE KEY", &der, &der_len) == 0) {
        int rc = parse_ec_private_sec1(der, der_len, priv_out);
        free(der);
        return rc;
    }
    return -1;
}

static int64_t days_from_civil(int y, unsigned m, unsigned d) {
    y -= (m <= 2U);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153U * (m + (m > 2U ? (unsigned)-3 : 9U)) + 2U) / 5U + d - 1U;
    unsigned doe = yoe * 365U + yoe / 4U - yoe / 100U + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int parse_x509_time(uint8_t tag, const uint8_t *v, size_t n, int64_t *ts_out) {
    char buf[32];
    if (n >= sizeof(buf)) return -1;
    memcpy(buf, v, n);
    buf[n] = '\0';
    int y = 0, mon = 0, day = 0, hr = 0, min = 0, sec = 0;
    if (tag == 0x17U && n >= 13 && buf[n - 1] == 'Z') {
        for (int i = 0; i < 12; ++i) if (buf[i] < '0' || buf[i] > '9') return -1;
        int yy = (buf[0] - '0') * 10 + (buf[1] - '0');
        y = (yy >= 50) ? (1900 + yy) : (2000 + yy);
        mon = (buf[2] - '0') * 10 + (buf[3] - '0');
        day = (buf[4] - '0') * 10 + (buf[5] - '0');
        hr  = (buf[6] - '0') * 10 + (buf[7] - '0');
        min = (buf[8] - '0') * 10 + (buf[9] - '0');
        sec = (buf[10] - '0') * 10 + (buf[11] - '0');
    } else if (tag == 0x18U && n >= 15 && buf[n - 1] == 'Z') {
        for (int i = 0; i < 14; ++i) if (buf[i] < '0' || buf[i] > '9') return -1;
        y   = (buf[0] - '0') * 1000 + (buf[1] - '0') * 100 + (buf[2] - '0') * 10 + (buf[3] - '0');
        mon = (buf[4] - '0') * 10 + (buf[5] - '0');
        day = (buf[6] - '0') * 10 + (buf[7] - '0');
        hr  = (buf[8] - '0') * 10 + (buf[9] - '0');
        min = (buf[10] - '0') * 10 + (buf[11] - '0');
        sec = (buf[12] - '0') * 10 + (buf[13] - '0');
    } else {
        return -1;
    }
    if (mon < 1 || mon > 12 || day < 1 || day > 31) return -1;
    int64_t days = days_from_civil(y, (unsigned)mon, (unsigned)day);
    *ts_out = days * 86400LL + (int64_t)hr * 3600LL + (int64_t)min * 60LL + (int64_t)sec;
    return 0;
}

void x509_cert_info_free(x509_cert_info_t *info) {
    if (!info) return;
    free(info->der);
    memset(info, 0, sizeof(*info));
}

int x509_load_cert_pem(const char *path, x509_cert_info_t *info) {
    memset(info, 0, sizeof(*info));
    if (pem_load_file(path, "CERTIFICATE", &info->der, &info->der_len) != 0) return -1;

    size_t pos = 0;
    uint8_t tag = 0;
    const uint8_t *cert = NULL, *tbs = NULL;
    size_t cert_len = 0, tbs_len = 0;
    if (der_read_tlv(info->der, info->der_len, &pos, &tag, NULL, &cert, &cert_len) != 0 ||
        tag != 0x30U || pos != info->der_len) {
        x509_cert_info_free(info);
        return -1;
    }
    size_t cpos = 0;
    size_t tbs_start = 0;
    if (der_read_tlv(cert, cert_len, &cpos, &tag, &tbs_start, &tbs, &tbs_len) != 0 || tag != 0x30U) {
        x509_cert_info_free(info);
        return -1;
    }
    size_t tpos = 0, tstart = 0;
    const uint8_t *val = NULL;
    size_t vlen = 0;
    /* Optional [0] version */
    if (der_read_tlv(tbs, tbs_len, &tpos, &tag, &tstart, &val, &vlen) != 0) {
        x509_cert_info_free(info); return -1;
    }
    if (tag == 0xa0U) {
        if (der_read_tlv(tbs, tbs_len, &tpos, &tag, &tstart, &val, &vlen) != 0) {
            x509_cert_info_free(info); return -1;
        }
    }
    /* serialNumber INTEGER */
    if (tag != 0x02U) { x509_cert_info_free(info); return -1; }
    info->serial_off = (size_t)(tbs + tstart - info->der);
    info->serial_len = (size_t)(val + vlen - (tbs + tstart));

    /* signature AlgorithmIdentifier */
    if (der_read_tlv(tbs, tbs_len, &tpos, &tag, NULL, &val, &vlen) != 0 || tag != 0x30U) {
        x509_cert_info_free(info); return -1;
    }
    /* issuer Name SEQUENCE */
    if (der_read_tlv(tbs, tbs_len, &tpos, &tag, &tstart, &val, &vlen) != 0 || tag != 0x30U) {
        x509_cert_info_free(info); return -1;
    }
    info->issuer_off = (size_t)(tbs + tstart - info->der);
    info->issuer_len = (size_t)(val + vlen - (tbs + tstart));

    /* validity SEQUENCE */
    if (der_read_tlv(tbs, tbs_len, &tpos, &tag, NULL, &val, &vlen) != 0 || tag != 0x30U) {
        x509_cert_info_free(info); return -1;
    }
    size_t vpos = 0;
    const uint8_t *tv = NULL;
    size_t tvlen = 0;
    uint8_t ttag = 0;
    if (der_read_tlv(val, vlen, &vpos, &ttag, NULL, &tv, &tvlen) != 0 ||
        parse_x509_time(ttag, tv, tvlen, &info->not_before) != 0 ||
        der_read_tlv(val, vlen, &vpos, &ttag, NULL, &tv, &tvlen) != 0 ||
        parse_x509_time(ttag, tv, tvlen, &info->not_after) != 0) {
        x509_cert_info_free(info); return -1;
    }

    /* subject Name SEQUENCE */
    if (der_read_tlv(tbs, tbs_len, &tpos, &tag, NULL, &val, &vlen) != 0 || tag != 0x30U) {
        x509_cert_info_free(info); return -1;
    }
    /* subjectPublicKeyInfo SEQUENCE */
    if (der_read_tlv(tbs, tbs_len, &tpos, &tag, NULL, &val, &vlen) != 0 || tag != 0x30U) {
        x509_cert_info_free(info); return -1;
    }
    size_t spki_pos = 0;
    const uint8_t *spki_alg = NULL, *spki_bits = NULL;
    size_t spki_alg_len = 0, spki_bits_len = 0;
    if (der_read_tlv(val, vlen, &spki_pos, &tag, NULL, &spki_alg, &spki_alg_len) != 0 || tag != 0x30U ||
        der_read_tlv(val, vlen, &spki_pos, &tag, NULL, &spki_bits, &spki_bits_len) != 0 || tag != 0x03U) {
        x509_cert_info_free(info); return -1;
    }
    (void)spki_alg; (void)spki_alg_len;
    if (spki_bits_len != 66 || spki_bits[0] != 0x00U || spki_bits[1] != 0x04U) {
        x509_cert_info_free(info); return -1;
    }
    memcpy(info->pub_xy, spki_bits + 2, 64);
    return 0;
}

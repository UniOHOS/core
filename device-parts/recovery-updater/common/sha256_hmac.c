/* SPDX-License-Identifier: Apache-2.0 */
#include "sha256_hmac.h"

#include <string.h>

static const uint32_t K256[64] = {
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

static inline uint32_t rotr32(uint32_t x, unsigned int n) {
    return (x >> n) | (x << (32U - n));
}

static void sha256_transform(dijun_sha256_ctx_t *ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = ((uint32_t)block[i * 4] << 24) |
               ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) |
               ((uint32_t)block[i * 4 + 3]);
    }
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = ctx->state[0];
    uint32_t b = ctx->state[1];
    uint32_t c = ctx->state[2];
    uint32_t d = ctx->state[3];
    uint32_t e = ctx->state[4];
    uint32_t f = ctx->state[5];
    uint32_t g = ctx->state[6];
    uint32_t h = ctx->state[7];

    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    ctx->state[0] += a;
    ctx->state[1] += b;
    ctx->state[2] += c;
    ctx->state[3] += d;
    ctx->state[4] += e;
    ctx->state[5] += f;
    ctx->state[6] += g;
    ctx->state[7] += h;
}

void dijun_sha256_init(dijun_sha256_ctx_t *ctx) {
    ctx->state[0] = 0x6a09e667U;
    ctx->state[1] = 0xbb67ae85U;
    ctx->state[2] = 0x3c6ef372U;
    ctx->state[3] = 0xa54ff53aU;
    ctx->state[4] = 0x510e527fU;
    ctx->state[5] = 0x9b05688cU;
    ctx->state[6] = 0x1f83d9abU;
    ctx->state[7] = 0x5be0cd19U;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

void dijun_sha256_update(dijun_sha256_ctx_t *ctx, const uint8_t *data, size_t len) {
    if (!data || len == 0) return;
    ctx->bitlen += (uint64_t)len * 8U;
    size_t idx = 0;
    if (ctx->buflen > 0) {
        size_t need = 64U - ctx->buflen;
        size_t take = len < need ? len : need;
        memcpy(ctx->buf + ctx->buflen, data, take);
        ctx->buflen += take;
        idx += take;
        if (ctx->buflen == 64U) {
            sha256_transform(ctx, ctx->buf);
            ctx->buflen = 0;
        }
    }
    while (idx + 64U <= len) {
        sha256_transform(ctx, data + idx);
        idx += 64U;
    }
    if (idx < len) {
        ctx->buflen = len - idx;
        memcpy(ctx->buf, data + idx, ctx->buflen);
    }
}

void dijun_sha256_final(dijun_sha256_ctx_t *ctx, uint8_t out[DIJUN_SHA256_LEN]) {
    ctx->buf[ctx->buflen++] = 0x80U;
    if (ctx->buflen > 56U) {
        memset(ctx->buf + ctx->buflen, 0, 64U - ctx->buflen);
        sha256_transform(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    memset(ctx->buf + ctx->buflen, 0, 56U - ctx->buflen);
    for (int i = 0; i < 8; ++i) {
        ctx->buf[56 + i] = (uint8_t)(ctx->bitlen >> (56 - i * 8));
    }
    sha256_transform(ctx, ctx->buf);
    for (int i = 0; i < 8; ++i) {
        out[i * 4]     = (uint8_t)(ctx->state[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(ctx->state[i]);
    }
}

void dijun_sha256_oneshot(const uint8_t *data, size_t len, uint8_t out[DIJUN_SHA256_LEN]) {
    dijun_sha256_ctx_t ctx;
    dijun_sha256_init(&ctx);
    dijun_sha256_update(&ctx, data, len);
    dijun_sha256_final(&ctx, out);
}

void dijun_hmac_sha256(const uint8_t *key, size_t key_len,
                       const uint8_t *msg, size_t msg_len,
                       uint8_t out[DIJUN_SHA256_LEN]) {
    uint8_t k_block[64];
    uint8_t ipad[64];
    uint8_t opad[64];
    uint8_t inner[DIJUN_SHA256_LEN];

    memset(k_block, 0, sizeof(k_block));
    if (key_len > 64U) {
        dijun_sha256_oneshot(key, key_len, k_block);
    } else if (key && key_len > 0) {
        memcpy(k_block, key, key_len);
    }

    for (int i = 0; i < 64; ++i) {
        ipad[i] = k_block[i] ^ 0x36U;
        opad[i] = k_block[i] ^ 0x5cU;
    }

    dijun_sha256_ctx_t ctx;
    dijun_sha256_init(&ctx);
    dijun_sha256_update(&ctx, ipad, sizeof(ipad));
    if (msg && msg_len > 0) {
        dijun_sha256_update(&ctx, msg, msg_len);
    }
    dijun_sha256_final(&ctx, inner);

    dijun_sha256_init(&ctx);
    dijun_sha256_update(&ctx, opad, sizeof(opad));
    dijun_sha256_update(&ctx, inner, sizeof(inner));
    dijun_sha256_final(&ctx, out);

    volatile uint8_t *vp = k_block;
    for (size_t i = 0; i < sizeof(k_block); ++i) vp[i] = 0;
    vp = ipad;
    for (size_t i = 0; i < sizeof(ipad); ++i) vp[i] = 0;
    vp = opad;
    for (size_t i = 0; i < sizeof(opad); ++i) vp[i] = 0;
    vp = inner;
    for (size_t i = 0; i < sizeof(inner); ++i) vp[i] = 0;
}

int dijun_ct_memeq(const uint8_t *a, const uint8_t *b, size_t len) {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

void dijun_hex_encode(const uint8_t *in, size_t len, char *out_hex) {
    static const char HEX[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out_hex[i * 2]     = HEX[(in[i] >> 4) & 0x0fU];
        out_hex[i * 2 + 1] = HEX[in[i] & 0x0fU];
    }
    out_hex[len * 2] = '\0';
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

int dijun_hex_decode(const char *hex, uint8_t *out, size_t out_len) {
    if (!hex || !out) return -1;
    for (size_t i = 0; i < out_len; ++i) {
        int hi = hex_nibble(hex[i * 2]);
        int lo = hex_nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return hex[out_len * 2] == '\0' ? 0 : -1;
}

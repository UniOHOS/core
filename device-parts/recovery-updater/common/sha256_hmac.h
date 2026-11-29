/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_COMMON_SHA256_HMAC_H
#define DIJUN_COMMON_SHA256_HMAC_H

#include <stddef.h>
#include <stdint.h>

#define DIJUN_SHA256_LEN 32

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buf[64];
    size_t buflen;
} dijun_sha256_ctx_t;

void dijun_sha256_init(dijun_sha256_ctx_t *ctx);
void dijun_sha256_update(dijun_sha256_ctx_t *ctx, const uint8_t *data, size_t len);
void dijun_sha256_final(dijun_sha256_ctx_t *ctx, uint8_t out[DIJUN_SHA256_LEN]);
void dijun_sha256_oneshot(const uint8_t *data, size_t len, uint8_t out[DIJUN_SHA256_LEN]);

void dijun_hmac_sha256(const uint8_t *key, size_t key_len,
                       const uint8_t *msg, size_t msg_len,
                       uint8_t out[DIJUN_SHA256_LEN]);

int dijun_ct_memeq(const uint8_t *a, const uint8_t *b, size_t len);
void dijun_hex_encode(const uint8_t *in, size_t len, char *out_hex);
int dijun_hex_decode(const char *hex, uint8_t *out, size_t out_len);

#endif

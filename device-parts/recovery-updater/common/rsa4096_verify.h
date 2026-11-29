/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_RSA4096_VERIFY_H
#define DIJUN_RSA4096_VERIFY_H

#include <stddef.h>
#include <stdint.h>

#define DIJUN_RSA4096_BYTES 512
#define DIJUN_RSA4096_LIMBS 128

typedef struct {
    uint32_t n[DIJUN_RSA4096_LIMBS];
    uint32_t rr[DIJUN_RSA4096_LIMBS];
    uint32_t n0_inv;
    uint32_t e;
} dijun_rsa4096_pub_t;

int dijun_rsa4096_parse_pub_der(const uint8_t *der, size_t der_len,
                                dijun_rsa4096_pub_t *out);

int dijun_rsa4096_verify_pkcs1v15_sha256(const dijun_rsa4096_pub_t *pub,
                                         const uint8_t digest[32],
                                         const uint8_t sig[DIJUN_RSA4096_BYTES]);

int dijun_rsa4096_verify_pss_sha256(const dijun_rsa4096_pub_t *pub,
                                    const uint8_t digest[32],
                                    const uint8_t sig[DIJUN_RSA4096_BYTES]);

#endif

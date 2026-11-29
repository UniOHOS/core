/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_SHA256_P256_H
#define DIJUN_SHA256_P256_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t state[8];
    uint64_t total_len;
    uint8_t buf[64];
    size_t buf_len;
} sha256_ctx_t;

void sha256_init(sha256_ctx_t *ctx);
void sha256_update(sha256_ctx_t *ctx, const void *data, size_t len);
void sha256_final(sha256_ctx_t *ctx, uint8_t out[32]);
void sha256_oneshot(const void *data, size_t len, uint8_t out[32]);
void hmac_sha256(const uint8_t *key, size_t key_len,
                 const uint8_t *msg, size_t msg_len,
                 uint8_t out[32]);

/* X.509 certificate metadata parsed directly from DER tbsCertificate */
typedef struct {
    uint8_t *der;
    size_t der_len;
    size_t issuer_off;
    size_t issuer_len;
    size_t serial_off;
    size_t serial_len;
    uint8_t pub_xy[64];
    int64_t not_before;
    int64_t not_after;
} x509_cert_info_t;

void x509_cert_info_free(x509_cert_info_t *info);

/* Load PEM certificate or PKCS#8/SEC1 EC P-256 private key */
int pem_load_file(const char *path, const char *label,
                  uint8_t **der_out, size_t *der_len_out);
int ec_load_private_key_pem(const char *path, uint8_t priv_out[32]);
int x509_load_cert_pem(const char *path, x509_cert_info_t *info);

/* Pure P-256 ECDSA operations */
int p256_derive_pubkey(const uint8_t priv[32], uint8_t pub_xy[64]);
int p256_ecdsa_sign_rfc6979(const uint8_t priv[32], const uint8_t digest[32],
                            uint8_t sig_der[80], size_t *sig_der_len);
int p256_ecdsa_verify(const uint8_t pub_xy[64], const uint8_t digest[32],
                      const uint8_t *sig_der, size_t sig_der_len);

/* ASN.1 DER traversal helper (strict bounds-checked, definite-length only) */
int der_read_tlv(const uint8_t *buf, size_t len, size_t *pos,
                 uint8_t *tag_out, size_t *tlv_start_out,
                 const uint8_t **val_out, size_t *vlen_out);

#endif /* DIJUN_SHA256_P256_H */

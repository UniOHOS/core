/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_CMS_PKCS7_H
#define DIJUN_CMS_PKCS7_H

#include "sha256_p256.h"
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} der_buf_t;

void der_buf_free(der_buf_t *b);

/* Build DER CMS SignedData wrapping content with [signing_cert, chain_certs...] */
int cms_build_signed_data(const uint8_t *content, size_t content_len,
                          const x509_cert_info_t *signing_cert,
                          const x509_cert_info_t *chain_certs, size_t num_chain,
                          const uint8_t priv_key[32],
                          const char *signing_time_utc13,
                          uint8_t **der_out, size_t *der_len_out);

/* Build detached DER CMS SignedData (eContent absent in encapContentInfo; messageDigest over content) */
int cms_build_detached_signed_data(const uint8_t *content, size_t content_len,
                                   const x509_cert_info_t *signing_cert,
                                   const x509_cert_info_t *chain_certs, size_t num_chain,
                                   const uint8_t priv_key[32],
                                   const char *signing_time_utc13,
                                   uint8_t **der_out, size_t *der_len_out);

/* Parse & cryptographically verify DER CMS SignedData.
 * Copies encapsulated content into newly allocated *content_out.
 * If trusted_root != NULL, verifies leaf cert chains to trusted_root (via embedded certs).
 */
int cms_verify_signed_data(const uint8_t *cms_der, size_t cms_len,
                           const x509_cert_info_t *trusted_root,
                           uint8_t **content_out, size_t *content_len_out);

/* Parse & cryptographically verify detached DER CMS SignedData against detached_content. */
int cms_verify_detached_signed_data(const uint8_t *cms_der, size_t cms_len,
                                    const uint8_t *detached_content, size_t detached_len,
                                    const x509_cert_info_t *trusted_root);

#endif /* DIJUN_CMS_PKCS7_H */

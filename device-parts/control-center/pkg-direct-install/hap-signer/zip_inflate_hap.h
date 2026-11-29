/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_ZIP_INFLATE_HAP_H
#define DIJUN_ZIP_INFLATE_HAP_H

#include <stddef.h>
#include <stdint.h>

#define HAP_SUBBLOCK_APP_SIG  0x20000000U
#define HAP_SUBBLOCK_PROPERTY 0x20000001U
#define HAP_SUBBLOCK_PROFILE  0x20000002U
#define HAP_SUBBLOCK_CODESIGN 0x20000003U
#define HAP_MAX_SUBBLOCKS     16U

typedef struct {
    uint32_t type;
    uint32_t length;
    uint32_t offset; /* relative to sb_start */
} hap_subblock_desc_t;

typedef struct {
    size_t file_size;
    size_t eocd_off;
    size_t eocd_size;
    size_t cd_off;
    size_t cd_size;
    size_t sb_start;
    int has_sb;
    uint32_t sb_version;
    uint32_t sub_count;
    hap_subblock_desc_t subs[HAP_MAX_SUBBLOCKS];
} hap_layout_t;

int hap_parse_layout(const uint8_t *data, size_t len, hap_layout_t *out);
const hap_subblock_desc_t *hap_find_subblock(const hap_layout_t *lay, uint32_t type);

/* Extract named entry from ZIP Central Directory (STORE=0 or DEFLATE=8) */
int hap_extract_entry(const uint8_t *data, const hap_layout_t *lay,
                      const char *entry_name, size_t max_uncomp,
                      uint8_t **out_buf, size_t *out_len);

/* Exposed for direct RFC 1951 inflate unit testing */
int rfc1951_inflate(const uint8_t *src, size_t src_len, size_t expected_or_max,
                    uint8_t **dst_out, size_t *dst_len_out);

/* Compute OHOS HAP Signing Block v3 Merkle SHA-256 digest (optional codesign block hashed before profile) */
int hap_compute_merkle_sha256_ex(const uint8_t *data, const hap_layout_t *lay,
                                 const uint8_t *codesign_bytes, size_t codesign_len,
                                 const uint8_t *p7b_bytes, size_t p7b_len,
                                 uint8_t digest_out[32]);

int hap_compute_merkle_sha256(const uint8_t *data, const hap_layout_t *lay,
                              const uint8_t *p7b_bytes, size_t p7b_len,
                              uint8_t digest_out[32]);

/* Encode 52-byte HAP digest header for AppSignature eContent */
void hap_encode_econtent_52(const uint8_t digest[32], uint8_t out[52]);
int hap_decode_econtent_52(const uint8_t *buf, size_t len, uint8_t digest_out[32]);

/* Assemble signed HAP atomically via temp file + rename (3 blocks if codesign_der != NULL) */
int hap_write_signed_ex(const char *out_path,
                        const uint8_t *orig_data, const hap_layout_t *lay,
                        const uint8_t *codesign_der, size_t codesign_len,
                        const uint8_t *p7b_der, size_t p7b_len,
                        const uint8_t *appsig_der, size_t appsig_len);

int hap_write_signed(const char *out_path,
                     const uint8_t *orig_data, const hap_layout_t *lay,
                     const uint8_t *p7b_der, size_t p7b_len,
                     const uint8_t *appsig_der, size_t appsig_len);

#endif /* DIJUN_ZIP_INFLATE_HAP_H */

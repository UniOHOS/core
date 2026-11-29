/* SPDX-License-Identifier: Apache-2.0
 * lz4_tiny.h - Pure C11 memory-safe LZ4 raw block & LZ4-legacy (0x184C2102)
 * decompressor for Stage-1 init ramdisk unpacking and DSOT v2.1 chunks.
 */
#ifndef DIJUN_COMMON_LZ4_TINY_H
#define DIJUN_COMMON_LZ4_TINY_H

#include <stddef.h>
#include <stdint.h>

#define DIJUN_LZ4_LEGACY_MAGIC   0x184C2102U
#define DIJUN_LZ4_LEGACY_BLKMAX  (8U * 1024U * 1024U)

/* Decompress a single raw LZ4 block into dst[0..dst_cap).
 * Returns exact decompressed byte count >= 0, or < 0 on corrupt/bounds error.
 */
int dijun_lz4_decompress_block(const uint8_t *src, size_t src_len,
                               uint8_t *dst, size_t dst_cap);

/* Decompress an LZ4-legacy stream (magic 02 21 4c 18, produced by
 * `lz4 -l -12 --favor-decSpeed`). Allocates output buffer via malloc;
 * caller owns *out_buf. Enforces max_out_bytes ceiling.
 */
int dijun_lz4_legacy_decompress(const uint8_t *src, size_t src_len,
                                size_t max_out_bytes,
                                uint8_t **out_buf, size_t *out_len);

#endif

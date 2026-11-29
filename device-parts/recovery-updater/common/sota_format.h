/* SPDX-License-Identifier: Apache-2.0
 * sota_format.h - Sovereign Self-Signed Lossless OTA v2.1 ("DSOT") Wire Format
 *
 * File Layout (Little-Endian):
 *   [0 .. 72)                     : dsot_header_t (72 bytes)
 *     [0..4)   magic              : "DSOT"
 *     [4..8)   version            : 21 (DSOT_VERSION_V2_1) or 2
 *     [8..12)  sig_scheme         : 1=RSA4096-PSS-SHA256, 2=RSA4096-PKCS1v15-SHA256
 *     [12..16) flags              : DSOT_FLAG_ZERO_DATA_WIPE (POWERWASH forbidden!)
 *     [16..24) target_slot[8]     : "_b\0..."
 *     [24..28) manifest_len       : bytes
 *     [28..32) sig_len            : 512
 *     [32..36) num_targets        : 1..16
 *     [36..40) anti_rollback_seq  : monotonically increasing security sequence (signed in [0..40))
 *     [40..72) manifest_sha256    : SHA-256 over binary manifest
 *   [72 .. 72 + manifest_len)     : Binary manifest (num_targets * target_hdr + chunks)
 *   [72 + mlen .. + 512)          : RSA-4096 signature over SHA-256(hdr[0..40] || manifest)
 *   [data_base .. EOF)            : Concatenated chunk blobs (64KB default chunks)
 */
#ifndef DIJUN_SOTA_FORMAT_H
#define DIJUN_SOTA_FORMAT_H

#include <stdint.h>

#define DSOT_MAGIC                "DSOT"
#define DSOT_VERSION_V2           2U
#define DSOT_VERSION_V2_1         21U
#define DSOT_HDR_SIZE             72U
#define DSOT_SIGNED_HDR_PREFIX    40U
#define DSOT_RSA4096_SIG_LEN      512U
#define DSOT_DEFAULT_CHUNK_SIZE   65536U

#define DSOT_SIG_RSA4096_PSS      1U
#define DSOT_SIG_RSA4096_PKCS1    2U

#define DSOT_FLAG_ZERO_DATA_WIPE  (1U << 0)
#define DSOT_FLAG_POWERWASH       (1U << 1) /* STRICTLY FORBIDDEN */
#define DSOT_FLAG_ATOMIC_MULTI    (1U << 2)
#define DSOT_FLAG_ENFORCE_ARB     (1U << 3) /* Enforce anti_rollback_seq >= device min_seq */

#define DSOT_KIND_VENDOR_BOOT_B   1U
#define DSOT_KIND_SUPER_B_LOG     2U
#define DSOT_KIND_DIJUN_EXT       3U
#define DSOT_KIND_BOOT_CHAIN_B    4U /* boot_b / init_boot_b / recovery_b / dtbo_b */

#define DSOT_TGT_FLAG_INCREMENTAL (1U << 0)

#define DSOT_COMP_RAW             0U
#define DSOT_COMP_ZSTD            1U
#define DSOT_COMP_ZERO            2U
#define DSOT_COMP_COPY_BASE       3U
#define DSOT_COMP_LZ4_RAW         4U /* Pure C11 LZ4 block for fast static recovery */

#define DSOT_TARGET_HDR_SIZE      280U
#define DSOT_CHUNK_ENTRY_SIZE     56U

#define DSOT_MAX_TARGETS          16U
#define DSOT_MAX_CHUNKS_PER_TGT   65536U
#define DSOT_MAX_MANIFEST_BYTES   (4U * 1024U * 1024U)
#define DSOT_MAX_CHUNK_BYTES      (4U * 1024U * 1024U)

#endif

/* SPDX-License-Identifier: Apache-2.0 */
#include "dijun_bionic_abi.h"
#include "dijun_host_shim_abi.h"
#include "dijun_mali_trace.h"
#include "dijun_ohos_wsi_bridge.h"
#include "dijun_tcb.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Android 15 Stable-C AIMapper v5 structs verified against mapper.xring.so & libGLES_mali.so */
#define DIJUN_AIMAPPER_VERSION_5 5U

enum aimapper_error {
    AIMAPPER_ERROR_NONE            = 0,
    AIMAPPER_ERROR_BAD_DESCRIPTOR  = 1,
    AIMAPPER_ERROR_BAD_BUFFER      = 2,
    AIMAPPER_ERROR_BAD_VALUE       = 3,
    AIMAPPER_ERROR_NO_RESOURCES    = 5,
    AIMAPPER_ERROR_UNSUPPORTED     = 7
};
_Static_assert(AIMAPPER_ERROR_NONE == 0 && AIMAPPER_ERROR_BAD_DESCRIPTOR == 1 &&
               AIMAPPER_ERROR_BAD_BUFFER == 2 && AIMAPPER_ERROR_BAD_VALUE == 3 &&
               AIMAPPER_ERROR_NO_RESOURCES == 5 && AIMAPPER_ERROR_UNSUPPORTED == 7,
               "AIMapper_Error must match AOSP/OS4 [0, 1, 2, 3, 5, 7]");

enum aimapper_std_metadata_type {
    STD_META_BUFFER_ID             = 1,
    STD_META_NAME                  = 2,
    STD_META_WIDTH                 = 3,
    STD_META_HEIGHT                = 4,
    STD_META_LAYER_COUNT           = 5,
    STD_META_PIXEL_FORMAT_REQ      = 6,
    STD_META_PIXEL_FORMAT_FOURCC   = 7,
    STD_META_PIXEL_FORMAT_MODIFIER = 8,
    STD_META_USAGE                 = 9,
    STD_META_ALLOCATION_SIZE       = 10,
    STD_META_PROTECTED_CONTENT     = 11,
    STD_META_COMPRESSION           = 12,
    STD_META_INTERLACED            = 13,
    STD_META_CHROMA_SITING         = 14,
    STD_META_PLANE_LAYOUTS         = 15,
    STD_META_CROP                  = 16,
    STD_META_DATASPACE             = 17,
    STD_META_BLEND_MODE            = 18,
    STD_META_SMPTE2086             = 19,
    STD_META_CTA861_3              = 20,
    STD_META_SMPTE2094_40          = 21,
    STD_META_STRIDE                = 23
};

/* AIDL PlaneLayoutComponentType values (android.hardware.graphics.common.PlaneLayoutComponentType) */
#define PL_COMP_Y   (1LL << 0)
#define PL_COMP_CB  (1LL << 1)
#define PL_COMP_CR  (1LL << 2)
#define PL_COMP_R   (1LL << 10)
#define PL_COMP_G   (1LL << 11)
#define PL_COMP_B   (1LL << 12)
#define PL_COMP_A   (1LL << 30)

#define STD_META_TYPE_DESC_STR   "android.hardware.graphics.common.StandardMetadataType"
#define ARM_META_TYPE_DESC_STR   "arm.graphics.ArmMetadataType"
#define XRING_META_TYPE_DESC_STR "xring.graphics.XringMetadataType"
#define COMP_TYPE_DESC_STR       "android.hardware.graphics.common.Compression"
#define ARM_COMP_TYPE_DESC_STR   "arm.graphics.Compression"
#define INTERLACED_DESC_STR      "android.hardware.graphics.common.Interlaced"
#define CHROMA_SITING_DESC_STR   "android.hardware.graphics.common.ChromaSiting"
#define PLANE_COMP_DESC_STR      "android.hardware.graphics.common.PlaneLayoutComponentType"

typedef struct aimapper_metadata_type_desc {
    aimapper_metadata_type_t metadataType;
    const char              *description;
    uint8_t                  isGettable;
    uint8_t                  isSettable;
    uint8_t                  reserved[38];
} aimapper_metadata_type_desc_t;
_Static_assert(sizeof(aimapper_metadata_type_desc_t) == 0x40,
               "AIMapper_MetadataTypeDescription must be 64B (Mali 0x1086860)");

typedef void (*aimapper_dump_cb_t)(void *ctx, aimapper_metadata_type_t type,
                                   const void *value, size_t value_size);
typedef void (*aimapper_begin_dump_cb_t)(void *ctx);

/* 128-byte AIMapper struct layout matching mapper.xring.so offsets +0x00..+0x78 */
typedef struct dijun_aimapper_v5 {
    uint32_t version;                                                               /* +0x00 */
    uint32_t pad0;                                                                  /* +0x04 */
    int (*importBuffer)(const void *raw_handle, void **out_buf);                    /* +0x08 */
    int (*freeBuffer)(void *buf);                                                   /* +0x10 */
    int (*getTransportSize)(void *buf, uint32_t *outFds, uint32_t *outInts);        /* +0x18 */
    int (*lock)(void *buf, uint64_t cpuUsage, aimapper_rect_t region,
                int acquireFence, void **outData);                                  /* +0x20 */
    int (*unlock)(void *buf, int *releaseFence);                                    /* +0x28 */
    int (*flushLockedBuffer)(void *buf);                                            /* +0x30 */
    int (*rereadLockedBuffer)(void *buf);                                           /* +0x38 */
    int32_t (*getMetadata)(void *buf, aimapper_metadata_type_t type,
                           void *outData, size_t outDataSize);                      /* +0x40 */
    int32_t (*getStandardMetadata)(void *buf, int64_t stdType,
                                   void *outData, size_t outDataSize);              /* +0x48 */
    int (*setMetadata)(void *buf, aimapper_metadata_type_t type,
                       const void *metadata, size_t metadataSize);                  /* +0x50 */
    int (*setStandardMetadata)(void *buf, int64_t stdType,
                               const void *metadata, size_t metadataSize);          /* +0x58 */
    int (*listSupportedMetadataTypes)(const aimapper_metadata_type_desc_t **outList,
                                      size_t *outCount);                            /* +0x60 */
    int (*dumpBuffer)(void *buf, aimapper_dump_cb_t cb, void *ctx);                 /* +0x68 */
    int (*dumpAllBuffers)(aimapper_begin_dump_cb_t beginCb,
                          aimapper_dump_cb_t cb, void *ctx);                        /* +0x70 */
    int (*getReservedRegion)(void *buf, void **outRegion, uint64_t *outSize);       /* +0x78 */
} dijun_aimapper_v5_t;

_Static_assert(sizeof(dijun_aimapper_v5_t) == 0x80, "AIMapper v5 struct must be 128B");
_Static_assert(offsetof(dijun_aimapper_v5_t, importBuffer) == 0x08, "slot +0x08");
_Static_assert(offsetof(dijun_aimapper_v5_t, freeBuffer) == 0x10, "slot +0x10");
_Static_assert(offsetof(dijun_aimapper_v5_t, getTransportSize) == 0x18, "slot +0x18");
_Static_assert(offsetof(dijun_aimapper_v5_t, lock) == 0x20, "slot +0x20");
_Static_assert(offsetof(dijun_aimapper_v5_t, unlock) == 0x28, "slot +0x28");
_Static_assert(offsetof(dijun_aimapper_v5_t, getMetadata) == 0x40, "slot +0x40");
_Static_assert(offsetof(dijun_aimapper_v5_t, getStandardMetadata) == 0x48, "slot +0x48");
_Static_assert(offsetof(dijun_aimapper_v5_t, setMetadata) == 0x50, "slot +0x50");
_Static_assert(offsetof(dijun_aimapper_v5_t, listSupportedMetadataTypes) == 0x60, "slot +0x60");
_Static_assert(offsetof(dijun_aimapper_v5_t, getReservedRegion) == 0x78, "slot +0x78");

uint32_t ANDROID_HAL_MAPPER_VERSION = DIJUN_AIMAPPER_VERSION_5;

static int v5_importBuffer(const void *raw_handle, void **out_buf) {
    if (!raw_handle || !out_buf) return AIMAPPER_ERROR_BAD_VALUE;
    int rc = dijun_ohos_import_handle((const bionic_native_handle_t *)raw_handle, out_buf);
    return (rc == 0) ? AIMAPPER_ERROR_NONE : AIMAPPER_ERROR_NO_RESOURCES;
}

static int v5_freeBuffer(void *buf) {
    if (!buf) return AIMAPPER_ERROR_BAD_BUFFER;
    return (dijun_ohos_free_handle(buf) == 0) ? AIMAPPER_ERROR_NONE : AIMAPPER_ERROR_BAD_BUFFER;
}

static int v5_getTransportSize(void *buf, uint32_t *outFds, uint32_t *outInts) {
    const bionic_native_handle_t *nh = (const bionic_native_handle_t *)buf;
    if (!nh || !outFds || !outInts) return AIMAPPER_ERROR_BAD_BUFFER;
    *outFds = (uint32_t)(nh->numFds >= 0 ? nh->numFds : 0);
    *outInts = (uint32_t)(nh->numInts >= 0 ? nh->numInts : 0);
    return AIMAPPER_ERROR_NONE;
}

static int v5_lock(void *buf, uint64_t cpuUsage, aimapper_rect_t region,
                   int acquireFence, void **outData) {
    int rc = dijun_ohos_lock_handle(buf, cpuUsage, region.left, region.top,
                                    region.right, region.bottom, acquireFence, outData);
    return (rc == 0) ? AIMAPPER_ERROR_NONE : AIMAPPER_ERROR_BAD_VALUE;
}

static int v5_unlock(void *buf, int *releaseFence) {
    int rc = dijun_ohos_unlock_handle(buf, releaseFence);
    return (rc == 0) ? AIMAPPER_ERROR_NONE : AIMAPPER_ERROR_BAD_BUFFER;
}

static int v5_flushLockedBuffer(void *buf) {
    (void)buf;
    return AIMAPPER_ERROR_NONE;
}

static int v5_rereadLockedBuffer(void *buf) {
    (void)buf;
    return AIMAPPER_ERROR_NONE;
}

/* Exact AOSP Gralloc4 ByteStream encoders (verified against libGLES_mali.so 0x108604c..0x1087700) */
typedef struct byte_writer {
    uint8_t *buf;
    size_t   cap;
    size_t   off;
} byte_writer_t;

static void bw_u32(byte_writer_t *w, uint32_t v) {
    if (w->off + 4U <= w->cap) memcpy(w->buf + w->off, &v, 4U);
    w->off += 4U;
}

static void bw_u64(byte_writer_t *w, uint64_t v) {
    if (w->off + 8U <= w->cap) memcpy(w->buf + w->off, &v, 8U);
    w->off += 8U;
}

static void bw_str(byte_writer_t *w, const char *s) {
    size_t n = s ? strlen(s) : 0U;
    bw_u64(w, (uint64_t)n);
    if (n > 0U && w->off + n <= w->cap) {
        memcpy(w->buf + w->off, s, n);
    }
    w->off += n;
}

static void bw_ext_type(byte_writer_t *w, const char *name, int64_t val) {
    bw_str(w, name);
    bw_u64(w, (uint64_t)val);
}

static void bw_plane_comp(byte_writer_t *w, int64_t comp_type, int64_t off_bits, int64_t sz_bits) {
    bw_ext_type(w, PLANE_COMP_DESC_STR, comp_type);
    bw_u64(w, (uint64_t)off_bits);
    bw_u64(w, (uint64_t)sz_bits);
}

static void afbc_plane_alloc_dims(uint64_t w, uint64_t h, uint64_t mod,
                                  uint64_t *out_w, uint64_t *out_h) {
    if (mod == DIJUN_DRM_FORMAT_MOD_LINEAR) {
        *out_w = w;
        *out_h = h;
        return;
    }
    uint64_t sb = mod & 0xFULL;
    int tiled = ((mod & DIJUN_AFBC_MOD_TILED) != 0ULL);
    uint64_t ax = (sb == DIJUN_AFBC_MOD_BLOCK_32x8) ? (tiled ? 256ULL : 32ULL) : (tiled ? 128ULL : 16ULL);
    uint64_t ay = (sb == DIJUN_AFBC_MOD_BLOCK_32x8) ? (tiled ? 64ULL : 8ULL) : (tiled ? 128ULL : 16ULL);
    *out_w = ((w + ax - 1ULL) / ax) * ax;
    *out_h = ((h + ay - 1ULL) / ay) * ay;
}

static void encode_plane_layouts_gralloc4(byte_writer_t *w, const dijun_shim_buffer_meta_t *m) {
    uint32_t fmt = m->ohos_format;
    uint64_t width = m->width;
    uint64_t height = m->height;
    uint64_t plane_w = width;
    uint64_t plane_h = height;
    afbc_plane_alloc_dims(width, height, m->drm_modifier, &plane_w, &plane_h);
    uint64_t chroma_w = (width + 1ULL) / 2ULL;
    uint64_t chroma_h = (height + 1ULL) / 2ULL;

    /* DPU D1+ AFBC YUV (NV12 / P010) single-plane merged layout contract */
    if (m->drm_modifier != DIJUN_DRM_FORMAT_MOD_LINEAR &&
        (fmt == DIJUN_OHOS_FMT_YCBCR_420_SP || fmt == DIJUN_OHOS_FMT_YCBCR_P010)) {
        int64_t cbits = (fmt == DIJUN_OHOS_FMT_YCBCR_P010) ? 10 : 8;
        bw_u64(w, 1ULL);
        bw_u64(w, 3ULL);
        bw_plane_comp(w, PL_COMP_Y, 0, cbits);
        bw_plane_comp(w, PL_COMP_CB, cbits, cbits);
        bw_plane_comp(w, PL_COMP_CR, cbits * 2, cbits);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, 0ULL);
        bw_u64(w, m->plane_strides[0]);
        bw_u64(w, plane_w);
        bw_u64(w, plane_h);
        bw_u64(w, m->plane_sizes[0]);
        bw_u64(w, 1ULL);
        bw_u64(w, 1ULL);
        return;
    }

    if (fmt == DIJUN_OHOS_FMT_YCBCR_420_SP || fmt == DIJUN_OHOS_FMT_YCRCB_420_SP) {
        /* NV12 (24) / NV21 (25): 2 planes, 8-bit Y + 16-bit interleaved CbCr/CrCb */
        int is_nv21 = (fmt == DIJUN_OHOS_FMT_YCRCB_420_SP);
        bw_u64(w, 2ULL);
        /* Plane 0: Y */
        bw_u64(w, 1ULL);
        bw_plane_comp(w, PL_COMP_Y, 0, 8);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, 8ULL);
        bw_u64(w, m->plane_strides[0]);
        bw_u64(w, width);
        bw_u64(w, height);
        bw_u64(w, m->plane_sizes[0]);
        bw_u64(w, 1ULL);
        bw_u64(w, 1ULL);
        /* Plane 1: Interleaved UV / VU */
        bw_u64(w, 2ULL);
        bw_plane_comp(w, PL_COMP_CB, is_nv21 ? 8 : 0, 8);
        bw_plane_comp(w, PL_COMP_CR, is_nv21 ? 0 : 8, 8);
        bw_u64(w, m->plane_offsets[1]);
        bw_u64(w, 16ULL);
        bw_u64(w, m->plane_strides[1]);
        bw_u64(w, chroma_w);
        bw_u64(w, chroma_h);
        bw_u64(w, m->plane_sizes[1]);
        bw_u64(w, 2ULL);
        bw_u64(w, 2ULL);
        return;
    }

    if (fmt == DIJUN_OHOS_FMT_YCBCR_P010 || fmt == DIJUN_OHOS_FMT_YCRCB_P010) {
        /* P010 (35 / 36): 2 planes, MSB-aligned 10-bit [15:6] in 16-bit words */
        int is_crcb = (fmt == DIJUN_OHOS_FMT_YCRCB_P010);
        bw_u64(w, 2ULL);
        /* Plane 0: Y (10 bits at bit offset 6, 16-bit sample increment) */
        bw_u64(w, 1ULL);
        bw_plane_comp(w, PL_COMP_Y, 6, 10);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, 16ULL);
        bw_u64(w, m->plane_strides[0]);
        bw_u64(w, width);
        bw_u64(w, height);
        bw_u64(w, m->plane_sizes[0]);
        bw_u64(w, 1ULL);
        bw_u64(w, 1ULL);
        /* Plane 1: CbCr (10 bits each at bit offsets 6 and 22, 32-bit sample increment) */
        bw_u64(w, 2ULL);
        bw_plane_comp(w, PL_COMP_CB, is_crcb ? 22 : 6, 10);
        bw_plane_comp(w, PL_COMP_CR, is_crcb ? 6 : 22, 10);
        bw_u64(w, m->plane_offsets[1]);
        bw_u64(w, 32ULL);
        bw_u64(w, m->plane_strides[1]);
        bw_u64(w, chroma_w);
        bw_u64(w, chroma_h);
        bw_u64(w, m->plane_sizes[1]);
        bw_u64(w, 2ULL);
        bw_u64(w, 2ULL);
        return;
    }

    if (fmt == DIJUN_OHOS_FMT_YCBCR_420_P || fmt == DIJUN_OHOS_FMT_YCRCB_420_P) {
        /* I420 (28) / YV12 (29): 3 planes */
        int is_yv12 = (fmt == DIJUN_OHOS_FMT_YCRCB_420_P);
        bw_u64(w, 3ULL);
        bw_u64(w, 1ULL);
        bw_plane_comp(w, PL_COMP_Y, 0, 8);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, 8ULL);
        bw_u64(w, m->plane_strides[0]);
        bw_u64(w, width);
        bw_u64(w, height);
        bw_u64(w, m->plane_sizes[0]);
        bw_u64(w, 1ULL);
        bw_u64(w, 1ULL);

        for (uint32_t i = 1; i <= 2U; ++i) {
            int64_t ctype = (i == 1U) ? (is_yv12 ? PL_COMP_CR : PL_COMP_CB)
                                      : (is_yv12 ? PL_COMP_CB : PL_COMP_CR);
            bw_u64(w, 1ULL);
            bw_plane_comp(w, ctype, 0, 8);
            bw_u64(w, m->plane_offsets[i]);
            bw_u64(w, 8ULL);
            bw_u64(w, m->plane_strides[i]);
            bw_u64(w, chroma_w);
            bw_u64(w, chroma_h);
            bw_u64(w, m->plane_sizes[i]);
            bw_u64(w, 2ULL);
            bw_u64(w, 2ULL);
        }
        return;
    }

    /* Single-plane RGB / RGBA / RGB888 / ALPHA8 / FP16 / RGB565 / RGBA1010102 / BLOB */
    if (fmt == 1U) fmt = DIJUN_OHOS_FMT_RGBA_8888;
    else if (fmt == 2U) fmt = DIJUN_OHOS_FMT_RGBX_8888;
    bw_u64(w, 1ULL);
    if (fmt == DIJUN_OHOS_FMT_ALPHA_8) {
        bw_u64(w, 1ULL);
        bw_plane_comp(w, PL_COMP_R, 0, 8);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, (m->drm_modifier != 0ULL) ? 0ULL : 8ULL);
    } else if (fmt == DIJUN_OHOS_FMT_RGB_888) {
        bw_u64(w, 3ULL);
        bw_plane_comp(w, PL_COMP_R, 0, 8);
        bw_plane_comp(w, PL_COMP_G, 8, 8);
        bw_plane_comp(w, PL_COMP_B, 16, 8);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, (m->drm_modifier != 0ULL) ? 0ULL : 24ULL);
    } else if (fmt == DIJUN_OHOS_FMT_RGB_565 || fmt == DIJUN_OHOS_FMT_BGR_565) {
        bw_u64(w, 3ULL);
        bw_plane_comp(w, PL_COMP_R, 11, 5);
        bw_plane_comp(w, PL_COMP_G, 5, 6);
        bw_plane_comp(w, PL_COMP_B, 0, 5);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, (m->drm_modifier != 0ULL) ? 0ULL : 16ULL);
    } else if (fmt == DIJUN_OHOS_FMT_RGBA_1010102) {
        bw_u64(w, 4ULL);
        bw_plane_comp(w, PL_COMP_R, 0, 10);
        bw_plane_comp(w, PL_COMP_G, 10, 10);
        bw_plane_comp(w, PL_COMP_B, 20, 10);
        bw_plane_comp(w, PL_COMP_A, 30, 2);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, (m->drm_modifier != 0ULL) ? 0ULL : 32ULL);
    } else if (fmt == DIJUN_OHOS_FMT_RGBA16_FLOAT) {
        bw_u64(w, 4ULL);
        bw_plane_comp(w, PL_COMP_R, 0, 16);
        bw_plane_comp(w, PL_COMP_G, 16, 16);
        bw_plane_comp(w, PL_COMP_B, 32, 16);
        bw_plane_comp(w, PL_COMP_A, 48, 16);
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, (m->drm_modifier != 0ULL) ? 0ULL : 64ULL);
    } else if (fmt == DIJUN_OHOS_FMT_BLOB) {
        bw_u64(w, 0ULL);
        bw_u64(w, 0ULL);
        bw_u64(w, 8ULL);
    } else {
        int is_bgra = (fmt == DIJUN_OHOS_FMT_BGRA_8888 || fmt == DIJUN_OHOS_FMT_BGRX_8888);
        int has_a = (fmt != DIJUN_OHOS_FMT_RGBX_8888 && fmt != DIJUN_OHOS_FMT_BGRX_8888);
        bw_u64(w, has_a ? 4ULL : 3ULL);
        bw_plane_comp(w, PL_COMP_R, is_bgra ? 16 : 0, 8);
        bw_plane_comp(w, PL_COMP_G, 8, 8);
        bw_plane_comp(w, PL_COMP_B, is_bgra ? 0 : 16, 8);
        if (has_a) {
            bw_plane_comp(w, PL_COMP_A, 24, 8);
        }
        bw_u64(w, m->plane_offsets[0]);
        bw_u64(w, (m->drm_modifier != 0ULL) ? 0ULL : 32ULL);
    }
    bw_u64(w, m->plane_strides[0]);
    bw_u64(w, plane_w);
    bw_u64(w, plane_h);
    bw_u64(w, m->plane_sizes[0]);
    bw_u64(w, 1ULL);
    bw_u64(w, 1ULL);
}

static int encode_std_meta_payload(byte_writer_t *w, int64_t stdType, const dijun_shim_buffer_meta_t *m) {
    uint32_t aligned_stride_px = m->stride_px ? m->stride_px : (uint32_t)m->width;
    switch (stdType) {
    case STD_META_BUFFER_ID:
        bw_u64(w, m->buffer_id);
        return 0;
    case STD_META_NAME:
        bw_str(w, "dijun-ohos");
        return 0;
    case STD_META_WIDTH:
        bw_u64(w, m->width);
        return 0;
    case STD_META_HEIGHT:
        bw_u64(w, m->height);
        return 0;
    case STD_META_LAYER_COUNT:
        bw_u64(w, m->layer_count);
        return 0;
    case STD_META_PIXEL_FORMAT_REQ:
        bw_u32(w, m->android_format);
        return 0;
    case STD_META_PIXEL_FORMAT_FOURCC:
        bw_u32(w, m->drm_fourcc);
        return 0;
    case STD_META_PIXEL_FORMAT_MODIFIER:
        bw_u64(w, m->drm_modifier);
        return 0;
    case STD_META_USAGE:
        bw_u64(w, m->usage);
        return 0;
    case STD_META_ALLOCATION_SIZE:
        bw_u64(w, m->allocation_size);
        return 0;
    case STD_META_PROTECTED_CONTENT:
        bw_u64(w, (m->usage & BIONIC_AHB_USAGE_PROTECTED) ? 1ULL : 0ULL);
        return 0;
    case STD_META_COMPRESSION:
        if (m->drm_modifier != DIJUN_DRM_FORMAT_MOD_LINEAR) {
            /* OS4 mapper.xring.so arm.graphics.Compression: 0 = AFBC, 1 = AFRC */
            bw_ext_type(w, ARM_COMP_TYPE_DESC_STR,
                        ((m->drm_modifier >> 52) == 0x082ULL) ? 1LL : (int64_t)m->compression_value);
        } else {
            /* android.hardware.graphics.common.Compression: 0 = NONE */
            bw_ext_type(w, COMP_TYPE_DESC_STR, 0LL);
        }
        return 0;
    case STD_META_INTERLACED:
        bw_ext_type(w, INTERLACED_DESC_STR, (int64_t)m->interlaced_value);
        return 0;
    case STD_META_CHROMA_SITING:
        bw_ext_type(w, CHROMA_SITING_DESC_STR, (int64_t)m->chroma_h_siting);
        return 0;
    case STD_META_PLANE_LAYOUTS:
        for (uint32_t pi = 0U; pi < m->plane_count && pi < 3U; ++pi) {
            if (m->plane_offsets[pi] > m->allocation_size ||
                m->plane_sizes[pi] > m->allocation_size - m->plane_offsets[pi]) {
                return -AIMAPPER_ERROR_BAD_BUFFER;
            }
        }
        encode_plane_layouts_gralloc4(w, m);
        return 0;
    case STD_META_CROP:
        bw_u64(w, 1ULL);
        bw_u32(w, (uint32_t)m->crop_left);
        bw_u32(w, (uint32_t)m->crop_top);
        bw_u32(w, (uint32_t)m->crop_right);
        bw_u32(w, (uint32_t)m->crop_bottom);
        return 0;
    case STD_META_DATASPACE:
        bw_u32(w, m->dataspace);
        return 0;
    case STD_META_BLEND_MODE:
        bw_u32(w, 1U); /* PREMULTIPLIED */
        return 0;
    case STD_META_STRIDE:
        bw_u32(w, aligned_stride_px);
        return 0;
    default:
        return -AIMAPPER_ERROR_UNSUPPORTED;
    }
}

static int32_t v5_getStandardMetadata(void *buf, int64_t stdType,
                                      void *outData, size_t outDataSize) {
    const bionic_native_handle_t *nh = (const bionic_native_handle_t *)buf;
    dijun_shim_buffer_meta_t m;
    if (dijun_ohos_query_handle_meta(nh, &m) != 0) {
        return -AIMAPPER_ERROR_BAD_BUFFER;
    }

    uint8_t scratch[1024];
    byte_writer_t bw = { scratch, sizeof(scratch), 0U };
    if (encode_std_meta_payload(&bw, stdType, &m) != 0) {
        return -AIMAPPER_ERROR_UNSUPPORTED;
    }

    if (outData && outDataSize >= bw.off) {
        memcpy(outData, scratch, bw.off);
    }
    return (int32_t)bw.off;
}

/* libGLES_mali.so calls getMetadata (+0x40) for:
 *  - StandardMetadataType (0x1086aec -> 0x1087648): expects 69-byte Gralloc4 framing header + payload;
 *  - ArmMetadataType/XringMetadataType PLANE_FDS=1 (0xd1a018 -> 0xb3df0c / 0x1085c40): raw headerless
 *    int64_t count + int64_t fds[count] (16B RGBA / 24B NV12,P010 / 32B I420);
 *  - ArmMetadataType FORMAT_DATATYPE=2 (0xd19114 -> 0x10893d8): raw headerless int64_t 0 (8B). */
static int32_t v5_getMetadata(void *buf, aimapper_metadata_type_t type,
                              void *outData, size_t outDataSize) {
    if (!type.name) {
        return -AIMAPPER_ERROR_UNSUPPORTED;
    }
    const bionic_native_handle_t *nh = (const bionic_native_handle_t *)buf;
    dijun_shim_buffer_meta_t m;
    uint8_t scratch[1024];
    byte_writer_t bw = { scratch, sizeof(scratch), 0U };

    if ((strcmp(type.name, ARM_META_TYPE_DESC_STR) == 0 && type.value == 1) ||
        (strcmp(type.name, XRING_META_TYPE_DESC_STR) == 0 && type.value == 1)) {
        if (dijun_ohos_query_handle_meta(nh, &m) != 0 || m.dmabuf_fd < 0) {
            return -AIMAPPER_ERROR_BAD_BUFFER;
        }
        uint32_t cnt = (m.plane_count >= 1U && m.plane_count <= 3U) ? m.plane_count : 1U;
        bw_u64(&bw, (uint64_t)cnt);
        for (uint32_t i = 0; i < cnt; ++i) {
            bw_u64(&bw, (uint64_t)(int64_t)m.dmabuf_fd);
        }
    } else if (strcmp(type.name, ARM_META_TYPE_DESC_STR) == 0 && type.value == 2) {
        if (dijun_ohos_query_handle_meta(nh, &m) != 0) {
            return -AIMAPPER_ERROR_BAD_BUFFER;
        }
        bw_u64(&bw, 0ULL);
    } else {
        if (strstr(type.name, "StandardMetadataType") == NULL) {
            return -AIMAPPER_ERROR_UNSUPPORTED;
        }
        if (dijun_ohos_query_handle_meta(nh, &m) != 0) {
            return -AIMAPPER_ERROR_BAD_BUFFER;
        }
        bw_str(&bw, STD_META_TYPE_DESC_STR);
        bw_u64(&bw, (uint64_t)type.value);
        if (encode_std_meta_payload(&bw, type.value, &m) != 0) {
            return -AIMAPPER_ERROR_UNSUPPORTED;
        }
    }

    if (outData && outDataSize >= bw.off) {
        memcpy(outData, scratch, bw.off);
    }
    return (int32_t)bw.off;
}

static int v5_setMetadata(void *buf, aimapper_metadata_type_t type,
                          const void *metadata, size_t metadataSize) {
    (void)buf; (void)type; (void)metadata; (void)metadataSize;
    return AIMAPPER_ERROR_NONE;
}

static int v5_setStandardMetadata(void *buf, int64_t stdType,
                                  const void *metadata, size_t metadataSize) {
    (void)buf; (void)stdType; (void)metadata; (void)metadataSize;
    return AIMAPPER_ERROR_NONE;
}

static const aimapper_metadata_type_desc_t g_std_descs[] = {
    { { STD_META_TYPE_DESC_STR, STD_META_BUFFER_ID }, "id", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_NAME }, "name", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_WIDTH }, "width", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_HEIGHT }, "height", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_LAYER_COUNT }, "layers", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_PIXEL_FORMAT_REQ }, "format", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_PIXEL_FORMAT_FOURCC }, "fourcc", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_PIXEL_FORMAT_MODIFIER }, "mod", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_USAGE }, "usage", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_ALLOCATION_SIZE }, "size", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_PROTECTED_CONTENT }, "protected", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_COMPRESSION }, "compression", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_INTERLACED }, "interlaced", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_CHROMA_SITING }, "chroma_siting", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_PLANE_LAYOUTS }, "planes", 1, 0, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_CROP }, "crop", 1, 1, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_DATASPACE }, "dataspace", 1, 1, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_BLEND_MODE }, "blend", 1, 1, {0} },
    { { STD_META_TYPE_DESC_STR, STD_META_STRIDE }, "stride", 1, 0, {0} },
    { { ARM_META_TYPE_DESC_STR, 1 }, "arm_plane_fds", 1, 0, {0} },
    { { ARM_META_TYPE_DESC_STR, 2 }, "arm_format_datatype", 1, 0, {0} },
    { { XRING_META_TYPE_DESC_STR, 1 }, "xring_plane_fds", 1, 0, {0} },
};

static int v5_listSupportedMetadataTypes(const aimapper_metadata_type_desc_t **outList,
                                         size_t *outCount) {
    if (!outList || !outCount) return AIMAPPER_ERROR_BAD_VALUE;
    *outList = g_std_descs;
    *outCount = sizeof(g_std_descs) / sizeof(g_std_descs[0]);
    return AIMAPPER_ERROR_NONE;
}

static int v5_dumpBuffer(void *buf, aimapper_dump_cb_t cb, void *ctx) {
    (void)buf; (void)cb; (void)ctx;
    return AIMAPPER_ERROR_NONE;
}

static int v5_dumpAllBuffers(aimapper_begin_dump_cb_t bcb, aimapper_dump_cb_t cb, void *ctx) {
    (void)bcb; (void)cb; (void)ctx;
    return AIMAPPER_ERROR_NONE;
}

static int v5_getReservedRegion(void *buf, void **outRegion, uint64_t *outSize) {
    (void)buf;
    if (outRegion) *outRegion = NULL;
    if (outSize) *outSize = 0ULL;
    return AIMAPPER_ERROR_UNSUPPORTED;
}

static pthread_once_t g_v5_once = PTHREAD_ONCE_INIT;
static dijun_aimapper_v5_t g_v5_mapper;

static void init_v5_mapper_once(void) {
    g_v5_mapper.version = DIJUN_AIMAPPER_VERSION_5;
    g_v5_mapper.pad0 = 0U;
    g_v5_mapper.importBuffer = (int (*)(const void *, void **))dijun_tramp_wrap_host_fn((void *)v5_importBuffer);
    g_v5_mapper.freeBuffer = (int (*)(void *))dijun_tramp_wrap_host_fn((void *)v5_freeBuffer);
    g_v5_mapper.getTransportSize = (int (*)(void *, uint32_t *, uint32_t *))dijun_tramp_wrap_host_fn((void *)v5_getTransportSize);
    g_v5_mapper.lock = (int (*)(void *, uint64_t, aimapper_rect_t, int, void **))dijun_tramp_wrap_host_fn((void *)v5_lock);
    g_v5_mapper.unlock = (int (*)(void *, int *))dijun_tramp_wrap_host_fn((void *)v5_unlock);
    g_v5_mapper.flushLockedBuffer = (int (*)(void *))dijun_tramp_wrap_host_fn((void *)v5_flushLockedBuffer);
    g_v5_mapper.rereadLockedBuffer = (int (*)(void *))dijun_tramp_wrap_host_fn((void *)v5_rereadLockedBuffer);
    g_v5_mapper.getMetadata = (int32_t (*)(void *, aimapper_metadata_type_t, void *, size_t))dijun_tramp_wrap_host_fn((void *)v5_getMetadata);
    g_v5_mapper.getStandardMetadata = (int32_t (*)(void *, int64_t, void *, size_t))dijun_tramp_wrap_host_fn((void *)v5_getStandardMetadata);
    g_v5_mapper.setMetadata = (int (*)(void *, aimapper_metadata_type_t, const void *, size_t))dijun_tramp_wrap_host_fn((void *)v5_setMetadata);
    g_v5_mapper.setStandardMetadata = (int (*)(void *, int64_t, const void *, size_t))dijun_tramp_wrap_host_fn((void *)v5_setStandardMetadata);
    g_v5_mapper.listSupportedMetadataTypes = (int (*)(const aimapper_metadata_type_desc_t **, size_t *))dijun_tramp_wrap_host_fn((void *)v5_listSupportedMetadataTypes);
    g_v5_mapper.dumpBuffer = (int (*)(void *, aimapper_dump_cb_t, void *))dijun_tramp_wrap_host_fn((void *)v5_dumpBuffer);
    g_v5_mapper.dumpAllBuffers = (int (*)(aimapper_begin_dump_cb_t, aimapper_dump_cb_t, void *))dijun_tramp_wrap_host_fn((void *)v5_dumpAllBuffers);
    g_v5_mapper.getReservedRegion = (int (*)(void *, void **, uint64_t *))dijun_tramp_wrap_host_fn((void *)v5_getReservedRegion);
}

int AIMapper_loadIMapper(void **outIMapper) {
    if (!outIMapper) return AIMAPPER_ERROR_BAD_VALUE;
    pthread_once(&g_v5_once, init_v5_mapper_once);
    *outIMapper = &g_v5_mapper;
    dijun_trace_logf("AIMAPPER5", 0, "AIMapper_loadIMapper v5 -> %p", *outIMapper);
    return AIMAPPER_ERROR_NONE;
}

void *dijun_aimapper_v5_lookup_symbol(const char *name) {
    if (!name) return NULL;
    if (strcmp(name, "AIMapper_loadIMapper") == 0) {
        return dijun_tramp_wrap_host_fn((void *)AIMapper_loadIMapper);
    }
    if (strcmp(name, "ANDROID_HAL_MAPPER_VERSION") == 0) {
        return (void *)&ANDROID_HAL_MAPPER_VERSION;
    }
    return NULL;
}

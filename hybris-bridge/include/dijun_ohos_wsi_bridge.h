/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_OHOS_WSI_BRIDGE_H
#define DIJUN_OHOS_WSI_BRIDGE_H

#include <stddef.h>
#include <stdint.h>
#include "dijun_bionic_abi.h"
#include "dijun_host_shim_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Exact OpenHarmony 56-byte BufferHandle (native_window/buffer_handle.h) */
typedef struct dijun_ohos_buffer_handle {
    int32_t  fd;
    int32_t  width;
    int32_t  stride;
    int32_t  height;
    int32_t  size;
    int32_t  format;
    uint64_t usage;
    void    *virAddr;
    uint64_t phyAddr;
    uint32_t reserveFds;
    uint32_t reserveInts;
    int32_t  reserve[0];
} dijun_ohos_buffer_handle_t;

#if defined(__cplusplus)
static_assert(sizeof(dijun_ohos_buffer_handle_t) == 56U, "OHOS BufferHandle must be 56B");
static_assert(offsetof(dijun_ohos_buffer_handle_t, virAddr) == 0x20U, "virAddr @ +0x20");
static_assert(offsetof(dijun_ohos_buffer_handle_t, phyAddr) == 0x28U, "phyAddr @ +0x28");
static_assert(offsetof(dijun_ohos_buffer_handle_t, reserveFds) == 0x30U, "reserveFds @ +0x30");
static_assert(offsetof(dijun_ohos_buffer_handle_t, reserveInts) == 0x34U, "reserveInts @ +0x34");
static_assert(offsetof(dijun_ohos_buffer_handle_t, reserve) == 0x38U, "reserve @ +0x38");
#else
_Static_assert(sizeof(dijun_ohos_buffer_handle_t) == 56U, "OHOS BufferHandle must be 56B");
_Static_assert(offsetof(dijun_ohos_buffer_handle_t, virAddr) == 0x20U, "virAddr @ +0x20");
_Static_assert(offsetof(dijun_ohos_buffer_handle_t, phyAddr) == 0x28U, "phyAddr @ +0x28");
_Static_assert(offsetof(dijun_ohos_buffer_handle_t, reserveFds) == 0x30U, "reserveFds @ +0x30");
_Static_assert(offsetof(dijun_ohos_buffer_handle_t, reserveInts) == 0x34U, "reserveInts @ +0x34");
_Static_assert(offsetof(dijun_ohos_buffer_handle_t, reserve) == 0x38U, "reserve @ +0x38");
#endif

typedef struct dijun_ohos_rect {
    int32_t  x;
    int32_t  y;
    uint32_t w;
    uint32_t h;
} dijun_ohos_rect_t;

typedef struct dijun_ohos_region {
    dijun_ohos_rect_t *rects;
    int32_t            rectNumber;
} dijun_ohos_region_t;

typedef struct dijun_ohos_native_buffer_config {
    int32_t width;
    int32_t height;
    int32_t format;
    int32_t usage;
    int32_t stride;
} dijun_ohos_native_buffer_config_t;

/* Exact NativeWindowOperation opcodes from OHOS external_window.h */
enum dijun_ohos_nw_op {
    DIJUN_OHOS_SET_BUFFER_GEOMETRY = 0,
    DIJUN_OHOS_GET_BUFFER_GEOMETRY = 1,
    DIJUN_OHOS_GET_FORMAT          = 2,
    DIJUN_OHOS_SET_FORMAT          = 3,
    DIJUN_OHOS_GET_USAGE           = 4,
    DIJUN_OHOS_SET_USAGE           = 5,
    DIJUN_OHOS_SET_STRIDE          = 6,
    DIJUN_OHOS_GET_STRIDE          = 7,
    DIJUN_OHOS_SET_SWAP_INTERVAL   = 8,
    DIJUN_OHOS_GET_SWAP_INTERVAL   = 9,
    DIJUN_OHOS_SET_TIMEOUT         = 10,
    DIJUN_OHOS_GET_TIMEOUT         = 11,
    DIJUN_OHOS_SET_COLOR_GAMUT     = 12,
    DIJUN_OHOS_GET_COLOR_GAMUT     = 13,
    DIJUN_OHOS_SET_TRANSFORM       = 14,
    DIJUN_OHOS_GET_TRANSFORM       = 15,
    DIJUN_OHOS_SET_UI_TIMESTAMP    = 16
};

/* Exact OH_NativeBuffer_Format opcodes from OHOS buffer_common.h */
enum dijun_ohos_pixel_fmt {
    DIJUN_OHOS_FMT_RGB_565        = 3,
    DIJUN_OHOS_FMT_ALPHA_8        = 10,
    DIJUN_OHOS_FMT_RGBX_8888      = 11,
    DIJUN_OHOS_FMT_RGBA_8888      = 12,
    DIJUN_OHOS_FMT_RGB_888        = 13,
    DIJUN_OHOS_FMT_BGR_565        = 14,
    DIJUN_OHOS_FMT_BGRX_8888      = 19,
    DIJUN_OHOS_FMT_BGRA_8888      = 20,
    DIJUN_OHOS_FMT_YCBCR_420_SP   = 24, /* NV12 */
    DIJUN_OHOS_FMT_YCRCB_420_SP   = 25, /* NV21 */
    DIJUN_OHOS_FMT_YCBCR_420_P    = 28, /* I420 */
    DIJUN_OHOS_FMT_YCRCB_420_P    = 29, /* YV12 */
    DIJUN_OHOS_FMT_RGBA_1010102   = 34,
    DIJUN_OHOS_FMT_YCBCR_P010     = 35,
    DIJUN_OHOS_FMT_YCRCB_P010     = 36,
    DIJUN_OHOS_FMT_BLOB           = 38,
    DIJUN_OHOS_FMT_RGBA16_FLOAT   = 39
};

/* Exact OH_NativeBuffer_TransformType opcodes from OHOS buffer_common.h */
enum dijun_ohos_transform_type {
    DIJUN_OHOS_ROTATE_NONE       = 0,  /* 0 deg */
    DIJUN_OHOS_ROTATE_90         = 1,  /* 90 deg CCW (== 270 deg CW) */
    DIJUN_OHOS_ROTATE_180        = 2,  /* 180 deg */
    DIJUN_OHOS_ROTATE_270        = 3,  /* 270 deg CCW (== 90 deg CW) */
    DIJUN_OHOS_FLIP_H            = 4,
    DIJUN_OHOS_FLIP_V            = 5,
    DIJUN_OHOS_FLIP_H_ROT90      = 6,  /* Flip H then 90 deg CCW */
    DIJUN_OHOS_FLIP_V_ROT90      = 7,  /* Flip V then 90 deg CCW */
    DIJUN_OHOS_FLIP_H_ROT180     = 8,  /* Flip H then 180 deg */
    DIJUN_OHOS_FLIP_V_ROT180     = 9,  /* Flip V then 180 deg */
    DIJUN_OHOS_FLIP_H_ROT270     = 10, /* Flip H then 270 deg CCW (== Flip H + 90 CW) */
    DIJUN_OHOS_FLIP_V_ROT270     = 11  /* Flip V then 270 deg CCW (== Flip V + 90 CW) */
};

/* Android NATIVE_WINDOW_TRANSFORM_* / HAL_TRANSFORM_* bitmasks (system/window.h) */
#define DIJUN_AND_TRANSFORM_NONE    0
#define DIJUN_AND_TRANSFORM_FLIP_H  1
#define DIJUN_AND_TRANSFORM_FLIP_V  2
#define DIJUN_AND_TRANSFORM_ROT_180 3
#define DIJUN_AND_TRANSFORM_ROT_90  4  /* 90 deg CW (applied after FLIP_H/FLIP_V) */
#define DIJUN_AND_TRANSFORM_ROT_270 7  /* 270 deg CW */

/* Exact OH_NativeBuffer_Usage bits from OHOS native_buffer.h */
#define DIJUN_HBM_USE_CPU_READ        (1ULL << 0)
#define DIJUN_HBM_USE_CPU_WRITE       (1ULL << 1)
#define DIJUN_HBM_USE_MEM_DMA         (1ULL << 3)
#define DIJUN_HBM_USE_MEM_MMZ_CACHE   (1ULL << 5)
#define DIJUN_HBM_USE_HW_RENDER       (1ULL << 8)
#define DIJUN_HBM_USE_HW_TEXTURE      (1ULL << 9)
#define DIJUN_HBM_USE_HW_COMPOSER     (1ULL << 10)
#define DIJUN_HBM_USE_VIDEO_ENCODER   (1ULL << 14)
#define DIJUN_HBM_USE_VIDEO_DECODER   (1ULL << 15)
#define DIJUN_HBM_USE_CPU_READ_OFTEN  (1ULL << 16)

/* DRM modifier & BufferHandle reserve[0] explicit modifier tags ('DMOD' / 'DJMD') */
#define DIJUN_BH_RESERVE_MOD_MAGIC     0x444D4F44
#define DIJUN_BH_RESERVE_MOD_MAGIC_ALT 0x444A4D44
#define DIJUN_DRM_FORMAT_MOD_LINEAR    0ULL
#define DIJUN_DRM_FORMAT_MOD_ARM_AFBC(afbc) ((0x08ULL << 56) | ((uint64_t)(afbc) & 0x000fffffffffffffULL))
#define DIJUN_DRM_FORMAT_MOD_ARM_AFRC(afrc) ((0x08ULL << 56) | (0x02ULL << 52) | ((uint64_t)(afrc) & 0x000fffffffffffffULL))
#define DIJUN_AFBC_MOD_BLOCK_16x16     (1ULL << 0)
#define DIJUN_AFBC_MOD_BLOCK_32x8      (2ULL << 0)
#define DIJUN_AFBC_MOD_BLOCK_64x4      (3ULL << 0)
#define DIJUN_AFBC_MOD_YTR             (1ULL << 4)
#define DIJUN_AFBC_MOD_SPLIT           (1ULL << 5)
#define DIJUN_AFBC_MOD_SPARSE          (1ULL << 6)
#define DIJUN_AFBC_MOD_CBR             (1ULL << 7)
#define DIJUN_AFBC_MOD_TILED           (1ULL << 8)
#define DIJUN_AFBC_MOD_SC              (1ULL << 9)
#define DIJUN_AFBC_MOD_DB              (1ULL << 10)
#define DIJUN_AFBC_MOD_BCH             (1ULL << 11)
#define DIJUN_AFBC_MOD_USM             (1ULL << 12)

/* OS4 vendor::arm::gralloc::properties::no_afbc_usage_flags / mask (SPEC-DPU-D1P-OS4-618.md) */
#define DIJUN_NO_AFBC_USAGE_FLAG       0x20000000ULL
#define DIJUN_NO_AFBC_USAGE_MASK       0x60000000ULL
#define DIJUN_AFRC_USAGE_CLEAR_MASK    0x0180000070000000ULL

/* Dynamically resolved / mock-injectable OHOS libsurface.z.so ops */
typedef struct dijun_ohos_surface_ops {
    int32_t (*nw_ref)(void *obj);
    int32_t (*nw_unref)(void *obj);
    int32_t (*nw_handle_opt)(void *window, int code, ...);
    int32_t (*nw_request_buffer)(void *window, void **out_nwb, int *out_fence);
    int32_t (*nw_flush_buffer)(void *window, void *nwb, int fence, dijun_ohos_region_t region);
    int32_t (*nw_abort_buffer)(void *window, void *nwb);
    dijun_ohos_buffer_handle_t *(*nw_get_buffer_handle)(void *nwb);
    void   *(*nb_alloc)(const dijun_ohos_native_buffer_config_t *cfg);
    int32_t (*nb_ref)(void *nb);
    int32_t (*nb_unref)(void *nb);
    void    (*nb_get_config)(void *nb, dijun_ohos_native_buffer_config_t *cfg);
    int32_t (*nb_map)(void *nb, void **vir_addr);
    int32_t (*nb_unmap)(void *nb);
    dijun_ohos_buffer_handle_t *(*nb_get_buffer_handle)(void *nb);
    void   *(*nwb_from_nb)(void *nb);
    void    (*nwb_destroy)(void *nwb);
} dijun_ohos_surface_ops_t;

void dijun_ohos_wsi_init_default(void);
void dijun_ohos_wsi_set_ops(const dijun_ohos_surface_ops_t *ops);
const dijun_ohos_surface_ops_t *dijun_ohos_wsi_get_ops(void);

/* Format, usage, and transform converters shared across WSI & Vulkan ICD */
int32_t dijun_fmt_ohos_to_android(int32_t ohos_fmt);
int32_t dijun_fmt_android_to_ohos(int32_t android_fmt);
uint32_t dijun_fmt_ohos_to_drm_fourcc(int32_t ohos_fmt);
uint64_t dijun_usage_ohos_to_android(uint64_t ohos_usage);
uint64_t dijun_usage_android_to_ohos(uint64_t android_usage);
int32_t dijun_transform_android_to_ohos(int32_t android_transform);
int32_t dijun_transform_ohos_to_android(int32_t ohos_transform);

/* DPU D1+ & Mali-G925 AFBC modifier intersection validator (SPEC-DPU-D1P-OS4-618.md) */
int dijun_dpu_d1p_is_mod_supported(int32_t ohos_fmt, uint64_t drm_modifier);
uint64_t dijun_ohos_sanitize_bh_drm_modifier(const dijun_ohos_buffer_handle_t *bh, int *out_was_rejected);

/* Wrap/unwrap OHNativeWindow <-> zero-copy Bionic ANativeWindow */
bionic_ANativeWindow_t *dijun_ohos_wrap_window(void *ohnw);
void *dijun_ohos_unwrap_window(bionic_ANativeWindow_t *anw);
void dijun_ohos_release_wrapped_window(bionic_ANativeWindow_t *anw);

/* Wrap/unwrap OH_NativeBuffer <-> zero-copy Bionic AHardwareBuffer & ANativeWindowBuffer */
bionic_AHardwareBuffer_t *dijun_ohos_wrap_native_buffer(void *oh_nb, const dijun_ohos_buffer_handle_t *opt_bh);
void *dijun_ohos_unwrap_native_buffer(bionic_AHardwareBuffer_t *ahb);
bionic_ANativeWindowBuffer_t *dijun_ohos_wrap_buffer_to_nwb(void *oh_buf);
void dijun_ohos_release_nwb(bionic_ANativeWindowBuffer_t *nwb);
bionic_native_handle_t *dijun_ohos_native_handle_from_oh(void *oh_buf_or_bh, bionic_AHardwareBuffer_t **out_ahb);
int dijun_ohos_is_native_window_buffer_magic(const void *ptr);

/* Zero-copy native_handle_t metadata lookup for AIMapper v5 & Gralloc4 shim */
int dijun_ohos_query_handle_meta(const bionic_native_handle_t *nh, dijun_shim_buffer_meta_t *out_meta);
int dijun_ohos_import_handle(const bionic_native_handle_t *raw_nh, void **out_imported);
int dijun_ohos_free_handle(void *imported);
int dijun_ohos_lock_handle(void *imported, uint64_t cpu_usage,
                           int32_t left, int32_t top, int32_t right, int32_t bottom,
                           int32_t acquire_fence, void **out_vaddr);
int dijun_ohos_unlock_handle(void *imported, int32_t *out_release_fence);
int dijun_ohos_alloc_handle(uint32_t width, uint32_t height, uint32_t android_format,
                            uint64_t usage, uint32_t layer_count,
                            void **out_handle, uint32_t *out_stride_px);

/* Exported bridge symbol lookup for Bionic namespace */
void *dijun_ohos_wsi_lookup_symbol(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* DIJUN_OHOS_WSI_BRIDGE_H */

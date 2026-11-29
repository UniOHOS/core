/* SPDX-License-Identifier: Apache-2.0 */
#ifndef DIJUN_HOST_SHIM_ABI_H
#define DIJUN_HOST_SHIM_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Pure-C ABI shared between libdijun_mali_hybris.so (OHOS musl host) and
 * libdijun_mali_bionic_shim.so (Android Bionic API 35 NDK C++ std::__1 shim).
 * Strictly POD C types so libstdc++ / libc++ ABI boundaries never cross. */

typedef struct aimapper_rect {
    int32_t left;
    int32_t top;
    int32_t right;
    int32_t bottom;
} aimapper_rect_t;

typedef struct aimapper_metadata_type {
    const char *name;
    int64_t     value;
} aimapper_metadata_type_t;

typedef struct dijun_shim_buffer_meta {
    uint64_t buffer_id;
    uint64_t width;
    uint64_t height;
    uint64_t usage;
    uint64_t allocation_size;
    uint64_t layer_count;
    uint64_t drm_modifier;
    uint64_t compression_value;
    uint64_t interlaced_value;
    uint32_t stride_bytes;
    uint32_t stride_px;
    uint32_t ohos_format;
    uint32_t android_format;
    uint32_t drm_fourcc;
    uint32_t dataspace;
    uint32_t plane_count;
    uint32_t slice_height;
    uint64_t plane_offsets[3];
    uint64_t plane_strides[3];
    uint64_t plane_sizes[3];
    uint32_t chroma_h_siting;
    uint32_t chroma_v_siting;
    int32_t  crop_left;
    int32_t  crop_top;
    int32_t  crop_right;
    int32_t  crop_bottom;
    int32_t  dmabuf_fd;
    int32_t  pad0;
} dijun_shim_buffer_meta_t;

typedef struct dijun_host_shim_callbacks {
    uint32_t struct_size;
    uint32_t abi_version;
    int (*query_buffer_meta)(const void *native_handle, dijun_shim_buffer_meta_t *out_meta);
    int (*import_native_handle)(const void *raw_handle, void **out_imported);
    int (*free_native_handle)(void *imported);
    int (*lock_native_handle)(void *imported, uint64_t cpu_usage,
                              int32_t left, int32_t top, int32_t right, int32_t bottom,
                              int32_t acquire_fence, void **out_vaddr);
    int (*unlock_native_handle)(void *imported, int32_t *out_release_fence);
    int (*alloc_native_handle)(uint32_t width, uint32_t height, uint32_t android_format,
                               uint64_t usage, uint32_t layer_count,
                               void **out_handle, uint32_t *out_stride_px);
    int (*get_system_prop)(const char *name, char *out_val, size_t cap);
    void (*trace_msg)(const char *cat, int32_t code, const char *msg);
} dijun_host_shim_callbacks_t;

/* Called by loader inside Bionic shim after loading libdijun_mali_bionic_shim.so */
int dijun_bionic_shim_bind_callbacks(const dijun_host_shim_callbacks_t *cbs);

/* Exposed by host OHOS bridge */
const dijun_host_shim_callbacks_t *dijun_host_get_shim_callbacks(void);

#ifdef __cplusplus
}
#endif

#endif /* DIJUN_HOST_SHIM_ABI_H */

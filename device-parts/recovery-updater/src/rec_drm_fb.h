/* SPDX-License-Identifier: Apache-2.0
 * rec_drm_fb.h - Dual-Backend Display Engine for Dijun LVGL v9.2 Recovery:
 *   1. Real Hardware Backend: xring-drm.ko Atomic KMS Double-Buffered Dumb FB
 *      (1440x3200 XRGB8888, 72B crtc_ext_state, 16B plane_ext_state, 4096B sram)
 *   2. Offline Headless Simulator Backend: 1440x3200 Software Framebuffer + BMP Exporter
 *   3. OLED Burn-In Guard: Clamped 25% Safe Brightness + 60s Auto BRI=0 + Clean Shutdown BRI=0
 */
#ifndef DIJUN_REC_DRM_FB_H
#define DIJUN_REC_DRM_FB_H

#include <stddef.h>
#include <stdint.h>

#define REC_FB_WIDTH            1440U
#define REC_FB_HEIGHT           3200U
#define REC_FB_BPP              32U
#define REC_FB_STRIDE           (REC_FB_WIDTH * 4U)
#define REC_FB_SIZE_BYTES       (REC_FB_STRIDE * REC_FB_HEIGHT)

#define REC_SAFE_BRI_PCT        25U
#define REC_IDLE_BLANK_MS       60000ULL

typedef struct {
    int headless_mode;
    int drm_fd;
    uint32_t conn_id;
    uint32_t crtc_id;
    uint32_t primary_plane_id;
    uint32_t mode_blob_id;
    uint32_t crtc_ext_blob_id;
    uint32_t plane_ext_blob_id;

    /* Double-buffered dumb FBs (index 0 & 1) */
    uint32_t dumb_handle[2];
    uint32_t fb_id[2];
    uint32_t dumb_pitch[2];
    uint64_t dumb_size[2];
    uint32_t *map_ptr[2];
    int front_idx;

    /* Software composition shadow buffer (always valid in both KMS & headless modes) */
    uint32_t *shadow_fb;

    /* Backlight & 60s OLED burn-in guard state */
    char backlight_dir[256];
    uint32_t max_brightness;
    uint32_t safe_brightness_val;
    uint32_t current_brightness;
    int screen_blanked;
    uint64_t last_activity_ms;
    uint32_t flip_count;
} rec_drm_ctx_t;

typedef struct {
    uint64_t total_pixels;
    uint64_t non_bg_pixels;
    uint64_t accent_pixels;
    uint64_t bright_text_pixels;
    uint32_t frame_crc32;
} rec_fb_stats_t;

/* Initialize KMS (when headless == 0) or software headless framebuffer (when headless == 1) */
int rec_drm_init(rec_drm_ctx_t *ctx, int headless, const char *backlight_sysfs_dir,
                 uint64_t now_ms);

/* Present a rectangular dirty region from LVGL draw buffer into shadow_fb & KMS dumb buffer */
void rec_drm_present_rect(rec_drm_ctx_t *ctx, int32_t x1, int32_t y1,
                          int32_t x2, int32_t y2, const uint8_t *px_map,
                          int is_last_part);

/* OLED burn-in protection state machine: blanks to BRI=0 after >= 60,000 ms idle */
int rec_drm_tick_idle_guard(rec_drm_ctx_t *ctx, uint64_t now_ms);
int rec_drm_notify_user_activity(rec_drm_ctx_t *ctx, uint64_t now_ms);
int rec_drm_force_bri0(rec_drm_ctx_t *ctx);

/* Deterministic 24-bit top-down BMP export & pixel statistics for offline verification */
int rec_drm_export_bmp(const rec_drm_ctx_t *ctx, const char *bmp_path);
void rec_drm_compute_stats(const rec_drm_ctx_t *ctx, uint32_t bg_rgb24,
                           rec_fb_stats_t *out_stats);

void rec_drm_destroy(rec_drm_ctx_t *ctx);

#endif

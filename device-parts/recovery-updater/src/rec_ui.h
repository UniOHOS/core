/* SPDX-License-Identifier: Apache-2.0
 * rec_ui.h - 1440x3200 @ 640 DPI LVGL v9.2 + TinyTTF HarmonyOS NEXT
 * Exclusive Recovery & Sovereign DSOT v2.1 Updater UI Controller.
 */
#ifndef DIJUN_REC_UI_H
#define DIJUN_REC_UI_H

#include "lvgl.h"
#include "rec_drm_fb.h"
#include "rec_input_haptics.h"

#include <stddef.h>
#include <stdint.h>

#define REC_BG_HEX         0x0B101BU
#define REC_CARD_COUNT     6

typedef enum {
    REC_VIEW_HOME      = 0,
    REC_VIEW_OTA_RING  = 1,
    REC_VIEW_FASTBOOTD = 2
} rec_view_mode_t;

typedef enum {
    REC_ACT_NONE            = 0,
    REC_ACT_BOOT_HMOS       = 1,
    REC_ACT_APPLY_DSOT      = 2,
    REC_ACT_ENTER_FASTBOOTD = 3,
    REC_ACT_SELF_HEAL       = 4,
    REC_ACT_BACKUP_MAINT    = 5,
    REC_ACT_EXPORT_LOGS     = 6
} rec_menu_action_t;

typedef struct {
    rec_drm_ctx_t *drm;
    rec_input_ctx_t *input;
    lv_display_t *disp;
    lv_indev_t *touch_indev;
    lv_indev_t *key_indev;
    lv_group_t *focus_group;
    uint8_t *draw_buf;
    size_t draw_buf_bytes;

    lv_font_t *font_title;
    lv_font_t *font_card;
    lv_font_t *font_body;
    uint8_t *ttf_blob;
    size_t ttf_blob_len;
    int owns_ttf_fonts;

    lv_obj_t *home_scr;
    lv_obj_t *ota_scr;
    lv_obj_t *fb_scr;
    lv_obj_t *cards[REC_CARD_COUNT];
    lv_obj_t *status_lbl;
    lv_obj_t *toast_lbl;
    lv_obj_t *ota_arc;
    lv_obj_t *ota_pct_lbl;
    lv_obj_t *ota_stage_lbl;

    rec_view_mode_t cur_view;
    int focused_card_idx;
    int tearing_down;
    rec_menu_action_t last_triggered_action;
    uint32_t action_trigger_count;
} rec_ui_ctx_t;

int rec_ui_init(rec_ui_ctx_t *ui, rec_drm_ctx_t *drm, rec_input_ctx_t *input,
                const char *ttf_font_path);
void rec_ui_switch_view(rec_ui_ctx_t *ui, rec_view_mode_t view);
void rec_ui_set_ota_progress(rec_ui_ctx_t *ui, uint32_t pct, const char *stage_text);
void rec_ui_set_status_banner(rec_ui_ctx_t *ui, const char *banner_text);
void rec_ui_step_frame(rec_ui_ctx_t *ui, uint32_t elapsed_ms);
void rec_ui_destroy(rec_ui_ctx_t *ui);

#endif

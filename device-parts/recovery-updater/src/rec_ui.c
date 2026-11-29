/* SPDX-License-Identifier: Apache-2.0
 * rec_ui.c - 1440x3200 @ 640 DPI LVGL v9.2 + TinyTTF Dark Card UI
 */
#define _GNU_SOURCE
#include "rec_ui.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *title;
    const char *subtitle;
    rec_menu_action_t action;
    uint32_t badge_hex;
} rec_card_spec_t;

static const rec_card_spec_t kCards[REC_CARD_COUNT] = {
    {
        "启动 HarmonyOS NEXT 7.0 主系统",
        "安全切入 B 槽位主系统 | 保留全部用户数据",
        REC_ACT_BOOT_HMOS,
        0x3B82F6U
    },
    {
        "安装自签离线更新包 (DSOT v2.1)",
        "RSA-4096 验签 + 防回滚核验 | 支持内置存储与 Type-C 闪存盘",
        REC_ACT_APPLY_DSOT,
        0x10B981U
    },
    {
        "进入高速刷写模式 (Fastbootd)",
        "USB 3.2 高速流式更新逻辑分区 | 硬件引导与校准区只读锁死",
        REC_ACT_ENTER_FASTBOOTD,
        0x6366F1U
    },
    {
        "热绑清理与图形兜底自愈",
        "一键移除异常调试挂载并恢复稳态图形驱动配置",
        REC_ACT_SELF_HEAL,
        0xF59E0BU
    },
    {
        "基带校准备份与 F2FS 存储维护",
        "只读导出校准镜像与校验清单 | 满血内联加密存储格式化",
        REC_ACT_BACKUP_MAINT,
        0x0EA5E9U
    },
    {
        "应急串口终端与故障日志导出",
        "按需启停调试通道 | 一键归档内核崩溃与启动诊断记录",
        REC_ACT_EXPORT_LOGS,
        0xEC4899U
    }
};

static void lv_flush_cb_bridge(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map) {
    rec_ui_ctx_t *ui = (rec_ui_ctx_t *)lv_display_get_user_data(disp);
    if (ui && ui->drm && area && px_map) {
        int is_last = lv_display_flush_is_last(disp) ? 1 : 0;
        rec_drm_present_rect(ui->drm, area->x1, area->y1, area->x2, area->y2,
                             px_map, is_last);
    }
    lv_display_flush_ready(disp);
}

static void lv_touch_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    rec_ui_ctx_t *ui = (rec_ui_ctx_t *)lv_indev_get_user_data(indev);
    if (!ui || !ui->input) {
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }
    data->point.x = ui->input->touch_x;
    data->point.y = ui->input->touch_y;
    data->state = ui->input->touch_pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static void lv_keypad_read_cb(lv_indev_t *indev, lv_indev_data_t *data) {
    rec_ui_ctx_t *ui = (rec_ui_ctx_t *)lv_indev_get_user_data(indev);
    if (!ui || !ui->input || ui->input->pending_key == REC_KEY_ACT_NONE) {
        data->state = LV_INDEV_STATE_RELEASED;
        data->key = 0;
        return;
    }
    rec_key_action_t act = ui->input->pending_key;
    ui->input->pending_key = REC_KEY_ACT_NONE;
    data->state = LV_INDEV_STATE_PRESSED;
    if (act == REC_KEY_ACT_PREV) {
        data->key = LV_KEY_PREV;
        ui->focused_card_idx = (ui->focused_card_idx + REC_CARD_COUNT - 1) % REC_CARD_COUNT;
    } else if (act == REC_KEY_ACT_NEXT) {
        data->key = LV_KEY_NEXT;
        ui->focused_card_idx = (ui->focused_card_idx + 1) % REC_CARD_COUNT;
    } else {
        data->key = LV_KEY_ENTER;
    }
}

static void on_card_clicked_cb(lv_event_t *e) {
    rec_ui_ctx_t *ui = (rec_ui_ctx_t *)lv_event_get_user_data(e);
    lv_obj_t *target = lv_event_get_target(e);
    if (!ui || !target) return;

    for (int i = 0; i < REC_CARD_COUNT; ++i) {
        if (ui->cards[i] == target) {
            ui->focused_card_idx = i;
            ui->last_triggered_action = kCards[i].action;
            ui->action_trigger_count++;
            if (ui->input) (void)rec_haptics_trigger_click(ui->input);
            if (ui->toast_lbl) {
                char msg[160];
                snprintf(msg, sizeof(msg), "已选择: %s", kCards[i].title);
                lv_label_set_text(ui->toast_lbl, msg);
            }
            break;
        }
    }
}

static void on_card_focused_cb(lv_event_t *e) {
    rec_ui_ctx_t *ui = (rec_ui_ctx_t *)lv_event_get_user_data(e);
    lv_obj_t *target = lv_event_get_target(e);
    if (!ui || ui->tearing_down || !target) return;
    for (int i = 0; i < REC_CARD_COUNT; ++i) {
        if (ui->cards[i] == target) {
            ui->focused_card_idx = i;
            lv_obj_set_style_border_color(ui->cards[i], lv_color_hex(0x60A5FAU), 0);
            lv_obj_set_style_border_width(ui->cards[i], 4, 0);
        } else if (ui->cards[i]) {
            lv_obj_set_style_border_color(ui->cards[i], lv_color_hex(0x24314AU), 0);
            lv_obj_set_style_border_width(ui->cards[i], 2, 0);
        }
    }
}

static void build_home_screen(rec_ui_ctx_t *ui) {
    ui->home_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(ui->home_scr, lv_color_hex(REC_BG_HEX), 0);
    lv_obj_set_style_bg_opa(ui->home_scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(ui->home_scr, LV_OBJ_FLAG_SCROLLABLE);

    /* Top Status Bar */
    lv_obj_t *top_bar = lv_obj_create(ui->home_scr);
    lv_obj_set_size(top_bar, 1320, 96);
    lv_obj_set_pos(top_bar, 60, 72);
    lv_obj_set_style_bg_color(top_bar, lv_color_hex(0x132440U), 0);
    lv_obj_set_style_border_color(top_bar, lv_color_hex(0x234375U), 0);
    lv_obj_set_style_border_width(top_bar, 2, 0);
    lv_obj_set_style_radius(top_bar, 28, 0);
    lv_obj_remove_flag(top_bar, LV_OBJ_FLAG_SCROLLABLE);

    ui->status_lbl = lv_label_create(top_bar);
    lv_obj_set_style_text_font(ui->status_lbl, ui->font_body, 0);
    lv_obj_set_style_text_color(ui->status_lbl, lv_color_hex(0x93C5FDU), 0);
    lv_label_set_text(ui->status_lbl, "槽位 B (活跃)  |  护眼亮度限幅 25%  |  80% 旁路护航就绪");
    lv_obj_center(ui->status_lbl);

    /* Hero Title Block */
    lv_obj_t *title = lv_label_create(ui->home_scr);
    lv_obj_set_style_text_font(title, ui->font_title, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xF8FAFCU), 0);
    lv_label_set_text(title, "玄戒鸿蒙恢复与系统更新中心");
    lv_obj_set_pos(title, 76, 212);

    lv_obj_t *sub = lv_label_create(ui->home_scr);
    lv_obj_set_style_text_font(sub, ui->font_body, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(0x94A3B8U), 0);
    lv_label_set_text(sub, "Dijun Sovereign Recovery v2.1  |  1440x3200  |  L2 与原厂槽位硬件写保护生效");
    lv_obj_set_pos(sub, 76, 286);

    /* 6 Action Rounded Cards */
    for (int i = 0; i < REC_CARD_COUNT; ++i) {
        lv_obj_t *btn = lv_button_create(ui->home_scr);
        lv_obj_set_size(btn, 1320, 356);
        lv_obj_set_pos(btn, 60, 376 + i * 388);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x151D2EU), 0);
        lv_obj_set_style_bg_color(btn, lv_color_hex(0x1E2D4AU), LV_STATE_PRESSED);
        lv_obj_set_style_radius(btn, 36, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(i == 0 ? 0x60A5FAU : 0x24314AU), 0);
        lv_obj_set_style_border_width(btn, i == 0 ? 4 : 2, 0);
        lv_obj_set_style_pad_all(btn, 36, 0);
        lv_obj_remove_flag(btn, LV_OBJ_FLAG_SCROLLABLE);

        /* Left colored accent bar */
        lv_obj_t *accent = lv_obj_create(btn);
        lv_obj_set_size(accent, 14, 240);
        lv_obj_align(accent, LV_ALIGN_LEFT_MID, 0, 0);
        lv_obj_set_style_bg_color(accent, lv_color_hex(kCards[i].badge_hex), 0);
        lv_obj_set_style_border_width(accent, 0, 0);
        lv_obj_set_style_radius(accent, 7, 0);
        lv_obj_remove_flag(accent, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *ctitle = lv_label_create(btn);
        lv_obj_set_style_text_font(ctitle, ui->font_card, 0);
        lv_obj_set_style_text_color(ctitle, lv_color_hex(0xF5F7FAU), 0);
        lv_label_set_text(ctitle, kCards[i].title);
        lv_obj_align(ctitle, LV_ALIGN_TOP_LEFT, 44, 48);

        lv_obj_t *csub = lv_label_create(btn);
        lv_obj_set_style_text_font(csub, ui->font_body, 0);
        lv_obj_set_style_text_color(csub, lv_color_hex(0xA7B4C9U), 0);
        lv_label_set_text(csub, kCards[i].subtitle);
        lv_obj_align(csub, LV_ALIGN_BOTTOM_LEFT, 44, -48);

        lv_obj_add_event_cb(btn, on_card_clicked_cb, LV_EVENT_CLICKED, ui);
        lv_obj_add_event_cb(btn, on_card_focused_cb, LV_EVENT_FOCUSED, ui);
        lv_group_add_obj(ui->focus_group, btn);
        ui->cards[i] = btn;
    }

    /* Footer Toast & Physical Key Guide */
    ui->toast_lbl = lv_label_create(ui->home_scr);
    lv_obj_set_style_text_font(ui->toast_lbl, ui->font_body, 0);
    lv_obj_set_style_text_color(ui->toast_lbl, lv_color_hex(0x34D399U), 0);
    lv_label_set_text(ui->toast_lbl, "就绪: 触控点击卡片或使用音量键切换、电源键确认");
    lv_obj_align(ui->toast_lbl, LV_ALIGN_BOTTOM_MID, 0, -168);

    lv_obj_t *hint = lv_label_create(ui->home_scr);
    lv_obj_set_style_text_font(hint, ui->font_body, 0);
    lv_obj_set_style_text_color(hint, lv_color_hex(0x64748BU), 0);
    lv_label_set_text(hint, "60 秒无操作自动关闭背光防烧屏  |  任意触控或按键即时唤醒");
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -88);
}

static void build_ota_progress_screen(rec_ui_ctx_t *ui) {
    ui->ota_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(ui->ota_scr, lv_color_hex(REC_BG_HEX), 0);
    lv_obj_set_style_bg_opa(ui->ota_scr, LV_OPA_COVER, 0);

    lv_obj_t *hdr = lv_label_create(ui->ota_scr);
    lv_obj_set_style_text_font(hdr, ui->font_title, 0);
    lv_obj_set_style_text_color(hdr, lv_color_hex(0xF8FAFCU), 0);
    lv_label_set_text(hdr, "正在安全更新系统 (DSOT v2.1)");
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 260);

    ui->ota_arc = lv_arc_create(ui->ota_scr);
    lv_obj_set_size(ui->ota_arc, 680, 680);
    lv_arc_set_rotation(ui->ota_arc, 270);
    lv_arc_set_bg_angles(ui->ota_arc, 0, 360);
    lv_arc_set_range(ui->ota_arc, 0, 100);
    lv_arc_set_value(ui->ota_arc, 0);
    lv_obj_remove_style(ui->ota_arc, NULL, LV_PART_KNOB);
    lv_obj_remove_flag(ui->ota_arc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_arc_width(ui->ota_arc, 36, LV_PART_MAIN);
    lv_obj_set_style_arc_color(ui->ota_arc, lv_color_hex(0x1E293BU), LV_PART_MAIN);
    lv_obj_set_style_arc_width(ui->ota_arc, 36, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(ui->ota_arc, lv_color_hex(0x3B82F6U), LV_PART_INDICATOR);
    lv_obj_center(ui->ota_arc);

    ui->ota_pct_lbl = lv_label_create(ui->ota_scr);
    lv_obj_set_style_text_font(ui->ota_pct_lbl, ui->font_title, 0);
    lv_obj_set_style_text_color(ui->ota_pct_lbl, lv_color_hex(0xFFFFFFU), 0);
    lv_label_set_text(ui->ota_pct_lbl, "0%");
    lv_obj_center(ui->ota_pct_lbl);

    ui->ota_stage_lbl = lv_label_create(ui->ota_scr);
    lv_obj_set_style_text_font(ui->ota_stage_lbl, ui->font_card, 0);
    lv_obj_set_style_text_color(ui->ota_stage_lbl, lv_color_hex(0x93C5FDU), 0);
    lv_label_set_text(ui->ota_stage_lbl, "等待 RSA-4096 签名与 Merkle 树校验...");
    lv_obj_align(ui->ota_stage_lbl, LV_ALIGN_BOTTOM_MID, 0, -420);
}

static void build_fastbootd_screen(rec_ui_ctx_t *ui) {
    ui->fb_scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(ui->fb_scr, lv_color_hex(REC_BG_HEX), 0);
    lv_obj_set_style_bg_opa(ui->fb_scr, LV_OPA_COVER, 0);

    lv_obj_t *hdr = lv_label_create(ui->fb_scr);
    lv_obj_set_style_text_font(hdr, ui->font_title, 0);
    lv_obj_set_style_text_color(hdr, lv_color_hex(0x60A5FAU), 0);
    lv_label_set_text(hdr, "Fastbootd 高速用户态刷写模式");
    lv_obj_align(hdr, LV_ALIGN_TOP_MID, 0, 320);

    lv_obj_t *info = lv_label_create(ui->fb_scr);
    lv_obj_set_style_text_font(info, ui->font_card, 0);
    lv_obj_set_style_text_color(info, lv_color_hex(0xE2E8F0U), 0);
    lv_label_set_text(info,
                      "is-userspace: yes  |  product: dijun  |  current-slot: b\n\n"
                      "允许目标: super / *_b 逻辑卷与镜像\n"
                      "硬件锁死: L2 引导链 / GPT / *_a 原厂槽 / 用户数据");
    lv_obj_center(info);
}

int rec_ui_init(rec_ui_ctx_t *ui, rec_drm_ctx_t *drm, rec_input_ctx_t *input,
                const char *ttf_font_path) {
    if (!ui || !drm) return -1;
    memset(ui, 0, sizeof(*ui));
    ui->drm = drm;
    ui->input = input;

    lv_init();

    /* 320-line partial buffer (1440 * 320 * 4 = 1.84 MiB) keeps memory low & fast */
    ui->draw_buf_bytes = REC_FB_WIDTH * 320U * 4U;
    ui->draw_buf = (uint8_t *)malloc(ui->draw_buf_bytes);
    if (!ui->draw_buf) return -2;

    ui->disp = lv_display_create(REC_FB_WIDTH, REC_FB_HEIGHT);
    lv_display_set_color_format(ui->disp, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_user_data(ui->disp, ui);
    lv_display_set_flush_cb(ui->disp, lv_flush_cb_bridge);
    lv_display_set_buffers(ui->disp, ui->draw_buf, NULL,
                           (uint32_t)ui->draw_buf_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);

    /* Load subsetted HarmonyOS Sans SC once into RAM and bind TinyTTF vector instances */
    struct stat st;
    if (ttf_font_path && ttf_font_path[0] && stat(ttf_font_path, &st) == 0 &&
        st.st_size > 1024 && st.st_size <= (16 * 1024 * 1024)) {
        int tfd = open(ttf_font_path, O_RDONLY | O_CLOEXEC);
        if (tfd >= 0) {
            size_t flen = (size_t)st.st_size;
            uint8_t *fbuf = (uint8_t *)malloc(flen);
            if (fbuf) {
                size_t got = 0;
                while (got < flen) {
                    ssize_t r = read(tfd, fbuf + got, flen - got);
                    if (r <= 0) {
                        if (r < 0 && errno == EINTR) continue;
                        break;
                    }
                    got += (size_t)r;
                }
                if (got == flen) {
                    ui->ttf_blob = fbuf;
                    ui->ttf_blob_len = flen;
                    ui->font_title = lv_tiny_ttf_create_data(fbuf, flen, 52);
                    ui->font_card = lv_tiny_ttf_create_data(fbuf, flen, 38);
                    ui->font_body = lv_tiny_ttf_create_data(fbuf, flen, 28);
                    if (ui->font_title && ui->font_card && ui->font_body) {
                        ui->owns_ttf_fonts = 1;
                    }
                } else {
                    free(fbuf);
                }
            }
            close(tfd);
        }
    }
    if (!ui->owns_ttf_fonts) {
        free(ui->ttf_blob);
        ui->ttf_blob = NULL;
        ui->ttf_blob_len = 0;
        ui->font_title = (lv_font_t *)&lv_font_montserrat_28;
        ui->font_card = (lv_font_t *)&lv_font_montserrat_20;
        ui->font_body = (lv_font_t *)&lv_font_montserrat_14;
    }

    ui->focus_group = lv_group_create();
    lv_group_set_wrap(ui->focus_group, true);

    ui->touch_indev = lv_indev_create();
    lv_indev_set_type(ui->touch_indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_user_data(ui->touch_indev, ui);
    lv_indev_set_read_cb(ui->touch_indev, lv_touch_read_cb);

    ui->key_indev = lv_indev_create();
    lv_indev_set_type(ui->key_indev, LV_INDEV_TYPE_KEYPAD);
    lv_indev_set_user_data(ui->key_indev, ui);
    lv_indev_set_read_cb(ui->key_indev, lv_keypad_read_cb);
    lv_indev_set_group(ui->key_indev, ui->focus_group);

    build_home_screen(ui);
    build_ota_progress_screen(ui);
    build_fastbootd_screen(ui);

    lv_screen_load(ui->home_scr);
    if (ui->cards[0]) lv_group_focus_obj(ui->cards[0]);
    ui->cur_view = REC_VIEW_HOME;
    rec_ui_step_frame(ui, 16U);
    return 0;
}

void rec_ui_switch_view(rec_ui_ctx_t *ui, rec_view_mode_t view) {
    if (!ui) return;
    ui->cur_view = view;
    if (view == REC_VIEW_OTA_RING && ui->ota_scr) {
        lv_screen_load(ui->ota_scr);
    } else if (view == REC_VIEW_FASTBOOTD && ui->fb_scr) {
        lv_screen_load(ui->fb_scr);
    } else if (ui->home_scr) {
        lv_screen_load(ui->home_scr);
    }
    rec_ui_step_frame(ui, 16U);
}

void rec_ui_set_ota_progress(rec_ui_ctx_t *ui, uint32_t pct, const char *stage_text) {
    if (!ui) return;
    if (pct > 100U) pct = 100U;
    if (ui->ota_arc) lv_arc_set_value(ui->ota_arc, (int32_t)pct);
    if (ui->ota_pct_lbl) {
        char pstr[16];
        snprintf(pstr, sizeof(pstr), "%u%%", pct);
        lv_label_set_text(ui->ota_pct_lbl, pstr);
    }
    if (ui->ota_stage_lbl && stage_text) {
        lv_label_set_text(ui->ota_stage_lbl, stage_text);
    }
    rec_ui_step_frame(ui, 16U);
}

void rec_ui_set_status_banner(rec_ui_ctx_t *ui, const char *banner_text) {
    if (!ui || !ui->status_lbl || !banner_text) return;
    lv_label_set_text(ui->status_lbl, banner_text);
    rec_ui_step_frame(ui, 16U);
}

void rec_ui_step_frame(rec_ui_ctx_t *ui, uint32_t elapsed_ms) {
    if (!ui) return;
    lv_tick_inc(elapsed_ms);
    lv_timer_handler();
}

void rec_ui_destroy(rec_ui_ctx_t *ui) {
    if (!ui) return;
    ui->tearing_down = 1;
    memset(ui->cards, 0, sizeof(ui->cards));
    if (ui->key_indev) {
        lv_indev_set_group(ui->key_indev, NULL);
    }
    if (ui->focus_group) {
        lv_group_delete(ui->focus_group);
        ui->focus_group = NULL;
    }
    if (ui->disp) {
        lv_display_delete(ui->disp);
        ui->disp = NULL;
    }
    if (ui->owns_ttf_fonts) {
        if (ui->font_title) lv_tiny_ttf_destroy(ui->font_title);
        if (ui->font_card) lv_tiny_ttf_destroy(ui->font_card);
        if (ui->font_body) lv_tiny_ttf_destroy(ui->font_body);
        ui->owns_ttf_fonts = 0;
    }
    lv_deinit();
    free(ui->ttf_blob);
    ui->ttf_blob = NULL;
    free(ui->draw_buf);
    ui->draw_buf = NULL;
}

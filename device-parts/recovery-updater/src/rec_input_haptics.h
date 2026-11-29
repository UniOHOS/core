/* SPDX-License-Identifier: Apache-2.0
 * rec_input_haptics.h - 240Hz Dual-Touch + Physical Keys (VolUp/VolDown/Power)
 * + CS40L26A Crisp 12ms FF_PERIODIC Click Haptics & Incremental Module Loader.
 */
#ifndef DIJUN_REC_INPUT_HAPTICS_H
#define DIJUN_REC_INPUT_HAPTICS_H

#include <linux/input.h>
#include <stddef.h>
#include <stdint.h>

#define REC_SCREEN_WIDTH          1440
#define REC_SCREEN_HEIGHT         3200

/* Linux input key codes */
#define REC_KEY_VOLUMEDOWN        114
#define REC_KEY_VOLUMEUP          115
#define REC_KEY_POWER             116

/* CS40L26A safety ceilings: <= 62% VBST (0x4F5C of 0x7FFF), <= 50 ms click */
#define REC_HAPTICS_DEFAULT_MAG   0x4000  /* 50% crisp click */
#define REC_HAPTICS_MAX_SAFE_MAG  0x4F5C  /* 62% ceiling */
#define REC_HAPTICS_CLICK_MS      12U
#define REC_HAPTICS_SINE_PERIOD   8U
#define REC_HAPTICS_MAX_MS        50U

typedef enum {
    REC_KEY_ACT_NONE  = 0,
    REC_KEY_ACT_PREV  = 1,
    REC_KEY_ACT_NEXT  = 2,
    REC_KEY_ACT_ENTER = 3
} rec_key_action_t;

typedef struct {
    int touch_pressed;
    int32_t touch_x;
    int32_t touch_y;
    int32_t abs_max_x;
    int32_t abs_max_y;
    rec_key_action_t pending_key;
    uint32_t wake_consumed_count;
    uint32_t haptics_click_count;
    int haptics_fd;
    int haptics_effect_id;
    int touch_fd;
    int key_fd;
} rec_input_ctx_t;

/* Load incremental touch + CS40L26A .ko closure from /lib/modules */
int rec_load_touch_haptics_modules(const char *mod_root, uint32_t *out_loaded);

/* Validate CS40L26A ff_effect safety invariants:
 * MUST be FF_PERIODIC + FF_SINE, magnitude <= 0x4F5C (62%), length <= 50ms.
 * Explicitly rejects FF_RUMBLE and FF_CONSTANT!
 */
int rec_haptics_validate_effect(const struct ff_effect *eff);
void rec_haptics_build_crisp_click(struct ff_effect *out_eff, int16_t magnitude);

/* Initialize evdev context (supports mock/synthetic injection when scan_dev == 0) */
void rec_input_init(rec_input_ctx_t *ctx, int scan_dev_input);
void rec_input_close(rec_input_ctx_t *ctx);

/* Process raw Linux input_event (updates touch X/Y, key action, and screen wake gate).
 * If *io_screen_blanked == 1, wakes screen (*io_screen_blanked = 0) and consumes the event
 * (returns 1 = consumed by wake, 0 = normal active event).
 */
int rec_input_feed_evdev(rec_input_ctx_t *ctx, const struct input_event *ev,
                         int *io_screen_blanked);

/* Trigger 12ms crisp click on CS40L26A (safe no-op + counter increment when haptics_fd < 0) */
int rec_haptics_trigger_click(rec_input_ctx_t *ctx);

#endif

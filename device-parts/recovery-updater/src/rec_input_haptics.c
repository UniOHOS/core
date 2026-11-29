/* SPDX-License-Identifier: Apache-2.0
 * rec_input_haptics.c - Touch/Key Evdev + CS40L26A Safe Click Haptics
 */
#define _GNU_SOURCE
#include "rec_input_haptics.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef MODULE_INIT_IGNORE_MODVERSIONS
#define MODULE_INIT_IGNORE_MODVERSIONS 1
#endif

static int load_one_ko_path(const char *ko_path, const char *params) {
    int fd = open(ko_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
#ifdef __NR_finit_module
    long rc = syscall(__NR_finit_module, fd, params ? params : "", 0);
    if (rc != 0 && errno == EEXIST) rc = 0;
#else
    (void)params;
    long rc = -1;
#endif
    close(fd);
    return (rc == 0) ? 0 : -1;
}

static int find_and_load_ko(const char *mod_root, const char *ko_name) {
    char direct[384];
    snprintf(direct, sizeof(direct), "%s/%s", mod_root, ko_name);
    struct stat st;
    if (stat(direct, &st) == 0 && S_ISREG(st.st_mode)) {
        return load_one_ko_path(direct, "");
    }

    DIR *d = opendir(mod_root);
    if (!d) return -1;
    struct dirent *de;
    int rc = -1;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char sub[384];
        snprintf(sub, sizeof(sub), "%s/%s/%s", mod_root, de->d_name, ko_name);
        if (stat(sub, &st) == 0 && S_ISREG(st.st_mode)) {
            rc = load_one_ko_path(sub, "");
            break;
        }
    }
    closedir(d);
    return rc;
}

int rec_load_touch_haptics_modules(const char *mod_root, uint32_t *out_loaded) {
    const char *root = (mod_root && mod_root[0]) ? mod_root : "/lib/modules";
    /* Configure kernel firmware search path so synaptics_spi_dijun.img & cs40l26* resolve */
    int fw_fd = open("/sys/module/firmware_class/parameters/path", O_WRONLY | O_CLOEXEC);
    if (fw_fd >= 0) {
        static const char kFwPath[] = "/lib/firmware";
        ssize_t wr = write(fw_fd, kFwPath, sizeof(kFwPath) - 1U);
        (void)wr;
        close(fw_fd);
    }

    /* Strict topological order verified against OS4.0.5.0 vendor_dlkm modules.dep */
    static const char *const kClosure[] = {
        "shub_boot_prepare.ko",
        "shub_ipc_drv.ko",
        "tui.ko",
        "xr_spi_mmio.ko",
        "xiaomi_touch_dijun.ko",
        "synaptics_tcm2.ko",
        "fts_touch_spi.ko",
        "xring_audio_hw_soc.ko",
        "xring_audio_hw_third.ko"
    };

    uint32_t loaded = 0;
    for (size_t i = 0; i < sizeof(kClosure) / sizeof(kClosure[0]); ++i) {
        if (find_and_load_ko(root, kClosure[i]) == 0) {
            loaded++;
        }
    }
    if (out_loaded) *out_loaded = loaded;
    return 0;
}

int rec_haptics_validate_effect(const struct ff_effect *eff) {
    if (!eff) return -EINVAL;
    /* Hard safety rule: NEVER permit FF_RUMBLE or FF_CONSTANT on CS40L26A */
    if (eff->type == FF_RUMBLE || eff->type == FF_CONSTANT) {
        return -EPERM;
    }
    if (eff->type != FF_PERIODIC) {
        return -EINVAL;
    }
    if (eff->u.periodic.waveform != FF_SINE) {
        return -EINVAL;
    }
    if (eff->u.periodic.magnitude < 0 ||
        eff->u.periodic.magnitude > REC_HAPTICS_MAX_SAFE_MAG) {
        return -ERANGE;
    }
    if (eff->replay.length == 0 || eff->replay.length > REC_HAPTICS_MAX_MS) {
        return -ERANGE;
    }
    return 0;
}

void rec_haptics_build_crisp_click(struct ff_effect *out_eff, int16_t magnitude) {
    if (!out_eff) return;
    memset(out_eff, 0, sizeof(*out_eff));
    int16_t clamped = magnitude;
    if (clamped <= 0) clamped = REC_HAPTICS_DEFAULT_MAG;
    if (clamped > REC_HAPTICS_MAX_SAFE_MAG) clamped = REC_HAPTICS_MAX_SAFE_MAG;

    out_eff->type = FF_PERIODIC;
    out_eff->id = -1;
    out_eff->u.periodic.waveform = FF_SINE;
    out_eff->u.periodic.period = REC_HAPTICS_SINE_PERIOD;
    out_eff->u.periodic.magnitude = clamped;
    out_eff->u.periodic.offset = 0;
    out_eff->u.periodic.phase = 0;
    out_eff->replay.length = REC_HAPTICS_CLICK_MS;
    out_eff->replay.delay = 0;
}

static int test_bit_ul(unsigned int bit, const unsigned long *arr, size_t nlongs) {
    size_t idx = bit / (sizeof(unsigned long) * 8U);
    unsigned int shift = bit % (sizeof(unsigned long) * 8U);
    if (idx >= nlongs) return 0;
    return (int)((arr[idx] >> shift) & 1UL);
}

void rec_input_init(rec_input_ctx_t *ctx, int scan_dev_input) {
    if (!ctx) return;
    memset(ctx, 0, sizeof(*ctx));
    ctx->abs_max_x = 143999;
    ctx->abs_max_y = 319999;
    ctx->haptics_fd = -1;
    ctx->haptics_effect_id = -1;
    ctx->touch_fd = -1;
    ctx->key_fd = -1;

    if (!scan_dev_input) return;

    DIR *d = opendir("/dev/input");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        char p[128];
        snprintf(p, sizeof(p), "/dev/input/%s", de->d_name);
        int fd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) fd = open(p, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        unsigned long evbits[4] = {0};
        if (ioctl(fd, EVIOCGBIT(0, sizeof(evbits)), evbits) < 0) {
            close(fd);
            continue;
        }

        if (ctx->haptics_fd < 0 && test_bit_ul(EV_FF, evbits, 4)) {
            struct ff_effect eff;
            rec_haptics_build_crisp_click(&eff, REC_HAPTICS_DEFAULT_MAG);
            if (rec_haptics_validate_effect(&eff) == 0 &&
                ioctl(fd, EVIOCSFF, &eff) == 0) {
                ctx->haptics_fd = fd;
                ctx->haptics_effect_id = eff.id;
                continue;
            }
        }

        if (ctx->touch_fd < 0 && test_bit_ul(EV_ABS, evbits, 4)) {
            struct input_absinfo ax, ay;
            memset(&ax, 0, sizeof(ax));
            memset(&ay, 0, sizeof(ay));
            if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) == 0 && ax.maximum > 0 &&
                ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) == 0 && ay.maximum > 0) {
                ctx->abs_max_x = ax.maximum;
                ctx->abs_max_y = ay.maximum;
                ctx->touch_fd = fd;
                continue;
            }
        }

        if (ctx->key_fd < 0 && test_bit_ul(EV_KEY, evbits, 4)) {
            unsigned long keybits[32] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybits)), keybits) >= 0 &&
                (test_bit_ul(REC_KEY_VOLUMEUP, keybits, 32) ||
                 test_bit_ul(REC_KEY_POWER, keybits, 32))) {
                ctx->key_fd = fd;
                continue;
            }
        }

        close(fd);
    }
    closedir(d);
}

void rec_input_close(rec_input_ctx_t *ctx) {
    if (!ctx) return;
    if (ctx->haptics_fd >= 0) { close(ctx->haptics_fd); ctx->haptics_fd = -1; }
    if (ctx->touch_fd >= 0) { close(ctx->touch_fd); ctx->touch_fd = -1; }
    if (ctx->key_fd >= 0) { close(ctx->key_fd); ctx->key_fd = -1; }
}

static int32_t scale_coord(int32_t raw, int32_t max_raw, int32_t screen_dim) {
    if (raw <= 0) return 0;
    if (max_raw <= 0) return (raw < screen_dim) ? raw : (screen_dim - 1);
    if (raw >= max_raw) return screen_dim - 1;
    int64_t scaled = ((int64_t)raw * (int64_t)screen_dim) / ((int64_t)max_raw + 1LL);
    if (scaled < 0) scaled = 0;
    if (scaled >= screen_dim) scaled = screen_dim - 1;
    return (int32_t)scaled;
}

int rec_input_feed_evdev(rec_input_ctx_t *ctx, const struct input_event *ev,
                         int *io_screen_blanked) {
    if (!ctx || !ev) return 0;

    if (ev->type == EV_ABS) {
        if (ev->code == ABS_MT_TRACKING_ID) {
            if (ev->value < 0) {
                ctx->touch_pressed = 0;
            } else {
                if (io_screen_blanked && *io_screen_blanked) {
                    *io_screen_blanked = 0;
                    ctx->touch_pressed = 0;
                    ctx->wake_consumed_count++;
                    return 1;
                }
                ctx->touch_pressed = 1;
            }
        } else if (ev->code == ABS_MT_POSITION_X || ev->code == ABS_X) {
            ctx->touch_x = scale_coord(ev->value, ctx->abs_max_x, REC_SCREEN_WIDTH);
        } else if (ev->code == ABS_MT_POSITION_Y || ev->code == ABS_Y) {
            ctx->touch_y = scale_coord(ev->value, ctx->abs_max_y, REC_SCREEN_HEIGHT);
        }
        return 0;
    }

    if (ev->type == EV_KEY) {
        if (ev->code == BTN_TOUCH) {
            if (ev->value == 0) {
                ctx->touch_pressed = 0;
            } else if (ev->value == 1) {
                if (io_screen_blanked && *io_screen_blanked) {
                    *io_screen_blanked = 0;
                    ctx->touch_pressed = 0;
                    ctx->wake_consumed_count++;
                    return 1;
                }
                ctx->touch_pressed = 1;
            }
            return 0;
        }

        if (ev->value == 1) { /* Key press down */
            if (io_screen_blanked && *io_screen_blanked) {
                *io_screen_blanked = 0;
                ctx->wake_consumed_count++;
                return 1;
            }
            if (ev->code == REC_KEY_VOLUMEUP) {
                ctx->pending_key = REC_KEY_ACT_PREV;
                (void)rec_haptics_trigger_click(ctx);
            } else if (ev->code == REC_KEY_VOLUMEDOWN) {
                ctx->pending_key = REC_KEY_ACT_NEXT;
                (void)rec_haptics_trigger_click(ctx);
            } else if (ev->code == REC_KEY_POWER) {
                ctx->pending_key = REC_KEY_ACT_ENTER;
                (void)rec_haptics_trigger_click(ctx);
            }
        }
    }
    return 0;
}

int rec_haptics_trigger_click(rec_input_ctx_t *ctx) {
    if (!ctx) return -1;
    ctx->haptics_click_count++;
    if (ctx->haptics_fd < 0 || ctx->haptics_effect_id < 0) {
        return 0;
    }
    struct input_event play;
    memset(&play, 0, sizeof(play));
    play.type = EV_FF;
    play.code = (uint16_t)ctx->haptics_effect_id;
    play.value = 1;
    ssize_t wr = write(ctx->haptics_fd, &play, sizeof(play));
    return (wr == (ssize_t)sizeof(play)) ? 0 : -1;
}

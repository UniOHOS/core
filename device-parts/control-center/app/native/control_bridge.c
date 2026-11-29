/* SPDX-License-Identifier: Apache-2.0
 * control_bridge.c - Thread-Safe Inode-Preserving Persistence, 12-Topic Backend
 * Sync, On-Demand Package Install Dispatch & DJBC One-Shot Trigger.
 */
#define _GNU_SOURCE
#include "control_bridge.h"
#include "../../common/dijun_boot_ctrl.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static pthread_mutex_t g_ctrl_mtx = PTHREAD_MUTEX_INITIALIZER;
static char g_vendor_dir[256] = "/data/vendor/dijun";
static char g_misc_path[256]  = "/dev/block/by-name/misc";
static char g_sysfs_root[256] = "/sys";
static uint32_t g_djbc_nonce  = 2000U;

static const uint32_t kTorchGearMa[CTRL_TORCH_MAX_GEAR + 1U] = {
    0U, 80U, 160U, 260U, 380U, 500U
};

static const char *const kPurityKeys[CTRL_PURITY_MOD_COUNT] = {
    "hiview_telemetry",
    "oaid_zero_lock",
    "security_guard_cloud",
    "install_cloud_scan",
    "browser_url_check",
    "ad_bidding_sink"
};

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static uint32_t snap_power_cap_w(uint32_t w) {
    if (w <= 35U) return 30U;
    if (w <= 55U) return 45U;
    if (w <= 78U) return 67U;
    return 90U;
}

static int mkdir_p_dir(const char *dir_path) {
    char tmp[288];
    size_t len = strlen(dir_path);
    if (len == 0U || len >= sizeof(tmp)) return -1;
    memcpy(tmp, dir_path, len + 1U);
    for (size_t i = 1U; i < len; ++i) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
            tmp[i] = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return -1;
    return 0;
}

/* In-place write + ftruncate + fsync preserving exact inode (st_ino) */
static int write_conf_inplace_locked(const char *filename, const char *body) {
    if (mkdir_p_dir(g_vendor_dir) != 0) return -1;
    char full[384];
    snprintf(full, sizeof(full), "%s/%s", g_vendor_dir, filename);

    int fd = open(full, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -2;

    size_t len = strlen(body);
    size_t off = 0U;
    while (off < len) {
        ssize_t w = pwrite(fd, body + off, len - off, (off_t)off);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            close(fd);
            return -3;
        }
        off += (size_t)w;
    }
    if (ftruncate(fd, (off_t)len) != 0 || fsync(fd) != 0) {
        close(fd);
        return -4;
    }
    close(fd);
    return 0;
}

static void read_conf_locked(const char *filename, char *out, size_t cap) {
    out[0] = '\0';
    char full[384];
    snprintf(full, sizeof(full), "%s/%s", g_vendor_dir, filename);
    int fd = open(full, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return;
    ssize_t n = read(fd, out, cap - 1U);
    close(fd);
    if (n > 0) out[n] = '\0';
}

static uint32_t parse_kv_u32(const char *text, const char *key, uint32_t def_val) {
    if (!text || !key) return def_val;
    size_t klen = strlen(key);
    const char *p = text;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            char *endp = NULL;
            unsigned long v = strtoul(p + klen + 1U, &endp, 10);
            if (endp != p + klen + 1U) return (uint32_t)v;
        }
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
    return def_val;
}

static int32_t parse_kv_i32(const char *text, const char *key, int32_t def_val) {
    if (!text || !key) return def_val;
    size_t klen = strlen(key);
    const char *p = text;
    while (*p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            char *endp = NULL;
            long v = strtol(p + klen + 1U, &endp, 10);
            if (endp != p + klen + 1U) return (int32_t)v;
        }
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
    return def_val;
}

static int32_t read_sysfs_i32_locked(const char *rel_path, int32_t def_val) {
    char full[384];
    snprintf(full, sizeof(full), "%s/%s", g_sysfs_root, rel_path);
    int fd = open(full, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return def_val;
    char buf[32] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);
    close(fd);
    if (n <= 0) return def_val;
    return (int32_t)strtol(buf, NULL, 10);
}

static void load_state_locked(dijun_control_state_t *st) {
    memset(st, 0, sizeof(*st));
    char buf[640];

    /* Group 1 */
    read_conf_locked("perf_refresh.conf", buf, sizeof(buf));
    st->perf_mode = clamp_u32(parse_kv_u32(buf, "perf_mode", 1U), 0U, 3U);
    st->refresh_mode = clamp_u32(parse_kv_u32(buf, "refresh_mode", 0U), 0U, 2U);

    read_conf_locked("gpu_engine.conf", buf, sizeof(buf));
    st->gpu_mode = clamp_u32(parse_kv_u32(buf, "gpu_mode", 0U), 0U, 2U);

    read_conf_locked("aod_gesture.conf", buf, sizeof(buf));
    st->aod_5s_enabled = clamp_u32(parse_kv_u32(buf, "aod_enabled", 1U), 0U, 1U);
    st->force_aod_off = clamp_u32(parse_kv_u32(buf, "force_aod_off", 0U), 0U, 1U);
    st->double_tap_wake = clamp_u32(parse_kv_u32(buf, "double_tap_wake", 1U), 0U, 1U);

    read_conf_locked("touch_profile.conf", buf, sizeof(buf));
    st->game_touch_boost = clamp_u32(parse_kv_u32(buf, "game_touch_boost", 0U), 0U, 1U);
    st->edge_reject_level = clamp_u32(parse_kv_u32(buf, "edge_reject_level", 2U), 0U, 3U);

    /* Group 2 */
    read_conf_locked("charging_policy.conf", buf, sizeof(buf));
    st->charge_limit_pct = clamp_u32(parse_kv_u32(buf, "charge_limit_pct", 80U), 50U, 100U);
    st->bypass_80_enabled = clamp_u32(parse_kv_u32(buf, "bypass_80_enabled", 1U), 0U, 1U);
    st->pps_full_unlock = clamp_u32(parse_kv_u32(buf, "pps_full_unlock", 1U), 0U, 1U);
    st->power_cap_w = snap_power_cap_w(parse_kv_u32(buf, "power_cap_w", 90U));
    st->night_temp_guard = clamp_u32(parse_kv_u32(buf, "night_temp_guard", 1U), 0U, 1U);
    st->reverse_10w_enabled = clamp_u32(parse_kv_u32(buf, "reverse_10w_enabled", 0U), 0U, 1U);

    int32_t cap = read_sysfs_i32_locked("class/power_supply/battery/capacity", 80);
    st->batt_capacity_pct = (uint32_t)clamp_i32(cap, 0, 100);
    st->batt_temp_deci_c = read_sysfs_i32_locked("class/power_supply/battery/temp", 260);
    int32_t full_uah = read_sysfs_i32_locked("class/power_supply/battery/charge_full", 6100000);
    int32_t des_uah  = read_sysfs_i32_locked("class/power_supply/battery/charge_full_design", 6100000);
    if (des_uah > 100000 && full_uah > 0) {
        int32_t hpct = (int32_t)(((int64_t)full_uah * 100LL + (des_uah / 2)) / des_uah);
        st->batt_health_pct = (uint32_t)clamp_i32(hpct, 50, 100);
    } else {
        st->batt_health_pct = 100U;
    }

    /* Group 3 */
    read_conf_locked("haptics_cs40l26.conf", buf, sizeof(buf));
    st->haptics_preset = clamp_u32(parse_kv_u32(buf, "preset_id", 0U), 0U, 5U);
    st->haptics_tap_pct = clamp_u32(parse_kv_u32(buf, "tap_pct", 52U), 0U, CTRL_HAPTICS_MAX_PCT);
    st->haptics_kbd_pct = clamp_u32(parse_kv_u32(buf, "kbd_pct", 46U), 0U, CTRL_HAPTICS_MAX_PCT);
    st->haptics_ring_pct = clamp_u32(parse_kv_u32(buf, "ring_pct", 58U), 0U, CTRL_HAPTICS_MAX_PCT);
    st->clab_braking_dms = clamp_u32(parse_kv_u32(buf, "clab_braking_dms", 60U),
                                     CTRL_HAPTICS_MIN_CLAB_DMS, CTRL_HAPTICS_MAX_CLAB_DMS);
    st->f0_trim_hz = clamp_i32(parse_kv_i32(buf, "f0_trim_hz", 0), -8, 8);

    read_conf_locked("audio_effects.conf", buf, sizeof(buf));
    st->dual_spk_vocal_200 = clamp_u32(parse_kv_u32(buf, "dual_spk_vocal_200", 0U), 0U, 1U);
    st->spatial_audio_on = clamp_u32(parse_kv_u32(buf, "spatial_audio_on", 1U), 0U, 1U);
    st->usb_dac_bitperfect = clamp_u32(parse_kv_u32(buf, "usb_dac_bitperfect", 0U), 0U, 1U);

    read_conf_locked("torch_level.conf", buf, sizeof(buf));
    st->torch_gear = clamp_u32(parse_kv_u32(buf, "torch_gear", 0U), 0U, CTRL_TORCH_MAX_GEAR);
    st->torch_current_ma = kTorchGearMa[st->torch_gear];

    /* Group 4 */
    read_conf_locked("fp_mode.conf", buf, sizeof(buf));
    st->fp_blind_unlock = clamp_u32(parse_kv_u32(buf, "blind_unlock", 1U), 0U, 1U);

    read_conf_locked("stealth_policy.conf", buf, sizeof(buf));
    st->dual_stealth_on = clamp_u32(parse_kv_u32(buf, "dual_stealth_on", 1U), 0U, 1U);

    read_conf_locked("privacy_state.conf", buf, sizeof(buf));
    for (size_t i = 0U; i < CTRL_PURITY_MOD_COUNT; ++i) {
        /* Default ALL 6 Silent Null-Sink modules to 1 out of the box! */
        st->purity_flags[i] = clamp_u32(parse_kv_u32(buf, kPurityKeys[i], 1U), 0U, 1U);
    }

    read_conf_locked("hotspot_policy.conf", buf, sizeof(buf));
    st->hotspot_band = clamp_u32(parse_kv_u32(buf, "hotspot_band", 0U), 0U, 2U);

    read_conf_locked("call_assist.conf", buf, sizeof(buf));
    st->offline_caller_id = clamp_u32(parse_kv_u32(buf, "offline_caller_id", 1U), 0U, 1U);
    st->silent_call_rec = clamp_u32(parse_kv_u32(buf, "silent_call_rec", 0U), 0U, 1U);

    read_conf_locked("gnss_nlp.conf", buf, sizeof(buf));
    st->offline_nlp_on = clamp_u32(parse_kv_u32(buf, "offline_nlp_on", 1U), 0U, 1U);

    read_conf_locked("euicc_trigger.conf", buf, sizeof(buf));
    st->esim_wake_seq = parse_kv_u32(buf, "esim_wake_seq", 0U);

    /* Group 5 */
    read_conf_locked("anco_freeze.conf", buf, sizeof(buf));
    st->anco_auto_freeze = clamp_u32(parse_kv_u32(buf, "anco_auto_freeze", 1U), 0U, 1U);

    read_conf_locked("oom_flash_swap.conf", buf, sizeof(buf));
    st->emergency_flash_swap = clamp_u32(parse_kv_u32(buf, "emergency_flash_swap_enabled", 0U), 0U, 1U);

    read_conf_locked("storage_display_ext.conf", buf, sizeof(buf));
    st->wireless_cast_enabled = clamp_u32(parse_kv_u32(buf, "wireless_cast_enabled", 0U), 0U, 1U);
    st->usb_eject_seq = parse_kv_u32(buf, "usb_eject_seq", 0U);

    read_conf_locked("dev_connect.conf", buf, sizeof(buf));
    st->usb_hdc_enabled = clamp_u32(parse_kv_u32(buf, "usb_hdc_enabled", 0U), 0U, 1U);
    st->wireless_debug_on = clamp_u32(parse_kv_u32(buf, "wireless_debug_on", 0U), 0U, 1U);
    st->usb_ncm_tether = clamp_u32(parse_kv_u32(buf, "usb_ncm_tether", 0U), 0U, 1U);

    djbc_block_t pending;
    if (djbc_peek_oneshot(g_misc_path, &pending) == 1) {
        st->last_reboot_target = pending.target_mode;
    }
}

void ctrl_bridge_set_paths(const char *vendor_dir, const char *misc_path,
                           const char *sysfs_root) {
    pthread_mutex_lock(&g_ctrl_mtx);
    if (vendor_dir && vendor_dir[0]) {
        snprintf(g_vendor_dir, sizeof(g_vendor_dir), "%s", vendor_dir);
    }
    if (misc_path && misc_path[0]) {
        snprintf(g_misc_path, sizeof(g_misc_path), "%s", misc_path);
    }
    if (sysfs_root && sysfs_root[0]) {
        snprintf(g_sysfs_root, sizeof(g_sysfs_root), "%s", sysfs_root);
    }
    pthread_mutex_unlock(&g_ctrl_mtx);
}

int ctrl_bridge_load_state(dijun_control_state_t *out_state) {
    if (!out_state) return -1;
    pthread_mutex_lock(&g_ctrl_mtx);
    load_state_locked(out_state);
    pthread_mutex_unlock(&g_ctrl_mtx);
    return 0;
}

int ctrl_bridge_set_group1_perf_display(uint32_t perf_mode, uint32_t refresh_mode,
                                        uint32_t gpu_mode, uint32_t aod_5s,
                                        uint32_t force_aod_off, uint32_t dt2w,
                                        uint32_t game_touch, uint32_t edge_level) {
    uint32_t pm = clamp_u32(perf_mode, 0U, 3U);
    uint32_t rm = clamp_u32(refresh_mode, 0U, 2U);
    uint32_t gm = clamp_u32(gpu_mode, 0U, 2U);
    uint32_t a5 = aod_5s ? 1U : 0U;
    uint32_t fo = force_aod_off ? 1U : 0U;
    uint32_t dw = dt2w ? 1U : 0U;
    uint32_t gt = game_touch ? 1U : 0U;
    uint32_t el = clamp_u32(edge_level, 0U, 3U);

    static const char *const kPerfDaemonToks[4] = { "powersave", "balance", "performance", "monster" };
    static const char *const kRefNames[3]       = { "smart", "lock120", "lock60" };
    static const char *const kGpuNames[3]       = { "dual", "mali", "panvk" };

    char b_pm[64], b_pr[160], b_rf[96], b_gpu[128], b_aod[256], b_aod_leg[64], b_tp[160];
    snprintf(b_pm, sizeof(b_pm), "%s\n", kPerfDaemonToks[pm]);
    snprintf(b_pr, sizeof(b_pr), "perf_mode=%u\nperf_profile=%s\nrefresh_mode=%u\n",
             pm, kPerfDaemonToks[pm], rm);
    snprintf(b_rf, sizeof(b_rf), "mode=%s\nmode_id=%u\n", kRefNames[rm], rm);
    snprintf(b_gpu, sizeof(b_gpu), "gpu_mode=%u\ndefault=%s\nhybris_hotbind=%u\n",
             gm, kGpuNames[gm], (gm == 2U) ? 0U : 1U);
    snprintf(b_aod, sizeof(b_aod),
             "aod_enabled=%u\nforce_aod_off=%u\nsingle_tap_aod_5s=%u\n"
             "double_tap_wake=%u\nlockscreen_dt2s=%u\npocket_guard=1\n"
             "aod_duration_ms=5000\naod_max_bri_hw=327\npixel_shift_px=8\n",
             a5, fo, a5, dw, dw);
    snprintf(b_aod_leg, sizeof(b_aod_leg), "enable=%u\nforce_off=%u\n",
             (a5 && !fo) ? 1U : 0U, fo);
    snprintf(b_tp, sizeof(b_tp),
             "edge_reject_level=%u\ngame_touch_boost=%u\nfastchg_antinoise_auto=1\n",
             el, gt);

    pthread_mutex_lock(&g_ctrl_mtx);
    int rc = 0;
    if (write_conf_inplace_locked("perf_mode.conf", b_pm) != 0) rc = -1;
    if (write_conf_inplace_locked("perf_refresh.conf", b_pr) != 0) rc = -1;
    if (write_conf_inplace_locked("refresh_mode.conf", b_rf) != 0) rc = -1;
    if (write_conf_inplace_locked("gpu_engine.conf", b_gpu) != 0) rc = -1;
    if (write_conf_inplace_locked("aod_gesture.conf", b_aod) != 0) rc = -1;
    if (write_conf_inplace_locked("aod.conf", b_aod_leg) != 0) rc = -1;
    if (write_conf_inplace_locked("touch_profile.conf", b_tp) != 0) rc = -1;
    pthread_mutex_unlock(&g_ctrl_mtx);
    return rc;
}

int ctrl_bridge_set_group2_charging(uint32_t limit_pct, uint32_t bypass_80,
                                    uint32_t pps_unlock, uint32_t power_cap_w,
                                    uint32_t night_guard, uint32_t rev_10w) {
    uint32_t lim = clamp_u32(limit_pct, 50U, 100U);
    uint32_t b80 = bypass_80 ? 1U : 0U;
    uint32_t pps = pps_unlock ? 1U : 0U;
    uint32_t cap_w = snap_power_cap_w(power_cap_w);
    uint32_t ng  = night_guard ? 1U : 0U;
    uint32_t r10 = rev_10w ? 1U : 0U;
    /* Hardware safety interlock: reverse 10W cannot engage concurrently with sink bypass */
    if (r10) b80 = 0U;

    char body[288];
    snprintf(body, sizeof(body),
             "charge_limit_pct=%u\n"
             "bypass_80_enabled=%u\n"
             "pps_full_unlock=%u\n"
             "smart_fv=0\n"
             "power_cap_w=%u\n"
             "night_temp_guard=%u\n"
             "reverse_10w_enabled=%u\n",
             lim, b80, pps, cap_w, ng, r10);

    pthread_mutex_lock(&g_ctrl_mtx);
    int rc = write_conf_inplace_locked("charging_policy.conf", body);
    pthread_mutex_unlock(&g_ctrl_mtx);
    return rc;
}

int ctrl_bridge_set_group3_haptics_audio(uint32_t preset, uint32_t tap_pct,
                                         uint32_t kbd_pct, uint32_t ring_pct,
                                         uint32_t clab_dms, int32_t f0_trim_hz,
                                         uint32_t vocal_200, uint32_t spatial_on,
                                         uint32_t usb_dac_bp, uint32_t torch_gear) {
    uint32_t pr = clamp_u32(preset, 0U, 5U);
    uint32_t tp = clamp_u32(tap_pct, 0U, CTRL_HAPTICS_MAX_PCT);
    uint32_t kp = clamp_u32(kbd_pct, 0U, CTRL_HAPTICS_MAX_PCT);
    uint32_t rp = clamp_u32(ring_pct, 0U, CTRL_HAPTICS_MAX_PCT);
    uint32_t cb = clamp_u32(clab_dms, CTRL_HAPTICS_MIN_CLAB_DMS, CTRL_HAPTICS_MAX_CLAB_DMS);
    int32_t  f0 = clamp_i32(f0_trim_hz, -8, 8);
    uint32_t tg = clamp_u32(torch_gear, 0U, CTRL_TORCH_MAX_GEAR);
    uint32_t ma = kTorchGearMa[tg];

    char hbody[256], abody[160], tbody[96];
    snprintf(hbody, sizeof(hbody),
             "preset_id=%u\ntap_pct=%u\nkbd_pct=%u\nring_pct=%u\ndial_pct=%u\n"
             "clab_braking_dms=%u\nf0_trim_hz=%d\nvbst_ceiling_pct=64\n",
             pr, tp, kp, rp, kp, cb, (int)f0);
    snprintf(abody, sizeof(abody),
             "dual_spk_vocal_200=%u\nspatial_audio_on=%u\nusb_dac_bitperfect=%u\n",
             vocal_200 ? 1U : 0U, spatial_on ? 1U : 0U, usb_dac_bp ? 1U : 0U);
    snprintf(tbody, sizeof(tbody),
             "torch_gear=%u\ntorch_ma=%u\nmax_ma=500\n", tg, ma);

    pthread_mutex_lock(&g_ctrl_mtx);
    int rc = 0;
    if (write_conf_inplace_locked("haptics_cs40l26.conf", hbody) != 0) rc = -1;
    if (write_conf_inplace_locked("audio_effects.conf", abody) != 0) rc = -1;
    if (write_conf_inplace_locked("torch_level.conf", tbody) != 0) rc = -1;
    pthread_mutex_unlock(&g_ctrl_mtx);
    return rc;
}

int ctrl_bridge_set_group4_sec_purity_comms(uint32_t fp_blind, uint32_t stealth_on,
                                            uint32_t purity_mask_6bit, uint32_t hotspot_band,
                                            uint32_t caller_id, uint32_t call_rec,
                                            uint32_t offline_nlp, uint32_t wake_esim) {
    uint32_t fb = fp_blind ? 1U : 0U;
    uint32_t st = stealth_on ? 1U : 0U;
    uint32_t hb = clamp_u32(hotspot_band, 0U, 2U);
    static const char *const kHotspotNames[3] = { "5g", "6g-eht", "relay" };

    char fp_b[192], st_b[96], pr_b[288], hs_b[128], ca_b[128], gn_b[96], eu_b[96];
    snprintf(fp_b, sizeof(fp_b),
             "blind_unlock=%u\nlow_bat_cutoff_pct=15\nhaptic_ms=12\n"
             "sensor_center_x_permil=500\nsensor_center_y_permil=782\nsensor_radius_px=92\n",
             fb);
    snprintf(st_b, sizeof(st_b), "dual_stealth_on=%u\nhide_dev_traces=%u\n", st, st);
    snprintf(pr_b, sizeof(pr_b),
             "hiview_telemetry=%u\n"
             "oaid_zero_lock=%u\n"
             "security_guard_cloud=%u\n"
             "install_cloud_scan=%u\n"
             "browser_url_check=%u\n"
             "ad_bidding_sink=%u\n",
             (purity_mask_6bit & (1U << 0)) ? 1U : 0U,
             (purity_mask_6bit & (1U << 1)) ? 1U : 0U,
             (purity_mask_6bit & (1U << 2)) ? 1U : 0U,
             (purity_mask_6bit & (1U << 3)) ? 1U : 0U,
             (purity_mask_6bit & (1U << 4)) ? 1U : 0U,
             (purity_mask_6bit & (1U << 5)) ? 1U : 0U);
    snprintf(hs_b, sizeof(hs_b), "hotspot_band=%u\nhotspot_profile=%s\n", hb, kHotspotNames[hb]);
    snprintf(ca_b, sizeof(ca_b),
             "offline_caller_id=%u\nsilent_call_rec=%u\nprox_ear_lock=1\n",
             caller_id ? 1U : 0U, call_rec ? 1U : 0U);
    snprintf(gn_b, sizeof(gn_b), "offline_nlp_on=%u\nbaro_altitude_assist=1\n",
             offline_nlp ? 1U : 0U);

    pthread_mutex_lock(&g_ctrl_mtx);
    char prev_eu[128];
    read_conf_locked("euicc_trigger.conf", prev_eu, sizeof(prev_eu));
    uint32_t eseq = parse_kv_u32(prev_eu, "esim_wake_seq", 0U);
    if (wake_esim) eseq++;
    snprintf(eu_b, sizeof(eu_b), "esim_wake_seq=%u\nidle_exit_ms=60000\n", eseq);

    int rc = 0;
    if (write_conf_inplace_locked("fp_mode.conf", fp_b) != 0) rc = -1;
    if (write_conf_inplace_locked("stealth_policy.conf", st_b) != 0) rc = -1;
    if (write_conf_inplace_locked("privacy_state.conf", pr_b) != 0) rc = -1;
    if (write_conf_inplace_locked("hotspot_policy.conf", hs_b) != 0) rc = -1;
    if (write_conf_inplace_locked("call_assist.conf", ca_b) != 0) rc = -1;
    if (write_conf_inplace_locked("gnss_nlp.conf", gn_b) != 0) rc = -1;
    if (write_conf_inplace_locked("euicc_trigger.conf", eu_b) != 0) rc = -1;
    pthread_mutex_unlock(&g_ctrl_mtx);
    return rc;
}

int ctrl_bridge_set_group5_system_maint(uint32_t anco_freeze, uint32_t emerg_swap,
                                        uint32_t wireless_cast, uint32_t trigger_usb_eject,
                                        uint32_t usb_hdc, uint32_t wireless_dbg,
                                        uint32_t usb_ncm) {
    uint32_t af = anco_freeze ? 1U : 0U;
    uint32_t es = emerg_swap ? 1U : 0U;

    char af_b[96], sw_b[128], sd_b[128], dc_b[128];
    snprintf(af_b, sizeof(af_b), "anco_auto_freeze=%u\nalarm_exempt=1\n", af);
    snprintf(sw_b, sizeof(sw_b),
             "emergency_flash_swap_enabled=%u\nemergency_swap_mb=%u\nzram_size_mb=8192\n",
             es, es ? 4096U : 0U);
    snprintf(dc_b, sizeof(dc_b),
             "usb_hdc_enabled=%u\nwireless_debug_on=%u\nusb_ncm_tether=%u\n",
             usb_hdc ? 1U : 0U, wireless_dbg ? 1U : 0U, usb_ncm ? 1U : 0U);

    pthread_mutex_lock(&g_ctrl_mtx);
    char prev_sd[192];
    read_conf_locked("storage_display_ext.conf", prev_sd, sizeof(prev_sd));
    uint32_t ej_seq = parse_kv_u32(prev_sd, "usb_eject_seq", 0U);
    if (trigger_usb_eject) ej_seq++;
    snprintf(sd_b, sizeof(sd_b),
             "wireless_cast_enabled=%u\nusb_eject_seq=%u\n",
             wireless_cast ? 1U : 0U, ej_seq);

    int rc = 0;
    if (write_conf_inplace_locked("anco_freeze.conf", af_b) != 0) rc = -1;
    if (write_conf_inplace_locked("oom_flash_swap.conf", sw_b) != 0) rc = -1;
    if (write_conf_inplace_locked("storage_display_ext.conf", sd_b) != 0) rc = -1;
    if (write_conf_inplace_locked("dev_connect.conf", dc_b) != 0) rc = -1;
    pthread_mutex_unlock(&g_ctrl_mtx);
    return rc;
}

int ctrl_bridge_arm_reboot_target(uint32_t target_mode, const char *ota_pkg_path,
                                  char *err_buf, size_t err_cap) {
    if (target_mode != DJBC_MODE_RECOVERY &&
        target_mode != DJBC_MODE_FASTBOOTD &&
        target_mode != DJBC_MODE_AUTO_OTA) {
        if (err_buf && err_cap > 0U) snprintf(err_buf, err_cap, "invalid reboot target_mode");
        return -1;
    }
    pthread_mutex_lock(&g_ctrl_mtx);
    uint32_t nonce = ++g_djbc_nonce;
    int rc = djbc_write_oneshot(g_misc_path, target_mode, ota_pkg_path, nonce, err_buf, err_cap);
    pthread_mutex_unlock(&g_ctrl_mtx);
    return rc;
}

static int sanitize_uri_to_local_path(const char *uri, char *out_path, size_t out_cap) {
    if (!uri || !uri[0] || !out_path || out_cap < 16U) return -1;
    const char *p = uri;
    if (strncmp(p, "file://media/", 13) == 0) {
        snprintf(out_path, out_cap, "/storage/media/100/local/files/%s", p + 13);
    } else if (strncmp(p, "file://docs/", 12) == 0) {
        snprintf(out_path, out_cap, "/storage/Users/currentUser/%s", p + 12);
    } else if (strncmp(p, "file://", 7) == 0) {
        const char *sl = strchr(p + 7, '/');
        if (!sl) return -2;
        snprintf(out_path, out_cap, "%s", sl);
    } else if (p[0] == '/') {
        snprintf(out_path, out_cap, "%s", p);
    } else {
        return -3;
    }
    if (strstr(out_path, "..") != NULL) return -4;
    for (size_t i = 0U; out_path[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)out_path[i];
        if (c < 0x20U || c == ';' || c == '|' || c == '&' || c == '`') return -5;
    }
    return 0;
}

int ctrl_bridge_dispatch_package_install(const char *pkg_uri_or_path,
                                         char *summary_out, size_t summary_cap) {
    char local_p[384];
    if (sanitize_uri_to_local_path(pkg_uri_or_path, local_p, sizeof(local_p)) != 0) {
        if (summary_out && summary_cap > 0U) {
            snprintf(summary_out, summary_cap, "安装包路径校验未通过");
        }
        return -1;
    }

    /* Record last install request deterministically for diagnostics / host test */
    char req_body[448];
    snprintf(req_body, sizeof(req_body), "last_pkg_path=%s\n", local_p);
    pthread_mutex_lock(&g_ctrl_mtx);
    (void)write_conf_inplace_locked("last_pkg_install.state", req_body);
    pthread_mutex_unlock(&g_ctrl_mtx);

    const char *helper = "/vendor/bin/dijun_pkg_direct_install";
    if (access(helper, X_OK) != 0) {
        if (summary_out && summary_cap > 0U) {
            snprintf(summary_out, summary_cap, "已登记安装包分发请求: %s", local_p);
        }
        return 0;
    }

    pid_t pid = fork();
    if (pid < 0) return -2;
    if (pid == 0) {
        char *const argv[] = { (char *)helper, (char *)"--in", local_p, NULL };
        execv(helper, argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0) {
        if (errno != EINTR) return -3;
    }
    int ok = (WIFEXITED(st) && WEXITSTATUS(st) == 0);
    if (summary_out && summary_cap > 0U) {
        snprintf(summary_out, summary_cap, "%s",
                 ok ? "已完成一键对齐签名与智能安装" : "安装包校验或安装未完成");
    }
    return ok ? 0 : -4;
}

int ctrl_bridge_state_to_json(char *json_out, size_t json_cap) {
    if (!json_out || json_cap < 768U) return -1;
    dijun_control_state_t st;
    (void)ctrl_bridge_load_state(&st);

    uint32_t pmask = 0U;
    for (uint32_t i = 0U; i < CTRL_PURITY_MOD_COUNT; ++i) {
        if (st.purity_flags[i]) pmask |= (1U << i);
    }

    int n = snprintf(
        json_out, json_cap,
        "{"
        "\"perfMode\":%u,\"refreshMode\":%u,\"gpuMode\":%u,"
        "\"aod5s\":%s,\"forceAodOff\":%s,\"dt2w\":%s,"
        "\"gameTouch\":%s,\"edgeLevel\":%u,"
        "\"chargeLimit\":%u,\"bypass80\":%s,\"ppsUnlock\":%s,\"powerCapW\":%u,"
        "\"nightGuard\":%s,\"reverse10w\":%s,"
        "\"battPct\":%u,\"battTempDeciC\":%d,\"battHealthPct\":%u,"
        "\"hapPreset\":%u,\"tapPct\":%u,\"kbdPct\":%u,\"ringPct\":%u,"
        "\"clabDms\":%u,\"f0TrimHz\":%d,"
        "\"vocal200\":%s,\"spatialAudio\":%s,\"usbDacBp\":%s,"
        "\"torchGear\":%u,\"torchMa\":%u,"
        "\"fpBlind\":%s,\"stealthOn\":%s,\"purityMask\":%u,"
        "\"hotspotBand\":%u,\"callerId\":%s,\"callRec\":%s,"
        "\"offlineNlp\":%s,\"esimWakeSeq\":%u,"
        "\"ancoFreeze\":%s,\"emergSwap\":%s,\"wirelessCast\":%s,\"usbEjectSeq\":%u,"
        "\"usbHdc\":%s,\"wirelessDebug\":%s,\"usbNcm\":%s,\"rebootTarget\":%u"
        "}",
        st.perf_mode, st.refresh_mode, st.gpu_mode,
        st.aod_5s_enabled ? "true" : "false",
        st.force_aod_off ? "true" : "false",
        st.double_tap_wake ? "true" : "false",
        st.game_touch_boost ? "true" : "false",
        st.edge_reject_level,
        st.charge_limit_pct,
        st.bypass_80_enabled ? "true" : "false",
        st.pps_full_unlock ? "true" : "false",
        st.power_cap_w,
        st.night_temp_guard ? "true" : "false",
        st.reverse_10w_enabled ? "true" : "false",
        st.batt_capacity_pct, st.batt_temp_deci_c, st.batt_health_pct,
        st.haptics_preset, st.haptics_tap_pct, st.haptics_kbd_pct, st.haptics_ring_pct,
        st.clab_braking_dms, (int)st.f0_trim_hz,
        st.dual_spk_vocal_200 ? "true" : "false",
        st.spatial_audio_on ? "true" : "false",
        st.usb_dac_bitperfect ? "true" : "false",
        st.torch_gear, st.torch_current_ma,
        st.fp_blind_unlock ? "true" : "false",
        st.dual_stealth_on ? "true" : "false",
        pmask,
        st.hotspot_band,
        st.offline_caller_id ? "true" : "false",
        st.silent_call_rec ? "true" : "false",
        st.offline_nlp_on ? "true" : "false",
        st.esim_wake_seq,
        st.anco_auto_freeze ? "true" : "false",
        st.emergency_flash_swap ? "true" : "false",
        st.wireless_cast_enabled ? "true" : "false",
        st.usb_eject_seq,
        st.usb_hdc_enabled ? "true" : "false",
        st.wireless_debug_on ? "true" : "false",
        st.usb_ncm_tether ? "true" : "false",
        st.last_reboot_target);
    return (n > 0 && (size_t)n < json_cap) ? 0 : -2;
}

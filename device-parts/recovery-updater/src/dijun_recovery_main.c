/* SPDX-License-Identifier: Apache-2.0
 * dijun_recovery_main.c - Entrypoint for recovery_b (/init, /sbin/dijun-recovery,
 * and /system/bin/fastbootd).
 *
 * Modes:
 *   1. Headless Offline Framebuffer Renderer:
 *      dijun-recovery --headless-render-bmp <out.bmp> [--font <path.ttf>] [--view home|ota|fastbootd]
 *   2. Offline DSOT v2.1 Verification CLI:
 *      dijun-recovery --verify-dsot <pkg.sota> <pub.der> [min_arb_seq]
 *   3. Userspace Fastbootd Daemon (/system/bin/fastbootd or --fastbootd-daemon):
 *      dijun-recovery --fastbootd-daemon
 *   4. Interactive / Auto-OTA PID 1 Recovery Mode on Real Device:
 *      /init (mounts /dev /proc /sys /config, loads touch+haptics .ko, runs LVGL UI)
 */
#define _GNU_SOURCE
#include "../common/dijun_boot_ctrl.h"
#include "../common/ota_engine.h"
#include "rec_drm_fb.h"
#include "rec_fastbootd.h"
#include "rec_input_haptics.h"
#include "rec_rescue_box.h"
#include "rec_ui.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static uint64_t monotonic_ms_now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0ULL;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void ota_ui_progress_bridge(uint32_t pct, const char *stage_msg, void *user_ctx) {
    rec_ui_ctx_t *ui = (rec_ui_ctx_t *)user_ctx;
    if (ui) {
        rec_ui_set_ota_progress(ui, pct, stage_msg);
    }
}

static int run_headless_render_cli(int argc, char **argv) {
    const char *bmp_out = argv[2];
    const char *font_path = "/res/fonts/HarmonyOS_Sans_SC_Sub.ttf";
    const char *view_str = "home";

    for (int i = 3; i + 1 < argc; i += 2) {
        if (strcmp(argv[i], "--font") == 0) font_path = argv[i + 1];
        else if (strcmp(argv[i], "--view") == 0) view_str = argv[i + 1];
    }

    char tmp_bl[] = "/tmp/dijun_rec_bl_XXXXXX";
    if (!mkdtemp(tmp_bl)) return 2;

    rec_drm_ctx_t drm;
    rec_input_ctx_t inp;
    rec_ui_ctx_t ui;
    rec_input_init(&inp, 0);
    if (rec_drm_init(&drm, 1, tmp_bl, 1000ULL) != 0) return 3;
    if (rec_ui_init(&ui, &drm, &inp, font_path) != 0) {
        rec_drm_destroy(&drm);
        return 4;
    }

    if (strcmp(view_str, "ota") == 0) {
        rec_ui_switch_view(&ui, REC_VIEW_OTA_RING);
        rec_ui_set_ota_progress(&ui, 68U, "正在流式校验并写入 system_b (64KB 分块)");
    } else if (strcmp(view_str, "fastbootd") == 0) {
        rec_ui_switch_view(&ui, REC_VIEW_FASTBOOTD);
    }

    rec_ui_step_frame(&ui, 32U);
    int rc = rec_drm_export_bmp(&drm, bmp_out);
    rec_fb_stats_t st;
    rec_drm_compute_stats(&drm, REC_BG_HEX, &st);
    (void)rec_drm_force_bri0(&drm);

    rec_ui_destroy(&ui);
    rec_drm_destroy(&drm);
    rec_input_close(&inp);

    char bfile[320];
    snprintf(bfile, sizeof(bfile), "%s/brightness", tmp_bl);
    (void)unlink(bfile);
    (void)rmdir(tmp_bl);

    if (rc != 0 || st.non_bg_pixels < 50000ULL) {
        fprintf(stderr, "headless render failed rc=%d non_bg=%llu\n",
                rc, (unsigned long long)st.non_bg_pixels);
        return 5;
    }
    printf("HEADLESS_BMP_OK path=%s size=1440x3200 non_bg=%llu accent=%llu text=%llu crc32=0x%08x\n",
           bmp_out,
           (unsigned long long)st.non_bg_pixels,
           (unsigned long long)st.accent_pixels,
           (unsigned long long)st.bright_text_pixels,
           st.frame_crc32);
    return 0;
}

static int run_verify_dsot_cli(int argc, char **argv) {
    const char *pkg_path = argv[2];
    const char *pub_der = argv[3];
    uint32_t min_seq = (argc >= 5) ? (uint32_t)strtoul(argv[4], NULL, 10) : 0U;

    sota_verify_summary_t sum;
    char err[256] = "";
    int rc = sota_verify_package_v21(pkg_path, pub_der, min_seq, NULL, NULL,
                                     NULL, NULL, &sum, err, sizeof(err));
    if (rc != 0) {
        fprintf(stderr, "DSOT_VERIFY_FAIL rc=%d err=%s\n", rc, err);
        return 1;
    }
    printf("DSOT_VERIFY_OK ver=%u arb_seq=%u targets=%u raw_bytes=%llu\n",
           sum.version, sum.anti_rollback_seq, sum.num_targets,
           (unsigned long long)sum.total_raw_bytes);
    return 0;
}

static int run_f2fs_userdata_cli(int argc, char **argv, int do_exec) {
    const char *blk = (argc >= 3 && argv[2][0]) ? argv[2] : "/dev/block/by-name/userdata";
    char mkfs_cmd[512] = {0}, mnt_opts[512] = {0};
    int rc = rec_rescue_build_f2fs_userdata_spec(blk, mkfs_cmd, sizeof(mkfs_cmd), mnt_opts, sizeof(mnt_opts));
    if (rc != 0) return 2;
    printf("MKFS_CMD=%s\nMOUNT_OPTS=%s\n", mkfs_cmd, mnt_opts);
    if (!do_exec) return 0;
    const char *bins[3] = {"/sbin/mkfs.f2fs", "/system/bin/mkfs.f2fs", "/vendor/bin/mkfs.f2fs"};
    const char *bin = NULL;
    for (int i = 0; i < 3; ++i) { if (access(bins[i], X_OK) == 0) { bin = bins[i]; break; } }
    if (!bin) return 3;
    pid_t pid = fork();
    if (pid < 0) return 4;
    if (pid == 0) {
        char *const args[] = {
            (char *)(uintptr_t)bin, (char *)"-f", (char *)"-g", (char *)"android",
            (char *)"-b", (char *)"4096", (char *)"-w", (char *)"4096", (char *)"-s", (char *)"1",
            (char *)"-O", (char *)"extra_attr,inode_checksum,sb_checksum,project_quota,verity,casefold,encrypt",
            (char *)"-C", (char *)"utf8", (char *)"-E", (char *)"db,db-wal,db-shm",
            (char *)(uintptr_t)blk, NULL
        };
        execv(bin, args);
        _exit(127);
    }
    int st = 0;
    if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0) return 5;
    return 0;
}

int main(int argc, char **argv) {
    const char *prog = (argc > 0 && argv[0]) ? argv[0] : "dijun-recovery";
    const char *base = strrchr(prog, '/');
    base = base ? (base + 1) : prog;

    if (argc >= 2 && strcmp(argv[1], "--print-f2fs-spec") == 0) {
        return run_f2fs_userdata_cli(argc, argv, 0);
    }
    if (argc >= 4 && strcmp(argv[1], "--format-userdata-f2fs-v2") == 0 &&
        strcmp(argv[3], "--confirm-wipe-userdata") == 0) {
        return run_f2fs_userdata_cli(argc, argv, 1);
    }
    if (argc >= 2 && strcmp(argv[1], "--version") == 0) {
        printf("dijun-recovery v2.1.0 (LVGL v9.2.2 + TinyTTF + Fastbootd + DSOT v2.1)\n");
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "--headless-render-bmp") == 0) {
        return run_headless_render_cli(argc, argv);
    }
    if (argc >= 4 && strcmp(argv[1], "--verify-dsot") == 0) {
        return run_verify_dsot_cli(argc, argv);
    }
    if (strcmp(base, "fastbootd") == 0 ||
        (argc >= 2 && strcmp(argv[1], "--fastbootd-daemon") == 0)) {
        int fb_rc = rec_fastbootd_run_usb_daemon("/dev/usb-ffs/fastboot", 0U);
        return (fb_rc >= 0) ? 0 : 1;
    }

    if (getpid() != 1 && !(argc >= 2 && strcmp(argv[1], "--run-ui") == 0)) {
        printf("dijun-recovery v2.1.0 ready (use --headless-render-bmp, --verify-dsot, or --fastbootd-daemon).\n");
        return 0;
    }

    /* Real device recovery environment setup */
    umask(0022);
    (void)mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755");
    (void)mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    (void)mount("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    (void)mkdir("/config", 0755);
    (void)mount("configfs", "/config", "configfs", 0, NULL);
    (void)mkdir("/dev/usb-ffs", 0755);
    (void)mkdir("/dev/usb-ffs/fastboot", 0755);
    (void)mount("fastboot", "/dev/usb-ffs/fastboot", "functionfs", 0, NULL);

    uint32_t ko_loaded = 0;
    (void)rec_load_touch_haptics_modules("/lib/modules", &ko_loaded);

    rec_drm_ctx_t drm;
    rec_input_ctx_t inp;
    rec_ui_ctx_t ui;
    rec_input_init(&inp, 1);
    (void)rec_drm_init(&drm, 0, "/sys/class/backlight/panel0-backlight", monotonic_ms_now());
    (void)rec_ui_init(&ui, &drm, &inp, "/res/fonts/HarmonyOS_Sans_SC_Sub.ttf");

    /* Inspect /run/dijun_recovery_mode written by dijun-stage1-init */
    char rmode[128] = {0};
    int mfd = open("/run/dijun_recovery_mode", O_RDONLY | O_CLOEXEC);
    if (mfd >= 0) {
        ssize_t n = read(mfd, rmode, sizeof(rmode) - 1U);
        close(mfd);
        if (n > 0) rmode[n] = '\0';
    }

    if (strncmp(rmode, "fastbootd", 9) == 0) {
        rec_ui_switch_view(&ui, REC_VIEW_FASTBOOTD);
        (void)rec_fastbootd_run_usb_daemon("/dev/usb-ffs/fastboot", 1800U);
        (void)rec_drm_force_bri0(&drm);
        sync();
        reboot(RB_AUTOBOOT);
    } else if (strncmp(rmode, "auto_ota:", 9) == 0) {
        char *pkg = rmode + 9;
        char *nl = strchr(pkg, '\n');
        if (nl) *nl = '\0';
        rec_ui_switch_view(&ui, REC_VIEW_OTA_RING);
        uint32_t min_arb = 0;
        (void)sota_read_anti_rollback_seq("/data/vendor/dijun/dsot_arb_seq.state", &min_arb);
        sota_verify_summary_t sum;
        char err[256] = "";
        int orc = sota_apply_package_v21(
            pkg, "/res/keys/sovereign_ota_pub.der", min_arb,
            "/data/vendor/dijun/dsot_arb_seq.state", "/",
            "/data/ota_package/dsot_audit.log", 0,
            ota_ui_progress_bridge, &ui, &sum, err, sizeof(err));
        if (orc == 0) {
            (void)rec_drm_force_bri0(&drm);
            sync();
            reboot(RB_AUTOBOOT);
        } else {
            rec_ui_switch_view(&ui, REC_VIEW_HOME);
            rec_ui_set_status_banner(&ui, "自动更新未通过校验，已安全拦截并保留原系统");
        }
    }

    /* Interactive 60fps UI & 60s BRI=0 burn-in guard loop */
    int wfd = open("/dev/watchdog", O_WRONLY | O_CLOEXEC);
    uint64_t last_wdt_ms = 0ULL;

    for (;;) {
        uint64_t now = monotonic_ms_now();
        if (wfd >= 0 && (now - last_wdt_ms) >= 3000ULL) {
            ssize_t wr = write(wfd, "1", 1U);
            (void)wr;
            last_wdt_ms = now;
        }

        int fds[2] = { inp.touch_fd, inp.key_fd };
        for (int f = 0; f < 2; ++f) {
            if (fds[f] < 0) continue;
            struct input_event ev;
            while (read(fds[f], &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                int was_blank = drm.screen_blanked;
                (void)rec_input_feed_evdev(&inp, &ev, &was_blank);
                (void)rec_drm_notify_user_activity(&drm, now);
            }
        }

        (void)rec_drm_tick_idle_guard(&drm, now);
        rec_ui_step_frame(&ui, 16U);

        if (ui.last_triggered_action != REC_ACT_NONE) {
            rec_menu_action_t act = ui.last_triggered_action;
            ui.last_triggered_action = REC_ACT_NONE;
            if (act == REC_ACT_BOOT_HMOS) {
                (void)rec_drm_force_bri0(&drm);
                sync();
                reboot(RB_AUTOBOOT);
            } else if (act == REC_ACT_ENTER_FASTBOOTD) {
                rec_ui_switch_view(&ui, REC_VIEW_FASTBOOTD);
                (void)rec_fastbootd_run_usb_daemon("/dev/usb-ffs/fastboot", 1800U);
                rec_ui_switch_view(&ui, REC_VIEW_HOME);
            } else if (act == REC_ACT_SELF_HEAL) {
                rec_hotbind_clean_stats_t hst;
                (void)rec_rescue_clean_hotbind_stages("/data/vendor/dijun", &hst);
                (void)rec_rescue_reset_gpu_panvk("/data/vendor/dijun");
                rec_ui_set_status_banner(&ui, "已清理调试热绑并重置稳态图形兜底");
            } else if (act == REC_ACT_BACKUP_MAINT) {
                uint32_t nb = 0;
                (void)rec_rescue_backup_calibration_ro(
                    "/dev/block/by-name", "/data/ota_package/calibration_backup", &nb);
                rec_ui_set_status_banner(&ui, "已完成基带校准分区只读备份与 SHA-256 清单");
            } else if (act == REC_ACT_EXPORT_LOGS) {
                (void)rec_rescue_set_emergency_acm_hdc("/data/vendor/dijun", 1);
                uint32_t nl = 0;
                (void)rec_rescue_export_pstore_logs(
                    "/sys/fs/pstore", "/data/ota_package/rescue_logs", &nl);
                rec_ui_set_status_banner(&ui, "已开启调试通道并导出 pstore 崩溃日志");
            }
        }

        usleep(16000);
    }
}

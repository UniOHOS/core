/* SPDX-License-Identifier: Apache-2.0
 * dijun_usb_udc_guard.c - Wave 4.8 USB dwc3 UDC Self-Heal & Developer-Options Guard v3
 * Target: /vendor/bin/dijun_usb_udc_guard (static AArch64 PAC+BTI)
 *
 * Wave 4.8 (W48-P5) Contract:
 *   - Strictly follows persist.hdc.mode.usb (abstract injectable reader for unit tests):
 *       * OFF (disable / unreadable): physically unlinks ffs.dijunhdc (and legacy f2).
 *         Protects boot first-15s ttyACM0 golden rescue window (uptime < 15000ms) and
 *         pre-desktop bringup; once desktop is ready AND uptime >= 15000ms, retracts
 *         early serial (acm.usb0 / f1 + unbind UDC + retraction marker) for zero
 *         exposure on public chargers. Recovery/fastbootd remain unaffected.
 *       * ON (enable): fixes healthy_active false-positive when ep1_ready && !has_ffs;
 *         if continuous >= 1500ms, auto-links ffs.dijunhdc and rebinds UDC with
 *         cooldown/retry backoff; < 1500ms strictly debounces without false trigger.
 *   - Enforces unique singleton flock lock (default /data/vendor/dijun/usb_udc_guard.lock,
 *     fail-closed on lock contention or open failure in daemon mode).
 *   - Zero /proc directory traversal in steady-state healthy or OFF polling.
 *   - Preserves Wave 4.4 OTG/DP dwc3-absent NOOP & instant reappear rebind.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DIJUN_USB_GUARD_TAG                  "postw48-usb-udc-guard-v4-20261128"
#define DIJUN_USB_GUARD_DIAG_MAX             (128u * 1024u)
#define DIJUN_USB_GUARD_MAX_RETRIES          3
#define DIJUN_USB_DEFAULT_UDC                "e1ac0000.dwc3"
#define DIJUN_USB_GUARD_FFS_HEAL_DEBOUNCE_MS 1500ULL
#define DIJUN_USB_GUARD_RESCUE_WINDOW_MS     15000ULL
#define DIJUN_USB_GUARD_PARAM_WS_MAX         (2u * 1024u * 1024u)
#define DIJUN_USB_GUARD_DEFAULT_LOCK_REL     "/data/vendor/dijun/usb_udc_guard.lock"
#define DIJUN_USB_GUARD_FALLBACK_LOCK_REL    "/data/vendor/usb_udc_guard.lock"
#define DIJUN_USB_GUARD_RETRACT_MARKER_REL   "/data/vendor/dijun/early_acm_retracted"
#define DIJUN_USB_GUARD_FUNC_MODE_REL        "/data/vendor/dijun/usb_func_mode"

enum usb_func_mode {
    USB_FUNC_NONE  = 0,
    USB_FUNC_NCM   = 1, /* Driverless USB NCM tethering (kernel built-in), RNDIS fallback */
    USB_FUNC_RNDIS = 2, /* Explicit RNDIS fallback via xring_usb_rndis.ko */
    USB_FUNC_MTP   = 3, /* Native MTP file transfer */
    USB_FUNC_PTP   = 4  /* Native PTP photo transfer */
};

#ifndef DIJUN_USB_GUARD_UNIT_TEST
static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig)
{
    (void)sig;
    g_stop = 1;
}
#endif

static uint64_t mono_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0ULL;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void join_path(char *dst, size_t cap, const char *root, const char *rel)
{
    if (!root || !root[0] || (root[0] == '/' && root[1] == '\0')) {
        snprintf(dst, cap, "%s", rel);
    } else {
        size_t rlen = strlen(root);
        while (rlen > 0 && root[rlen - 1] == '/') {
            rlen--;
        }
        snprintf(dst, cap, "%.*s%s", (int)rlen, root, rel);
    }
}

static int read_trimmed_line(const char *path, char *buf, size_t cap)
{
    if (!buf || cap == 0) return -EINVAL;
    buf[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    ssize_t n = read(fd, buf, cap - 1u);
    int err = (n < 0) ? errno : 0;
    close(fd);
    if (n < 0) {
        buf[0] = '\0';
        return -err;
    }
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                     buf[n - 1] == ' ' || buf[n - 1] == '\t')) {
        buf[--n] = '\0';
    }
    return 0;
}

static int write_text_file(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0) return -errno;
    size_t len = strlen(text);
    ssize_t w = write(fd, text, len);
    int err = (w < 0) ? errno : 0;
    close(fd);
    if (w < 0) return -err;
    if ((size_t)w != len) return -EIO;
    return 0;
}

static int write_create_file(const char *path, const char *text, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return -errno;
    size_t len = strlen(text);
    ssize_t w = write(fd, text, len);
    int err = (w < 0) ? errno : 0;
    close(fd);
    if (w < 0) return -err;
    if ((size_t)w != len) return -EIO;
    return 0;
}

static void diag_log(const char *diag_path, const char *msg)
{
    if (!diag_path || !diag_path[0] || !msg) return;
    int fd = open(diag_path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0666);
    if (fd < 0) return;
    (void)chmod(diag_path, 0666);
    struct stat st;
    if (fstat(fd, &st) == 0 && (uint64_t)st.st_size < (uint64_t)DIJUN_USB_GUARD_DIAG_MAX) {
        char line[512];
        int n = snprintf(line, sizeof(line), "[%llu] %s: %s\n",
                         (unsigned long long)mono_ms(), DIJUN_USB_GUARD_TAG, msg);
        if (n > 0) {
            size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1u;
            ssize_t w = write(fd, line, len);
            (void)w;
        }
    }
    close(fd);
}

static bool path_exists(const char *p)
{
    struct stat st;
    return (lstat(p, &st) == 0);
}

/* ---------------- OpenHarmony param workspace & text fallback reader ---------------- */

static const unsigned char *find_bytes(const unsigned char *hay, size_t hlen,
                                       const char *needle, size_t nlen)
{
    if (!hay || !needle || nlen == 0 || nlen > hlen) return NULL;
    size_t limit = hlen - nlen;
    unsigned char first = (unsigned char)needle[0];
    for (size_t i = 0; i <= limit; ++i) {
        if (hay[i] == first && memcmp(hay + i, needle, nlen) == 0) {
            return hay + i;
        }
    }
    return NULL;
}

/* Matches OHOS ParamNode layout in /dev/__parameters__/u:object_r:*:s0:
 * key starts at offset 0 or right after NUL ('\0'), followed by '=', value, and NUL. */
static bool ohos_param_ws_lookup(const unsigned char *buf, size_t len,
                                 const char *key, char *out, size_t out_cap)
{
    size_t klen = strlen(key);
    size_t pos = 0;
    if (out && out_cap > 0) out[0] = '\0';
    if (!buf || !key || klen == 0 || len < klen + 2u) return false;

    while (pos + klen + 2u <= len) {
        const unsigned char *p = find_bytes(buf + pos, len - pos, key, klen);
        if (!p) return false;
        size_t at = (size_t)(p - buf);
        pos = at + 1u;
        if (at > 0 && buf[at - 1u] != 0) continue;
        if (buf[at + klen] != '=') continue;
        size_t vstart = at + klen + 1u;
        size_t j = 0;
        while (vstart + j < len && buf[vstart + j] != 0 && j + 1u < out_cap) {
            if (out) out[j] = (char)buf[vstart + j];
            j++;
        }
        if (out && out_cap > 0) out[j] = '\0';
        if (vstart + j < len && buf[vstart + j] == 0) {
            return true;
        }
    }
    return false;
}

static bool read_ohos_param_ws_file(const char *root, const char *ws_rel,
                                    const char *key, char *out, size_t out_cap)
{
    char path[448];
    join_path(path, sizeof(path), root, ws_rel);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return false;
    }
    size_t want = (size_t)st.st_size;
    if (want > DIJUN_USB_GUARD_PARAM_WS_MAX) want = DIJUN_USB_GUARD_PARAM_WS_MAX;
    unsigned char *buf = (unsigned char *)malloc(want);
    if (!buf) {
        close(fd);
        return false;
    }
    size_t got = 0;
    while (got < want) {
        ssize_t r = read(fd, buf + got, want - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    bool ok = (got > 0) && ohos_param_ws_lookup(buf, got, key, out, out_cap);
    free(buf);
    return ok;
}

static bool read_text_kv_file(const char *root, const char *rel,
                              const char *key, char *out, size_t out_cap)
{
    char path[448];
    join_path(path, sizeof(path), root, rel);
    FILE *fp = fopen(path, "re");
    if (!fp) return false;
    size_t klen = strlen(key);
    char line[512];
    bool found = false;
    while (fgets(line, sizeof(line), fp) != NULL) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (*s == '#' || *s == '\0' || *s == '\n' || *s == '\r') continue;
        if (strncmp(s, key, klen) != 0) continue;
        char *p = s + klen;
        while (*p == ' ' || *p == '\t') p++;
        if (*p != '=') continue;
        p++;
        while (*p == ' ' || *p == '\t' || *p == '"') p++;
        char *end = p + strlen(p);
        while (end > p && (end[-1] == '\n' || end[-1] == '\r' ||
                           end[-1] == ' ' || end[-1] == '\t' || end[-1] == '"')) {
            end--;
        }
        size_t vlen = (size_t)(end - p);
        if (out && out_cap > 0) {
            if (vlen >= out_cap) vlen = out_cap - 1u;
            memcpy(out, p, vlen);
            out[vlen] = '\0';
        }
        found = true;
    }
    fclose(fp);
    return found;
}

static int parse_enable_str(const char *val)
{
    if (!val || !val[0]) return -1;
    if (strcmp(val, "enable") == 0 || strcmp(val, "true") == 0 || strcmp(val, "1") == 0) {
        return 1;
    }
    if (strcmp(val, "disable") == 0 || strcmp(val, "false") == 0 || strcmp(val, "0") == 0) {
        return 0;
    }
    return -1;
}

/* Default OHOS persist.hdc.mode.usb reader:
 * 1) /dev/__parameters__/u:object_r:developtools_hdc_auth_param:s0 (live param workspace)
 * 2) /data/service/el1/startup/parameters/persist_parameters (persisted file fallback)
 * 3) /system/etc/param/hdc.para (default para fallback)
 * Fail-closed: returns 0 (disable) if absent or unreadable. */
static int default_read_hdc_usb_mode(void *ctx, const char *root)
{
    (void)ctx;
    char val[64];
    if (read_ohos_param_ws_file(root,
            "/dev/__parameters__/u:object_r:developtools_hdc_auth_param:s0",
            "persist.hdc.mode.usb", val, sizeof(val))) {
        int parsed = parse_enable_str(val);
        if (parsed >= 0) return parsed;
    }
    if (read_text_kv_file(root,
            "/data/service/el1/startup/parameters/persist_parameters",
            "persist.hdc.mode.usb", val, sizeof(val))) {
        int parsed = parse_enable_str(val);
        if (parsed >= 0) return parsed;
    }
    if (read_text_kv_file(root, "/system/etc/param/hdc.para",
            "persist.hdc.mode.usb", val, sizeof(val))) {
        int parsed = parse_enable_str(val);
        if (parsed >= 0) return parsed;
    }
    return 0;
}

/* Default OHOS desktop-ready reader:
 * Checks bootevent.boot.completed=true (devinfo_public_param / bootevent_param)
 * and bootevent.wms.fullscreen.ready=true (bootevent_wms_param / bootevent_param). */
static int default_read_desktop_ready(void *ctx, const char *root)
{
    (void)ctx;
    char val[64];
    if (read_ohos_param_ws_file(root,
            "/dev/__parameters__/u:object_r:devinfo_public_param:s0",
            "bootevent.boot.completed", val, sizeof(val)) &&
        strcmp(val, "true") == 0) {
        return 1;
    }
    if (read_ohos_param_ws_file(root,
            "/dev/__parameters__/u:object_r:bootevent_wms_param:s0",
            "bootevent.wms.fullscreen.ready", val, sizeof(val)) &&
        strcmp(val, "true") == 0) {
        return 1;
    }
    if (read_ohos_param_ws_file(root,
            "/dev/__parameters__/u:object_r:bootevent_param:s0",
            "bootevent.boot.completed", val, sizeof(val)) &&
        strcmp(val, "true") == 0) {
        return 1;
    }
    if (read_ohos_param_ws_file(root,
            "/dev/__parameters__/u:object_r:bootevent_param:s0",
            "bootevent.wms.fullscreen.ready", val, sizeof(val)) &&
        strcmp(val, "true") == 0) {
        return 1;
    }
    char fpath[448];
    join_path(fpath, sizeof(fpath), root, "/data/vendor/dijun/desktop_ready");
    if (read_trimmed_line(fpath, val, sizeof(val)) == 0 &&
        (strcmp(val, "1") == 0 || strcmp(val, "true") == 0)) {
        return 1;
    }
    return 0;
}

/* Single-file uptime reader (reads <root>/proc/uptime directly, never scans /proc). */
static uint64_t default_read_uptime_ms(void *ctx, const char *root)
{
    (void)ctx;
    char path[448], buf[128];
    join_path(path, sizeof(path), root, "/proc/uptime");
    if (read_trimmed_line(path, buf, sizeof(buf)) == 0 && isdigit((unsigned char)buf[0])) {
        char *end = NULL;
        unsigned long long sec = strtoull(buf, &end, 10);
        unsigned long long frac_ms = 0ULL;
        if (end && *end == '.') {
            const char *f = end + 1;
            unsigned long long mult = 100ULL;
            while (*f && isdigit((unsigned char)*f) && mult > 0ULL) {
                frac_ms += (unsigned long long)(*f - '0') * mult;
                mult /= 10ULL;
                f++;
            }
        }
        return (uint64_t)sec * 1000ULL + (uint64_t)frac_ms;
    }
    struct timespec ts;
#ifdef CLOCK_BOOTTIME
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
    }
#endif
    return mono_ms();
}

static uint64_t default_now_ms(void *ctx)
{
    (void)ctx;
    return mono_ms();
}

static int parse_usb_func_mode_str(const char *val)
{
    if (!val || !val[0]) return USB_FUNC_NONE;
    if (strstr(val, "ncm") != NULL) return USB_FUNC_NCM;
    if (strstr(val, "rndis") != NULL) return USB_FUNC_RNDIS;
    if (strstr(val, "mtp") != NULL) return USB_FUNC_MTP;
    if (strstr(val, "ptp") != NULL) return USB_FUNC_PTP;
    return USB_FUNC_NONE;
}

static const char *usb_func_mode_name(int mode)
{
    switch (mode) {
    case USB_FUNC_NCM:   return "ncm";
    case USB_FUNC_RNDIS: return "rndis";
    case USB_FUNC_MTP:   return "mtp";
    case USB_FUNC_PTP:   return "ptp";
    default:             return "none";
    }
}

/* Orthogonal USB data function reader (strictly independent of persist.hdc.mode.usb):
 * 1) /data/vendor/dijun/usb_func_mode (explicit single-token override)
 * 2) OHOS live sys.usb.config / persist.sys.usb.config param workspace */
static int default_read_usb_func_mode(void *ctx, const char *root)
{
    (void)ctx;
    char fpath[448], val[96];
    join_path(fpath, sizeof(fpath), root, DIJUN_USB_GUARD_FUNC_MODE_REL);
    if (read_trimmed_line(fpath, val, sizeof(val)) == 0 && val[0] != '\0') {
        return parse_usb_func_mode_str(val);
    }
    if (read_ohos_param_ws_file(root,
            "/dev/__parameters__/u:object_r:musl_param:s0",
            "sys.usb.config", val, sizeof(val))) {
        return parse_usb_func_mode_str(val);
    }
    if (read_ohos_param_ws_file(root,
            "/dev/__parameters__/u:object_r:devinfo_public_param:s0",
            "sys.usb.config", val, sizeof(val))) {
        return parse_usb_func_mode_str(val);
    }
    if (read_text_kv_file(root,
            "/data/service/el1/startup/parameters/persist_parameters",
            "persist.sys.usb.config", val, sizeof(val))) {
        return parse_usb_func_mode_str(val);
    }
    return USB_FUNC_NONE;
}

struct guard_ops {
    void *ctx;
    uint64_t (*now_ms)(void *ctx);
    uint64_t (*uptime_ms)(void *ctx, const char *root);
    int (*read_hdc_usb_mode)(void *ctx, const char *root);
    int (*read_desktop_ready)(void *ctx, const char *root);
    int (*read_usb_func_mode)(void *ctx, const char *root);
};

static int ops_usb_func_mode(const struct guard_ops *ops, const char *root)
{
    return (ops && ops->read_usb_func_mode)
               ? ops->read_usb_func_mode(ops->ctx, root)
               : default_read_usb_func_mode(NULL, root);
}

static uint64_t ops_now_ms(const struct guard_ops *ops)
{
    return (ops && ops->now_ms) ? ops->now_ms(ops->ctx) : default_now_ms(NULL);
}

static uint64_t ops_uptime_ms(const struct guard_ops *ops, const char *root)
{
    return (ops && ops->uptime_ms) ? ops->uptime_ms(ops->ctx, root) : default_read_uptime_ms(NULL, root);
}

static int ops_hdc_usb_mode(const struct guard_ops *ops, const char *root)
{
    return (ops && ops->read_hdc_usb_mode)
               ? ops->read_hdc_usb_mode(ops->ctx, root)
               : default_read_hdc_usb_mode(NULL, root);
}

static int ops_desktop_ready(const struct guard_ops *ops, const char *root)
{
    return (ops && ops->read_desktop_ready)
               ? ops->read_desktop_ready(ops->ctx, root)
               : default_read_desktop_ready(NULL, root);
}

/* ---------------- Hardware / gadget / proc helpers ---------------- */

static bool detect_udc_name(const char *root, const char *override_udc, char *out, size_t cap)
{
    if (override_udc && override_udc[0]) {
        snprintf(out, cap, "%s", override_udc);
        return true;
    }
    char p_pref[384];
    join_path(p_pref, sizeof(p_pref), root, "/sys/class/udc/e1ac0000.dwc3");
    struct stat st;
    if (stat(p_pref, &st) == 0 && S_ISDIR(st.st_mode)) {
        snprintf(out, cap, "e1ac0000.dwc3");
        return true;
    }
    char dirp[384];
    join_path(dirp, sizeof(dirp), root, "/sys/class/udc");
    DIR *d = opendir(dirp);
    if (!d) return false;
    struct dirent *de;
    bool found = false;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        if (strstr(de->d_name, "dummy") != NULL) continue;
        snprintf(out, cap, "%s", de->d_name);
        found = true;
        break;
    }
    closedir(d);
    return found;
}

static bool detect_gadget_dir(const char *root, const char *override_gadget, char *out, size_t cap)
{
    if (override_gadget && override_gadget[0]) {
        snprintf(out, cap, "%s", override_gadget);
        return true;
    }
    const char *cands[2] = { "/config/usb_gadget/dijun", "/config/usb_gadget/g1" };
    for (int i = 0; i < 2; ++i) {
        char p[384];
        join_path(p, sizeof(p), root, cands[i]);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(out, cap, "%s", p);
            return true;
        }
    }
    return false;
}

static int read_usb_vbus_online(const char *root)
{
    static const char *const kPaths[] = {
        "/sys/class/power_supply/usb/online",
        "/sys/class/power_supply/usb/present",
        "/sys/class/power_supply/pc_port/online",
        "/sys/class/power_supply/charger/online"
    };
    char p[384], val[32];
    int saw_any = 0;
    for (size_t i = 0; i < sizeof(kPaths) / sizeof(kPaths[0]); ++i) {
        join_path(p, sizeof(p), root, kPaths[i]);
        if (read_trimmed_line(p, val, sizeof(val)) == 0) {
            saw_any = 1;
            if (val[0] == '1') return 1;
        }
    }
    return saw_any ? 0 : -1;
}

static int find_hdcd_pid(const char *root)
{
    char procp[384];
    join_path(procp, sizeof(procp), root, "/proc");
    DIR *d = opendir(procp);
    if (!d) return -1;
    struct dirent *de;
    int best_pid = -1;
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        bool all_dig = true;
        for (const char *q = de->d_name; *q; ++q) {
            if (!isdigit((unsigned char)*q)) {
                all_dig = false;
                break;
            }
        }
        if (!all_dig) continue;
        char commp[448], comm[64];
        snprintf(commp, sizeof(commp), "%s/%s/comm", procp, de->d_name);
        if (read_trimmed_line(commp, comm, sizeof(comm)) == 0 && strcmp(comm, "hdcd") == 0) {
            int pid = atoi(de->d_name);
            if (pid > best_pid) best_pid = pid;
        }
    }
    closedir(d);
    return best_pid;
}

static bool is_state_attached_unconfigured(const char *state)
{
    return (strcmp(state, "attached") == 0 ||
            strcmp(state, "powered") == 0 ||
            strcmp(state, "default") == 0 ||
            strcmp(state, "addressed") == 0 ||
            strcmp(state, "suspended") == 0);
}

static bool probe_cached_hdcd_pid(const char *root, int pid)
{
    if (pid <= 0) return false;
    char rel[64], path[448], comm[64];
    snprintf(rel, sizeof(rel), "/proc/%d/comm", pid);
    join_path(path, sizeof(path), root, rel);
    return (read_trimmed_line(path, comm, sizeof(comm)) == 0 && strcmp(comm, "hdcd") == 0);
}

static void ensure_parent_dirs(const char *path)
{
    char tmp[512];
    size_t len = strlen(path);
    if (len == 0 || len >= sizeof(tmp)) return;
    memcpy(tmp, path, len + 1u);
    for (char *p = tmp + 1; *p; ++p) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0755);
            *p = '/';
        }
    }
}

static int try_lock_path(const char *lock_path, int *out_fd)
{
    ensure_parent_dirs(lock_path);
    int fd = open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -errno;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        int err = errno;
        close(fd);
        if (err == EWOULDBLOCK || err == EAGAIN) return 1;
        return -err;
    }
    (void)ftruncate(fd, 0);
    char pidbuf[32];
    int n = snprintf(pidbuf, sizeof(pidbuf), "%d\n", (int)getpid());
    if (n > 0) {
        ssize_t w = pwrite(fd, pidbuf, (size_t)n, 0);
        (void)w;
    }
    if (out_fd) *out_fd = fd;
    else close(fd);
    return 0;
}

static int acquire_singleton_lock_ex(const char *root, const char *override_lock, int *out_fd)
{
    if (out_fd) *out_fd = -1;
    if (override_lock && override_lock[0]) {
        return try_lock_path(override_lock, out_fd);
    }
    char primary[448], fallback[448];
    join_path(primary, sizeof(primary), root, DIJUN_USB_GUARD_DEFAULT_LOCK_REL);
    int rc = try_lock_path(primary, out_fd);
    if (rc == 0 || rc == 1) return rc;
    join_path(fallback, sizeof(fallback), root, DIJUN_USB_GUARD_FALLBACK_LOCK_REL);
    return try_lock_path(fallback, out_fd);
}

#ifdef DIJUN_USB_GUARD_UNIT_TEST
static int acquire_singleton_lock(const char *root, int *out_fd)
{
    return acquire_singleton_lock_ex(root, NULL, out_fd);
}
#endif

struct guard_state {
    int      last_hdcd_pid;
    int      last_vbus;
    int      unconf_streak;
    int      retries_in_episode;
    uint64_t last_rebind_ms;
    uint64_t last_proc_scan_ms;
    uint64_t proc_scan_count;
    uint64_t ffs_missing_since_ms;
    uint64_t ffs_heal_count;
    uint64_t off_unlink_count;
    uint64_t serial_retract_count;
    bool     udc_was_absent;
    bool     instant_rebind_armed;
    bool     serial_retracted;
    bool     last_hdc_enabled;
    bool     initialized;
    int      active_usb_func;
    int      last_want_extra_func;
    bool     ncm_fallback_rndis;
    uint64_t usb_func_switch_count;
};

static bool udc_dir_present(const char *root, const char *udc_name)
{
    char dir_rel[192], dir_path[448];
    snprintf(dir_rel, sizeof(dir_rel), "/sys/class/udc/%s", udc_name);
    join_path(dir_path, sizeof(dir_path), root, dir_rel);
    struct stat st;
    return (stat(dir_path, &st) == 0 && S_ISDIR(st.st_mode));
}

static ssize_t read_sysfs_bounded(const char *path, char *buf, size_t cap)
{
    if (!path || !buf || cap < 2u) return -1;
    buf[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1u);
    close(fd);
    if (n < 0) {
        buf[0] = '\0';
        return -1;
    }
    buf[n] = '\0';
    return n;
}

static bool extcon_state_indicates_host_only(const char *text)
{
    if (!text || !text[0]) return false;
    bool host_on = false;
    bool dev_on = false;
    const char *p = text;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
        if (!*p) break;
        const char *eol = p;
        while (*eol && *eol != '\n' && *eol != '\r') ++eol;
        size_t len = (size_t)(eol - p);
        if ((len >= 10u && strncmp(p, "USB-HOST=1", 10u) == 0) ||
            (len >= 6u && strncmp(p, "HOST=1", 6u) == 0)) {
            host_on = true;
        } else if (len >= 5u && strncmp(p, "USB=1", 5u) == 0 &&
                   (len == 5u || p[5] == ' ' || p[5] == '\t')) {
            dev_on = true;
        }
        p = eol;
    }
    return (host_on && !dev_on);
}

/* BUG-USB-2B strict contract:
 *   - NEVER write to /sys/class/typec/port0/data_role (zero PD DR_Swap!).
 *   - Follow extcon1/extcon0 (USB-HOST=1 vs USB=1) and port0/data_role ([host])
 *     strictly read-only so Type-C docks and 2-in-1 PD+Audio adapters stay in
 *     Host mode even when VBUS=1 and 80% bypass charging are active. */
static bool is_typec_host_mode_active(const char *root)
{
    char path[448], buf[512];
    join_path(path, sizeof(path), root, "/sys/class/typec/port0/data_role");
    if (read_sysfs_bounded(path, buf, sizeof(buf)) > 0) {
        if (strstr(buf, "[host]") != NULL) {
            return true;
        }
    }
    static const char *const kExtcons[2] = {
        "/sys/class/extcon/extcon1/state",
        "/sys/class/extcon/extcon0/state",
    };
    for (size_t i = 0; i < 2u; ++i) {
        join_path(path, sizeof(path), root, kExtcons[i]);
        if (read_sysfs_bounded(path, buf, sizeof(buf)) > 0 &&
            extcon_state_indicates_host_only(buf)) {
            return true;
        }
    }
    return false;
}

static bool pick_first_link_path(const char *gadget_dir,
                                 const char *const *names,
                                 size_t count,
                                 char *out_path,
                                 size_t cap)
{
    for (size_t i = 0; i < count; ++i) {
        char cand[448];
        snprintf(cand, sizeof(cand), "%s/configs/b.1/%s", gadget_dir, names[i]);
        if (path_exists(cand)) {
            snprintf(out_path, cap, "%s", cand);
            return true;
        }
    }
    snprintf(out_path, cap, "%s/configs/b.1/%s", gadget_dir, names[0]);
    return false;
}

static void resolve_gadget_func_links(const char *gadget_dir,
                                      char *acm_link, size_t acm_cap, bool *out_has_acm,
                                      char *ffs_link, size_t ffs_cap, bool *out_has_ffs)
{
    static const char *const kAcmNames[2] = { "acm.usb0", "f1" };
    static const char *const kFfsNames[2] = { "ffs.dijunhdc", "f2" };
    bool has_acm = pick_first_link_path(gadget_dir, kAcmNames, 2u, acm_link, acm_cap);
    bool has_ffs = pick_first_link_path(gadget_dir, kFfsNames, 2u, ffs_link, ffs_cap);
    if (out_has_acm) *out_has_acm = has_acm;
    if (out_has_ffs) *out_has_ffs = has_ffs;
}

static void unlink_all_ffs_links(const char *gadget_dir)
{
    static const char *const kFfsRel[4] = {
        "configs/b.1/ffs.dijunhdc",
        "configs/b.1/f2",
        "configs/c.1/ffs.dijunhdc",
        "configs/c.1/f2"
    };
    for (size_t i = 0; i < 4u; ++i) {
        char p[448];
        snprintf(p, sizeof(p), "%s/%s", gadget_dir, kFfsRel[i]);
        if (path_exists(p)) (void)unlink(p);
    }
}

static void unlink_all_acm_links(const char *gadget_dir)
{
    static const char *const kAcmRel[4] = {
        "configs/b.1/acm.usb0",
        "configs/b.1/f1",
        "configs/c.1/acm.usb0",
        "configs/c.1/f1"
    };
    for (size_t i = 0; i < 4u; ++i) {
        char p[448];
        snprintf(p, sizeof(p), "%s/%s", gadget_dir, kAcmRel[i]);
        if (path_exists(p)) (void)unlink(p);
    }
}

static void unlink_all_extra_func_links(const char *gadget_dir)
{
    static const char *const kExtraRel[8] = {
        "configs/b.1/ncm.usb0",
        "configs/b.1/rndis.rn0",
        "configs/b.1/ffs.mtp",
        "configs/b.1/ffs.ptp",
        "configs/c.1/ncm.usb0",
        "configs/c.1/rndis.rn0",
        "configs/c.1/ffs.mtp",
        "configs/c.1/ffs.ptp"
    };
    for (size_t i = 0; i < 8u; ++i) {
        char p[448];
        snprintf(p, sizeof(p), "%s/%s", gadget_dir, kExtraRel[i]);
        if (path_exists(p)) (void)unlink(p);
    }
}

static const char *resolve_extra_func_name(const char *gadget_dir, int want_func, bool *out_rndis_fb)
{
    if (out_rndis_fb) *out_rndis_fb = false;
    char fn_ncm[448], fn_rndis[448], fn_mtp[448], fn_ptp[448];
    snprintf(fn_ncm, sizeof(fn_ncm), "%s/functions/ncm.usb0", gadget_dir);
    snprintf(fn_rndis, sizeof(fn_rndis), "%s/functions/rndis.rn0", gadget_dir);
    snprintf(fn_mtp, sizeof(fn_mtp), "%s/functions/ffs.mtp", gadget_dir);
    snprintf(fn_ptp, sizeof(fn_ptp), "%s/functions/ffs.ptp", gadget_dir);

    if (want_func == USB_FUNC_NCM) {
        if (path_exists(fn_ncm)) return "ncm.usb0";
        if (path_exists(fn_rndis)) {
            if (out_rndis_fb) *out_rndis_fb = true;
            return "rndis.rn0";
        }
        return NULL;
    }
    if (want_func == USB_FUNC_RNDIS) {
        if (path_exists(fn_rndis)) {
            if (out_rndis_fb) *out_rndis_fb = true;
            return "rndis.rn0";
        }
        return NULL;
    }
    if (want_func == USB_FUNC_MTP) {
        return path_exists(fn_mtp) ? "ffs.mtp" : NULL;
    }
    if (want_func == USB_FUNC_PTP) {
        return path_exists(fn_ptp) ? "ffs.ptp" : NULL;
    }
    return NULL;
}

static bool extra_func_links_match(const char *gadget_dir, int want_func, bool *out_rndis_fb)
{
    const char *want_name = resolve_extra_func_name(gadget_dir, want_func, out_rndis_fb);
    static const char *const kNames[4] = { "ncm.usb0", "rndis.rn0", "ffs.mtp", "ffs.ptp" };
    for (size_t i = 0; i < 4u; ++i) {
        char ln[448];
        snprintf(ln, sizeof(ln), "%s/configs/b.1/%s", gadget_dir, kNames[i]);
        bool present = path_exists(ln);
        bool wanted = (want_name != NULL && strcmp(want_name, kNames[i]) == 0);
        if (present != wanted) return false;
    }
    return true;
}

static bool sync_extra_func_links(const char *gadget_dir, int want_func, bool *out_rndis_fb)
{
    const char *want_name = resolve_extra_func_name(gadget_dir, want_func, out_rndis_fb);
    unlink_all_extra_func_links(gadget_dir);
    if (!want_name) return false;
    char fn[448], ln[448];
    snprintf(fn, sizeof(fn), "%s/functions/%s", gadget_dir, want_name);
    snprintf(ln, sizeof(ln), "%s/configs/b.1/%s", gadget_dir, want_name);
    return (symlink(fn, ln) == 0);
}

static int perform_rebind_pulse_ex(const char *root,
                                   const char *gadget_dir,
                                   const char *udc_name,
                                   const char *bound_udc,
                                   uint32_t pulse_ms,
                                   bool dry_run,
                                   bool allow_acm_link,
                                   bool allow_ffs_link,
                                   int want_extra_func,
                                   bool *out_rndis_fallback,
                                   const char *diag_path,
                                   const char *reason)
{
    char udc_path[448];
    char ep1_path[384];
    char fn_acm[448], fn_ffs[448], ln_acm[448], ln_ffs[448];
    bool has_acm = false;
    bool has_ffs = false;
    bool rndis_fb = false;

    snprintf(udc_path, sizeof(udc_path), "%s/UDC", gadget_dir);
    join_path(ep1_path, sizeof(ep1_path), root, "/dev/usb-ffs/hdc/ep1");
    snprintf(fn_acm, sizeof(fn_acm), "%s/functions/acm.usb0", gadget_dir);
    snprintf(fn_ffs, sizeof(fn_ffs), "%s/functions/ffs.dijunhdc", gadget_dir);
    resolve_gadget_func_links(gadget_dir, ln_acm, sizeof(ln_acm), &has_acm,
                              ln_ffs, sizeof(ln_ffs), &has_ffs);

    bool hdc_ready = allow_ffs_link && path_exists(ep1_path);
    const char *extra_name = resolve_extra_func_name(gadget_dir, want_extra_func, &rndis_fb);
    if (out_rndis_fallback) *out_rndis_fallback = rndis_fb;
    if (dry_run) {
        char msg[384];
        snprintf(msg, sizeof(msg),
                 "dry_rebind reason=%s udc=%s hdc_ready=%d has_acm=%d has_ffs=%d allow_acm=%d allow_ffs=%d extra=%s",
                 reason, udc_name, hdc_ready ? 1 : 0, has_acm ? 1 : 0,
                 has_ffs ? 1 : 0, allow_acm_link ? 1 : 0, allow_ffs_link ? 1 : 0,
                 extra_name ? extra_name : "none");
        diag_log(diag_path, msg);
        return 0;
    }

    /* Step 1: Unbind UDC cleanly only when currently bound */
    int rc_unbind = 0;
    if (bound_udc && bound_udc[0] != '\0') {
        rc_unbind = write_text_file(udc_path, "\n");
        if (pulse_ms > 0) {
            usleep((useconds_t)pulse_ms * 1000u);
        }
    }

    /* Step 2: Synchronize acm.usb0, ffs.dijunhdc & orthogonal NCM/RNDIS/MTP/PTP links */
    if (!allow_acm_link && has_acm) {
        unlink_all_acm_links(gadget_dir);
        has_acm = false;
    } else if (allow_acm_link && !has_acm && path_exists(fn_acm)) {
        if (symlink(fn_acm, ln_acm) == 0) {
            has_acm = true;
        }
    }

    if (!allow_ffs_link && has_ffs) {
        unlink_all_ffs_links(gadget_dir);
        has_ffs = false;
    } else if (hdc_ready && !has_ffs && path_exists(fn_ffs)) {
        if (symlink(fn_ffs, ln_ffs) == 0) {
            has_ffs = true;
        }
    }

    bool has_extra = sync_extra_func_links(gadget_dir, want_extra_func, &rndis_fb);
    if (out_rndis_fallback) *out_rndis_fallback = rndis_fb;

    /* Step 3: Rebind UDC; on real wedged failure (not -ENODEV) with ffs linked,
     * fall back to ACM-only ONLY when early serial has not been retracted. */
    char udc_line[160];
    snprintf(udc_line, sizeof(udc_line), "%s\n", udc_name);
    int rc_bind = write_text_file(udc_path, udc_line);
    bool acm_fallback = false;
    if (rc_bind != 0 && rc_bind != -ENODEV && has_ffs && path_exists(ln_ffs)) {
        (void)unlink(ln_ffs);
        usleep(50000);
        if ((allow_acm_link && has_acm) || has_extra) {
            rc_bind = write_text_file(udc_path, udc_line);
            acm_fallback = true;
        }
    }

    char msg[384];
    snprintf(msg, sizeof(msg),
             "rebind reason=%s udc=%s unbind_rc=%d bind_rc=%d hdc_ready=%d has_ffs=%d mode=%s extra=%s acm_fallback=%d",
             reason, udc_name, rc_unbind, rc_bind, hdc_ready ? 1 : 0,
             has_ffs ? 1 : 0, usb_func_mode_name(want_extra_func),
             (has_extra && extra_name) ? extra_name : "none", acm_fallback ? 1 : 0);
    diag_log(diag_path, msg);
    return rc_bind;
}

static int guard_poll_once_ex(const char *root,
                              const char *udc_name,
                              const char *gadget_dir,
                              uint32_t cooldown_ms,
                              uint32_t pulse_ms,
                              bool dry_run,
                              const char *diag_path,
                              const struct guard_ops *ops,
                              struct guard_state *gs,
                              bool *out_rebound)
{
    if (out_rebound) *out_rebound = false;

    /* 1. Check <root>/sys/class/udc/<udc_name> dir AND Type-C Host mode FIRST.
     *    When xr_usb_depopulate_dwc3() removes dwc3 OR Type-C port0 / extcon1 is in
     *    DFP Host mode (dock / 2-in-1 PD+DAC adapter with VBUS=1), strictly NOOP
     *    without touching gadget/UDC or port0/data_role. */
    bool udc_present = udc_dir_present(root, udc_name);
    bool host_mode = is_typec_host_mode_active(root);
    if (!udc_present || host_mode) {
        if (!gs->udc_was_absent) {
            char msg[192];
            snprintf(msg, sizeof(msg),
                     host_mode ? "typec_host_mode_noop udc=%s" : "udc_absent_noop udc=%s",
                     udc_name);
            diag_log(diag_path, msg);
        }
        gs->last_rebind_ms = 0ULL;
        gs->retries_in_episode = 0;
        gs->unconf_streak = 0;
        gs->ffs_missing_since_ms = 0ULL;
        gs->udc_was_absent = true;
        gs->instant_rebind_armed = true;
        gs->initialized = true;
        gs->last_vbus = read_usb_vbus_online(root);
        return 0;
    }

    if (gs->udc_was_absent) {
        gs->udc_was_absent = false;
        gs->instant_rebind_armed = true;
        gs->last_rebind_ms = 0ULL;
        gs->retries_in_episode = 0;
        gs->unconf_streak = 0;
        gs->ffs_missing_since_ms = 0ULL;
    }

    uint64_t now = ops_now_ms(ops);
    uint64_t up_ms = ops_uptime_ms(ops, root);
    bool hdc_enabled = (ops_hdc_usb_mode(ops, root) == 1);
    bool desktop_ready = (ops_desktop_ready(ops, root) == 1);
    int want_extra_func = ops_usb_func_mode(ops, root);
    bool want_rndis_fb = false;
    const char *want_extra_name = resolve_extra_func_name(gadget_dir, want_extra_func, &want_rndis_fb);
    bool extra_matches = extra_func_links_match(gadget_dir, want_extra_func, &want_rndis_fb);

    if (gs->initialized &&
        (hdc_enabled != gs->last_hdc_enabled || want_extra_func != gs->last_want_extra_func)) {
        gs->retries_in_episode = 0;
        gs->unconf_streak = 0;
        gs->last_rebind_ms = 0ULL;
        if (hdc_enabled != gs->last_hdc_enabled) {
            gs->ffs_missing_since_ms = 0ULL;
        }
    }
    gs->last_hdc_enabled = hdc_enabled;
    gs->last_want_extra_func = want_extra_func;

    char state_path[448], udc_file[448], ep1_path[384], fn_acm[448];
    char ln_acm[448], ln_ffs[448], marker_path[448];
    bool has_acm = false;
    bool has_ffs = false;
    char udc_rel[192];
    snprintf(udc_rel, sizeof(udc_rel), "/sys/class/udc/%s/state", udc_name);
    join_path(state_path, sizeof(state_path), root, udc_rel);
    snprintf(udc_file, sizeof(udc_file), "%s/UDC", gadget_dir);
    join_path(ep1_path, sizeof(ep1_path), root, "/dev/usb-ffs/hdc/ep1");
    snprintf(fn_acm, sizeof(fn_acm), "%s/functions/acm.usb0", gadget_dir);
    join_path(marker_path, sizeof(marker_path), root, DIJUN_USB_GUARD_RETRACT_MARKER_REL);
    resolve_gadget_func_links(gadget_dir, ln_acm, sizeof(ln_acm), &has_acm,
                              ln_ffs, sizeof(ln_ffs), &has_ffs);

    char state[64], bound_udc[128];
    if (read_trimmed_line(state_path, state, sizeof(state)) != 0) {
        snprintf(state, sizeof(state), "unknown");
    }
    if (read_trimmed_line(udc_file, bound_udc, sizeof(bound_udc)) != 0) {
        bound_udc[0] = '\0';
    }
    int vbus = read_usb_vbus_online(root);
    gs->last_vbus = vbus;
    gs->initialized = true;

    /* ---------------- Branch A: persist.hdc.mode.usb != enable (OFF) ---------------- */
    if (!hdc_enabled) {
        gs->ffs_missing_since_ms = 0ULL;
        gs->unconf_streak = 0;
        bool in_rescue_window = (up_ms < DIJUN_USB_GUARD_RESCUE_WINDOW_MS);
        bool should_retract_serial = (!in_rescue_window && desktop_ready);

        if (want_extra_name != NULL) {
            /* Orthogonal NCM/RNDIS/MTP/PTP while USB debugging stays strictly OFF! */
            bool marker_exists = path_exists(marker_path);
            if (should_retract_serial && !marker_exists && !dry_run) {
                ensure_parent_dirs(marker_path);
                (void)write_create_file(marker_path, "retracted=1\n", 0644);
                gs->serial_retract_count++;
            }
            if (should_retract_serial) {
                gs->serial_retracted = true;
            }
            bool acm_needs_drop = (should_retract_serial && has_acm);
            if (!extra_matches || has_ffs || acm_needs_drop || strcmp(bound_udc, udc_name) != 0) {
                bool used_rndis = false;
                int rc = perform_rebind_pulse_ex(root, gadget_dir, udc_name, bound_udc,
                                                 pulse_ms, dry_run,
                                                 !should_retract_serial /* keep rescue ACM only before retract */,
                                                 false /* strictly unlink ffs.dijunhdc */,
                                                 want_extra_func, &used_rndis,
                                                 diag_path, "hdc_off_orthogonal_usb_func");
                if (has_ffs) gs->off_unlink_count++;
                if (gs->active_usb_func != want_extra_func) gs->usb_func_switch_count++;
                gs->active_usb_func = want_extra_func;
                gs->ncm_fallback_rndis = used_rndis;
                if (out_rebound) *out_rebound = true;
                return rc;
            }
            gs->active_usb_func = want_extra_func;
            gs->ncm_fallback_rndis = want_rndis_fb;
            return 0;
        }

        if (should_retract_serial) {
            bool marker_exists = path_exists(marker_path);
            if (has_ffs || has_acm || !extra_matches || bound_udc[0] != '\0' || !marker_exists) {
                if (!dry_run) {
                    if (bound_udc[0] != '\0') {
                        (void)write_text_file(udc_file, "\n");
                        if (pulse_ms > 0) usleep((useconds_t)pulse_ms * 1000u);
                    }
                    unlink_all_ffs_links(gadget_dir);
                    unlink_all_acm_links(gadget_dir);
                    unlink_all_extra_func_links(gadget_dir);
                    ensure_parent_dirs(marker_path);
                    (void)write_create_file(marker_path, "retracted=1\n", 0644);
                }
                if (has_ffs) gs->off_unlink_count++;
                if (gs->active_usb_func != USB_FUNC_NONE) gs->usb_func_switch_count++;
                gs->active_usb_func = USB_FUNC_NONE;
                gs->ncm_fallback_rndis = false;
                gs->serial_retract_count++;
                gs->serial_retracted = true;
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "hdc_off_retract_serial udc=%s up_ms=%llu had_ffs=%d had_acm=%d dry=%d",
                         udc_name, (unsigned long long)up_ms,
                         has_ffs ? 1 : 0, has_acm ? 1 : 0, dry_run ? 1 : 0);
                diag_log(diag_path, msg);
                if (out_rebound) *out_rebound = true;
            } else {
                gs->serial_retracted = true;
                gs->active_usb_func = USB_FUNC_NONE;
                gs->ncm_fallback_rndis = false;
            }
            return 0;
        }

        /* Within first-15s golden rescue window OR desktop not yet ready:
         * Physically unlink ffs.dijunhdc if present, but NEVER retract acm.usb0! */
        if (has_ffs || !extra_matches) {
            bool used_rndis = false;
            int rc = perform_rebind_pulse_ex(root, gadget_dir, udc_name, bound_udc,
                                             pulse_ms, dry_run,
                                             true /* keep acm.usb0 rescue window */,
                                             false /* unlink ffs.dijunhdc */,
                                             USB_FUNC_NONE, &used_rndis,
                                             diag_path, "hdc_off_unlink_ffs_keep_rescue_acm");
            if (has_ffs) gs->off_unlink_count++;
            gs->active_usb_func = USB_FUNC_NONE;
            gs->ncm_fallback_rndis = false;
            if (out_rebound) *out_rebound = true;
            return rc;
        }
        gs->active_usb_func = USB_FUNC_NONE;
        gs->ncm_fallback_rndis = false;
        return 0;
    }

    /* ---------------- Branch B: persist.hdc.mode.usb == enable (ON) ---------------- */
    bool ep1_ready = path_exists(ep1_path);
    bool acm_ready = has_acm || (!gs->serial_retracted && path_exists(fn_acm));
    bool ffs_missing_while_ready = (ep1_ready && !has_ffs);
    bool healthy_active = (strcmp(state, "configured") == 0 &&
                           strcmp(bound_udc, udc_name) == 0 &&
                           !ffs_missing_while_ready &&
                           extra_matches);
    bool healthy_unplugged = (strcmp(state, "not attached") == 0 &&
                              vbus != 1 &&
                              bound_udc[0] != '\0' &&
                              !ffs_missing_while_ready &&
                              extra_matches);

    /* Healthy active USB connection with ffs + orthogonal func intact -> strictly NOOP, ZERO /proc scan */
    if (healthy_active) {
        gs->ffs_missing_since_ms = 0ULL;
        gs->unconf_streak = 0;
        gs->retries_in_episode = 0;
        gs->instant_rebind_armed = false;
        gs->active_usb_func = (want_extra_name != NULL) ? want_extra_func : USB_FUNC_NONE;
        gs->ncm_fallback_rndis = want_rndis_fb;
        return 0;
    }

    /* Physically unplugged while still bound with ffs intact -> strictly NOOP, ZERO /proc scan */
    if (healthy_unplugged) {
        gs->ffs_missing_since_ms = 0ULL;
        gs->unconf_streak = 0;
        gs->retries_in_episode = 0;
        gs->instant_rebind_armed = false;
        gs->active_usb_func = (want_extra_name != NULL) ? want_extra_func : USB_FUNC_NONE;
        gs->ncm_fallback_rndis = want_rndis_fb;
        return 0;
    }

    /* Track continuous duration of ep1_ready && !has_ffs for 1500ms self-heal debounce */
    if (ffs_missing_while_ready) {
        if (gs->ffs_missing_since_ms == 0ULL) {
            gs->ffs_missing_since_ms = now;
        }
    } else {
        gs->ffs_missing_since_ms = 0ULL;
    }

    const char *trigger_reason = NULL;
    bool bypass_cooldown = false;
    bool is_ffs_heal = false;

    if (!extra_matches) {
        trigger_reason = "usb_func_mode_sync";
        bypass_cooldown = true;
    } else if (bound_udc[0] == '\0' && gs->instant_rebind_armed &&
        (ep1_ready || acm_ready || vbus == 1 || is_state_attached_unconfigured(state))) {
        trigger_reason = "udc_reappeared_instant";
        bypass_cooldown = true;
    } else if (ffs_missing_while_ready) {
        uint64_t elapsed_ms = (now >= gs->ffs_missing_since_ms)
                                  ? (now - gs->ffs_missing_since_ms)
                                  : 0ULL;
        if (elapsed_ms >= DIJUN_USB_GUARD_FFS_HEAL_DEBOUNCE_MS) {
            trigger_reason = "ffs_missing_self_heal";
            bypass_cooldown = (gs->last_rebind_ms == 0ULL);
            is_ffs_heal = true;
        } else {
            /* Strictly debounce < 1500ms without triggering premature rebind or /proc scan */
            return 0;
        }
    } else {
        /* Only probe hdcd PID on actual unhealthy recovery paths (never in healthy steady state) */
        int hdcd_pid = -1;
        if (gs->last_hdcd_pid > 0 && probe_cached_hdcd_pid(root, gs->last_hdcd_pid)) {
            hdcd_pid = gs->last_hdcd_pid;
        } else if (gs->last_proc_scan_ms == 0ULL || now < gs->last_proc_scan_ms ||
                   (now - gs->last_proc_scan_ms) >= 15000ULL) {
            hdcd_pid = find_hdcd_pid(root);
            gs->proc_scan_count++;
            gs->last_proc_scan_ms = now;
        } else {
            hdcd_pid = gs->last_hdcd_pid;
        }
        bool hdcd_restarted = (hdcd_pid > 0 && gs->last_hdcd_pid > 0 && hdcd_pid != gs->last_hdcd_pid);
        if (hdcd_restarted) {
            gs->retries_in_episode = 0;
        }
        gs->last_hdcd_pid = hdcd_pid;

        if (bound_udc[0] == '\0' && (ep1_ready || acm_ready || vbus == 1 || is_state_attached_unconfigured(state))) {
            trigger_reason = "udc_unbound_while_ready";
        } else if (hdcd_restarted && (vbus == 1 || is_state_attached_unconfigured(state) || bound_udc[0] == '\0')) {
            trigger_reason = "hdcd_restarted_unconfigured";
            bypass_cooldown = true;
        } else if (is_state_attached_unconfigured(state)) {
            gs->unconf_streak++;
            if (gs->unconf_streak >= 2) {
                trigger_reason = "udc_wedged_unconfigured";
            }
        } else {
            gs->unconf_streak = 0;
        }
    }

    if (!trigger_reason) {
        return 0;
    }

    if (!bypass_cooldown && gs->last_rebind_ms != 0ULL &&
        now >= gs->last_rebind_ms && (now - gs->last_rebind_ms) < (uint64_t)cooldown_ms) {
        return 0;
    }
    if (gs->retries_in_episode >= DIJUN_USB_GUARD_MAX_RETRIES) {
        return 0;
    }

    bool allow_acm = !(gs->serial_retracted || (desktop_ready && up_ms >= DIJUN_USB_GUARD_RESCUE_WINDOW_MS && !has_acm));
    bool used_rndis = false;
    int rc = perform_rebind_pulse_ex(root, gadget_dir, udc_name, bound_udc,
                                     pulse_ms, dry_run, allow_acm, true,
                                     want_extra_func, &used_rndis,
                                     diag_path, trigger_reason);
    gs->last_rebind_ms = ops_now_ms(ops);
    gs->retries_in_episode++;
    gs->unconf_streak = 0;
    gs->instant_rebind_armed = false;
    if (gs->active_usb_func != ((want_extra_name != NULL) ? want_extra_func : USB_FUNC_NONE)) {
        gs->usb_func_switch_count++;
    }
    gs->active_usb_func = (want_extra_name != NULL) ? want_extra_func : USB_FUNC_NONE;
    gs->ncm_fallback_rndis = used_rndis;
    if (is_ffs_heal) {
        gs->ffs_heal_count++;
        gs->ffs_missing_since_ms = 0ULL;
    }
    if (out_rebound) *out_rebound = true;
    return rc;
}

static int guard_poll_once(const char *root,
                           const char *udc_name,
                           const char *gadget_dir,
                           uint32_t cooldown_ms,
                           uint32_t pulse_ms,
                           bool dry_run,
                           const char *diag_path,
                           struct guard_state *gs,
                           bool *out_rebound)
{
    return guard_poll_once_ex(root, udc_name, gadget_dir, cooldown_ms, pulse_ms,
                              dry_run, diag_path, NULL, gs, out_rebound);
}

#ifndef DIJUN_USB_GUARD_UNIT_TEST
int main(int argc, char **argv)
{
    const char *root = "";
    const char *override_udc = "";
    const char *override_gadget = "";
    const char *override_lock = "";
    const char *diag_path = "/data/vendor/usb_udc_guard.log";
    uint32_t interval_ms = 2000u;
    uint32_t cooldown_ms = 10000u;
    uint32_t pulse_ms = 250u;
    int check_loops = 0;
    bool check_once = false;
    bool dry_run = false;

    for (int i = 1; i < argc; ++i) {
        if (strncmp(argv[i], "--root=", 7) == 0) {
            root = argv[i] + 7;
        } else if (strncmp(argv[i], "--udc=", 6) == 0) {
            override_udc = argv[i] + 6;
        } else if (strncmp(argv[i], "--gadget=", 9) == 0) {
            override_gadget = argv[i] + 9;
        } else if (strncmp(argv[i], "--lock-file=", 12) == 0) {
            override_lock = argv[i] + 12;
        } else if (strncmp(argv[i], "--diag=", 7) == 0) {
            diag_path = argv[i] + 7;
        } else if (strncmp(argv[i], "--interval-ms=", 14) == 0) {
            interval_ms = (uint32_t)strtoul(argv[i] + 14, NULL, 10);
        } else if (strncmp(argv[i], "--cooldown-ms=", 14) == 0) {
            cooldown_ms = (uint32_t)strtoul(argv[i] + 14, NULL, 10);
        } else if (strncmp(argv[i], "--pulse-ms=", 11) == 0) {
            pulse_ms = (uint32_t)strtoul(argv[i] + 11, NULL, 10);
        } else if (strncmp(argv[i], "--loops=", 8) == 0) {
            check_loops = atoi(argv[i] + 8);
        } else if (strcmp(argv[i], "--check-once") == 0) {
            check_once = true;
        } else if (strcmp(argv[i], "--daemon") == 0) {
            check_once = false;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = true;
        }
    }
    if (interval_ms < 200u) interval_ms = 200u;

    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);

    char udc_name[128], gadget_dir[384];
    if (!detect_udc_name(root, override_udc, udc_name, sizeof(udc_name))) {
        char udc_root[384];
        struct stat st;
        join_path(udc_root, sizeof(udc_root), root, "/sys/class/udc");
        if (stat(udc_root, &st) == 0 && S_ISDIR(st.st_mode)) {
            snprintf(udc_name, sizeof(udc_name), "%s", DIJUN_USB_DEFAULT_UDC);
        } else {
            diag_log(diag_path, "startup_skip reason=no_udc_found");
            return check_once ? 2 : 0;
        }
    }
    if (!detect_gadget_dir(root, override_gadget, gadget_dir, sizeof(gadget_dir))) {
        diag_log(diag_path, "startup_skip reason=no_gadget_found");
        return check_once ? 3 : 0;
    }

    int lock_fd = -1;
    if (!check_once) {
        int lrc = acquire_singleton_lock_ex(root, override_lock, &lock_fd);
        if (lrc == 1) {
            diag_log(diag_path, "startup_skip reason=singleton_lock_held");
            return 0;
        }
        if (lrc < 0) {
            char msg[192];
            snprintf(msg, sizeof(msg), "startup_fail reason=singleton_lock_error rc=%d", lrc);
            diag_log(diag_path, msg);
            return 1;
        }
    }

    {
        char msg[320];
        snprintf(msg, sizeof(msg), "startup udc=%s gadget=%s interval_ms=%u cooldown_ms=%u dry=%d",
                 udc_name, gadget_dir, interval_ms, cooldown_ms, dry_run ? 1 : 0);
        diag_log(diag_path, msg);
    }

    struct guard_state gs;
    memset(&gs, 0, sizeof(gs));

    if (check_once) {
        bool rebound = false;
        int rc = guard_poll_once(root, udc_name, gadget_dir, cooldown_ms, pulse_ms,
                                 dry_run, diag_path, &gs, &rebound);
        printf("USB_UDC_GUARD_ONCE udc=%s rebound=%d rc=%d\n", udc_name, rebound ? 1 : 0, rc);
        return (rc == 0) ? 0 : 1;
    }

    int iter = 0;
    while (!g_stop) {
        bool rebound = false;
        (void)guard_poll_once(root, udc_name, gadget_dir, cooldown_ms, pulse_ms,
                              dry_run, diag_path, &gs, &rebound);
        iter++;
        if (check_loops > 0 && iter >= check_loops) {
            break;
        }
        /* Adaptive lightweight sleep: use faster 500ms cadence only during active debounce */
        uint32_t sleep_target = interval_ms;
        if (gs.ffs_missing_since_ms != 0ULL && sleep_target > 500u) {
            sleep_target = 500u;
        }
        uint32_t slept = 0;
        while (!g_stop && slept < sleep_target) {
            uint32_t step = (sleep_target - slept > 250u) ? 250u : (sleep_target - slept);
            usleep((useconds_t)step * 1000u);
            slept += step;
        }
    }
    if (lock_fd >= 0) close(lock_fd);
    return 0;
}
#endif /* DIJUN_USB_GUARD_UNIT_TEST */

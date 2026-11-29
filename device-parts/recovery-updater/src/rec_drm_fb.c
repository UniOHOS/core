/* SPDX-License-Identifier: Apache-2.0
 * rec_drm_fb.c - xring-drm.ko KMS Dumb Double-Buffer + Headless BMP Renderer
 * Self-contained DRM UAPI subset (zero libdrm dependency, zero card0 literal).
 */
#define _GNU_SOURCE
#include "rec_drm_fb.h"
#include "../common/dijun_boot_ctrl.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* Minimal self-contained Linux + XRing DRM UAPI definitions */
#define DRM_IOCTL_BASE_CH              'd'
#define REC_DRM_IOWR(nr, type)         _IOWR(DRM_IOCTL_BASE_CH, nr, type)
#define REC_DRM_IOW(nr, type)          _IOW(DRM_IOCTL_BASE_CH, nr, type)
#define REC_DRM_IO(nr)                 _IO(DRM_IOCTL_BASE_CH, nr)

#define REC_DRM_CLIENT_CAP_UNIVERSAL   2ULL
#define REC_DRM_CLIENT_CAP_ATOMIC      3ULL
#define REC_DRM_FORMAT_XRGB8888        0x34325258U
#define REC_DRM_MODE_CONNECTED         1U
#define REC_DRM_MODE_CONNECTOR_DSI     16U
#define REC_DRM_MODE_ATOMIC_ALLOW_MS   0x0400U
#define REC_DRM_OBJ_CRTC               0xCCCCCCCCU
#define REC_DRM_OBJ_CONNECTOR          0xC0C0C0C0U
#define REC_DRM_OBJ_PLANE              0xEEEEEEEEU
#define REC_DPU_POWER_ON               0U
#define REC_DPU_POWER_OFF              3U

struct rec_drm_set_client_cap {
    uint64_t capability;
    uint64_t value;
};

struct rec_drm_mode_modeinfo {
    uint32_t clock;
    uint16_t hdisplay, hsync_start, hsync_end, htotal, hskew;
    uint16_t vdisplay, vsync_start, vsync_end, vtotal, vscan;
    uint32_t vrefresh, flags, type;
    char name[32];
};

struct rec_drm_mode_card_res {
    uint64_t fb_id_ptr, crtc_id_ptr, connector_id_ptr, encoder_id_ptr;
    uint32_t count_fbs, count_crtcs, count_connectors, count_encoders;
    uint32_t min_width, max_width, min_height, max_height;
};

struct rec_drm_mode_get_connector {
    uint64_t encoders_ptr, modes_ptr, props_ptr, prop_values_ptr;
    uint32_t count_modes, count_props, count_encoders;
    uint32_t encoder_id, connector_id, connector_type, connector_type_id;
    uint32_t connection, mm_width, mm_height, subpixel, pad;
};

struct rec_drm_mode_get_plane_res {
    uint64_t plane_id_ptr;
    uint32_t count_planes;
};

struct rec_drm_mode_get_plane {
    uint32_t plane_id, crtc_id, fb_id, possible_crtcs, gamma_size, count_format_types;
    uint64_t format_type_ptr;
};

struct rec_drm_mode_obj_get_props {
    uint64_t props_ptr, prop_values_ptr;
    uint32_t count_props, obj_id, obj_type;
};

struct rec_drm_mode_get_prop {
    uint64_t values_ptr, enum_blob_ptr;
    uint32_t prop_id, flags;
    char name[32];
    uint32_t count_values, count_enum_blobs;
};

struct rec_drm_mode_create_dumb {
    uint32_t height, width, bpp, flags, handle, pitch;
    uint64_t size;
};

struct rec_drm_mode_map_dumb {
    uint32_t handle, pad;
    uint64_t offset;
};

struct rec_drm_mode_destroy_dumb {
    uint32_t handle;
};

struct rec_drm_mode_fb_cmd2 {
    uint32_t fb_id, width, height, pixel_format, flags;
    uint32_t handles[4], pitches[4], offsets[4];
    uint64_t modifier[4];
};

struct rec_drm_mode_create_blob {
    uint64_t data;
    uint32_t length, blob_id;
};

struct rec_drm_mode_destroy_blob {
    uint32_t blob_id;
};

struct rec_drm_mode_atomic {
    uint32_t flags, count_objs;
    uint64_t objs_ptr, count_props_ptr, props_ptr, prop_values_ptr, reserved, user_data;
};

/* Exact OS4 6.18 xring-drm.ko calibrated ext_state layouts (16B & 72B) */
struct rec_xring_plane_ext_618 {
    uint32_t layer_side;
    uint32_t extender_mode;
    uint16_t axi_id;
    uint16_t reserved_0a;
    uint16_t stripe_count;
    uint8_t source_split_en;
    uint8_t protected_en;
};

struct rec_xring_crtc_ext_618 {
    uint64_t bg_color;
    uint16_t pu_x, pu_y, pu_w, pu_h;
    int32_t wb_id;
    uint16_t wb_w, wb_h;
    uint64_t expect_present_time;
    uint32_t mixer_type;
    uint32_t keep_power_on;
    uint16_t lm_width;
    uint16_t lm_height;
    uint8_t reserved_2c[28];
};

_Static_assert(sizeof(struct rec_xring_plane_ext_618) == 16U, "plane_ext must be 16B");
_Static_assert(sizeof(struct rec_xring_crtc_ext_618) == 72U, "crtc_ext must be 72B");

#define IOCTL_SET_CLIENT_CAP  REC_DRM_IOW(0x0d, struct rec_drm_set_client_cap)
#define IOCTL_SET_MASTER      REC_DRM_IO(0x1e)
#define IOCTL_DROP_MASTER     REC_DRM_IO(0x1f)
#define IOCTL_GET_RESOURCES   REC_DRM_IOWR(0xA0, struct rec_drm_mode_card_res)
#define IOCTL_GET_CONNECTOR   REC_DRM_IOWR(0xA7, struct rec_drm_mode_get_connector)
#define IOCTL_GET_PROP        REC_DRM_IOWR(0xAA, struct rec_drm_mode_get_prop)
#define IOCTL_RMFB            REC_DRM_IOWR(0xAF, uint32_t)
#define IOCTL_CREATE_DUMB     REC_DRM_IOWR(0xB2, struct rec_drm_mode_create_dumb)
#define IOCTL_MAP_DUMB        REC_DRM_IOWR(0xB3, struct rec_drm_mode_map_dumb)
#define IOCTL_DESTROY_DUMB    REC_DRM_IOWR(0xB4, struct rec_drm_mode_destroy_dumb)
#define IOCTL_GET_PLANERES    REC_DRM_IOWR(0xB5, struct rec_drm_mode_get_plane_res)
#define IOCTL_GET_PLANE       REC_DRM_IOWR(0xB6, struct rec_drm_mode_get_plane)
#define IOCTL_ADDFB2          REC_DRM_IOWR(0xB8, struct rec_drm_mode_fb_cmd2)
#define IOCTL_OBJ_GETPROPS    REC_DRM_IOWR(0xB9, struct rec_drm_mode_obj_get_props)
#define IOCTL_ATOMIC          REC_DRM_IOWR(0xBC, struct rec_drm_mode_atomic)
#define IOCTL_CREATE_BLOB     REC_DRM_IOWR(0xBD, struct rec_drm_mode_create_blob)
#define IOCTL_DESTROY_BLOB    REC_DRM_IOWR(0xBE, struct rec_drm_mode_destroy_blob)

static uint32_t read_u32_file(const char *path, uint32_t fallback) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return fallback;
    char buf[32] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);
    close(fd);
    if (n <= 0) return fallback;
    unsigned long v = strtoul(buf, NULL, 10);
    return (v > 0 && v <= 65535UL) ? (uint32_t)v : fallback;
}

static int write_u32_file(const char *path, uint32_t val) {
    int fd = open(path, O_WRONLY | O_TRUNC | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%u\n", val);
    ssize_t wr = (n > 0) ? write(fd, buf, (size_t)n) : -1;
    close(fd);
    return (wr > 0) ? 0 : -1;
}

static int set_backlight_level(rec_drm_ctx_t *ctx, uint32_t val) {
    char p[320];
    snprintf(p, sizeof(p), "%s/brightness", ctx->backlight_dir);
    ctx->current_brightness = val;
    return write_u32_file(p, val);
}

static uint32_t find_drm_prop_id(int fd, uint32_t obj_id, uint32_t obj_type, const char *want) {
    struct rec_drm_mode_obj_get_props gp;
    memset(&gp, 0, sizeof(gp));
    gp.obj_id = obj_id;
    gp.obj_type = obj_type;
    if (ioctl(fd, IOCTL_OBJ_GETPROPS, &gp) != 0 || gp.count_props == 0 || gp.count_props > 128U) {
        return 0;
    }
    uint32_t pids[128];
    uint64_t pvals[128];
    gp.props_ptr = (uint64_t)(uintptr_t)pids;
    gp.prop_values_ptr = (uint64_t)(uintptr_t)pvals;
    if (ioctl(fd, IOCTL_OBJ_GETPROPS, &gp) != 0) return 0;

    for (uint32_t i = 0; i < gp.count_props; ++i) {
        struct rec_drm_mode_get_prop pr;
        memset(&pr, 0, sizeof(pr));
        pr.prop_id = pids[i];
        if (ioctl(fd, IOCTL_GET_PROP, &pr) == 0 && strcmp(pr.name, want) == 0) {
            return pids[i];
        }
    }
    return 0;
}

static int open_xring_drm_master(rec_drm_ctx_t *ctx) {
    DIR *d = opendir("/dev/dri");
    if (!d) return -1;
    struct dirent *de;
    int opened_fd = -1;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "card", 4) != 0) continue;
        char devp[128];
        snprintf(devp, sizeof(devp), "/dev/dri/%s", de->d_name);
        int fd = open(devp, O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;

        struct rec_drm_set_client_cap cap_u = { REC_DRM_CLIENT_CAP_UNIVERSAL, 1ULL };
        struct rec_drm_set_client_cap cap_a = { REC_DRM_CLIENT_CAP_ATOMIC, 1ULL };
        (void)ioctl(fd, IOCTL_SET_CLIENT_CAP, &cap_u);
        if (ioctl(fd, IOCTL_SET_CLIENT_CAP, &cap_a) == 0) {
            (void)ioctl(fd, IOCTL_SET_MASTER, 0);
            struct rec_drm_mode_card_res res;
            memset(&res, 0, sizeof(res));
            if (ioctl(fd, IOCTL_GET_RESOURCES, &res) == 0 && res.count_connectors > 0 &&
                res.count_crtcs > 0) {
                opened_fd = fd;
                break;
            }
        }
        close(fd);
    }
    closedir(d);
    if (opened_fd < 0) return -1;

    struct rec_drm_mode_card_res res;
    memset(&res, 0, sizeof(res));
    if (ioctl(opened_fd, IOCTL_GET_RESOURCES, &res) != 0 ||
        res.count_connectors > 32U || res.count_crtcs > 16U) {
        close(opened_fd);
        return -2;
    }
    uint32_t conns[32] = {0};
    uint32_t crtcs[16] = {0};
    res.connector_id_ptr = (uint64_t)(uintptr_t)conns;
    res.crtc_id_ptr = (uint64_t)(uintptr_t)crtcs;
    if (ioctl(opened_fd, IOCTL_GET_RESOURCES, &res) != 0) {
        close(opened_fd);
        return -2;
    }

    ctx->crtc_id = crtcs[0];
    struct rec_drm_mode_modeinfo chosen_mode;
    memset(&chosen_mode, 0, sizeof(chosen_mode));
    int got_mode = 0;

    for (uint32_t i = 0; i < res.count_connectors; ++i) {
        struct rec_drm_mode_get_connector gc;
        memset(&gc, 0, sizeof(gc));
        gc.connector_id = conns[i];
        if (ioctl(opened_fd, IOCTL_GET_CONNECTOR, &gc) != 0 || gc.count_modes == 0) continue;
        if (gc.connector_type != REC_DRM_MODE_CONNECTOR_DSI &&
            gc.connection != REC_DRM_MODE_CONNECTED) {
            continue;
        }
        uint32_t nmodes = gc.count_modes > 32U ? 32U : gc.count_modes;
        struct rec_drm_mode_modeinfo modes[32];
        memset(modes, 0, sizeof(modes));
        gc.count_modes = nmodes;
        gc.modes_ptr = (uint64_t)(uintptr_t)modes;
        gc.count_props = 0;
        gc.count_encoders = 0;
        if (ioctl(opened_fd, IOCTL_GET_CONNECTOR, &gc) == 0) {
            ctx->conn_id = conns[i];
            chosen_mode = modes[0];
            for (uint32_t m = 0; m < nmodes; ++m) {
                if (modes[m].hdisplay == REC_FB_WIDTH && modes[m].vdisplay == REC_FB_HEIGHT) {
                    chosen_mode = modes[m];
                    break;
                }
            }
            got_mode = 1;
            break;
        }
    }
    if (!got_mode) {
        close(opened_fd);
        return -3;
    }

    struct rec_drm_mode_get_plane_res pres;
    memset(&pres, 0, sizeof(pres));
    if (ioctl(opened_fd, IOCTL_GET_PLANERES, &pres) == 0 &&
        pres.count_planes > 0 && pres.count_planes <= 64U) {
        uint32_t pids[64] = {0};
        pres.plane_id_ptr = (uint64_t)(uintptr_t)pids;
        if (ioctl(opened_fd, IOCTL_GET_PLANERES, &pres) == 0) {
            ctx->primary_plane_id = pids[0];
        }
    }

    /* Allocate double-buffered linear XRGB8888 dumb buffers */
    for (int i = 0; i < 2; ++i) {
        struct rec_drm_mode_create_dumb cd;
        memset(&cd, 0, sizeof(cd));
        cd.width = REC_FB_WIDTH;
        cd.height = REC_FB_HEIGHT;
        cd.bpp = REC_FB_BPP;
        if (ioctl(opened_fd, IOCTL_CREATE_DUMB, &cd) != 0) {
            close(opened_fd);
            return -4;
        }
        struct rec_drm_mode_fb_cmd2 fb2;
        memset(&fb2, 0, sizeof(fb2));
        fb2.width = REC_FB_WIDTH;
        fb2.height = REC_FB_HEIGHT;
        fb2.pixel_format = REC_DRM_FORMAT_XRGB8888;
        fb2.handles[0] = cd.handle;
        fb2.pitches[0] = cd.pitch;
        if (ioctl(opened_fd, IOCTL_ADDFB2, &fb2) != 0) {
            close(opened_fd);
            return -5;
        }
        struct rec_drm_mode_map_dumb md;
        memset(&md, 0, sizeof(md));
        md.handle = cd.handle;
        if (ioctl(opened_fd, IOCTL_MAP_DUMB, &md) != 0) {
            close(opened_fd);
            return -6;
        }
        void *mp = mmap(NULL, (size_t)cd.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                        opened_fd, (off_t)md.offset);
        if (mp == MAP_FAILED) {
            close(opened_fd);
            return -7;
        }
        ctx->dumb_handle[i] = cd.handle;
        ctx->fb_id[i] = fb2.fb_id;
        ctx->dumb_pitch[i] = cd.pitch;
        ctx->dumb_size[i] = cd.size;
        ctx->map_ptr[i] = (uint32_t *)mp;
        memset(mp, 0, (size_t)cd.size);
    }

    /* Create XRing calibrated property blobs (mode + 72B crtc_ext + 16B plane_ext) */
    struct rec_drm_mode_create_blob mb = {
        (uint64_t)(uintptr_t)&chosen_mode, sizeof(chosen_mode), 0
    };
    if (ioctl(opened_fd, IOCTL_CREATE_BLOB, &mb) == 0) ctx->mode_blob_id = mb.blob_id;

    struct rec_xring_crtc_ext_618 cext;
    memset(&cext, 0, sizeof(cext));
    cext.wb_id = -1;
    cext.mixer_type = 1U; /* DIJUN_MIXER_PRIMARY (CRTC-0 DSI-1) */
    cext.lm_width = (uint16_t)REC_FB_WIDTH;
    cext.lm_height = (uint16_t)REC_FB_HEIGHT;
    struct rec_drm_mode_create_blob cb = {
        (uint64_t)(uintptr_t)&cext, sizeof(cext), 0
    };
    if (ioctl(opened_fd, IOCTL_CREATE_BLOB, &cb) == 0) ctx->crtc_ext_blob_id = cb.blob_id;

    struct rec_xring_plane_ext_618 pext;
    memset(&pext, 0, sizeof(pext));
    struct rec_drm_mode_create_blob pb = {
        (uint64_t)(uintptr_t)&pext, sizeof(pext), 0
    };
    if (ioctl(opened_fd, IOCTL_CREATE_BLOB, &pb) == 0) ctx->plane_ext_blob_id = pb.blob_id;

    ctx->drm_fd = opened_fd;
    return 0;
}

static void commit_kms_buffer(rec_drm_ctx_t *ctx, int buf_idx) {
    if (ctx->drm_fd < 0 || ctx->primary_plane_id == 0 || ctx->crtc_id == 0) return;

    uint32_t objs[3];
    uint32_t obj_pcounts[3];
    uint32_t props[24];
    uint64_t vals[24];
    uint32_t n_objs = 0;
    uint32_t n_props = 0;

    /* Connector properties */
    uint32_t p_conn_crtc = find_drm_prop_id(ctx->drm_fd, ctx->conn_id, REC_DRM_OBJ_CONNECTOR, "CRTC_ID");
    uint32_t p_power = find_drm_prop_id(ctx->drm_fd, ctx->conn_id, REC_DRM_OBJ_CONNECTOR, "power_mode");
    uint32_t c_start = n_props;
    if (p_conn_crtc) { props[n_props] = p_conn_crtc; vals[n_props++] = ctx->crtc_id; }
    if (p_power) {
        props[n_props] = p_power;
        vals[n_props++] = ctx->screen_blanked ? REC_DPU_POWER_OFF : REC_DPU_POWER_ON;
    }
    if (n_props > c_start) {
        objs[n_objs] = ctx->conn_id;
        obj_pcounts[n_objs++] = n_props - c_start;
    }

    /* CRTC properties */
    uint32_t p_active = find_drm_prop_id(ctx->drm_fd, ctx->crtc_id, REC_DRM_OBJ_CRTC, "ACTIVE");
    uint32_t p_mode = find_drm_prop_id(ctx->drm_fd, ctx->crtc_id, REC_DRM_OBJ_CRTC, "MODE_ID");
    uint32_t p_cext = find_drm_prop_id(ctx->drm_fd, ctx->crtc_id, REC_DRM_OBJ_CRTC, "ext_state");
    uint32_t cr_start = n_props;
    if (p_active) { props[n_props] = p_active; vals[n_props++] = ctx->screen_blanked ? 0ULL : 1ULL; }
    if (p_mode && ctx->mode_blob_id) { props[n_props] = p_mode; vals[n_props++] = ctx->mode_blob_id; }
    if (p_cext && ctx->crtc_ext_blob_id) { props[n_props] = p_cext; vals[n_props++] = ctx->crtc_ext_blob_id; }
    if (n_props > cr_start) {
        objs[n_objs] = ctx->crtc_id;
        obj_pcounts[n_objs++] = n_props - cr_start;
    }

    /* Primary Plane properties */
    uint32_t pl = ctx->primary_plane_id;
    uint32_t p_fb = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "FB_ID");
    uint32_t p_pcrtc = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "CRTC_ID");
    uint32_t p_sx = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "SRC_X");
    uint32_t p_sy = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "SRC_Y");
    uint32_t p_sw = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "SRC_W");
    uint32_t p_sh = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "SRC_H");
    uint32_t p_cx = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "CRTC_X");
    uint32_t p_cy = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "CRTC_Y");
    uint32_t p_cw = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "CRTC_W");
    uint32_t p_ch = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "CRTC_H");
    uint32_t p_sharefd = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "sharefd");
    uint32_t p_cmdlist = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "cmdlist_node_id");
    uint32_t p_pext = find_drm_prop_id(ctx->drm_fd, pl, REC_DRM_OBJ_PLANE, "ext_state");

    uint32_t pl_start = n_props;
    if (p_fb) { props[n_props] = p_fb; vals[n_props++] = ctx->fb_id[buf_idx]; }
    if (p_pcrtc) { props[n_props] = p_pcrtc; vals[n_props++] = ctx->crtc_id; }
    if (p_sx) { props[n_props] = p_sx; vals[n_props++] = 0ULL; }
    if (p_sy) { props[n_props] = p_sy; vals[n_props++] = 0ULL; }
    if (p_sw) { props[n_props] = p_sw; vals[n_props++] = ((uint64_t)REC_FB_WIDTH) << 16; }
    if (p_sh) { props[n_props] = p_sh; vals[n_props++] = ((uint64_t)REC_FB_HEIGHT) << 16; }
    if (p_cx) { props[n_props] = p_cx; vals[n_props++] = 0ULL; }
    if (p_cy) { props[n_props] = p_cy; vals[n_props++] = 0ULL; }
    if (p_cw) { props[n_props] = p_cw; vals[n_props++] = REC_FB_WIDTH; }
    if (p_ch) { props[n_props] = p_ch; vals[n_props++] = REC_FB_HEIGHT; }
    if (p_sharefd) { props[n_props] = p_sharefd; vals[n_props++] = (uint64_t)(int64_t)-1; }
    if (p_cmdlist) { props[n_props] = p_cmdlist; vals[n_props++] = 0ULL; }
    if (p_pext && ctx->plane_ext_blob_id) { props[n_props] = p_pext; vals[n_props++] = ctx->plane_ext_blob_id; }
    if (n_props > pl_start) {
        objs[n_objs] = pl;
        obj_pcounts[n_objs++] = n_props - pl_start;
    }

    if (n_objs == 0) return;
    struct rec_drm_mode_atomic at;
    memset(&at, 0, sizeof(at));
    at.flags = (ctx->flip_count == 0) ? REC_DRM_MODE_ATOMIC_ALLOW_MS : 0U;
    at.count_objs = n_objs;
    at.objs_ptr = (uint64_t)(uintptr_t)objs;
    at.count_props_ptr = (uint64_t)(uintptr_t)obj_pcounts;
    at.props_ptr = (uint64_t)(uintptr_t)props;
    at.prop_values_ptr = (uint64_t)(uintptr_t)vals;
    (void)ioctl(ctx->drm_fd, IOCTL_ATOMIC, &at);
}

int rec_drm_init(rec_drm_ctx_t *ctx, int headless, const char *backlight_sysfs_dir,
                 uint64_t now_ms) {
    if (!ctx) return -1;
    memset(ctx, 0, sizeof(*ctx));
    ctx->drm_fd = -1;
    ctx->headless_mode = headless ? 1 : 0;
    ctx->last_activity_ms = now_ms;
    snprintf(ctx->backlight_dir, sizeof(ctx->backlight_dir), "%s",
             (backlight_sysfs_dir && backlight_sysfs_dir[0])
                 ? backlight_sysfs_dir
                 : "/sys/class/backlight/panel0-backlight");

    ctx->shadow_fb = (uint32_t *)calloc(REC_FB_WIDTH * REC_FB_HEIGHT, sizeof(uint32_t));
    if (!ctx->shadow_fb) return -2;

    char max_p[320];
    snprintf(max_p, sizeof(max_p), "%s/max_brightness", ctx->backlight_dir);
    ctx->max_brightness = read_u32_file(max_p, 255U);
    ctx->safe_brightness_val = (ctx->max_brightness * REC_SAFE_BRI_PCT) / 100U;
    if (ctx->safe_brightness_val == 0) ctx->safe_brightness_val = 1U;

    if (!ctx->headless_mode) {
        if (open_xring_drm_master(ctx) != 0) {
            /* Fall back gracefully to headless buffer if KMS node unavailable */
            ctx->headless_mode = 1;
        }
    }

    (void)set_backlight_level(ctx, ctx->safe_brightness_val);
    return 0;
}

void rec_drm_present_rect(rec_drm_ctx_t *ctx, int32_t x1, int32_t y1,
                          int32_t x2, int32_t y2, const uint8_t *px_map,
                          int is_last_part) {
    if (!ctx || !ctx->shadow_fb || !px_map) return;
    if (x1 < 0) x1 = 0;
    if (y1 < 0) y1 = 0;
    if (x2 >= (int32_t)REC_FB_WIDTH) x2 = (int32_t)REC_FB_WIDTH - 1;
    if (y2 >= (int32_t)REC_FB_HEIGHT) y2 = (int32_t)REC_FB_HEIGHT - 1;
    if (x1 > x2 || y1 > y2) return;

    uint32_t copy_w = (uint32_t)(x2 - x1 + 1);
    const uint32_t *src = (const uint32_t *)(const void *)px_map;
    for (int32_t y = y1; y <= y2; ++y) {
        uint32_t *dst_row = ctx->shadow_fb + (size_t)y * REC_FB_WIDTH + (size_t)x1;
        memcpy(dst_row, src, (size_t)copy_w * sizeof(uint32_t));
        src += copy_w;
    }

    if (is_last_part) {
        if (!ctx->headless_mode && ctx->drm_fd >= 0 && !ctx->screen_blanked) {
            int back = 1 - ctx->front_idx;
            uint32_t *dst_map = ctx->map_ptr[back];
            uint32_t pitch_px = ctx->dumb_pitch[back] / 4U;
            if (dst_map) {
                for (uint32_t ry = 0; ry < REC_FB_HEIGHT; ++ry) {
                    memcpy(dst_map + (size_t)ry * pitch_px,
                           ctx->shadow_fb + (size_t)ry * REC_FB_WIDTH,
                           REC_FB_STRIDE);
                }
                commit_kms_buffer(ctx, back);
                ctx->front_idx = back;
            }
        }
        ctx->flip_count++;
    }
}

int rec_drm_tick_idle_guard(rec_drm_ctx_t *ctx, uint64_t now_ms) {
    if (!ctx) return -1;
    if (!ctx->screen_blanked && now_ms >= ctx->last_activity_ms &&
        (now_ms - ctx->last_activity_ms) >= REC_IDLE_BLANK_MS) {
        ctx->screen_blanked = 1;
        (void)set_backlight_level(ctx, 0U);
        if (!ctx->headless_mode && ctx->drm_fd >= 0) {
            commit_kms_buffer(ctx, ctx->front_idx);
        }
        return 1; /* Newly blanked to BRI=0 */
    }
    return 0;
}

int rec_drm_notify_user_activity(rec_drm_ctx_t *ctx, uint64_t now_ms) {
    if (!ctx) return -1;
    ctx->last_activity_ms = now_ms;
    if (ctx->screen_blanked) {
        ctx->screen_blanked = 0;
        (void)set_backlight_level(ctx, ctx->safe_brightness_val);
        if (!ctx->headless_mode && ctx->drm_fd >= 0) {
            commit_kms_buffer(ctx, ctx->front_idx);
        }
        return 1; /* Woke from BRI=0 */
    }
    return 0;
}

int rec_drm_force_bri0(rec_drm_ctx_t *ctx) {
    if (!ctx) return -1;
    ctx->screen_blanked = 1;
    return set_backlight_level(ctx, 0U);
}

static void put_le16_b(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static void put_le32_b(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
    p[2] = (uint8_t)((v >> 16) & 0xFFU);
    p[3] = (uint8_t)((v >> 24) & 0xFFU);
}

int rec_drm_export_bmp(const rec_drm_ctx_t *ctx, const char *bmp_path) {
    if (!ctx || !ctx->shadow_fb || !bmp_path) return -1;
    const uint32_t row_bytes = REC_FB_WIDTH * 3U; /* 1440 * 3 = 4320 (multiple of 4) */
    const uint32_t pixel_bytes = row_bytes * REC_FB_HEIGHT;
    const uint32_t file_bytes = 54U + pixel_bytes;

    int fd = open(bmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) return -2;

    uint8_t hdr[54];
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B';
    hdr[1] = 'M';
    put_le32_b(hdr + 2, file_bytes);
    put_le32_b(hdr + 10, 54U);
    put_le32_b(hdr + 14, 40U);
    put_le32_b(hdr + 18, REC_FB_WIDTH);
    /* Negative biHeight = top-down scanline order */
    put_le32_b(hdr + 22, (uint32_t)(-(int32_t)REC_FB_HEIGHT));
    put_le16_b(hdr + 26, 1U);
    put_le16_b(hdr + 28, 24U);
    put_le32_b(hdr + 34, pixel_bytes);
    put_le32_b(hdr + 38, 25197U); /* 640 DPI ~ 25197 px/meter */
    put_le32_b(hdr + 42, 25197U);

    if (write(fd, hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)) {
        close(fd);
        return -3;
    }

    uint8_t *row = (uint8_t *)malloc(row_bytes);
    if (!row) {
        close(fd);
        return -4;
    }
    for (uint32_t y = 0; y < REC_FB_HEIGHT; ++y) {
        const uint32_t *src = ctx->shadow_fb + (size_t)y * REC_FB_WIDTH;
        for (uint32_t x = 0; x < REC_FB_WIDTH; ++x) {
            uint32_t px = src[x];
            row[x * 3U + 0U] = (uint8_t)(px & 0xFFU);         /* B */
            row[x * 3U + 1U] = (uint8_t)((px >> 8) & 0xFFU);  /* G */
            row[x * 3U + 2U] = (uint8_t)((px >> 16) & 0xFFU); /* R */
        }
        size_t sent = 0;
        while (sent < row_bytes) {
            ssize_t w = write(fd, row + sent, row_bytes - sent);
            if (w <= 0) {
                free(row);
                close(fd);
                return -5;
            }
            sent += (size_t)w;
        }
    }
    free(row);
    close(fd);
    return 0;
}

void rec_drm_compute_stats(const rec_drm_ctx_t *ctx, uint32_t bg_rgb24,
                           rec_fb_stats_t *out_stats) {
    if (!out_stats) return;
    memset(out_stats, 0, sizeof(*out_stats));
    if (!ctx || !ctx->shadow_fb) return;

    uint64_t total = (uint64_t)REC_FB_WIDTH * (uint64_t)REC_FB_HEIGHT;
    out_stats->total_pixels = total;
    for (uint64_t i = 0; i < total; ++i) {
        uint32_t rgb = ctx->shadow_fb[i] & 0x00FFFFFFU;
        if (rgb != (bg_rgb24 & 0x00FFFFFFU)) {
            out_stats->non_bg_pixels++;
        }
        uint8_t r = (uint8_t)((rgb >> 16) & 0xFFU);
        uint8_t g = (uint8_t)((rgb >> 8) & 0xFFU);
        uint8_t b = (uint8_t)(rgb & 0xFFU);
        if (b > 180U && b > r + 40U) {
            out_stats->accent_pixels++;
        }
        if (r > 200U && g > 200U && b > 200U) {
            out_stats->bright_text_pixels++;
        }
    }
    out_stats->frame_crc32 = djbc_crc32_ieee((const uint8_t *)ctx->shadow_fb, REC_FB_SIZE_BYTES);
}

void rec_drm_destroy(rec_drm_ctx_t *ctx) {
    if (!ctx) return;
    if (ctx->drm_fd >= 0) {
        if (ctx->mode_blob_id) {
            struct rec_drm_mode_destroy_blob db = { ctx->mode_blob_id };
            (void)ioctl(ctx->drm_fd, IOCTL_DESTROY_BLOB, &db);
        }
        if (ctx->crtc_ext_blob_id) {
            struct rec_drm_mode_destroy_blob db = { ctx->crtc_ext_blob_id };
            (void)ioctl(ctx->drm_fd, IOCTL_DESTROY_BLOB, &db);
        }
        if (ctx->plane_ext_blob_id) {
            struct rec_drm_mode_destroy_blob db = { ctx->plane_ext_blob_id };
            (void)ioctl(ctx->drm_fd, IOCTL_DESTROY_BLOB, &db);
        }
        for (int i = 0; i < 2; ++i) {
            if (ctx->map_ptr[i]) {
                munmap(ctx->map_ptr[i], (size_t)ctx->dumb_size[i]);
                ctx->map_ptr[i] = NULL;
            }
            if (ctx->fb_id[i]) {
                uint32_t id = ctx->fb_id[i];
                (void)ioctl(ctx->drm_fd, IOCTL_RMFB, &id);
            }
            if (ctx->dumb_handle[i]) {
                struct rec_drm_mode_destroy_dumb dd = { ctx->dumb_handle[i] };
                (void)ioctl(ctx->drm_fd, IOCTL_DESTROY_DUMB, &dd);
            }
        }
        (void)ioctl(ctx->drm_fd, IOCTL_DROP_MASTER, 0);
        close(ctx->drm_fd);
        ctx->drm_fd = -1;
    }
    free(ctx->shadow_fb);
    ctx->shadow_fb = NULL;
}

/* SPDX-License-Identifier: Apache-2.0
 * uniohos_scene.c - Exact 1:1 C99 port of locked UniOHOS OLED 120Hz choreography.
 */
#include "uniohos_scene.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline double clamp01(double v)
{
    if (v < 0.0) return 0.0;
    if (v > 1.0) return 1.0;
    return v;
}

static inline double lerp_d(double a, double b, double k)
{
    return a + (b - a) * k;
}

static inline double seg(double t, double t0, double t1)
{
    return clamp01((t - t0) / (t1 - t0));
}

static inline double smoother(double v)
{
    v = clamp01(v);
    return v * v * v * (v * (v * 6.0 - 15.0) + 10.0);
}

static inline double smooth_bell(double t, double t0, double t1)
{
    double u = seg(t, t0, t1);
    if (u <= 0.0 || u >= 1.0) return 0.0;
    double s = sin(u * M_PI);
    return s * s;
}

static inline double ease_out_cubic(double v)
{
    double inv = 1.0 - clamp01(v);
    return 1.0 - inv * inv * inv;
}

static inline double ease_out_quart(double v)
{
    double inv = 1.0 - clamp01(v);
    double inv2 = inv * inv;
    return 1.0 - inv2 * inv2;
}

static inline double ease_in_out_sine(double v)
{
    return -(cos(M_PI * clamp01(v)) - 1.0) * 0.5;
}

static inline double snappy_harmony(double v)
{
    v = clamp01(v);
    return smoother(v) * 0.38 + (1.0 - pow(1.0 - v, 3.5)) * 0.62;
}

void uniohos_config_default(uniohos_config_t *cfg)
{
    if (!cfg) return;
    cfg->demo_id     = 2; /* star_wake locked default */
    cfg->palette_id  = UNIOHOS_PALETTE_HARMONY;
    cfg->speed       = 0.50f;
    cfg->glow_gain   = 0.00f;
    cfg->range_scale = 0.50f;
    cfg->flash_gain  = 1.00f;
    cfg->opt_bounce  = 1;
    cfg->opt_caustic = 1;
}

static void fill_palette(int palette_id, uniohos_scene_state_t *out)
{
    static const float pal_harmony[4][3] = {
        { 0.3608f, 0.6588f, 1.0000f },
        { 0.0392f, 0.3490f, 0.9686f },
        { 0.3608f, 0.6588f, 1.0000f },
        { 0.0392f, 0.3490f, 0.9686f },
    };
    static const float pal_silicon[4][3] = {
        { 0.3098f, 0.2745f, 0.8980f },
        { 0.0392f, 0.3490f, 0.9686f },
        { 0.0235f, 0.7137f, 0.8314f },
        { 0.0392f, 0.3490f, 0.9686f },
    };
    static const float pal_open[4][3] = {
        { 0.9725f, 0.9804f, 0.9882f },
        { 0.9725f, 0.9804f, 0.9882f },
        { 0.9725f, 0.9804f, 0.9882f },
        { 0.0392f, 0.3490f, 0.9686f },
    };

    const float (*p)[3] = pal_harmony;
    if (palette_id == UNIOHOS_PALETTE_SILICON) p = pal_silicon;
    else if (palette_id == UNIOHOS_PALETTE_OPEN) p = pal_open;

    memcpy(out->col_left,  p[0], sizeof(out->col_left));
    memcpy(out->col_mid,   p[1], sizeof(out->col_mid));
    memcpy(out->col_right, p[2], sizeof(out->col_right));
    memcpy(out->col_final, p[3], sizeof(out->col_final));
}

void uniohos_solve_scene(const uniohos_config_t *cfg,
                         double story_t,
                         double exit_progress,
                         const float glyph_base_x_upm[UNIOHOS_GLYPH_COUNT],
                         uniohos_scene_state_t *out)
{
    if (!out) return;
    uniohos_config_t def;
    if (!cfg) {
        uniohos_config_default(&def);
        cfg = &def;
    }
    memset(out, 0, sizeof(*out));

    const double eff_t = story_t < 0.0 ? 0.0 : story_t;
    const double max_half_angle = 54.0 * M_PI / 180.0;
    const double cy_start = 12.0;
    const double cy_final = 84.0;

    double exit_alpha  = 1.0;
    double exit_blur   = 0.0;
    double exit_lift   = 0.0;
    double exit_expand = 0.0;
    if (exit_progress > 0.0) {
        double p_out = smoother(clamp01(exit_progress));
        exit_alpha  = 1.0 - p_out;
        exit_blur   = p_out * 30.0;
        exit_lift   = p_out * 20.0;
        exit_expand = p_out;
    }

    const double r_ring   = 166.0 * (1.0 + 0.048 * exit_expand);
    const double r_cradle = 274.0 * (1.0 + 0.048 * exit_expand);
    const double target_arc_half_len = r_cradle * max_half_angle;

    /* 1. Spatial Pull-Focus Entrance (Constant 1:1 Scale) */
    const double p_ring_focus = ease_out_quart(seg(eff_t, 0.04, 0.50));
    const double ring_alpha   = smoother(seg(eff_t, 0.04, 0.36)) * exit_alpha;
    const double ring_blur    = (1.0 - p_ring_focus) * 34.0 + exit_blur;
    const double ring_float   = (1.0 - ease_out_cubic(seg(eff_t, 0.04, 0.50))) * (-12.0);

    const double p_blue_focus = ease_out_quart(seg(eff_t, 0.00, 0.42));
    const double blue_blur    = (1.0 - p_blue_focus) * 26.0 + exit_blur;
    const double blue_float   = (1.0 - ease_out_cubic(seg(eff_t, 0.00, 0.42))) * (-10.0);

    /* 2. Dynamic-Island 3-Stage Capillary Liquid Coalescence */
    const double p_mid_in    = snappy_harmony(seg(eff_t, 0.00, 0.30));
    const double p_approach  = ease_out_cubic(seg(eff_t, 0.02, 0.28));
    const double p_snap_fuse = smoother(pow(seg(eff_t, 0.22, 0.56), 1.32));

    /* 3. Synchronized Upward Bend & Constant-1:1 Lift */
    const double p_lift_bend = snappy_harmony(seg(eff_t, 0.56, 1.28));
    const double loop_fade   = smoother(seg(eff_t, 1.72, 2.75));
    const double breath_t    = eff_t > 1.72 ? (eff_t - 1.72) : 0.0;
    const double breath      = (0.5 - 0.5 * cos(breath_t * 1.55)) * loop_fade;

    double micro_bounce = 0.0;
    if (cfg->opt_bounce) {
        double b_tau = seg(eff_t, 1.06, 1.72);
        if (b_tau > 0.0 && b_tau < 1.0) {
            micro_bounce = sin(b_tau * M_PI) * exp(-2.4 * b_tau) *
                           sin(b_tau * M_PI * 1.65) * 9.5;
        }
    }

    const double cy_concentric = lerp_d(cy_start, cy_final, p_lift_bend) + exit_lift;
    const double y_bot         = cy_concentric - r_cradle + blue_float;
    const double cradle_push   = smooth_bell(eff_t, 0.56, 1.30) * 6.0;
    const double ring_center_y = cy_concentric + ring_float + cradle_push + micro_bounce + breath * 1.4;

    const double mid_alpha    = smoother(seg(eff_t, 0.00, 0.26)) * exit_alpha;
    const double mid_half_len = lerp_d(102.0 * p_mid_in, target_arc_half_len, p_snap_fuse);

    double ripple_amp = 0.0;
    {
        double r_tau = seg(eff_t, 0.34, 0.78);
        if (r_tau > 0.0 && r_tau < 1.0) {
            ripple_amp = sin(r_tau * M_PI) * exp(-3.2 * r_tau) *
                         sin(r_tau * M_PI * 2.2) * 3.8;
        }
    }

    const double mid_hw     = lerp_d(25.0, 30.0, p_lift_bend) + smooth_bell(eff_t, 0.30, 0.60) * 2.2;
    const double bend_alpha = max_half_angle * p_lift_bend;

    const double dist_approach = lerp_d(288.0, 168.0, p_approach);
    const double side_dist     = lerp_d(dist_approach, 92.0, p_snap_fuse);
    const double side_stretch  = smooth_bell(eff_t, 0.12, 0.42) * 30.0;
    const double side_fade_in  = smoother(seg(eff_t, 0.02, 0.24));
    const double side_absorb   = 1.0 - smoother(seg(p_snap_fuse, 0.48, 0.96));
    const double side_alpha    = side_fade_in * side_absorb * exit_alpha;
    const double side_half_len = lerp_d(19.0, 10.0, p_snap_fuse);
    const double side_hw       = lerp_d(24.0, 12.0, p_snap_fuse);
    const double smooth_k      = smooth_bell(eff_t, 0.14, 0.48) * 34.0;
    const double color_unify   = smoother(seg(eff_t, 0.24, 0.56));

    /* 4. Settle Highlight */
    const double u_flash    = seg(eff_t, 1.18, 1.90);
    const double flash_prog = smoother(u_flash) * 0.35 + ease_in_out_sine(u_flash) * 0.65;
    const double flash_amp  = smooth_bell(eff_t, 1.18, 1.90) * (double)cfg->flash_gain * exit_alpha;

    /* 5. Continuous Domain-Warped Liquid Flowing Light (infinite seamless!) */
    const double fluid_time = eff_t > 1.55 ? (eff_t - 1.55) : 0.0;
    const double fluid_amp  = smoother(seg(eff_t, 1.62, 2.65)) * 0.94;

    /* Note: word_y matches Studio line 1126: (cyFinal - rCradle) - 96.0 */
    const double word_y = (cy_final - r_cradle) - 96.0;

    out->eff_time      = (float)eff_t;
    out->ring_center_y = (float)ring_center_y;
    out->ring_radius   = (float)r_ring;
    out->ring_hw       = 30.0f;
    out->ring_alpha    = (float)ring_alpha;
    out->ring_blur     = (float)ring_blur;

    out->y_bot         = (float)y_bot;
    out->mid_half_len  = (float)mid_half_len;
    out->mid_hw        = (float)mid_hw;
    out->bend_alpha    = (float)bend_alpha;
    out->mid_alpha     = (float)mid_alpha;
    out->blue_blur     = (float)blue_blur;

    out->side_dist     = (float)side_dist;
    out->side_half_len = (float)side_half_len;
    out->side_stretch  = (float)side_stretch;
    out->side_hw       = (float)side_hw;
    out->side_alpha    = (float)side_alpha;
    out->smooth_k      = (float)smooth_k;
    out->color_unify   = (float)color_unify;
    out->ripple_amp    = (float)ripple_amp;

    fill_palette(cfg->palette_id, out);

    out->glow_gain   = cfg->glow_gain;
    out->range_scale = cfg->range_scale;
    out->breath      = (float)breath;

    out->demo_id     = cfg->demo_id;
    out->flash_amp   = (float)flash_amp;
    out->flash_prog  = (float)flash_prog;

    out->fluid_time  = (float)fluid_time;
    out->fluid_amp   = (float)fluid_amp;
    out->caustic_opt = cfg->opt_caustic ? 1.0f : 0.0f;

    out->word_y      = (float)word_y;
    out->exit_alpha  = (float)exit_alpha;
    out->exit_blur   = (float)exit_blur;
    out->exit_lift   = (float)exit_lift;

    /* 6. Per-letter Zero-Jitter Wordmark Pose (matches Studio lines 912-988) */
    const double t_start = 1.14;
    const double global_p = smoother(seg(eff_t, t_start, t_start + 0.66));
    const double extra_spread_upm = (1.0 - global_p) * 44.0;
    const double exit_blur_upm = (exit_blur / 58.0) * 1000.0;

    for (int i = 0; i < UNIOHOS_GLYPH_COUNT; ++i) {
        const double u = clamp01((eff_t - (t_start + (double)i * 0.035)) / 0.48);
        const float base_x = glyph_base_x_upm ? glyph_base_x_upm[i] : 0.0f;
        if (u <= 0.001 || exit_alpha <= 0.001) {
            out->glyphs[i].alpha    = 0.0f;
            out->glyphs[i].dx_upm   = base_x;
            out->glyphs[i].dy_upm   = 150.0f;
            out->glyphs[i].blur_upm = 0.0f;
        } else {
            const double alpha   = smoother(clamp01(u * 1.32)) * exit_alpha;
            const double focus_s = smoother(u);
            const double lift_s  = smoother(u);
            const double blur_u  = pow(1.0 - focus_s, 2.2) * 185.0 + exit_blur_upm;
            const double dx      = (double)base_x + ((double)i - 3.0) * extra_spread_upm;
            const double dy      = (1.0 - lift_s) * 150.0;
            out->glyphs[i].alpha    = (float)alpha;
            out->glyphs[i].dx_upm   = (float)dx;
            out->glyphs[i].dy_upm   = (float)dy;
            out->glyphs[i].blur_upm = (float)blur_u;
        }
    }
}

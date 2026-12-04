/* SPDX-License-Identifier: Apache-2.0
 * uniohos_wordmark.c - Independent UOSF v1 SDF loader + procedural geometric fallback.
 */
#include "uniohos_wordmark.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t rd_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static float rd_f32_le(const uint8_t *p)
{
    uint32_t u = rd_u32_le(p);
    float f = 0.0f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static void compute_base_x(uniohos_wordmark_atlas_t *a)
{
    float total = 0.0f;
    for (int i = 0; i < UNIOHOS_GLYPH_COUNT; ++i) {
        total += a->glyphs[i].adv_upm;
    }
    total += a->track_upm * (float)(UNIOHOS_GLYPH_COUNT - 1);
    float cur = -0.5f * total;
    for (int i = 0; i < UNIOHOS_GLYPH_COUNT; ++i) {
        a->base_x_upm[i] = cur;
        cur += a->glyphs[i].adv_upm + a->track_upm;
    }
}

void uniohos_wordmark_free(uniohos_wordmark_atlas_t *atlas)
{
    if (!atlas) return;
    free(atlas->pixels);
    memset(atlas, 0, sizeof(*atlas));
}

int uniohos_wordmark_load_file(const char *path, uniohos_wordmark_atlas_t *out)
{
    if (!path || !path[0] || !out) return -1;
    memset(out, 0, sizeof(*out));

    FILE *fp = fopen(path, "rb");
    if (!fp) return -1;

    uint8_t hdr[24];
    if (fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        fclose(fp);
        return -1;
    }
    if (memcmp(hdr, "UOSF", 4) != 0) {
        fclose(fp);
        return -1;
    }
    uint32_t ver   = rd_u32_le(hdr + 4);
    uint32_t w     = rd_u32_le(hdr + 8);
    uint32_t h     = rd_u32_le(hdr + 12);
    float spread   = rd_f32_le(hdr + 16);
    float track    = rd_f32_le(hdr + 20);
    if (ver != 1u || w < 64u || w > 4096u || h < 32u || h > 1024u ||
        !(spread > 10.0f && spread < 4000.0f)) {
        fclose(fp);
        return -1;
    }

    uint8_t gbuf[UNIOHOS_GLYPH_COUNT * 36];
    if (fread(gbuf, 1, sizeof(gbuf), fp) != sizeof(gbuf)) {
        fclose(fp);
        return -1;
    }
    for (int i = 0; i < UNIOHOS_GLYPH_COUNT; ++i) {
        const uint8_t *g = gbuf + (size_t)i * 36u;
        out->glyphs[i].adv_upm = rd_f32_le(g + 0);
        out->glyphs[i].x0_upm  = rd_f32_le(g + 4);
        out->glyphs[i].y0_upm  = rd_f32_le(g + 8);
        out->glyphs[i].x1_upm  = rd_f32_le(g + 12);
        out->glyphs[i].y1_upm  = rd_f32_le(g + 16);
        out->glyphs[i].u0      = rd_f32_le(g + 20);
        out->glyphs[i].v0      = rd_f32_le(g + 24);
        out->glyphs[i].u1      = rd_f32_le(g + 28);
        out->glyphs[i].v1      = rd_f32_le(g + 32);
    }

    size_t npx = (size_t)w * (size_t)h;
    uint8_t *px = (uint8_t *)malloc(npx);
    if (!px) {
        fclose(fp);
        return -1;
    }
    if (fread(px, 1, npx, fp) != npx) {
        free(px);
        fclose(fp);
        return -1;
    }
    fclose(fp);

    out->atlas_w    = w;
    out->atlas_h    = h;
    out->spread_upm = spread;
    out->track_upm  = track;
    out->pixels     = px;
    out->from_file  = 1;
    compute_base_x(out);
    return 0;
}

/* ---------- Independent Procedural Geometric SDF Fallback ("UniOHOS") ---------- */

static inline float minf(float a, float b) { return a < b ? a : b; }
static inline float maxf(float a, float b) { return a > b ? a : b; }

static float sd_segment(float px, float py, float ax, float ay, float bx, float by, float r)
{
    float vx = bx - ax, vy = by - ay;
    float wx = px - ax, wy = py - ay;
    float len2 = vx * vx + vy * vy;
    float t = (len2 > 1e-6f) ? ((wx * vx + wy * vy) / len2) : 0.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float dx = wx - t * vx;
    float dy = wy - t * vy;
    return sqrtf(dx * dx + dy * dy) - r;
}

static float sd_box(float px, float py, float x0, float y0, float x1, float y1)
{
    float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
    float hx = 0.5f * (x1 - x0), hy = 0.5f * (y1 - y0);
    float qx = fabsf(px - cx) - hx;
    float qy = fabsf(py - cy) - hy;
    float ox = maxf(qx, 0.0f), oy = maxf(qy, 0.0f);
    return sqrtf(ox * ox + oy * oy) + minf(maxf(qx, qy), 0.0f);
}

static float sd_ring_ell(float px, float py, float cx, float cy, float rx, float ry, float hw)
{
    /* Normalized ellipse ring distance approximation, accurate near contour */
    float dx = (px - cx) / rx;
    float dy = (py - cy) / ry;
    float k0 = sqrtf(dx * dx + dy * dy);
    if (k0 < 1e-5f) return minf(rx, ry) - hw;
    float gx = dx / rx, gy = dy / ry;
    float k1 = sqrtf(gx * gx + gy * gy);
    float d = k0 * (k0 - 1.0f) / maxf(k1, 1e-5f);
    return fabsf(d) - hw;
}

static float sd_builtin_glyph(int idx, float x, float y)
{
    const float sw = 54.0f; /* half stroke width in UPM */
    switch (idx) {
    case 0: { /* 'U' */
        float d1 = sd_box(x, y, 78.0f, -382.0f, 186.0f, 70.0f);
        float d2 = sd_box(x, y, 554.0f, -382.0f, 662.0f, 70.0f);
        float d3 = (y >= 70.0f)
            ? sd_ring_ell(x, y, 370.0f, 70.0f, 238.0f, 238.0f, sw)
            : 1e5f;
        return minf(minf(d1, d2), d3);
    }
    case 1: { /* 'n' */
        float d1 = sd_box(x, y, 74.0f, -168.0f, 176.0f, 350.0f);
        float d2 = sd_box(x, y, 420.0f, 30.0f, 522.0f, 350.0f);
        float d3 = (y <= 35.0f)
            ? sd_ring_ell(x, y, 298.0f, 35.0f, 173.0f, 165.0f, 51.0f)
            : 1e5f;
        return minf(minf(d1, d2), d3);
    }
    case 2: { /* 'i' */
        float d1 = sd_box(x, y, 74.0f, -168.0f, 176.0f, 350.0f);
        float d2 = sqrtf((x - 125.0f) * (x - 125.0f) + (y + 320.0f) * (y + 320.0f)) - 64.0f;
        return minf(d1, d2);
    }
    case 3:
    case 5: { /* 'O' */
        return sd_ring_ell(x, y, 384.0f, -16.0f, 282.0f, 324.0f, 56.0f);
    }
    case 4: { /* 'H' */
        float d1 = sd_box(x, y, 84.0f, -382.0f, 192.0f, 350.0f);
        float d2 = sd_box(x, y, 562.0f, -382.0f, 670.0f, 350.0f);
        float d3 = sd_box(x, y, 160.0f, -76.0f, 594.0f, 20.0f);
        return minf(minf(d1, d2), d3);
    }
    case 6: { /* 'S' */
        /* Two clean opposing rounded loops joined by smooth diagonal spine */
        float top = (y <= -10.0f && (x < 460.0f || y < -160.0f))
            ? sd_ring_ell(x, y, 295.0f, -195.0f, 192.0f, 148.0f, 51.0f)
            : 1e5f;
        float bot = (y >= -20.0f && (x > 110.0f || y > 130.0f))
            ? sd_ring_ell(x, y, 292.0f, 152.0f, 204.0f, 158.0f, 51.0f)
            : 1e5f;
        float mid = sd_segment(x, y, 150.0f, -88.0f, 435.0f, 46.0f, 51.0f);
        return minf(minf(top, bot), mid);
    }
    default:
        return 1e5f;
    }
}

int uniohos_wordmark_synth_builtin(uniohos_wordmark_atlas_t *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof(*out));

    static const float advs[UNIOHOS_GLYPH_COUNT] = {
        740.0f, 588.0f, 250.0f, 770.0f, 755.0f, 770.0f, 579.0f
    };

    const uint32_t cell_w = 144u;
    const uint32_t atlas_w = cell_w * UNIOHOS_GLYPH_COUNT; /* 1008 */
    const uint32_t atlas_h = 160u;
    const float spread_upm = 360.0f;
    const float pad_upm    = 320.0f;
    const float y0_upm     = -720.0f;
    const float y1_upm     =  700.0f;

    uint8_t *px = (uint8_t *)malloc((size_t)atlas_w * (size_t)atlas_h);
    if (!px) return -1;

    out->atlas_w    = atlas_w;
    out->atlas_h    = atlas_h;
    out->spread_upm = spread_upm;
    out->track_upm  = 52.0f;
    out->pixels     = px;
    out->from_file  = 0;

    for (int i = 0; i < UNIOHOS_GLYPH_COUNT; ++i) {
        const float gx0 = -pad_upm;
        const float gx1 = advs[i] + pad_upm;
        out->glyphs[i].adv_upm = advs[i];
        out->glyphs[i].x0_upm  = gx0;
        out->glyphs[i].y0_upm  = y0_upm;
        out->glyphs[i].x1_upm  = gx1;
        out->glyphs[i].y1_upm  = y1_upm;
        out->glyphs[i].u0 = ((float)(i * (int)cell_w) + 0.5f) / (float)atlas_w;
        out->glyphs[i].u1 = ((float)((i + 1) * (int)cell_w) - 0.5f) / (float)atlas_w;
        out->glyphs[i].v0 = 0.5f / (float)atlas_h;
        out->glyphs[i].v1 = ((float)atlas_h - 0.5f) / (float)atlas_h;

        for (uint32_t row = 0; row < atlas_h; ++row) {
            float ty = ((float)row + 0.5f) / (float)atlas_h;
            float uy = y0_upm + ty * (y1_upm - y0_upm);
            uint8_t *dst_row = px + (size_t)row * atlas_w + (size_t)i * cell_w;
            for (uint32_t col = 0; col < cell_w; ++col) {
                float tx = ((float)col + 0.5f) / (float)cell_w;
                float ux = gx0 + tx * (gx1 - gx0);
                float sd = sd_builtin_glyph(i, ux, uy); /* <0 inside, >0 outside */
                float norm = 0.5f - sd / (2.0f * spread_upm);
                if (norm < 0.0f) norm = 0.0f;
                if (norm > 1.0f) norm = 1.0f;
                dst_row[col] = (uint8_t)(norm * 255.0f + 0.5f);
            }
        }
    }

    compute_base_x(out);
    return 0;
}

/* SPDX-License-Identifier: Apache-2.0
 * uniohos_wordmark.h - Independent SDF glyph atlas loader & built-in geometric fallback.
 *
 * File format UOSF v1 (little-endian, zero external font binaries in Git):
 *   Header (24 bytes):
 *     char     magic[4]    = {'U','O','S','F'}
 *     uint32_t version     = 1
 *     uint32_t atlas_w
 *     uint32_t atlas_h
 *     float    spread_upm  (signed distance represented by [0..1] -> [-spread..+spread])
 *     float    track_upm   (inter-letter tracking in UPM, e.g. 52.0)
 *   Glyph descriptors (7 * 36 bytes = 252 bytes):
 *     float adv_upm;
 *     float x0_upm, y0_upm, x1_upm, y1_upm;  (glyph cell bounds in UPM, +y DOWN)
 *     float u0, v0, u1, v1;                   (normalized UV in atlas)
 *   Pixel payload (atlas_w * atlas_h bytes):
 *     uint8_t sdf_r8[atlas_w * atlas_h]       (128 = edge, >128 inside, <128 outside)
 */
#ifndef UNIOHOS_WORDMARK_H
#define UNIOHOS_WORDMARK_H

#include <stddef.h>
#include <stdint.h>
#include "uniohos_scene.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float adv_upm;
    float x0_upm;
    float y0_upm;
    float x1_upm;
    float y1_upm;
    float u0;
    float v0;
    float u1;
    float v1;
} uniohos_glyph_desc_t;

typedef struct {
    uint32_t atlas_w;
    uint32_t atlas_h;
    float    spread_upm;
    float    track_upm;
    uniohos_glyph_desc_t glyphs[UNIOHOS_GLYPH_COUNT];
    float    base_x_upm[UNIOHOS_GLYPH_COUNT];
    uint8_t *pixels; /* owned heap buffer, atlas_w * atlas_h */
    int      from_file;
} uniohos_wordmark_atlas_t;

/* Loads external UOSF v1 SDF atlas if path exists and validates cleanly;
 * returns 0 on success, -1 on failure (caller can invoke builtin fallback). */
int uniohos_wordmark_load_file(const char *path, uniohos_wordmark_atlas_t *out);

/* Synthesizes a 100% independent procedural geometric "UniOHOS" SDF atlas in RAM
 * (zero proprietary font data, zero filesystem dependency). Returns 0 on success. */
int uniohos_wordmark_synth_builtin(uniohos_wordmark_atlas_t *out);

void uniohos_wordmark_free(uniohos_wordmark_atlas_t *atlas);

#ifdef __cplusplus
}
#endif

#endif /* UNIOHOS_WORDMARK_H */

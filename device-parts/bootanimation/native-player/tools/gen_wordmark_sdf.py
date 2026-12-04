#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# SPDX-License-Identifier: Apache-2.0
"""Generate a independent UOSF v1 Euclidean Signed Distance Field (SDF) wordmark atlas
from any user-installed TrueType / OpenType font (local build step; zero font data in Git).
"""
from __future__ import annotations

import argparse
import hashlib
import math
import os
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw
from fontTools.pens.recordingPen import RecordingPen
from fontTools.ttLib import TTFont

try:
    from fontTools.varLib.instancer import instantiateVariableFont
except Exception:
    instantiateVariableFont = None

WORD = "UniOHOS"
DEFAULT_FONT_CANDIDATES = [
    "/usr/share/fonts/harmonyos-sans/HarmonyOS_Sans.ttf",
    "/usr/share/fonts/harmonyos-sans/HarmonyOS_Sans_Medium.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
]


def _sample_quad(p0, p1, p2, steps: int = 16):
    pts = []
    for k in range(1, steps + 1):
        t = k / steps
        mt = 1.0 - t
        x = mt * mt * p0[0] + 2.0 * mt * t * p1[0] + t * t * p2[0]
        y = mt * mt * p0[1] + 2.0 * mt * t * p1[1] + t * t * p2[1]
        pts.append((x, y))
    return pts


def _sample_cubic(p0, p1, p2, p3, steps: int = 20):
    pts = []
    for k in range(1, steps + 1):
        t = k / steps
        mt = 1.0 - t
        x = mt**3 * p0[0] + 3 * mt**2 * t * p1[0] + 3 * mt * t**2 * p2[0] + t**3 * p3[0]
        y = mt**3 * p0[1] + 3 * mt**2 * t * p1[1] + 3 * mt * t**2 * p2[1] + t**3 * p3[1]
        pts.append((x, y))
    return pts


def extract_glyph_contours_upm(font: TTFont, ch: str, weight: float = 500.0):
    """Extract normalized 1000-UPM contours with +y DOWN matching SVG studio coordinates."""
    if "fvar" in font and instantiateVariableFont is not None:
        axes = {a.axisTag: a for a in font["fvar"].axes}
        if "wght" in axes:
            a = axes["wght"]
            w = max(a.minValue, min(a.maxValue, weight))
            font = instantiateVariableFont(font, {"wght": w}, inplace=False)

    upm = float(font["head"].unitsPerEm)
    scale = 1000.0 / upm
    cmap = font.getBestCmap()
    gname = cmap[ord(ch)]
    gset = font.getGlyphSet()
    adv_raw, _ = font["hmtx"][gname]
    adv_upm = adv_raw * scale

    pen = RecordingPen()
    gset[gname].draw(pen)

    contours = []
    cur_poly = []
    cur_pt = (0.0, 0.0)
    start_pt = (0.0, 0.0)

    # Vertical baseline alignment matching Studio: SVG y = 350.0 - font_y_upm
    # (cap height ~732 UPM -> top ~ -382, baseline = +350)
    def xf(pt):
        return (pt[0] * scale, 350.0 - pt[1] * scale)

    for op, args in pen.value:
        if op == "moveTo":
            if len(cur_poly) >= 3:
                contours.append(cur_poly)
            cur_pt = xf(args[0])
            start_pt = cur_pt
            cur_poly = [cur_pt]
        elif op == "lineTo":
            cur_pt = xf(args[0])
            cur_poly.append(cur_pt)
        elif op == "qCurveTo":
            pts = [xf(p) for p in args]
            if len(pts) == 1:
                cur_pt = pts[0]
                cur_poly.append(cur_pt)
            else:
                # TrueType implied on-curve midpoints
                for idx in range(len(pts) - 1):
                    ctrl = pts[idx]
                    nxt = pts[idx + 1]
                    if idx < len(pts) - 2:
                        on = ((ctrl[0] + nxt[0]) * 0.5, (ctrl[1] + nxt[1]) * 0.5)
                    else:
                        on = nxt
                    cur_poly.extend(_sample_quad(cur_pt, ctrl, on, steps=18))
                    cur_pt = on
        elif op == "curveTo":
            p1, p2, p3 = xf(args[0]), xf(args[1]), xf(args[2])
            cur_poly.extend(_sample_cubic(cur_pt, p1, p2, p3, steps=20))
            cur_pt = p3
        elif op in ("closePath", "endPath"):
            if len(cur_poly) >= 3:
                contours.append(cur_poly)
            cur_poly = []
            cur_pt = start_pt

    if len(cur_poly) >= 3:
        contours.append(cur_poly)

    return adv_upm, contours


def felzenszwalb_edt_1d(f: np.ndarray) -> np.ndarray:
    """Exact 1D squared Euclidean distance transform (Felzenszwalb & Huttenlocher, O(n))."""
    n = f.shape[0]
    v = np.zeros(n, dtype=np.int32)
    z = np.empty(n + 1, dtype=np.float64)
    k = 0
    v[0] = 0
    z[0] = -1e18
    z[1] = 1e18
    for q in range(1, n):
        fq = f[q]
        while True:
            vk = v[k]
            s = ((fq + q * q) - (f[vk] + vk * vk)) / (2.0 * (q - vk))
            if s <= z[k]:
                k -= 1
            else:
                break
        k += 1
        v[k] = q
        z[k] = s
        z[k + 1] = 1e18
    out = np.empty(n, dtype=np.float64)
    k = 0
    for q in range(n):
        while z[k + 1] < q:
            k += 1
        d = q - v[k]
        out[q] = d * d + f[v[k]]
    return out


def exact_edt_2d(mask_bool: np.ndarray) -> np.ndarray:
    """Exact 2D Euclidean distance to nearest False pixel (0 outside, >0 inside)."""
    try:
        from scipy.ndimage import distance_transform_edt
        return distance_transform_edt(mask_bool)
    except Exception:
        pass
    h, w = mask_bool.shape
    inf = 1e12
    grid = np.where(mask_bool, inf, 0.0)
    tmp = np.empty_like(grid)
    for y in range(h):
        tmp[y, :] = felzenszwalb_edt_1d(grid[y, :])
    out = np.empty_like(grid)
    for x in range(w):
        out[:, x] = felzenszwalb_edt_1d(tmp[:, x])
    return np.sqrt(np.maximum(out, 0.0))


def rasterize_evenodd_mask(contours, x0, y0, x1, y1, w_px, h_px) -> np.ndarray:
    """Exact even-odd winding rasterizer (handles O/i inner holes cleanly)."""
    # Use PIL XOR per contour at supersampled resolution -> exact even-odd fill!
    acc = np.zeros((h_px, w_px), dtype=np.uint8)
    sx = w_px / (x1 - x0)
    sy = h_px / (y1 - y0)
    for poly in contours:
        img = Image.new("L", (w_px, h_px), 0)
        draw = ImageDraw.Draw(img)
        pts = [((p[0] - x0) * sx, (p[1] - y0) * sy) for p in poly]
        draw.polygon(pts, fill=255)
        acc ^= (np.asarray(img, dtype=np.uint8) > 127).astype(np.uint8)
    return acc.astype(bool)


def generate_sdf_atlas(font_path: Path, out_path: Path, weight: float = 500.0) -> dict:
    font = TTFont(str(font_path))

    cell_w = 144
    atlas_h = 160
    atlas_w = cell_w * len(WORD)  # 1008
    ss = 4  # 4x supersampling for sub-UPM exact contour distance!
    spread_upm = 360.0
    pad_upm = 320.0
    y0_upm = -720.0
    y1_upm = 700.0
    track_upm = 52.0

    atlas = np.zeros((atlas_h, atlas_w), dtype=np.uint8)
    glyph_descs = []

    for i, ch in enumerate(WORD):
        adv_upm, contours = extract_glyph_contours_upm(font, ch, weight=weight)
        gx0 = -pad_upm
        gx1 = adv_upm + pad_upm
        # High-res binary inside mask
        hi_w = cell_w * ss
        hi_h = atlas_h * ss
        inside = rasterize_evenodd_mask(contours, gx0, y0_upm, gx1, y1_upm, hi_w, hi_h)

        # Compute exact signed distance in UPM (note: pixel aspect ratio!)
        upm_per_px_x = (gx1 - gx0) / hi_w
        upm_per_px_y = (y1_upm - y0_upm) / hi_h
        # Resample to isotropic grid for exact Euclidean UPM metric before EDT
        iso_step = min(upm_per_px_x, upm_per_px_y)
        iso_w = max(64, int(round((gx1 - gx0) / iso_step)))
        iso_h = max(64, int(round((y1_upm - y0_upm) / iso_step)))
        inside_iso = rasterize_evenodd_mask(contours, gx0, y0_upm, gx1, y1_upm, iso_w, iso_h)

        dist_in = exact_edt_2d(inside_iso)
        dist_out = exact_edt_2d(~inside_iso)
        # Signed distance: negative inside, positive outside (shift 0.5px boundary midpoint)
        sd_iso_upm = np.where(inside_iso, -(dist_in - 0.5), (dist_out - 0.5)) * iso_step

        # Bilinear sample into (atlas_h, cell_w) cell centers
        ys = ((np.arange(atlas_h) + 0.5) / atlas_h) * iso_h - 0.5
        xs = ((np.arange(cell_w) + 0.5) / cell_w) * iso_w - 0.5
        ys_c = np.clip(ys, 0, iso_h - 1.001)
        xs_c = np.clip(xs, 0, iso_w - 1.001)
        y0i = np.floor(ys_c).astype(np.int32)
        x0i = np.floor(xs_c).astype(np.int32)
        fy = (ys_c - y0i)[:, None]
        fx = (xs_c - x0i)[None, :]
        sd_cell = (
            sd_iso_upm[y0i[:, None], x0i[None, :]] * (1 - fy) * (1 - fx)
            + sd_iso_upm[y0i[:, None], x0i[None, :] + 1] * (1 - fy) * fx
            + sd_iso_upm[y0i[:, None] + 1, x0i[None, :]] * fy * (1 - fx)
            + sd_iso_upm[y0i[:, None] + 1, x0i[None, :] + 1] * fy * fx
        )

        norm = np.clip(0.5 - sd_cell / (2.0 * spread_upm), 0.0, 1.0)
        atlas[:, i * cell_w:(i + 1) * cell_w] = np.round(norm * 255.0).astype(np.uint8)

        u0 = (i * cell_w + 0.5) / atlas_w
        u1 = ((i + 1) * cell_w - 0.5) / atlas_w
        v0 = 0.5 / atlas_h
        v1 = (atlas_h - 0.5) / atlas_h
        glyph_descs.append((adv_upm, gx0, y0_upm, gx1, y1_upm, u0, v0, u1, v1))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    with out_path.open("wb") as f:
        f.write(struct.pack("<4sIIIff", b"UOSF", 1, atlas_w, atlas_h, spread_upm, track_upm))
        for gd in glyph_descs:
            f.write(struct.pack("<9f", *gd))
        f.write(atlas.tobytes())

    raw = out_path.read_bytes()
    return {
        "out_path": str(out_path),
        "font": str(font_path),
        "bytes": len(raw),
        "sha256": hashlib.sha256(raw).hexdigest(),
        "atlas_w": atlas_w,
        "atlas_h": atlas_h,
        "advances_upm": [round(g[0], 2) for g in glyph_descs],
    }


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate UOSF v1 SDF wordmark atlas from a local font")
    ap.add_argument("--font", default="", help="Path to local TTF/OTF font")
    ap.add_argument("--weight", type=float, default=500.0, help="Variable font wght axis (default 500)")
    ap.add_argument("--out", required=True, help="Output .sdf file path")
    args = ap.parse_args()

    font_path = Path(args.font) if args.font else None
    if not font_path or not font_path.is_file():
        for cand in DEFAULT_FONT_CANDIDATES:
            if Path(cand).is_file():
                font_path = Path(cand)
                break
    if not font_path or not font_path.is_file():
        print("ERROR: no local font found; pass --font /path/to/font.ttf", file=sys.stderr)
        return 1

    info = generate_sdf_atlas(font_path, Path(args.out), weight=args.weight)
    print(f"UOSF_SDF_OK bytes={info['bytes']} sha256={info['sha256']} adv={info['advances_upm']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

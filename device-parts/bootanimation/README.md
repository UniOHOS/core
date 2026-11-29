**English** | [简体中文](README.zh-CN.md)

# UniOHOS Native 120Hz OLED Bootanimation (`uniohos-bootanim`)

Resolution-independent open-source OpenGL ES 3.0 real-time SDF shader bootanimation engineered for high-refresh-rate OLED OpenHarmony devices (`1440x3200 @ 120Hz`, `1080x2400 @ 120Hz`, tablets, foldables, and desktop monitors with zero aspect distortion).

## Layout

| Path | Role |
| :--- | :--- |
| `native-player/` | Pure C11 (`DT_NEEDED = [libc.so]` only) OpenGL ES 3.0 native bootanimation daemon (`~48 KiB` stripped ARM64 binary), deterministic choreography solver, UOSF v1 SDF wordmark loader + built-in geometric procedural SDF fallback, `gen_wordmark_sdf.py`, and host real-GPU verification test. |
| `web-studio/` | Offline-capable WebGL2 interactive parameter studio (`uniohos-bootanim-studio.html`, zero external CDN, zero bundled proprietary fonts) for real-time shader tuning in any modern browser. |

## Typography & Font Compliance Boundary

Zero font binaries (`.ttf`/`.otf`) or pre-extracted proprietary glyph paths are stored in Git.
- Without an external `uniohos_wordmark.sdf` file, `uniohos-bootanim` automatically synthesizes a procedural geometric `UniOHOS` SDF atlas in RAM at startup (`< 2 ms`).
- To use any font already installed locally on your build machine (for example `Inter`, `DejaVu Sans`, or a locally installed system sans-serif), generate a local `UOSF` v1 SDF atlas (`~158 KiB`) on your own workstation:

```bash
python3 native-player/tools/gen_wordmark_sdf.py --font /path/to/local-font.ttf --weight 500 --out uniohos_wordmark.sdf
```

## Quick Host Build & Self-Test

```bash
make -C native-player test-cpu
# With host EGL + GLES3 libraries installed:
make -C native-player test-gpu
```

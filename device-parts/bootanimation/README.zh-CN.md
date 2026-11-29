[English](README.md) | **简体中文**

# UniOHOS 原生 120Hz OLED 实时着色器开机动画（`uniohos-bootanim`）

全分辨率自适应的开源 OpenGL ES 3.0 实时 SDF 着色器开机动画，支持高刷 OLED 屏（如 `1440x3200 @ 120Hz`、`1080x2400 @ 120Hz`、平板及折叠屏，无拉伸变形，替代高体积 JPEG 序列帧与 60fps 帧率上限）。

## 目录结构

| 目录 | 职责说明 |
| :--- | :--- |
| `native-player/` | 纯 C11（仅依赖 `libc.so`）原生 GLES 3.0 实时着色器播放器（ARM64 裁剪后仅约 `48 KiB`）、确定性动画求解器、UOSF v1 字标 SDF 加载器与内置纯几何 SDF 兜底引擎、`gen_wordmark_sdf.py` 本地字标生成脚本及宿主机真 GPU 离屏自测程序。 |
| `web-studio/` | 100% 离线可运行的 WebGL2 实时参数预览工坊（`uniohos-bootanim-studio.html`，零外部 CDN、零内置商业字体轮廓）。 |

## 字体与开源合规边界

本仓库**绝不提交**任何 `.ttf`/`.otf` 字体文件或商业字体预提取轮廓路径：
- 未提供外部 `uniohos_wordmark.sdf` 文件时，播放器会在启动时于内存内 `< 2 ms` 自动合成纯几何 `UniOHOS` SDF 字标；
- 开发者可使用本机已安装的任意字体，在本地通过如下命令生成约 `158 KiB` 的无锯齿矢量 SDF 图集供真机加载：

```bash
python3 native-player/tools/gen_wordmark_sdf.py --font /path/to/local-font.ttf --weight 500 --out uniohos_wordmark.sdf
```

## 宿主机快速编译自测

```bash
make -C native-player test-cpu
# 若宿主机具备 EGL + GLES3 驱动环境：
make -C native-player test-gpu
```

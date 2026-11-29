**English** | [简体中文](README.zh-CN.md)

# UniOHOS/core

**Core Runtime Framework, `TPIDR_EL0` Hybris GPU Bridge, Bionic Sidecar, `AnCo` Container Engine & System Components**

> **Early Development & Compliance Sanitization Notice**
>
> UniOHOS is currently under **active early development**. Documentation, interfaces, and repository layouts may undergo major breaking changes and are **not yet considered stable**; please understand the risks before testing or relying on any component.
>
> For open-source license, trademark, and compliance reasons, parts of the code, configurations, and paths in these public repositories have been **sanitized, parameterized, or omitted**, and no proprietary firmware or non-public workarounds are included. Developers building on their own hardware will need to review the source and locally configure, revise, or supplement relevant sections to use them properly. Developers and device porters are warmly welcome to join via Issues, Discussions, and Pull Requests to improve the ecosystem together.

> **Legal & Trademark Notice**
>
> **UniOHOS** is an independent, non-profit open-source community dedicated to OpenHarmony ecosystem porting and multi-platform hardware adaptation.
> 1. **Non-Affiliation**: UniOHOS is **NOT** affiliated with, endorsed by, sponsored by, or authorized by Huawei Technologies Co., Ltd., the OpenAtom Foundation, Xiaomi Corporation, Qualcomm Incorporated, MediaTek Inc., Arm Limited, or any device manufacturer. Product and technology names such as `OpenHarmony`, `HarmonyOS`, `Xiaomi`, `HyperOS`, `XRING`, `Snapdragon`, `Dimensity`, and `Arm` are trademarks of their respective owners and are referenced strictly under **Nominative Fair Use** to describe hardware compatibility and interface specifications.
> 2. **Zero Proprietary Binary Hosting**: UniOHOS and UniOHOS-Devices Git repositories host **ONLY** original open-source source code, build recipes, and documentation. **Zero bytes** of proprietary system images, closed-source shared libraries, closed-source kernel modules, trusted applications, proprietary firmware, or commercial packages are stored, hosted, or redistributed.

---

## Five Core Subsystems

Maintaining these five tightly coupled runtime subsystems in one `Apache-2.0` repository keeps IPC wire protocols and system interfaces synchronized atomically:

| Directory | Role |
| :--- | :--- |
| [`early-bringup/`](early-bringup/) | Modular Stage-0/Stage-1 PID1 router (`stage1-init`), `misc+0x1000` persistent early log, and ConfigFS `USB ACM` / `hdc` controller guard (`usb-udc-guard`). |
| [`sidecar-runtime/`](sidecar-runtime/) | Isolated Android Bionic mount/linker namespace launcher, critical partition `ro,norecovery` mount guard, shared property arena, and typed IPC protocol headers (SoC-specific audio/DSP bridges reside in `UniOHOS-Devices/*-bsp`). |
| [`hybris-bridge/`](hybris-bridge/) | ARM64 static `bti c` `TPIDR_EL0` dual-TLS zero-copy GPU trampoline pools (`.data.rel.ro`, zero `TEXTREL`), Musl<->Bionic ABI shim, WSI bridge, and automatic Mesa `PanVK`/`Turnip` fallback router. |
| [`anco-engine/`](anco-engine/) | `AnCo` container runtime (`anco-runtime`): `XComponent` viewport composition, `FUSE_PASSTHROUGH` storage, `cgroup.freeze` standby suspension, and audio/camera/IME/APK bridge daemons. |
| [`device-parts/`](device-parts/) | Zero-launcher-icon Settings hardware control extension (`control-center` driven by per-device `capabilities.json` + standalone `hap-signer`), DRM dumb-FB touch `recovery-updater` & `fastbootd`, and native 120Hz GLES3 real-time SDF shader [`bootanimation/`](device-parts/bootanimation/). |

---

## `v0.1.0` Validation Scope & Cross-Device Portability Status

`UniOHOS/core` is structured around cross-platform runtime boundaries, and **`v0.1.0` has so far been hardware-tested only on Xiaomi 15S Pro (`dijun` / Xiaomi `XRING O1`)**:

- **Designed to be cross-device reusable (estimated portable; untested on other devices)**: `device-parts/bootanimation/`, `hap-signer/`, the ARM64 `TPIDR_EL0` trampoline/Bionic loader core in `hybris-bridge/`, the namespace/IPC skeleton in `sidecar-runtime/`, and the `AnCo` viewport/host bridge framework. Because only Xiaomi 15S Pro is currently available for live hardware testing, compatibility on other SoCs and devices is **estimated rather than hardware-verified** — real-device testing reports and pull requests from developers with other hardware are warmly welcome.
- **Currently carrying `XRING O1` / `dijun` reference defaults**: Several files still retain `dijun_*` symbol/file prefixes or reference hardware paths (such as the default UDC controller name in `usb-udc-guard`, Arm Mali/G925 paths in `hybris-bridge`, `smart_chg` sysfs paths in `control-center`, and default `1440x3200` DRM geometry in `recovery-updater`; board-specific `AnCo` `.prop` files and OEM MITEE DRM backends have already been moved to `UniOHOS-Devices/xiaomi-xring-o1-bsp`). These reference defaults are kept intact in `v0.1.0` to maintain parity with live-tested builds and will be progressively parameterized via community PRs as additional devices are tested.

---

## Build, Verification & Silicon BSP Integration

- **Architecture & Porting Docs**: See [`UniOHOS/docs`](https://github.com/UniOHOS/docs) (`https://uniohos.github.io/docs/`).
- **Reference Silicon Integration**: See [`UniOHOS-Devices/xiaomi-xring-o1-bsp`](https://github.com/UniOHOS-Devices/xiaomi-xring-o1-bsp) and [`UniOHOS/devices`](https://github.com/UniOHOS/devices).
- **Host Verification & Hygiene Gate**:

```bash
python3 scripts/check_hygiene.py
make -C device-parts/bootanimation/native-player test-cpu
```

## License

Licensed under the [Apache License, Version 2.0](LICENSE). See [`CREDITS.md`](CREDITS.md) for upstream attributions.

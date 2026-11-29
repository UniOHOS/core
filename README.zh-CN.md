[English](README.md) | **简体中文**

# UniOHOS/core

**UniOHOS 核心运行态框架、`TPIDR_EL0` 双 TLS GPU 跳板、Sidecar 隔离加载器、`AnCo` 容器引擎与系统配套组件**

> **开发阶段、合规脱敏说明与共建邀请**
>
> 当前项目仍处于**早期积极完善阶段**，相关文档、接口与仓库结构后续可能会发生重大变更，暂不具备生产稳定性，使用前请充分知悉相关风险。
>
> 同时，出于开源许可证、第三方商标与合规性考虑，公开仓库中的部分代码、配置与路径已作**脱敏、参数化或裁剪处理**，不包含任何闭源固件或不适合公开托管的内容；开发者在自有设备上构建或适配时，需结合自身环境阅读相关代码并自行修订、配置或补充后方可正常使用。十分欢迎各位开发者通过 Issue、Discussions 与 Pull Request 积极加入 UniOHOS，一起完善各模块与更多机型支持。

> **法律与商标非官方免责声明**
>
> **UniOHOS** 是面向鸿蒙生态移植开发与多硬件平台适配的独立非营利开源技术社区。
> 1. **非官方声明**：本社区与华为技术有限公司（Huawei）、开放原子开源基金会（OpenAtom Foundation）、小米科技有限责任公司（Xiaomi）、高通（Qualcomm）、联发科（MediaTek）、Arm Limited 或任何终端制造商**均无隶属、合作、授权或官方背书关系**。文档中提及的 `OpenHarmony`、`HarmonyOS`、`鸿蒙`、`Xiaomi`、`HyperOS`、`XRING`、`玄戒`、`Snapdragon`、`Dimensity` 等名称均为各自权利人的商标，此处仅依据商标法「指示性合理使用（Nominative Fair Use）」原则客观描述兼容硬件与接口规格。
> 2. **零专有二进制托管原则**：`UniOHOS` 与 `UniOHOS-Devices` 旗下所有 Git 源码仓库仅存放原创开源代码、构建配方与文档；**绝不存储、托管或再分发任何提取自商业零售设备的专有系统镜像、闭源动态库、闭源内核模块、可信应用、闭源固件或商业应用包**。

---

## 五大核心子目录

将以下五个强耦合的核心运行态子系统聚合在同一 `Apache-2.0` 仓库中，便于 IPC 协议与核心接口原子演进：

| 子目录 | 核心职责 |
| :--- | :--- |
| [`early-bringup/`](early-bringup/) | 模块化第一阶段 PID1 路由（`stage1-init`）、`misc+0x1000` 早期持久化日志与 ConfigFS `USB ACM` / `hdc` 控制器守卫（`usb-udc-guard`）。 |
| [`sidecar-runtime/`](sidecar-runtime/) | 最小化 Android Bionic 隔离命名空间加载器、关键基带与校准分区 `ro,norecovery` 只读挂载守卫、共享属性区与通用 IPC 协议头（芯片专属音频/DSP 桥位于对应芯片 BSP 仓）。 |
| [`hybris-bridge/`](hybris-bridge/) | ARM64 静态 `bti c` `TPIDR_EL0` 双 TLS 进程内零拷贝 GPU 跳板（`.data.rel.ro`，零 `TEXTREL`）、Musl<->Bionic ABI 垫片、WSI 桥接与开源 Mesa `PanVK`/`Turnip` 自动回退路由器。 |
| [`anco-engine/`](anco-engine/) | `AnCo` 容器运行态引擎（`anco-runtime`）：`XComponent` 视口合成、`FUSE_PASSTHROUGH` 零拷贝存储、`cgroup.freeze` 熄屏冻结，以及音频/相机/输入法/应用安装桥接服务。 |
| [`device-parts/`](device-parts/) | 零桌面图标系统设置硬件控制插件（按 `capabilities.json` 动态渲染、内置独立 `hap-signer`）、DRM 触屏 Recovery / `fastbootd` 升级套件，以及原生 120Hz GLES3 实时 SDF 着色器开机动画 [`bootanimation/`](device-parts/bootanimation/)。 |

---

## 关于 `v0.1.0` 实测范围与通用化现状说明

`UniOHOS/core` 按跨平台运行态边界组织架构，但 **`v0.1.0` 目前仅在 Xiaomi 15S Pro（`dijun` / 小米玄戒 `XRING O1`）一台真机上完成过实测**，各模块当前状态如实说明如下：

- **按跨设备通用设计的模块（预估可用，尚未在其他机型实测）**：`device-parts/bootanimation/`（自适应分辨率 GLES3 开机动画）、`hap-signer/`、`hybris-bridge/` 的 ARM64 `TPIDR_EL0` 跳板与 Bionic 加载核心、`sidecar-runtime/` 命名空间与 IPC 骨架，以及 `AnCo` 视口与宿主机桥接框架。受限于目前只有 Xiaomi 15S Pro 真机条件，这些模块在其他芯片或机型上仅属于**设计预估可用**，尚待实机验证，非常欢迎持有其他设备的开发者实测反馈并提交 PR 共同完善；
- **当前仍带 `XRING O1` / `dijun` 默认参考路径的模块（移植新平台需参数化或替换后端）**：部分源码仍沿用 `dijun_*` 文件/符号前缀，且少量默认硬件节点（如 `usb-udc-guard` 中的默认 UDC 名称、`hybris-bridge` 的 Arm Mali/G925 路径、`control-center` 的 `smart_chg` 充电节点与 `recovery-updater` 的默认 `1440x3200` 坐标）目前指向玄戒 O1 参考平台（强绑定小米的 `AnCo` 容器 `.prop` 与 MITEE DRM 后端已拆分至 `UniOHOS-Devices/xiaomi-xring-o1-bsp`）。其余默认值在 `v0.1.0` 暂保留以保证与实测基线一致，后续随多机型实测与社区 PR 逐步收敛为配置化接口与 `uniohos_*` 命名。

---

## 构建校验与芯片适配对接

- **架构白皮书与设备移植指南**：详见 [`UniOHOS/docs`](https://github.com/UniOHOS/docs)（`https://uniohos.github.io/docs/`）。
- **参考芯片对接示范**：详见 [`UniOHOS-Devices/xiaomi-xring-o1-bsp`](https://github.com/UniOHOS-Devices/xiaomi-xring-o1-bsp) 与 [`UniOHOS/devices`](https://github.com/UniOHOS/devices)。
- **本地门禁与自检**：

```bash
python3 scripts/check_hygiene.py
make -C device-parts/bootanimation/native-player test-cpu
```

## 开源许可证

采用 [Apache License, Version 2.0](LICENSE) 开源发布，上游致谢见 [`CREDITS.zh-CN.md`](CREDITS.zh-CN.md)。

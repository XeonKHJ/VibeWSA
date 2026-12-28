# Windows 上的 AOSP 子系统（VibeWSA）

在 Windows 11 x64 **Hyper-V WHP（`WinHvPlatform.dll`）+ `crosvm` + `virtio-gpu / gfxstream`** 上运行自编 AOSP 17（`android-17.0.0_r2`），通过**跨进程 GPU 零拷贝（Win32 共享纹理 NT Handle + 时间线 Fence）**将 Android 应用独立呈现到原生 **WinUI 3 `SwapChainPanel`** 窗口。Windows 管理窗口、键鼠和用户态网络（`slirp`）；Android 保留应用运行时、权限模型和窗口内部布局，全程**无需管理员权限（Medium Integrity）**且**零 H.264 编解码**。

**当前状态：WHP 零拷贝 PoC 1–4 已全部通过（2026-12-29），正在按修订后的 WHP A–E1 计划推进迁移与全量回归。**
- 历史 Hyper-V Gen 2（软编 H.264 + 硬解）基线已完成 A1–D1 全部验收，里程碑冻结于 Git 标签 `milestone/hyperv-gen2-d1-pass`（`a6848e2`），因 GPU-P 跨 VM 共享表面缺少公开宿主导入 ABI，架构已升级至 WHP + `crosvm` + `gfxstream` 真零拷贝路线。
- WHP PoC 1–4 已在真实 Windows 11 x64 + Intel Arc 140V 上以**普通用户（Medium Integrity）**验证：Android 17 启动（暖启动 12.5–16.1 s）、SELinux `Enforcing`、真实硬件 Vulkan 1.4 / ANGLE GLES 3.2（零 SwiftShader）、跨进程零拷贝 WinUI 3 `SwapChainPanel`（60 Hz 达 60.09 fps / P50 0.36 ms，120 Hz 达 **118.51 fps / P50 0.33 ms / P95 0.46 ms**，零 H.264、零 CPU 像素拷贝、零 TDR）、`libslirp` NAT 出网（HTTP 200/301）以及非管理员 `AF_VSOCK` / `virtio-console` Named Pipe 本地控制通道。

| 文档 | 用途 |
|---|---|
| [AGENTS.md](AGENTS.md) | 人和编码代理的工作入口、范围与完成规则 |
| [复现手册](docs/reproduce.md) | 从空机器复现当前进度的命令顺序、日常启动、迭代与故障处理 |
| [架构](docs/architecture.md) | WHP / `crosvm` / `gfxstream` 零拷贝组件边界、窗口契约与技术决策 |
| [宿主桥协议](docs/protocol.md) | 宿主与来宾代理之间的控制协议帧格式、消息、限制和错误码 |
| [宿主工具](host/README.md) | `Wsa.Host.Bridge`、`wsa-hostctl` 与 WinUI 3 零拷贝窗口宿主 |
| [实施计划](docs/implementation.md) | 修订后的 WHP 零拷贝 A–E1 任务队列（含历史 Gen 2 基线索引） |
| [验收手册](docs/verification.md) | WHP A3–E1 验收步骤、判定标准和证据清单 |
| [交接记录](docs/status.md) | 现状、PoC 1–4 实测证据与下一项任务 |

首版完成目标（E1）：以普通用户权限在一台 WHP 虚拟机中同时运行多个硬件加速 Android 17 应用窗口，跨进程 GPU 零拷贝呈现至独立 WinUI 3 `SwapChainPanel`，支持 60/120 Hz 高刷与 3D 负载稳定运行、原生 resize/全屏/横竖布局与输入隔离、无 ADB `user` 发行更新与加密 userdata 持久化。

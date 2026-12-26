# Windows 上的 AOSP 子系统

在 Hyper-V Gen 2 VM 中运行自编 AOSP，让 Android 应用以独立 Windows 窗口运行。Windows 管理窗口、键鼠和网络接入；Android 保留应用运行时、权限模型和窗口内部布局。

**当前状态：A1、A2、B1、B2、C1、C2 通过；C3 实现已完成，等待真实 Hyper-V 冷启动验收。** 自编 AOSP `android-17.0.0_r2` 已在 Hyper-V Gen 2 上启动；Windows 可通过 Hyper-V Socket 安装、启动和关闭应用，并在 WinUI 3 独立窗口中硬件解码该应用的虚拟显示器画面，鼠标与键盘按 `displayId`/UID 隔离。C3 增加第二个 HWND、真实 resize/DPI、presenter 生命周期、输入隔离和独立视频流重启。

| 文档 | 用途 |
|---|---|
| [AGENTS.md](AGENTS.md) | 人和编码代理的工作入口、范围与完成规则 |
| [复现手册](docs/reproduce.md) | 从空机器复现当前进度的命令顺序、日常启动、迭代与故障处理 |
| [架构](docs/architecture.md) | 组件边界、窗口契约和技术决策 |
| [宿主桥协议](docs/protocol.md) | 宿主与来宾代理之间 Hyper-V Socket 的帧格式、消息、限制和错误码 |
| [宿主工具](host/README.md) | `Wsa.Host.Bridge`、`wsa-hostctl` 与 WinUI 3 C2 窗口的构建和用法 |
| [实施计划](docs/implementation.md) | 从构建基线到 Hyper-V 和多窗口的任务队列 |
| [验收手册](docs/verification.md) | 验收步骤、判定标准和证据清单 |
| [交接记录](docs/status.md) | 现状、下一项任务和已知阻塞 |

首个产品里程碑：一台 Hyper-V VM 同时运行两个 APK 窗口。每个窗口能独立调整大小、全屏和切换横竖布局，键鼠不串窗，应用数据在 VM 重启后保留。

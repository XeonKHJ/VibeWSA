# Windows 上的 AOSP 子系统

在 Hyper-V Gen 2 VM 中运行自编 AOSP，让 Android 应用以独立 Windows 窗口运行。Windows 管理窗口、键鼠和网络接入；Android 保留应用运行时、权限模型和窗口内部布局。

**当前状态：A1、A2、B1、B2 通过。** 自编 AOSP `android-17.0.0_r2` 已在 Hyper-V Gen 2 上启动，并通过 SELinux、APK 网络、x86_64 JNI、WebView 和重启后数据持久化验收。下一项是 C1：建立不依赖 ADB 的 Hyper-V Socket 控制通道。

| 文档 | 用途 |
|---|---|
| [AGENTS.md](AGENTS.md) | 人和编码代理的工作入口、范围与完成规则 |
| [复现手册](docs/reproduce.md) | 从空机器复现当前进度的命令顺序、日常启动、迭代与故障处理 |
| [架构](docs/architecture.md) | 组件边界、窗口契约和技术决策 |
| [实施计划](docs/implementation.md) | 从构建基线到 Hyper-V 和多窗口的任务队列 |
| [验收手册](docs/verification.md) | 验收步骤、判定标准和证据清单 |
| [交接记录](docs/status.md) | 现状、下一项任务和已知阻塞 |

首个产品里程碑：一台 Hyper-V VM 同时运行两个 APK 窗口。每个窗口能独立调整大小、全屏和切换横竖布局，键鼠不串窗，应用数据在 VM 重启后保留。

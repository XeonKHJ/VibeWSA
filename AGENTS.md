# 项目操作指南

## 开工顺序

1. 先读 [交接记录](docs/status.md)，再从 [实施计划](docs/implementation.md) 选第一个依赖已满足、尚未完成的任务。新环境先按 [复现手册](docs/reproduce.md) 搭建到当前进度。
2. 读该任务涉及的 [架构](docs/architecture.md) 和 [验收手册](docs/verification.md)。默认一次只实现一项任务；先建立可运行基线，再裁剪或优化。
3. 实现后按任务的验收项跑最小可用检查。把实际命令、环境、结果和证据位置写入交接记录；更新任务状态和下一步。缺环境就记为阻塞，不得标成通过。

## 项目约束

- 宿主为启用完整 Hyper-V 的 Windows 11 x64；来宾为自编 `x86_64` AOSP。优先在 WSL 2 的 Linux 文件系统中同步和编译 AOSP；Windows 与 WSL 即使在同一台机器上，也要分别标注命令和结果的执行环境。Cuttlefish 另需可用的 `/dev/kvm`，见 [复现手册](docs/reproduce.md#0-宿主前提)。
- 访问 Google 等受限外网时，可使用 Windows 侧代理 `localhost:1080`。从 WSL 使用前先确认代理的协议以及宿主端点是否可达；不要把机器专用的代理设置写入构建脚本。
- 初始源码标签为 `android-17.0.0_r2`，开发用 `userdebug`。Cuttlefish 是 Linux/KVM 上的对照环境；最终产物必须在 Hyper-V Gen 2 上验证。
- AOSP 构建若出现内存不足或 OOM，先保留日志和测量，再按 `.wslconfig` 调高 WSL 2 内存并重启 WSL；记录调整前后的 Windows 与 WSL 资源配置，不把机器专用数值写进构建脚本。
- 保留 APK 依赖的 Framework、ART、Binder、图形合成、输入与权限模型。优先从产品配置裁剪硬件能力和预装应用，不从 Framework 删除服务来缩短启动路径。
- AOSP 构建图过大时，用 `tools/prune-aosp-for-runtime.sh` 添加可逆的 `.find-ignore`，先排除 CTS、平台测试、测试目录和汽车专用配置；当前已验证的 A2/B2 构建都包含这一步。不得删除 Framework、ART、Binder、图形或输入源码来压缩构建；`--unprune` 必须可还原。
- 对 AOSP 树的改动只能通过 `aosp-overlays/` 或 `tools/apply-aosp-runtime-patches.sh` 进行，不在 AOSP 树中手工修改；`tools/verify-aosp-tree.sh` 必须通过。
- Windows 管理窗口与宿主设备，Android 管理 task、应用布局和生命周期。缩放像素不是通过 resize 验收；窗口间不得串输入。
- 宿主与来宾之间的控制只走 [宿主桥协议](docs/protocol.md)；改协议时，来宾代理、宿主库与协议文档在同一提交中修改，并重跑 C1 验收。发行验收不得依赖开放的 ADB。
- 不扩大首版范围到 ARM 转译、GMS、GPU-P、蓝牙代理或完整手机硬件。涉及应用兼容性或宿主权限的设计变更先记录原因和影响。
- 不提交 AOSP 整棵源码树、VHDX、APK、构建缓存、签名私钥或带用户数据的日志。不为开发便利关闭宿主安全功能或全局关闭来宾 SELinux；开发镜像和发行镜像分开。

## 完成标准

只有对应目标平台上的验收项通过，且记录足以让下一位执行者复现，才把任务标为完成。实现了但尚未验收的任务保留未完成状态。Hyper-V 启动不能用 Cuttlefish 结果代替，独立窗口不能用整屏预览代替。新增或改变构建、打包、部署、验收步骤时，在同一提交中更新 [复现手册](docs/reproduce.md)。

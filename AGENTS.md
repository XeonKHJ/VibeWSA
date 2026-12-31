# 项目操作指南

## 开工顺序

1. **启动新 Goal 前先确认 Review 模型**：每次启动一个新的 Goal 或多步任务时，若用户尚未指定本次任务的独立 Review AI 模型，必须先请用户明确指定一个 Review 模型，再进入实现（文档与脚本中**严禁写死**任何具体的 Review 模型名称）。
2. 先读 [交接记录](docs/status.md)，再从 [实施计划](docs/implementation.md) 选第一个依赖已满足、尚未完成的任务。新环境先按 [复现手册](docs/reproduce.md) 搭建到当前进度。
3. 读该任务涉及的 [架构](docs/architecture.md) 和 [验收手册](docs/verification.md)。默认一次只实现一项任务；先建立可运行基线，再裁剪或优化。
4. 实现后按任务的验收项跑最小可用检查，再交由**用户本次指定的独立 Review 模型**完成代码与**模拟真实人类操作**的独立审查与修复闭环（见下方“独立 Review 闭环门控”）。通过后再把实际命令、环境、结果、Review 结论和证据位置写入交接记录；更新任务状态和下一步。缺环境就记为阻塞，不得标成通过。

## 项目约束

- 宿主为启用 Windows Hypervisor Platform（`HypervisorPlatform` / `WinHvPlatform.dll`）的 Windows 11 x64；来宾为自编 `x86_64` AOSP。优先在 WSL 2 的 Linux 文件系统中同步和编译 AOSP；Windows 侧 `crosvm.exe`、`gfxstream_backend.dll` 与 WinUI 3 宿主在 Windows 原生环境构建与运行。Windows 与 WSL 即使在同一台机器上，也要分别标注命令和结果的执行环境。Cuttlefish 另需可用的 `/dev/kvm`，见 [复现手册](docs/reproduce.md#0-宿主前提)。
- 访问 Google 等受限外网时，可使用 Windows 侧代理 `localhost:1080`。从 WSL 使用前先确认代理的协议以及宿主端点是否可达；不要把机器专用的代理设置写入构建脚本。
- 初始源码标签为 `android-17.0.0_r2`，开发用 `userdebug`，发行用 `user`。Cuttlefish 是 Linux/KVM 上的对照环境；最终产物必须在 **Windows 11 x64 Hyper-V WHP（`crosvm --hypervisor whpx` + `virtio-gpu / gfxstream`）** 上以**普通用户（Medium Integrity，无需管理员权限）**验证。历史 Hyper-V Gen 2 D1 里程碑保留在 Git 标签 `milestone/hyperv-gen2-d1-pass` 作为性能与行为对照基线。
- AOSP 构建若出现内存不足或 OOM，先保留日志和测量，再按 `.wslconfig` 调高 WSL 2 内存并重启 WSL；记录调整前后的 Windows 与 WSL 资源配置，不把机器专用数值写进构建脚本。
- 保留 APK 依赖的 Framework、ART、Binder、图形合成、输入与权限模型。优先从产品配置裁剪硬件能力和预装应用，不从 Framework 删除服务来缩短启动路径。
- AOSP 构建图过大时，用 `tools/prune-aosp-for-runtime.sh` 添加可逆的 `.find-ignore`，先排除 CTS、平台测试、测试目录和汽车专用配置；当前已验证的构建都包含这一步。不得删除 Framework、ART、Binder、图形或输入源码来压缩构建；`--unprune` 必须可还原。
- 对 AOSP 树的改动只能通过 `aosp-overlays/` 或 `tools/apply-aosp-runtime-patches.sh` 进行，不在 AOSP 树中手工修改；`tools/verify-aosp-tree.sh` 必须通过。Windows 侧 `crosvm` 与 `gfxstream` 构建必须通过仓库内可复现脚本从锁定 AOSP commit 导出并打补丁，不提交上游整棵源码树或二进制缓存。
- Windows 管理窗口与宿主设备，Android 管理 task、应用布局和生命周期。缩放像素不是通过 resize 验收；窗口间不得串输入。
- 画面主链路必须走 **跨进程 GPU 零拷贝**：`crosvm` 内 `gfxstream_backend.dll` 渲染到宿主共享 GPU 纹理（Win32 NT Handle + 共享时间线 Fence），独立 WinUI 3 `SwapChainPanel` 进程在 GPU 上同步并按显示器刷新率呈现；不得使用 H.264/AVC 编解码器或逐帧 CPU 像素拷贝/回读冒充零拷贝。
- 宿主与来宾之间的控制只走 [宿主桥协议](docs/protocol.md)（非管理员本地通道，不依赖开放 ADB）；改协议时，来宾代理、宿主库与协议文档在同一提交中修改，并重跑 C1 验收。发行验收不得依赖开放的 ADB。
- 不扩大首版范围到 ARM 转译、GMS、GPU-P、音频、剪贴板、文件共享、蓝牙代理或完整手机硬件。涉及应用兼容性或宿主权限的设计变更先记录原因和影响。
- 不提交 AOSP 整棵源码树、外部 `crosvm`/`gfxstream` 构建目录、磁盘镜像（raw/VHDX）、APK、构建缓存、签名私钥或带用户数据的日志。不为开发便利关闭宿主安全功能或全局关闭来宾 SELinux；开发镜像和发行镜像分开。

## 独立 Review 闭环门控

- **动态指定，绝不写死**：每次启动一个新 Goal 时，必须由用户指定本次使用的独立 Review AI 模型（通过子代理或独立审查会话调用该指定模型）；不得在 `AGENTS.md`、任何文档或脚本中硬编码具体的 Review 模型名称。
- **每个任务必经独立 Review**：每项任务实现并完成自身自动化验收后、标为“完成”前，必须交由用户本次指定的 Review 模型独立审阅全部交付结果：
  1. **代码与合规审查**：核查 diff、架构/协议一致性、安全边界（Medium Integrity、0 ADB、SELinux `Enforcing`、0 AVC、零 H.264 / 零 CPU 拷贝）与 AOSP/补丁可复现性；
  2. **模拟真实人类操作审查**：不能仅依赖代码静态审阅或既定自动化脚本绿灯，Review 模型须站在真实用户角度在目标 Windows 11 x64 WHP 实机上模拟交互操作（如打开窗口、点击真实界面控件、输入中英文/输入法上屏、滚轮与返回手势、拖动 resize/最大化/全屏、网络切换/代理变化、关闭重开与退出清理），并通过真实画面截图、应用状态与日志验证实际体验无缺陷。
- **反馈与修改闭环**：若 Review 模型发现任何功能、体验、边界或合规问题，须输出带复现步骤的明确缺陷清单反馈给主执行方；主执行方逐项修改并重跑回归后，须**再次提交给 Review 模型复审**，直至 Review 模型确认无阻断项并给出明确 **PASS**，方可结束任务、更新文档并推送。
- **验证与审查防卡死门控**：所有自动化验证与独立 Review 的非守护命令必须显式设置超时（如 `NotificationTimeoutSeconds` 及 `tools/whp/run-as-medium.py --timeout <秒>`）并关闭交互式标准输入；多行测试逻辑必须写入独立 `.py`/`.ps1` 脚本文件执行，禁止在命令行内联拼接多行脚本字符串；主执行方等待独立 Review 子代理期间必须同步挂载定时看门狗（`schedule`），一旦检测到命令超时或无输出卡滞须立即中断并清理残留进程，杜绝无限期阻塞。
- **锁屏/灭屏兼容设计与阻塞跳过规则**：自动化验证与独立 Review 的模拟人类操作应优先采用在 Windows 锁屏/灭屏状态下仍可正常执行的机制（如通过 `wsa-ctl` 宿主桥注入点击/键盘/滚轮/resize、直接读取零拷贝共享 GPU 纹理截图、WASAPI 环回采样等，避免依赖锁屏后失效的 Win32 `SendInput` 或桌面 GDI 抓屏）。若某项 Review 检查确因宿主处于锁屏或显示器灭屏状态而被阻塞（例如强依赖解锁桌面交互或物理亮屏 DWM VSync 的子项），可将受锁屏/灭屏阻塞的该项 Review 先行跳过并继续推进后续开发任务，但必须在 [交接记录](docs/status.md) 等文档中如实记录跳过的具体项目与原因，并在全部任务干完后向用户集中汇报所有因锁屏/灭屏跳过的 Review 项清单。

## 完成标准

只有对应目标平台（Windows 11 x64 WHP）上的验收项通过、**已通过用户本次指定的独立 Review 模型（含模拟人类实机操作）审查闭环**，且记录足以让下一位执行者复现，才把任务标为完成。实现了但尚未验收或未通过独立 Review 的任务保留未完成状态。WHP 启动与零拷贝呈现不能用 Cuttlefish 或旧 Hyper-V Gen 2 H.264 结果代替，独立窗口不能用整屏预览代替。新增或改变构建、打包、部署、验收步骤时，在同一提交中更新 [复现手册](docs/reproduce.md)。

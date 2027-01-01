# 实施计划（WHP + crosvm + gfxstream 跨进程零拷贝路线）

按依赖顺序执行。任务框仅在 [对应验收](verification.md) 已于真实目标平台通过、证据已写入 [交接记录](status.md) 后勾选。

> **架构演进说明（2026-12-29）：** 早期 Hyper-V Gen 2（H.264 软编 + 硬件解码）路线已完成 A1–D1 全部验收，里程碑归档在 Git 标签 `milestone/hyperv-gen2-d1-pass`（`a6848e2`），作为后续性能与兼容性对照基线。因 Hyper-V GPU-P 缺少普通宿主进程可用的跨 VM 共享显存导入 ABI（原 E1/E2 阻塞），经用户确认，项目于 PoC 1–4 全部实测通过后全面切换为 **Windows 11 x64 Hyper-V WHP（`WinHvPlatform.dll`）+ `crosvm` + `virtio-gpu / gfxstream` → 跨进程 Win32 NT Handle + Fence 零拷贝 WinUI 3 `SwapChainPanel`** 路线，终点为下方 **新 E1**。

## 历史基线归档（Hyper-V Gen 2，只读对照）

| 阶段 | 状态 | 说明与对照指标 |
|---|---|---|
| Gen2 A1–D1 | 已归档（`milestone/hyperv-gen2-d1-pass`） | Hyper-V Gen 2 + H.264 + 管理员 `AF_HYPERV`；C2 基线 30.9 fps / P95 27.194 ms，C3 双窗 29.1–31.0 fps / P95 10.6–45.5 ms，D1 `user` 无 ADB 通过。详见 [交接记录](status.md)。 |
| WHP PoC 1–4 | **通过（2026-12-29）** | 普通用户（Medium Integrity）启动 Android 17（暖启动 12.5–16.1 s）、SELinux `Enforcing`、真实 Intel Arc 140V Vulkan 1.4 / ANGLE GLES 3.2（零 SwiftShader）、跨进程零拷贝 WinUI 3 `SwapChainPanel`（60 Hz 60.09 fps / P50 0.36 ms；120 Hz 118.51 fps / P50 0.33 ms / P95 0.46 ms，零 H.264、零 CPU 拷贝、零 TDR）、`libslirp` NAT HTTP 200/301、非管理员 `AF_VSOCK` / `virtio-console` Named Pipe。 |

---

## A. 可重复构建、Android 对照与 WHP 宿主运行时

- [x] **A1：准备环境、固定源码。** WSL、KVM、Windows Hyper-V/WHP、`android-17.0.0_r2` 同步及 revision manifest 已通过；直接沿用。证据见 [交接记录](status.md#a1--2026-12-23--通过)。
- [x] **A2：自编 Cuttlefish 和窗口行为探针。** `aosp_cf_x86_64_only_phone-cp4a-userdebug` 严格构建、Cuttlefish 对照与三类探针 APK 已通过；直接沿用。证据见 [交接记录](status.md#a2--2026-12-24--通过)。
- [x] **A3：可复现的 Windows WHP 宿主运行时构建（`crosvm.exe` + `gfxstream_backend.dll` + `libslirp-0.dll`）。** 在仓库 `tools/whp/` 中固化从 AOSP 17 锁定 commit（`external/crosvm` `bf4364a7e`、`external/minijail` `df6974cef`、`hardware/google/gfxstream` `84e906894`）导出源码、应用最小补丁并构建 Windows x64 原生二进制的脚本：
  - 固化补丁：`crosvm` Windows `device_virtio_net` vhost-user `workers[idx]` 空队列修复、多实例用户态命名管道辅助、host→guest `AF_VSOCK` 命名管道桥与管道断开 `OP_SHUTDOWN` 修复、每 scanout 独立 EDID 序列号、`WSA_DISPLAY_CTRL_PIPE` 动态显示增删改、多 scanout 资源路由；`gfxstream` Windows `clang-cl` 编译兼容、Win32 外部时间线信号量扩展启用与多 scanout `WsaZeroCopySink`（按 `scanoutId` 导出跨进程 D3D11 NT Handle + `D3D12_FENCE` 时间线同步，支持 `slotCount=0` 静默抑制与移除回收，环境变量门控）；
  - 锁定工具链与第三方校验（`protoc`、`libslirp-0.dll` 等全部运行库 SHA-256），产物输出到 `%LOCALAPPDATA%\WsaWhp\runtime\` 并生成 `SHA256SUMS.txt` 与 `BUILD_INFO.txt`，不修改 `~/aosp/src`（`verify-aosp-tree.sh` 全部 PASS）。证据见 [交接记录](status.md#a3whp--2026-12-29--通过)。依赖：A1。验收：A3。

A2 已提供 [测试夹具](../aosp-overlays/wsa-tests/README.md)。未裁剪的全量 AOSP 模块图在 30 GiB WSL 中无法完成分析，因此构建前均运行 `tools/prune-aosp-for-runtime.sh` 添加可逆的 `.find-ignore`，`--unprune` 可恢复全量扫描。

## B. WHP 启动、硬件 GPU 与 APK 基线

- [x] **B1：WHP 直接内核引导到早期用户空间与双盘探测。** 不依赖 U-Boot/GRUB 或管理员权限，在 Windows 11 x64 以 **Medium Integrity 普通用户令牌**（`S-1-16-8192`, `Administrators=deny-only`）启动 `crosvm --hypervisor whpx`，验证直接引导官方 AOSP 17 GKI `6.18.32` 内核 + 最小 initramfs 到 PID 1 早期用户空间、`/dev/hvc0` `virtio-console` 诊断、9 个 VirtIO 总线设备与 `vda`/`vdb` 双 VirtIO 原始稀疏磁盘识别，并由 S5 干净关机（`crosvm_exit_code=0`, 4.81 s）。证据见 [交接记录](status.md#b1whp--2026-12-29--通过)。依赖：A3。验收：B1。
- [x] **B2：WHP 专用 AOSP 产品（`aosp_whp_x86_64`）与硬件 GPU 基线。** 在 `aosp-overlays/wsa_whp_x86_64/` 定义干净的 WHP 产品（保留 Cuttlefish 原样，通过 `verify-aosp-tree.sh`）：
  - 复用官方 AOSP 17 GKI `6.18.32` 内核与 VirtIO/minigbm/ranchu HWC3/vulkan.ranchu/ANGLE 硬件图形栈，彻底剥离 Cuttlefish 宿主守护依赖 HAL（`CuttlefishService`、`lights-cuttlefish`、`oemlock`、`sensors-multihal`、`threadnetwork`、`bt_hci`、`rild` 等）与 SwiftShader（APEX 仅含 `vulkan.ranchu.so`），配置 `eth0` 自动适配 `libslirp` DHCP/NAT 与 `ro.lockscreen.disable.default=true`；
  - 根治 `external/mesa3d/src/gfxstream/guest/vulkan_enc/ResourceTracker.cpp` 中 `mHostDeviceExtensions` 的多线程竞态，使 `WsaNativeProbe` 连续 3 次冷启动均 100% 通过 Direct Vulkan + `AHardwareBuffer` 导入 + GPU 队列提交 + ANGLE Intel Arc 140V GLES 3.2（零 SwiftShader）；
  - 以**普通用户（Medium Integrity）**无 ADB 运行双盘（`os.img` + 独立 `userdata.img`），验收 `sys.boot_completed=1`（冷启 19.8 s / 暖启 11.9 s）、SELinux `Enforcing`（0 AVC 拒绝）、自动 `eth0` DHCP `10.0.2.4/24` + `slirp` LAN HTTP 200、`featureAudit=PASS`、DEX/x86_64 JNI/WebView、真实硬件 Vulkan/GLES 与关机重启加密数据持久化（`run=1 -> 2`）。证据见 [交接记录](status.md#b2whp--2026-12-29--通过)。依赖：A2、B1。验收：B2。

## C. 非管理员宿主桥与跨进程零拷贝多窗口

- [x] **C1：非管理员本地控制通道（WHP Named Pipe ↔ `AF_VSOCK` `0x5753`）。** 将 `Wsa.Host.Bridge`、`wsa-hostctl` 与 [宿主桥协议](protocol.md) 同步迁移至 WHP 非管理员本地传输（`crosvm` `WSA_VSOCK_HOST_PORTS=22355` 暴露用户态多实例命名管道 `\\.\pipe\<host-guid>\vsock-guest-22355` 并修复上游 Windows `vsock.rs` 3 KiB RX 描述符上限与 `OP_SHUTDOWN`），在**普通用户（Medium Integrity，`S-1-16-8192`）**、0 个 `adb.exe` 进程下跑通全部 **26/26** 控制验收（握手、安装 0.4 s、启动、关闭、会话接管、错误拒绝、重连），SELinux `Enforcing` 且 `wsa_bridge_app` AVC 拒绝为 0，同运行时重跑 B2 回归 PASS（冷启 19.8 s / 暖启 9.9 s）。证据见 [交接记录](status.md#c1whp--2026-12-29--通过)。依赖：B2。验收：C1。
- [x] **C2：单应用窗口跨进程零拷贝 WinUI 3 呈现。** 重构 `host/src/wsa-c2-window` 与 `WsaBridge`（协议 v1.4）：
  - 彻底移除来宾 `MediaCodec` H.264 编码器、视频流 `0x5754` socket 和宿主 Media Foundation H.264 MFT（PE 导入 0 个 MF 编解码 DLL、运行期 `mf_codec_loaded=false`）；
  - 改由 `crosvm` + `gfxstream` `WsaZeroCopySink` 通过 Win32 共享纹理 NT Handle + 双向 `ID3D11Fence` 时间线信号量直接将独立硬件显示器（`DisplayAddress.getPort() == scanoutId` + 静态 RRO `wsa_whp_overlay_frameworks_base_core`）的 GPU 帧零拷贝同步到 WinUI 3 `SwapChainPanel`；
  - 在**普通用户（Medium Integrity，`S-1-16-8192`）**、0 个 `adb.exe` 下实测通过：冷启 17.8 s、`displayId=2`、`scanoutId=1`、GPU 交接延迟 **P50 `0.25 ms` / P95 `0.36 ms`**、0 丢帧、`cpu_pixel_copy_bytes=0`、PMv2 与 `CompositionScale` 1.0x/1.5x/2.0x 逆矩阵往返 PASS、原生 resize `896×704` 与恢复 `720×1080`（`streamReset=false`）、键鼠精准路由、关闭后 0 残留 task/display 与 0 AVC 拒绝。证据见 [交接记录](status.md#c2whp--2026-12-29--通过)。依赖：C1。验收：C2。
- [x] **C3：双窗口跨进程零拷贝与完整窗口生命周期。** 在同一 WHP VM 中为每个 WinUI 3 `WindowRuntime` 分配独立 `virtio-gpu` scanout（EDID 去除标准时序回退并原子对齐 `display_info()` 与 `display_params`）、独立 Android `displayId` 与独立共享纹理 NT Handle 环：
  - 在**普通用户（Medium Integrity，`S-1-16-8192`）**、0 个 `adb.exe` 下实测通过响应式 + 锁竖屏双窗并行：**双窗均 `57.50 fps`**（`drop_rate=0.0000`）、GPU 交接延迟 **P50 `0.17–0.27 ms` / P95 `0.29–0.37 ms`**、`cpu_pixel_copy_bytes=0`、`mf_codec_loaded=false`、原生 resize/最大化/无边框全屏/最小化恢复/横竖切换（锁竖屏硬件旋转保持 `portrait` 不拉伸）、双窗输入严格隔离（`C3_ONE`/`C3_TWO`/`C3_RESIZED`/`C3_LOCKED`/`C3_SURVIVOR` 0 串窗）、单窗关闭存活与零显存/display 残留；
  - 同源码重跑 C1（26/26 PASS）与 B2（冷启 19.8 s / 暖启 11.4 s / `native_vulkan_ahb_angle_3x=PASS` / `run=1->2` PASS）回归全部通过。证据见 [交接记录](status.md#c3whp--2026-12-29--通过)。依赖：C2。验收：C3。

## D. WHP 发行收敛

- [x] **D1：`aosp_whp_x86_64-cp4a-user` 发行构建与无 ADB 验收。** 发行目标 `user` 构建通过 `audit-whp-release.sh`（7/7 PASS：`ro.build.type=user`、`ro.debuggable=0`、`ro.secure=1`、`dev-keys`、无 `adbd` APEX / TCP 5555、20 项硬件 feature 显式 `unavailable`），并生成含校验 APK 的 `d1` 包与零 ADB / 零测试 APK 的纯发行 `d1-release` 包；在**普通用户（Medium Integrity，`S-1-16-8192`）**、0 个 `adb.exe`、无调试串口下全量通过：
  - 独立运行 `user` 发行态 C1 控制验收 **26/26 PASS**（`Hello` 返回 `buildType=user`, `buildTags=dev-keys`, `secure=true`, `debuggable=false`, `selinuxEnforced=true`, `adbTcpPort=-1`）；
  - 首启零拷贝验证 `WsaDexProbe`（**AMBER** marker、`run=1`、`releaseType=user`、`debuggableApp=false`、`featureAudit=PASS`、LAN HTTP 200）、`WsaNativeProbe`（**BLUE** marker、Intel Arc 140V Direct Vulkan + `AHardwareBuffer` + ANGLE GLES 3.2）与 `WsaWebViewProbe`（**PURPLE** `D1_WEBVIEW_PASS` + `webview-ok 360x540`）；
  - 停机后仅用纯发行 `d1-release\os.img` 替换分区 1–8（`metadata` 64 MiB 分区 SHA-256 `af6463c1e7e5ad76` 逐字节不变、独立 `userdata.img` 保留）并重启，验证 `WsaDexProbe` 视觉切换为 **GREEN** marker（`run=2` 加密数据持久化），并同 `user` 镜像无 ADB 跑通 C3 双窗口零拷贝全量回归（`w1_fps=40.74` / `w2_fps=40.74`、P95 `0.41 / 0.39 ms`、0 丢帧、`cpu_pixel_copy_bytes=0`、`mf_codec_loaded=false`）。证据见 [交接记录](status.md#d1whp--2026-12-29--通过)。依赖：C3。验收：D1。

## E. 高刷压测与端到端零拷贝审计（首版终点）

- [x] **E1：60/120 Hz 高刷与重度 3D 负载稳定性及零拷贝终审。** 在 `aosp_whp_x86_64` 开发态（`userdebug`）与发行态（`user`，零 ADB / 无调试串口）上均以**普通用户（Medium Integrity，`S-1-16-8192`）**全量通过最终性能、稳定性与安全审计：
  - **高刷节奏与延迟（10 s 热稳态，持续 3D OpenGL ES 3×3 旋转着色立方体）：**
    - `userdebug`：60 Hz **`60.000 fps`**（`P50 0.28 ms` / `P95 0.44 ms`、0 丢帧、宿主 CPU `6.8%`）；120 Hz **`120.000 fps`**（`P50 0.29 ms` / `P95 0.42 ms`、0 丢帧、宿主 CPU `7.9%`）；
    - `user` 发行版：60 Hz **`59.999 fps`**（`P50 0.28 ms` / `P95 0.39 ms`、0 丢帧、宿主 CPU `6.4%`）；120 Hz **`120.001 fps`**（`P50 0.30 ms` / `P95 0.45 ms`、0 丢帧、宿主 CPU `7.5%`）；
    - 物理显示器当前为 `3840×2160@60Hz`（DWM `60.00 Hz`），因此 60 Hz 为真实 DWM 60 Hz 锁相，120 Hz 为来宾 120 Hz VSync 到宿主 WinUI 3 Flip-Discard 跨进程零拷贝全速吞吐（物理 120 Hz DWM 锁相待外接屏切至 120 Hz 后可复验，未调用 `SetDisplayConfig` 强改显示模式）。
  - **重度 3D 与多窗并发稳定（6 轮双窗并发 3D resize + 关闭/重开压测）：** `userdebug` 与 `user` 均 `result=PASS`，VRAM 基线 `39.0 MB` → 6 轮后 `43.5 MB` → 全部关闭后回落至 **`13.8 MB`**（`vram_no_leak=PASS`），进程工作集 `106.8–106.9 MB -> 108.3 MB` 稳定，零 TDR（`device_removed_hr=0x0`）、零崩溃；
  - **端到端零拷贝与安全终审：** `wsa-c2-window.exe` PE 导入 10 个系统 DLL（**0 个 Media Foundation 编解码器 DLL**），运行期 `mf_codec_loaded=false`、`cpu_pixel_copy_bytes=0`，`WsaBridge` 源码 0 处 `MediaCodec`/`video/avc`/`0x5754`，0 个 `adb.exe`，`SELinux=Enforcing` 且 `wsa_bridge_avc_denials=0`，临时工作盘与进程已全量清理，已产出与历史 Hyper-V Gen 2 C3 基线的量化对比表。证据见 [交接记录](status.md#e1whp--2026-12-29--通过)。依赖：D1。验收：E1。

音频、剪贴板、宿主文件共享、ARM 转译、GMS 与蓝牙外设代理保持在首版 E1 范围之外。

---

## F. 体验打磨、架构整改与常驻子系统（v1.1+）

在 E1 首版基线之上，按低风险演进顺序推进桌面日常体验打磨、代码结构收敛与常驻子系统化（不推倒重来，保持全程普通用户 Medium Integrity、零 ADB 与跨进程 GPU 零拷贝核心架构不变）。

- [x] **F1：桌面体验打磨（原生 4K、自动 DPI/高刷、桌面键鼠与中文输入法）。** 依赖：E1。验收：F1 + C1/C2/C3/E1 回归。
  - **原生 4K UHD 与 24-bit DisplayID 高刷 EDID**：`crosvm` Windows 软上限、WsaBridge 像素预算（`4096×2160`）与 WinUI 3 `FitDisplaySize` 全部提升至原生 `3840×2160`（8 像素宽度对齐），修复 `3840×2160@120Hz` 下 16-bit 基础 DTD 时钟溢出（超限时发射 VESA Dummy Descriptor `0x10` 并转由 24-bit DisplayID Type I 时序块承载）；新增 `--density auto`（实测自动识别 `240 dpi`）与 DRR 安全 `--fps auto`（读取显示器最大刷新率 `120 Hz` 而非空闲瞬时 DWM 频率）；
  - **桌面输入与无弹窗中文 IME（协议 v1.5 / `WsaBridge 0.5.0`）**：新增滚轮事件（`kind: "scroll"` → `MotionEvent.ACTION_SCROLL` `SOURCE_MOUSE`）、右键/鼠标侧键 `XButton1`/`Alt+Left` 映射 `KEYCODE_BACK`，以及 WinUI 3 隐藏 `TextBox`（补齐 `IXamlMetadataProvider` + `XamlControlsResources`）接管 Windows 原生 TSF 中文/Unicode 输入法直传来宾无界面 `WsaImeService`（`onEvaluateInputViewShown() == false`，包隔离 `commitText`）；
  - **实测通过与全量回归（2026-12-30，普通用户 Medium Integrity、0 ADB）**：F1 全量 PASS（`3840×2160@120Hz` 零拷贝与 4K 截图 `8,294,400/8,294,400` 非黑像素、2K `2560×1440`、滚轮 `vScroll=-3.0/2.0`、`KEYCODE_BACK`、中文 `你好WSA世界2026` 直传、`vram 10.8 -> 206.3 -> 17.8 MB`、0 AVC 拒绝）；同构建回归 C1 **26/26 PASS**、C2 PASS、C3 PASS（含真实 `3840×2054` 最大化与 `3840×2160` 无边框全屏零拷贝，双窗 `56.79 fps` / P95 `0.37–0.46 ms`）、E1 PASS（60 Hz `59.988 fps` / 120 Hz `119.690 fps` / P95 `0.39–0.54 ms` / 6 轮 3D 显存无泄漏）。证据见 [交接记录](status.md#f1whp--2026-12-30--通过)。

- [x] **F2：软件体系结构整改与跨厂商/多显卡适配。** 依赖：F1。验收：F1/F2 + C1/C2/C3/E1 全量回归。
  - **抽取共享底座 `host/core/` 并合并统一窗口宿主 `wsa-window-host`**：彻底合并删除原 `host/src/wsa-c2-window`（`main.cpp` 与 `C3Application.cpp` 重复实现），抽取无 UI 耦合的 `host/core/`（`TextUtil`、`BridgeProtocol`、`DisplayControl`、`GeometryTxEngine`、`ZeroCopyCore`），新建统一多窗宿主 `host/window-host/`（`AndroidWindow` + `WindowHostApp`，单窗即 `N = 1`），并将 C2/C3/E1/F1 自动化验收剥离到外置 `host/tests/AcceptanceSuite.{h,cpp}`；
  - **跨进程 GPU `AdapterLuid` 对齐（兼容 NVIDIA/AMD 单卡与核显+独显双卡机）**：升级 `WsaZeroCopySink` 与 `ZeroCopyHub` 握手为 `WsaZcAttachReqV2`（`"WSA4"`，40 字节，交换 `VkPhysicalDeviceIDProperties::deviceLUID` 与 `DXGI_ADAPTER_DESC::AdapterLuid`），失配时由 `IDXGIFactory4::EnumAdapterByLuid` 自动重绑 D3D11 设备并重建 SwapChain；
  - **历史遗留清理与补丁规范化**：清理主分支中已归档于标签 `milestone/hyperv-gen2-d1-pass` 的 23 个旧 Hyper-V Gen 2 文件，将 `apply-whp-host-patches.py` 1,485 行内联字符串重构为 105 行幂等 `git apply` 驱动并固化标准 `.patch` 补丁集于 `runtime-patches/{crosvm,gfxstream}/`；
  - **来宾拆分、协议 v1.6 高频异步输入与 `OUT_DIR` 分离**：将 `BridgeSession.java` 拆分为 `WindowRegistry`、`DisplayCoordinator`、`TaskController`、`InputRouter` 并升级至 `WsaBridge 0.6.0`（协议 v1.6：新增 `0x0013 ListApps` 与 32 字节零 JSON 单向 `0x0025 FastInput`）；`package-whp-aosp.sh` / `audit-whp-release.sh` 支持独立 `OUT_DIR`；
  - **实测通过与全量回归（2026-12-30，普通用户 Medium Integrity、0 ADB）**：F1/F2 专项 PASS（`protocol=1.6`、`luid_matched=true` `0:13255`、`listed_apps=10`、`v1_6_fast_input=PASS`、4K 截图 `8,294,400/8,294,400`、0 AVC）；同构建 C1 **26/26 PASS**（`org.wsa.bridge/0.6.0`）、C2 PASS（P95 `0.39 ms`）、C3 PASS（双窗 `52.10 fps` / P95 `0.36–0.40 ms` / 零串窗）、E1 PASS（60 Hz `60.000 fps` / 120 Hz `120.004 fps` / P95 `0.38–0.44 ms` / 6 轮 3D 显存无泄漏、`pe_mf_codec_imports=0`）。证据见 [交接记录](status.md#f2whp--2026-12-30--通过)。

- [x] **F3：常驻宿主守护进程（`wsa-daemon`）、应用启动器与 WHP 空闲内存回收。** 依赖：F2。验收：F3 + C1/C3 回归。
  - **单一宿主守护进程 `wsa-daemon` 与薄 CLI `wsa-ctl`（普通用户权限）**：复用 `host/core/`（新增 `DaemonRpc` 本地 Named Pipe JSON-lines RPC，`PIPE_REJECT_REMOTE_CLIENTS`），构建无 WinUI 依赖的 `host/daemon/wsa-daemon.exe`（内置 `VmSupervisor` + Job Object `KILL_ON_JOB_CLOSE`、`BridgeGateway` 独占 `WsaBridge` 长连接、`MemoryGovernor`、`TrayIcon` 与 `WM_QUERYENDSESSION` 安全关机）及 `host/ctl/wsa-ctl.exe`（`status`/`list-apps`/`install`/`launch`/`launcher`/`close`/`mem`/`reclaim`/`deflate`/`shutdown`）；
  - **WHP 空闲内存回收（`MemoryGovernor` + `virtio-balloon`）**：在 `init.wsa_whp.rc` 自动加载 GKI `virtio_balloon.ko`（0 AVC 拒绝），新增 `runtime-patches/crosvm/whp-balloon-perf.patch` 消除 WHPX `handle_inflate`/`handle_deflate` 每 4 KiB 页 `info!` 日志风暴，结合非阻塞 `crosvm balloon` + `balloon_stats` 轮询、`OfferVirtualMemory` 与 `EmptyWorkingSet` 实现空闲内存回收及打开应用时自动放气归还；
  - **按需 WinUI 3 宿主与应用启动器**：`wsa-window-host.exe` 支持 `--daemon-pipe` / `--ui-pipe` / `--launcher` 接入守护进程（关全部窗自动退出 UI 进程且保持 VM 常驻、应用列表点击秒开、支持拖放 `.apk` 安装）；
  - **实测通过与回归（2026-12-30，普通用户 Medium Integrity、0 ADB）**：F3 专项 `tools\probe-whp-f3.ps1` 全量 PASS（守护进程冷启 `19.51 s`、窗口 1 首开 `0.87 s`、全关窗后 `wsa-window-host` 自动退出且 `crosvm` 常驻不变、**设置窗二次热启 `0.84 s`**、`virtio-balloon` 充气 **`1536 MiB`** + 工作集修剪将 `crosvm` 宿主工作集从 **`4685.0 MiB` 降至 `64.9 MiB`（净回收 `4620.0 MiB`）**、回收后再开窗自动放气回 **`0 MiB`** 零 OOM/崩溃/TDR、应用启动器 RPC PASS、平滑 S5 关机 `rc=0` 零进程残留、0 AVC、`pe_mf_codec_imports=0`）；同构建回归 C1 **26/26 PASS**（`org.wsa.bridge/0.6.0`）与 C3 PASS（双窗 `48.80 / 48.86 fps`、P95 `0.28–0.40 ms`、0 串窗、0 AVC）。证据见 [交接记录](status.md#f3whp--2026-12-30--通过)。

- [x] **F4：原生多点触控与触控笔（Touch / Pen）支持。** 依赖：F2。验收：F4 + C1/C2/C3/E1/F1/F3 全量回归。
  - **Windows WinUI 3 多指与压感采集**：`AndroidWindow` 设置 `ManipulationModes::None` 禁止宿主默认手势劫持，区分 `PointerDeviceType::Touch`、`Pen` 与 `Mouse`，维护最多 10 指活跃触点表（`PointerId`、`Pressure`、`ContactRect` 接触椭圆缩放至来宾像素、`XTilt`/`YTilt` 转 `tilt`/`orientation`、触控笔橡皮擦 `IsEraser()`），窗口失焦、最小化、捕获丢失或几何切换时自动补发 `ACTION_CANCEL`；
  - **协议 v1.7 与来宾 `WsaBridge 0.7.0` 多指隔离注入**：扩展 `0x0024 Input` 新增 `kind: "touch"`（完整 `pointers[]`、`actionIndex`、`source: touchscreen|stylus`、`toolType: finger|stylus|eraser|mouse`、压感/接触尺寸/倾角）并扩展 `0x0025 FastInput` 新增 `kind=3`（16 + 28×N 字节单向零 JSON 多指/触控笔 `ACTION_MOVE`）；`WsaBridge 0.7.0` 构造真实多指 `MotionEvent`（`SOURCE_TOUCHSCREEN` / `SOURCE_STYLUS`、`ACTION_POINTER_DOWN` / `ACTION_MOVE` / `ACTION_POINTER_UP` / `ACTION_CANCEL`）并按独占硬件 `displayId` 隔离注入；
  - **实测通过与 7 套最终全量回归（2026-12-30，普通用户 Medium Integrity、0 ADB，全流程 `6m59s` 7/7 PASS）**：
    - **F4 专项（`tools\probe-whp-f4.ps1`）**：`result=PASS`（`protocol=1.7`、`luid_matched=true`、单指拖动、双指捏合跨度 `120.0 px → 420.0 px` 零 JSON `FastTouchMove`、三指并发触控、触控笔压感 `0.75 → 0.90` + 倾角 `0.45 → 0.48` + 橡皮擦 `tool0=4`、`ACTION_CANCEL` 恢复、触控↔键鼠滚轮无缝切换、未聚焦窗拒绝与双窗零串触 9/9 来宾 logcat 检查全部 PASS、`pe_mf_codec_imports=0`、0 AVC、`shutdown_rc=0`）；
    - **同构建 6 套回归全部一次 PASS**：C1 **26/26 PASS**（`org.wsa.bridge/0.7.0`、`minor=7`）、F3 PASS（热启 `0.63 s`、`balloon=1536 MiB`、回收工作集 `4714.0 MiB`、自动放气 `0 MiB`）、F1/F2 PASS（4K `8,294,400/8,294,400`、`listed_apps=10`、`luid_matched=true`）、C2 PASS（P95 `0.40 ms`）、C3 PASS（双窗 `48.31 / 48.30 fps` / P95 `0.37–0.42 ms` / 9/9 隔离 PASS）、E1 PASS（60 Hz `60.001 fps` / 120 Hz `120.004 fps` / P95 `0.38–0.40 ms` / 6 轮 3D VRAM 回归 `13.8 MB` 无泄漏、`0x0` TDR、`0 AVC`）。证据见 [交接记录](status.md#f4whp--2026-12-30--通过)。

- [x] **F5：宿主动态网络自愈、VirtIO-Net 载波联动与隔离宿主系统代理同步（协议 v1.8）。** 依赖：F3。验收：F5 + C1(v1.8)/F3/F4/C3 回归。
  - **动态活跃路由 DNS 自愈（`runtime-patches/crosvm/whp-net-dynamic.patch`）**：在 `crosvm` Windows `slirp` worker 拦截发往 `10.0.2.3:53` 的 IPv4 UDP DNS 查询，改为查询 Windows 真实活动默认路由网卡 DNS（`GetBestInterface` + `GetAdaptersAddresses` 按 `isBest` 与 `Ipv4Metric` 排序并周期/事件刷新，彻底消除 `libslirp` 启动期静态 `GetNetworkParams` 导致的 Wi-Fi↔有线/VPN 断网问题），并暴露 `WSA_SLIRP_CTRL_PIPE`（`refresh_dns`/`set_dns`/`status`）；
  - **VirtIO-Net 载波实时联动（`VIRTIO_NET_F_STATUS`）**：在 `crosvm` `device_virtio_net` 协商 `VIRTIO_NET_F_STATUS` 与 `VhostUserProtocolFeatures::BACKEND_REQ`，暴露 `WSA_NET_CTRL_PIPE`（`set_link`/`pulse_link`/`status`），通过 `VhostBackendReqConnection::send_config_changed()` 触发来宾实时 VirtIO 配置中断，驱动 Linux `eth0` 载波通断与 Android `ConnectivityService` 即时感知宿主断网/联网/切网；
  - **隔离宿主系统代理同步（协议 v1.8 / `WsaBridge 0.8.0` / `AF_VSOCK 22357`，零宿主回环暴露）**：保持 `libslirp` `disable_access_to_host=true` 不变；`wsa-daemon` 内 `NetworkMonitor` 监听 Windows 路由/接口/代理注册表变化（`NotifyRouteChange2`、`NotifyIpInterfaceChange`、`WinHttpGetIEProxyConfigForCurrentUser` + `RegNotifyChangeKeyValue`），在 `\\.\pipe\<host-guid>\vsock-22357` 提供单目标白名单转发器，经协议 v1.8 `0x0026 SetNetworkConfig` 同步至 `WsaBridge 0.8.0`（在来宾侧仅绑定 IPv4 `127.0.0.1:18080` 并直连 `AF_VSOCK(CID=2, 22357)`，同时更新 `Settings.Global.HTTP_PROXY` 及 `":0"` 干净清零）；新增 `wsa-ctl net {status,set-link,pulse,set-dns,set-proxy}` CLI；
  - **实测通过与回归（2026-12-30，普通用户 Medium Integrity、0 ADB，5/5 PASS）**：
    - **F5 专项（`tools\probe-whp-f5.ps1`）**：`WHP F5 ACCEPTANCE PASSED`（`protocol=1.8`、`virtio_net_status_acked=true`、初始活跃路由 DNS `192.168.50.1:53` 与宿主一致、DNS Route A→Route B + `pulse`→`auto` 热切及 `ConnectivityService` 重探全通 `31/31` 应答、`set-link down` 彻底阻断 `0` 命中 → `set-link up` 自动恢复连通、`set-proxy` 经 `127.0.0.1:18080 → AF_VSOCK 22357` 命中本地代理且 `set-proxy off` 清空、未授权宿主回环哨兵 `10.0.2.2` 命中 **`0`**、`pe_mf_codec_imports=0`、`daemon_exit_code=0`、0 残留进程、SELinux `Enforcing`、0 AVC）；
    - **同构建 4 套回归全部一次 PASS**：C1 **26/26 PASS**（`org.wsa.bridge/0.8.0`、`minor=8`、0 AVC）、F3 PASS（热启 `0.94 s`、工作集回收 `4700.5 MiB`、自动放气 `0 MiB`、0 残留）、F4 PASS（`protocol=1.8`、9/9 触控/触控笔/零串触 PASS、0 AVC）、C3 PASS（双窗 `57.50 / 57.50 fps`、P95 `0.36–0.39 ms`、9/9 隔离 PASS、0 AVC）。证据见 [交接记录](status.md#f5whp--2026-12-30--通过)。

---

## G. v2 桌面互通、生态扩展与 MSIX 打包发行（规划中）

> 以下阶段为在 A1–F5 已验证基线之上规划的 v2 演进路线；默认延续普通用户 Medium Integrity、0 ADB、SELinux `Enforcing` 与跨进程 GPU 零拷贝原则。当前发行目标优先落地本地/直链分发 MSIX 打包与安装体验，暂不纳入 Microsoft Store 上架审核流程。

- [x] **G1：双向剪贴板同步与受控文件共享（协议 v1.9）。** 依赖：F5。验收：G1 + C1（v1.9）+ F3 回归 + 独立 Review 闭环 PASS。
  - **双向纯文本剪贴板同步（协议 v1.9 `0x0040 GetClipboard` / `0x0041 SetClipboard`）**：`WsaBridge 0.9.0` 新增主线程 `ClipboardController`（申请平台签名 `READ_CLIPBOARD_IN_BACKGROUND` + `SUPPRESS_CLIPBOARD_ACCESS_NOTIFICATION`，维护单调 `seq`、`origin` 防回显窗口与 UTF-16 代理对安全截断），宿主 `wsa-daemon` 新增 `ClipboardSync`（Win32 `HWND_MESSAGE` + `AddClipboardFormatListener` 实时推送、窗口聚焦/`Ctrl+V` 即时刷入、`Ctrl+C`/`Ctrl+X` 80 ms 快速拉取、锁屏 `LogonUI` 挂起保护与空闲内存回收期轮询暂停），同时在 `InputInjector` 补齐 `KeyEvent.normalizeMetaState` 与 `pointerEvent` `TOOL_TYPE_FINGER`；
  - **受控隔离目录共享与原生 `DocumentsProvider`（`0x0042..0x0047 Shared*`）**：严格沙盒化在宿主 `%USERPROFILE%\Downloads\WSA`（或 `--shared-dir`）与来宾 `/storage/emulated/0/Download/WindowsShared` 之间双向对账同步（`SharedFolderSync` + `SharedFolderController`），支持 `afterPath`/`nextAfterPath` 多页游标、256 KiB 逐帧加锁非阻塞大文件流式传输、`SharedPutCommit({"abort":true})` 异常清理、Unicode 大小写折叠键 + FUSE `readdir` 真实大小写重命名保数据，以及 `WsaSharedDocumentsProvider`（`org.wsa.bridge.shared`，`ROOT_DOC_ID="shared:"`）在 Android「文件」应用侧边栏自动展示“Windows Shared”并实时刷新；严拒 `..`、符号链接/NTFS 重解析点与保留设备名；顺带修复 `ZeroCopyCore` `PIPE_UNLIMITED_INSTANCES` 守护进程 UI 重拉重连竞态并扩展 `wsa-ctl` 零拷贝截图与人机交互命令；
  - **实测通过、回归与独立 Review 闭环（2026-12-31，普通用户 Medium Integrity、0 ADB）**：`tools\probe-whp-g1.ps1` 全项 PASS（`protocol=1.9`、中英文 `Ctrl+V` + 中文 IME + `Ctrl+A`/`Ctrl+C` 往返一致且 2.0 s 零回显环路、2.5 MiB/1.5 MiB 双向自动同步 SHA-256 精确一致、双向删除与双向大小写重命名零丢数据、NTFS Junction 与来宾软链严格拦截、`Enforcing`、0 AVC、`daemon_exit_code=0`）；同构建 C1 **26/26 PASS**（`org.wsa.bridge/0.9.0`）、F3 PASS（二次热启 **`0.68 s`**、空闲净回收 **`4696.8 MiB`**）；经用户本次指定的独立 Review 模型完成三轮代码合规与模拟真人实机交互审查闭环并给出明确 **PASS**。证据见 [交接记录](status.md#g1whp--2026-12-31--通过)。

- [x] **G2：原生音频输出与输入（`virtio-snd` → Windows WASAPI）。** 依赖：F5。验收：G2 音频回放/设备热切换/麦克风采集/零爆音测试 + C1/F3/G1 回归 + 独立 Review 闭环 PASS。
  - **Windows `crosvm` WASAPI 后端与实时热切换（`runtime-patches/crosvm/whp-audio-wasapi.patch`）**：启用 `--virtio-snd backend=winaudio,capture=true,num_output_devices=1,num_input_devices=1,num_output_streams=2,num_input_streams=1`，实现来宾 1024 帧对宿主 480 帧多周期实时排空、100 ms 共享 WASAPI 缓冲（50–60 ms 有界前导缓冲，并发零拷贝 resize 零断音）、常驻 `COINIT_MULTITHREADED` FIFO 线程卸载慢速 `IAudioClient::Stop()/Initialize()` 避免来宾 ALSA XRUN、修复 `DeviceCapturer` 空指针切片 UB 与拔麦无超时阻塞并补齐 `Drop::drop` `Stop()` 及 `WSA_SND_CTRL_PIPE`（`wsa-ctl audio {status,rebind,set-mode}`）；
  - **来宾 ALSA `virtio_snd.ko` + AIDL Audio HAL 与系统设置兼容**：`init.wsa_whp.rc` 在 `vendor.audio-hal-aidl` 前同步等待 `virtio_snd.ko` 就绪为 Card 0 并屏蔽 `snd_aloop`，启用独立 48 kHz 立体声 `audio_policy_configuration.xml` 与 `android.hardware.audio.output` / `microphone` 特性，新增带 `ScrollView` 的交互式 `WsaAudioProbe` 并补齐无蓝牙配置下 `SettingsLib/LocalMediaManager` 与 `Settings/sound/*PreferenceController` 空蓝牙保护；
  - **实测通过、回归与独立 Review 闭环（2026-12-31，普通用户 Medium Integrity、0 ADB）**：`tools\probe-whp-g2.ps1` 全项 PASS（440 Hz 双声道 `64.49 dB` SNR 零断音、连续快速 resize 并发播放 `61.76–78.44 dB` SNR 零断音、立体声分离度 `104.7–110.27 dB`、播放中 `noop/auto/rebind` 4 次热切后 `63.97–67.93 dB` SNR 零 XRUN、运行时 `RECORD_AUDIO` 弹窗授权 + 4 声道阵列麦克风 48k/16k 采集与 `--capture noop` 满帧静默回退、`Settings -> Sound & vibration` 打开/滚动/拖动音量滑块实时调控宿主音量零崩溃、`Enforcing`、0 AVC、`daemon_exit_code=0`）；同构建 C1 **26/26 PASS**、F3 PASS、G1 PASS；经用户本次指定的独立 Review 模型完成三轮代码审计与模拟真人实机交互审查闭环并给出明确 **PASS**。证据见 [交接记录](status.md#g2whp--2026-12-31--通过)。

- [x] **G3：Windows 桌面深度集成（开始菜单快捷方式、APK 双击安装与通知转发，协议 v1.10）。** 依赖：F3。验收：G3 安装/快捷方式秒开/通知点击直达/卸载清理验证 + C1（v1.10）/ F3 回归 + 独立 Review 闭环 PASS。
  - **协议 v1.10 与图标/通知/卸载全链路（`WsaBridge 0.10.0`）**：扩展 `0x0010 InstallBegin` 支持省略 `packageName`（来宾经 `ApkLiteParseUtils` 自动解析真实包名并在 `0x0012 InstallCommit` 返回 `packageName` + `label`，支持任意重命名/中文名 `.apk` 双击安装），扩展 `0x0013 ListApps` 增加 `versionCode` / `isSystem`，新增 `0x0014 UninstallApp`、`0x0015 GetAppIcon`（二进制 PNG 帧）与 `0x0050 GetNotifications` / `0x0051 NotificationAction`（`WsaNotificationListenerService` 自授权监听，40 KiB 有界分页，点击通知按目标 `displayId` 授权后台启动 `PendingIntent` 并支持来宾与宿主双向消除）；
  - **Windows 开始菜单快捷方式、多尺寸 `.ico`、`.apk` 关联与原生 Toast（`DesktopIntegration`）**：在 `%APPDATA%\Microsoft\Windows\Start Menu\Programs\WSA\` 自动同步 `.lnk` 快捷方式与 WIC 生成的双尺寸（`48×48` 32-bpp DIB + `128×128` PNG）`.ico` 图标，注册当前用户 `HKCU\Software\Classes\AppUserModelId\Org.Wsa.Whp.Subsystem`、`.apk` 文件关联（`wsa-ctl install-apk "%1"`）与 `wsa-toast://` 协议，将 Android 通知实时映射为 Windows 11 原生 `ToastNotification`（点击冷开新窗或复用焦点已有窗口并双向消除），卸载应用时同步移除快捷方式与图标；同时修复 `WsaZeroCopySink` UI 宿主重启管道重连、`virtio-gpu` `get_edid(scanout_id)` 热插拔竞态、失败启动 `RemoveDisplay` 回收与 App Launcher 原地卸载刷新；
  - **实测通过、回归与独立 Review 闭环（2026-12-31，普通用户 Medium Integrity、0 ADB）**：`tools\probe-whp-g3.ps1` 全项 PASS（`protocol=1.10`、预装 9 个快捷方式同步、无包名重命名/中文名 `.apk` 双击安装、双尺寸 `.ico` `LoadImageW` 校验通过、`.lnk` 秒开 `1.045 s`、Toast 冷开深链与复用已开窗口焦点传递、来宾取消通知同步移除 3 条 Windows Toast、卸载清理 `.lnk`/`.ico`、连续异常包名热插拔压力下 `scanoutId` 零泄漏零阻塞、`Enforcing`、0 AVC、`daemon_exit_code=0`）；同构建 C1 **26/26 PASS**（`org.wsa.bridge/0.10.0`）、F3 PASS（热启 **`0.62 s`**、净回收 **`4568.1 MiB`**）；经用户本次指定的独立 Review 模型完成三轮代码合规与模拟真人实机操作（含 WinUI 3 启动器 UIA 点击卸载与快速热插拔压测）审查闭环并给出明确 **PASS**。证据见 [交接记录](status.md#g3whp--2026-12-31--通过)。

- [x] **G3b：原生平板大屏模式（`ActivityEmbedding` 平行视界双栏、`tablet` 特征与平板/手机窗口模式切换）。** 依赖：F3。验收：Settings 等大屏双栏实机呈现、动态拉窄折回单栏/拉宽展开双栏及平板/手机预设切换验证 + C1 / C3 / G3 / F3 回归 + 独立 Review 闭环 PASS。
  - **AOSP 大屏扩展与平板身份（`androidx.window.extensions` + `tablet,nosdcard`）**：在 `aosp_whp_x86_64.mk` 继承 `large_screen_common.mk`、显式纳入 `androidx.window.extensions` 与 `androidx.window.sidecar` 系统扩展库并设置 `PRODUCT_CHARACTERISTICS := tablet,nosdcard`，在 `BridgeApplication` 确保首次开机即时置位 `DEVICE_PROVISIONED`/`USER_SETUP_COMPLETE` 并在 `Hello` 报告 `characteristics`/`largeScreenOpt`/`windowExtensionsEnabled`，新增平台签名静态产品 RRO `wsa_whp_overlay_settings`（`600dp` 宽 / `400dp` 高及最小宽双栏阈值，隐藏无电话机型的 `Safety & emergency` 与 SIM 项）及 `apply-aosp-runtime-patches.sh` 中 `Connected devices` 等无蓝牙空适配器保护，确保独立应用所在的非默认硬件屏 `displayId != 0` 原生开启双栏 `ActivityEmbedding` 且顶层全分类零崩溃；
  - **宿主平板 / 手机窗口模式预设与实时切换**：在 `wsa-daemon`（`--window-mode tablet|phone`，默认 `tablet` `1120×760dp` 横屏双栏，独立管道自动隔离持久化 `window_mode.txt`）、`wsa-ctl`（`window-mode [status|tablet|phone] [--apply-open]`、`launch --mode tablet|phone` 与严格 CLI 参数校验）、系统托盘菜单及 WinUI 3 启动器（实时同步 `Mode: Tablet (2-Pane)` ↔ `Mode: Phone (Portrait)` 切换按钮、单飞防抖、逐窗 `geometryMutex` 串行化及最大化/最小化 `WINDOWPLACEMENT` 无回弹尺寸保持）提供双模式切换并保持任意拖拽缩放响应式折合/展开；
  - **实测通过、回归与独立 Review 闭环（2026-12-31，普通用户 Medium Integrity、0 ADB）**：`tools\probe-whp-g3b.ps1` 全项 PASS（`Display #2` `2240×1520 @ 320dpi` = `1120×760dp` 原生双栏呈现 `This tablet`、左栏顶层全分类含 `Connected devices` 遍历点击零崩溃、拉窄 `880px` 自动折叠单栏 → 拉宽 `2160px` 重新展开双栏、包含最小化/最大化窗口在内的 `tablet ↔ phone` 实时切换与还原无回弹、`Enforcing`、0 AVC、`daemon_exit_code=0`）；同构建 C1 **26/26 PASS**、C3 双窗/锁竖屏回归 **PASS**、G3 回归 **PASS**、F3 回归 **PASS**；经用户本次指定的独立 Review 模型完成两轮代码合规与模拟真人实机操作（含 3 窗并发最大化/最小化切换、UIA 点击启动器 `Mode:` 按钮与重启持久化）审查闭环并给出明确 **PASS**。证据见 [交接记录](status.md#g3bwhp--2026-12-31--通过)。

- [x] **G4：ARM64（`arm64-v8a`）二进制转译集成与三方性能基准（Host / WSA x86_64 / WSA+ARM64）。** 依赖：F5。验收：纯 `arm64-v8a` 探针 APK + 代表性真实交互 APK 实机验证 + 自动化三方 Benchmark 报告 + C1 / F3 / G3b 回归 + 独立 Review 闭环 PASS。
  - **已落地技术路线（路线 1）**：采用 Android 原生 **`NativeBridge`（`NativeBridgeCallbacks` v8）+ 外部导入匹配 `sdk=37` 的 Google `libndk_translation`（Berberis `16.0.0` ARM64）+ GKI `6.18.32` `binfmt_misc`**。Java/Kotlin 继续由原生 `x86_64` ART 执行，纯 `arm64-v8a` JNI `.so` 与独立 `EM_AARCH64` 可执行程序分别经 `libndk_translation` 与 `ndk_translation_program_runner_binfmt_misc_arm64` JIT 执行，GLES 3.2 / Vulkan 1.4 经 `libproxy_arm64_to_x86_64_lib*.so` 代理直连 `vulkan.ranchu` → `gfxstream` 宿主跨进程硬件零拷贝；
  - **零闭源入库导入与 `/system` + `/product` 确定性同步打包**：新增非特权用户态提取与校验脚本 `tools/import-arm64-translator.sh`（支持从用户本地 Android 17 `x86_64` 系统镜像压缩包或镜像提取 26 个 `EM_X86_64` 转译/代理二进制与 59 个 `EM_AARCH64` 来宾运行时库至仓库外 `~/aosp/arm64-translator`，强制拦截仓库内输出路径、校验 ELF64 `e_machine` / `NativeBridgeItf` v8 / SDK 37 / `SHA256SUMS`）；`tools/package-whp-aosp.sh` 按 `WSA_ENABLE_ARM64_TRANSLATION=0|1` 确定性重写并重打包 `system.img` 与 `product.img`（`0` 时 `/system` 与 `/product` 严格同步为纯 `x86_64` + `native.bridge=0` 并以 `INSTALL_FAILED_NO_MATCHING_ABIS` 拒绝纯 ARM64 包，`1` 时同步为 `x86_64,arm64-v8a` + `libndk_translation.so` 并交叉编译纯 `EM_AARCH64` `WsaBenchArm64.apk` 与交互式 `WsaArm64Showcase.apk`）；`WsaBridge` `0x0001 Hello` 与 `wsa-ctl status` 增补 `supportedAbis` / `nativeBridge`；同时修复 `ZeroCopyHub::Stop()` / `DaemonRpcServer::Stop()` 同步命名管道 `CancelSynchronousIo` 退场竞态；
  - **三方同源 Clang `-O3` 性能 Benchmark 与实测通过（2026-12-31，普通用户 Medium Integrity、0 ADB）**：共享单份 C++17 核心 `aosp-overlays/wsa-tests/bench/jni/wsa_bench_core.h`（含 `BenchOpaqueZero` + `BenchDoNotOptimize` 防 DCE 屏障与 `RunGemmTileKernel` `__restrict` 向量化核），编译 `host/bench/wsa-bench-host.exe`（`clang-cl /clang:-O3`）、`WsaBenchX86_64.apk`（纯 `EM_X86_64`）与 `WsaBenchArm64.apk`（纯 `EM_AARCH64`），`tools\probe-whp-g4.ps1` 全项 PASS：
    1. **CPU 五项同源基准（五项跨架构校验和与 SHA-256 100% 一致）**：`int_branch` `1484.02` vs `1343.41` (90.5%) vs **`833.58 Mops/s`** (转译达 WSA `x86_64` **62.0%**)、`fp32_gemm_256` `38.14` vs `24.72` (64.8%) vs **`24.56 GFLOPS`** (**99.4%**，JIT 预热 `8.50 ms → 4.10 ms`)、`fp64_gemm_192` `20.09` vs `12.11` vs **`13.07 GFLOPS`** (**107.9%**，JIT 预热 `13.77 ms → 3.25 ms`)、`simd_f32x4`（SSE2 ↔ NEON）`45.66` vs `43.33` (94.9%) vs **`27.30 GFLOPS`** (**63.0%**，JIT 预热 `6.46 ms → 3.23 ms`)、`lz_sha256` `703.92` vs `698.00` (99.2%) vs **`371.55 MiB/s`** (**53.2%**，预热 `58.09 ms → 48.45 ms`)；
    2. **3D 图形渲染与跨进程 GPU 零拷贝（`1280×720` 同 27 立方体 8 谐波着色器，`cpuCopyBytes=0`）**：60 Hz 三端均为 **`60.00 fps`**（WSA `arm64-v8a` GPU 交接 P50/P95 **`0.274 / 0.370 ms`**，宿主 CPU `0.78%`），120 Hz 三端分别为 `120.00` / `120.01` / **`120.01 fps`**（WSA `arm64-v8a` P50/P95 **`0.296 / 0.402 ms`**，宿主 CPU `0.54%`），纯 ARM64 `libvulkan.so` 直通 `Virtio-GPU GFXStream (Intel(R) Arc(TM) 140V GPU)` + `AHardwareBuffer` 校验通过；
    3. **纯 `arm64-v8a` 代表性交互应用（`WsaArm64Showcase.apk`）与回归**：开始菜单快捷方式/双尺寸 `.ico`、NEON 物理步进、GKI `binfmt_misc` 独立 `EM_AARCH64` 子进程执行（`rc=0`）、中文 IME 输入（SHA-256 + `zlib` CRC32 驱动 3D 着色）、拖拽旋转/滚轮缩放、多比例动态 resize、与原生 `x86_64` 双栏 `Settings` 同屏多窗无串扰、SELinux `Enforcing`、0 AVC；同构建 C1 **26/26 PASS**、F3 PASS、G3b PASS；经用户本次指定的独立 Review 模型完成两轮代码合规与模拟真人实机交互审查闭环并给出明确 **PASS**。证据见 [交接记录](status.md#g4whp--2026-12-31--通过)。

- [x] **G5：MSIX 安装包打包与只读系统盘分离（暂不上架 Microsoft Store）。** 依赖：G1–G3b（也可先于 G4 独立推进）。验收：基于最新 `user` 发行态的 D1/E1 回归 + MSIX 本地侧载安装/升级保数据/卸载清理实机通过 + 独立 Review 闭环 PASS。
  - **100% 只读 `os.img` 架构改造与发行构建**：`tools/package-whp-aosp.sh` 将可写 `metadata`（64 MiB ext4）/`misc`/`frp` 迁入独立稀疏 `userdata.img`（`4280 MiB` GPT，`00:02.0`），使 `os.img`（`2640 MiB` GPT，`00:01.0`）仅含 8 个不可变 EROFS 分区（`os_readonly=1`）；`VmSupervisor` 仅对 `os_readonly=1` 以 `--block path=...,ro=true,sparse=false` 直接只读挂载 `C:\Program Files\WindowsApps\<Package>\images\os.img`（零 2.6 GiB 复制），并在 `LocalState\disks\userdata.img` 缺失时通过 `FSCTL_SET_SPARSE` + 临时文件原子初始化（含读错/短读校验），`user` 发行态关机优先 `crosvm powerbtn` 安全卸载 `/data` 再兜底 `crosvm stop`；
  - **MSIX 打包、路径适配与非虚拟化开始菜单集成**：新增 `host/core/PackagePaths.{h,cpp}`（适配 `Package.Current.InstalledLocation`、`ApplicationData.Current.LocalFolder` 与基于 `GetFileAttributesW` 的版本稳定 `AppExecutionAlias` 解析）、`host/msix/AppxManifest.xml.in`（`WsaApp`/`WsaCtl`/`WsaDaemon` 独立 `AppExecutionAlias`、`.apk` `FileTypeAssociation`、`wsa-toast` `Protocol`、`rescap:runFullTrust` + `rescap:unvirtualizedResources` + `desktop6:FileSystemWriteVirtualization=disabled` 及自动生成全部 23 项 Windows App SDK `inProcessServer`）与 `tools/msix/{new-wsa-dev-cert,build-wsa-msix,install-wsa-msix,uninstall-wsa-msix}.ps1`（严格仓库外私钥/输出边界拦截、兼容 PowerShell 5.1/7 共存环境、打包完整 `crosvm` 运行时与伴随 DLL、严格 `MakeAppx` Schema 校验与 SHA-256 Authenticode 签名）；
  - **WHP 前置检测与高 DPI WinUI 3 引导界面**：新增 `host/core/WhpPreflight.{h,cpp}`（经 `LOAD_LIBRARY_SEARCH_SYSTEM32` 查询 `WinHvPlatform.dll!WHvGetCapability(HypervisorPresent)`，支持 `--simulate-whp-missing` / `WSA_SIMULATE_WHP_MISSING=1` 与一键打开 `OptionalFeatures.exe`）、`wsa-ctl preflight` 子命令与高 DPI 自适应暗色主题 WinUI 3 引导窗口（含一键打开 Windows 可选功能、复制管理员 PowerShell 开启命令及离屏截图验证）；
  - **实测通过、最新 `user` 回归与独立 Review 闭环（2026-12-31，普通用户 Medium Integrity、0 ADB）**：最新 `aosp_whp_x86_64-cp4a-user`（`audit-whp-release.sh` 8/8 PASS）上 `probe-whp-d1.ps1` **PASS**（C1 26/26、`os_readonly=1` 零改写切换 `AMBER → GREEN`、C3 双窗 `46.78 fps / P95 0.32–0.38 ms`）、`probe-whp-e1.ps1` **PASS**（60 Hz `60.003 fps` / 120 Hz `120.000 fps` / P95 `0.40–0.41 ms` / 6 轮双窗 3D 无泄漏）、`probe-whp-g5.ps1` **PASS**（`WsaWhp_1.10.0.0_x64.msix` `1.18 GiB` `Valid` 签名、普通用户侧载冷启 `24.99 s` 直挂 `WindowsApps\...\os.img` `ro=true` 且 `LocalState` 零复制、`v1.10.0.0 → v1.10.1.0` 原地升级无损保留 `userdata.img` 与稳定别名 `.lnk` 且 `WsaDexProbe` `AMBER → GREEN` `run=2`、`Remove-AppxPackage` 卸载零残留）；经用户本次指定的独立 Review 模型完成代码合规审计与模拟真人实机交互（含 `--packaged-entry` 启动引导、真实 `.lnk` `os.startfile` 启动、打包 `.apk` 与 `wsa-toast://` 激活及原地升级复验）并给出明确 **PASS**。证据见 [交接记录](status.md#g5whp--2026-12-31--通过)。

- [ ] **G6：真实物理硬件边界复验（当前本机缺对应物理外设，按规范记为阻塞，不得标成通过）。** 依赖：具备对应物理设备；前置硬件探测见 `tools/probe-whp-g6-hardware.ps1` 与 [交接记录](status.md#g6whp--2026-12-31--阻塞缺对应物理硬件按规范保留未完成-)。
  - **阻塞（DRR / 60 Hz 态）**：关闭 DRR 后的物理固定 120 Hz 显示器 DWM 锁相实测（当前实测 `dwmComposeHz=60`，不强改宿主显示设置）；
  - **阻塞（缺独显/双卡）**：NVIDIA / AMD 独立显卡及核显+独显双卡机实机跨卡 `AdapterLuid` 自动重绑与热路径复验（当前仅单卡 `Intel(R) Arc(TM) 140V GPU`）；
  - **阻塞（缺触控屏/数位笔与多屏）**：实体多点触控屏 / 数位笔硬件手势体验（当前 `SM_DIGITIZER=0`、`GetPointerDevices=0`）与跨不同缩放比多显示器拖动复验（当前仅 1 块活动显示器）。

---

## H. 发行瘦身、插件化扩展生态、设置中心与多媒体外设直通（v3）

> 在 A1–G5 已验证的 WHP + 跨进程 GPU 零拷贝 + MSIX 只读系统盘基线之上，按低风险、逐项可验收顺序推进 v3 五项计划。全程保持普通用户（Medium Integrity）、0 ADB、SELinux `Enforcing`、0 H.264/CPU 像素拷贝，严禁向 Git 仓库提交任何闭源二进制、Google APK、签名私钥或镜像产物；每项完成后均须经用户本次指定的独立 Review 模型完成代码合规与模拟真实人类实机操作闭环审查。

- [ ] **H1：MSIX 安装包瘦身与运行时洁净化（Release `r8Brain.dll` + 压缩 `userdata.img.gz` 模板）。** 依赖：G5。验收：H1 专项验收（0 Debug CRT DLL、安装后 `WindowsApps` 体积 `< 3.2 GiB`、首次冷启流式解压稀疏 `userdata.img`、原地升级保数据）+ G2 音频回归 + G5 打包回归 + 独立 Review 闭环 PASS。
  - **消除运行时 Debug CRT 依赖**：在 `tools/whp/build-whp-runtime.ps1` 与 `runtime-patches/crosvm/` 中固化从开源 `r8brain-free-src`（校验锁定版本 SHA-256）以 Release 编译 `r8Brain.dll` / `r8Brain.lib` 并链接入 `crosvm.exe`，彻底清除 `ucrtbased.dll` 与 `vcruntime140d.dll`，使运行时与 MSIX `runtime\` 实现 **0 个 Debug CRT DLL**；
  - **MSIX 压缩 `userdata.img.gz` 模板与首次流式稀疏解压**：`tools/msix/build-wsa-msix.ps1` 将空白 `userdata.img` 模板无损流式压缩为 `images\userdata.img.gz` 并写入元数据摘要；`VmSupervisor::InitializeSparseUserdataIfMissing` 兼容识别 `userdata.img.gz`（同时向后兼容未压缩 `userdata.img`），首次启动时流式解压并跳过全零块写入带 `FSCTL_SET_SPARSE` 的 `LocalState\disks\userdata.img`（含原子 `.init_tmp` 重命名与校验），将安装后 `WindowsApps` 实际磁盘占用从 `~6.9 GiB` 降至 `~2.7 GiB`。

- [ ] **H2：纯 Windows 可选只读扩展盘架构（`LocalState\addons\` + `overlayfs`）与在线 ARM64 转译插件。** 依赖：H1。验收：H2 专项验收（无 WSL 纯净 `x86_64` MSIX 拒绝纯 ARM64 APK → 纯 Windows 下载构建 `arm64-addon.img` 并重启生效 → 运行纯 `arm64-v8a` 探针与交互应用 → 一键卸载还原纯 `x86_64`）+ C1 / G5 回归 + 独立 Review 闭环 PASS。
  - **来宾早期只读扩展盘与 `overlayfs` 挂载**：在 `aosp_whp_x86_64` 的 `BoardConfig.mk`、`init.wsa_whp.rc` 与 SEPolicy 增配可选只读第 3 块 VirtIO 块设备（`00:03.0`，只读挂载不改写不可变 `WindowsApps\...\os.img`），在 `zygote` 与 `PackageManagerService` 启动前将其 `system/` 与 `product/` 子树通过 GKI `overlayfs` 只读叠加至 `/system` 与 `/product`，并动态加载扩展属性与 `binfmt_misc`；
  - **零 WSL 依赖的纯 Windows 扩展管理器与 `wsa-ctl addon`**：在 `host/core/` 与 `wsa-daemon` 实现纯 Windows 在线下载（自动复用宿主系统代理、显式用户确认、SHA-256 校验）、官方 Google Android SDK `x86_64-37.x` 镜像解析提取与带 `security.selinux` 扩展属性的只读 `LocalState\addons\arm64-addon.img` 确定性打包，暴露 `wsa-ctl addon {status,install,enable,disable,uninstall}`，且扩展盘位于 `LocalState\addons\` 跨 MSIX 升级自动保留。

- [ ] **H3：可选精简 Google Play + GMS 插件、按应用自动识别启停与空闲换出磁盘内存治理（协议 v1.11）。** 依赖：H2。验收：H3 专项验收（纯 Windows 安装/卸载 `gms-addon.img`、Play Store 零拷贝拉起、无 GMS 应用保持禁用、需 GMS 应用自动唤醒与引用计数、两阶段冷冻换出 `< 100 ms` 温恢复与自动停用 0 RAM 量化对比、单应用 3 态覆盖）+ C1（v1.11）回归 + 独立 Review 闭环 PASS。
  - **纯 Windows 官方来源精简 GMS 扩展盘（零闭源入库）**：复用 H2 扩展盘架构，支持在用户显式同意下从官方 Google Android SDK `google_apis_playstore`（`API 37 x86_64`）目录在线提取最小 Pico/Core 集（`PrebuiltGmsCore`、`Phonesky`、`GoogleServicesFramework` 及最小 `privapp-permissions` / `sysconfig`，剔除 `Velvet`/Wellbeing/AndroidAuto/SetupWizard 等冗余组件）封装为 `LocalState\addons\gms-addon.img`（并与 `arm64-addon.img` 兼容合并挂载），支持一键完整卸载；如实记录 Play Integrity（`MEETS_DEVICE` / `STRONG_INTEGRITY`）认证边界；
  - **按应用自动探测与两阶段渐进式内存治理**：`WsaBridge`（协议 v1.11）在启动应用前扫描 APK 元数据（`com.google.android.gms.version`、GMS 权限与 Google 包名）并结合单应用 3 态持久化策略（`auto` / `force_on` / `force_off`）与活跃 GMS 窗口引用计数控制启停：
    1. **阶段 1（空闲 ~30 s）**：通过 Android **cgroup v2 Freezer** 冷冻 `GmsCore` 进程组 + 来宾 `zram` 磁盘回写 / `process_madvise(MADV_PAGEOUT)` 与宿主 `EmptyWorkingSet` 将匿名页换出至磁盘，保留主进程存活以实现 `< 100 ms` 温恢复；
    2. **阶段 2（深度空闲或无活跃窗口）**：自动 `pm disable` 停用 `GmsCore` / `Phonesky`（0 进程、0 常驻内存、0 后台唤醒）并触发宿主工作集回收。

- [ ] **H4：原生 WinUI 3「WSA 设置中心」界面。** 依赖：H3。验收：H4 专项验收（托盘/启动器/开始菜单/`wsa-ctl settings` 多入口打开、4 大分页高 DPI 暗色主题离屏视觉校验、实时开关/插件管理/单应用 GMS 策略/内存与桌面配置闭环生效与持久化）+ 独立 Review 闭环 PASS。
  - 在 `host/window-host/` 内置多页 `NavigationView` 暗色主题高 DPI 自适应设置中心：
    1. **扩展插件**：ARM64 与 Google Play 状态、一键下载安装/启用/停用/卸载、实时进度与磁盘占用；
    2. **应用与 GMS 策略**：已装应用列表、逐应用 `自动 / 始终启用 / 始终禁用` GMS 切换、启动与卸载；
    3. **性能与内存**：CPU 核心数、内存上限、空闲回收与 GMS 冷冻/停用阈值、宿主/来宾内存与显存实时遥测及一键回收；
    4. **桌面与系统**：平板/手机默认窗口模式、共享目录路径与打开按钮、网络与代理状态、音频端点状态与热重绑、一键导出诊断日志包。

- [ ] **H5：硬件视频解码加速（DXVA/D3D11VA → Android MediaCodec）与 Windows 摄像头 / 手柄直通。** 依赖：H3。验收：H5 专项验收（1080p/4K 硬件解码零掉帧与软/硬解 CPU 量化对比、Media Foundation 摄像头虚拟 Camera2 链路与真实外设/合成源兜底、XInput/DirectInput 手柄跨窗口隔离注入与模拟控制器实测）+ C1 / F3 / G5 回归 + 独立 Review 闭环 PASS（若本机缺物理摄像头/物理手柄，须按规范如实记录硬件边界）。
  - **硬件视频解码直通**：构建 D3D11VA/DXVA 硬件解码桥接至 Android MediaCodec / Codec2（面向 H.264/HEVC/VP9/AV1 播放场景，严守主窗口合成路径零 H.264 编码与零 CPU 拷贝原则），量化对比软解与硬解 CPU 占用及丢帧率；
  - **Windows 摄像头直通**：基于宿主 Media Foundation 采集枚举经同用户私有通道接入来宾虚拟 Camera2 HAL（含无物理摄像头时的合成测试帧回退与真实摄像头探测）；
  - **Windows 手柄直通**：在 `wsa-daemon` / `wsa-window-host` 轮询 XInput/DirectInput 经宿主桥协议注入 `WsaBridge` `SOURCE_GAMEPAD` / `SOURCE_JOYSTICK`（按窗口隔离、零串窗），提供自动化模拟手柄验收与物理手柄实测探测。

# 架构与技术决策

> **架构路线（2026-12-29 修订）：** 本项目采用 **Windows 11 x64 Hyper-V WHP（`WinHvPlatform.dll`）+ `crosvm` + `virtio-gpu / gfxstream` → 跨进程 Win32 NT Handle + Fence 零拷贝 WinUI 3 `SwapChainPanel`** 架构。早期 Hyper-V Gen 2（H.264 软编 + 硬件解码，A1–D1 PASS）基线保留于 Git 标签 `milestone/hyperv-gen2-d1-pass`（`a6848e2`），原 GPU-P 方案（`docs/gpu-p-design.md`）因缺少普通宿主进程可用的跨 VM 共享显存导入 ABI 而停止，本文以 WHP 零拷贝架构为现行基线。

## 基线

| 决策 | 选择及边界 |
|---|---|
| AOSP | 固定官方 `android-17.0.0_r2`；同步后保存锁定每个项目提交的 manifest（SHA-256 `b8f54f6ecc...`）。更新基线时记录平台标签、内核版本和迁移验证结果。 |
| 参考设备 | `aosp_cf_x86_64_only_phone`，开发使用 `userdebug`。在 Linux/KVM 上验证 Framework 行为；不直接作为最终产品发布镜像。 |
| 产品设备 | 新建 **`aosp_whp_x86_64`**（位于 `aosp-overlays/wsa_whp_x86_64/`），保留 Cuttlefish 原样并通过 `tools/verify-aosp-tree.sh`。复用官方 AOSP 17 GKI `6.18.32` 内核与 VirtIO/minigbm/ranchu HWC3/vulkan.ranchu/ANGLE 硬件图形栈，剥离 Cuttlefish 宿主守护 HAL（`CuttlefishService`、`lights-cuttlefish`、`oemlock`、`sensors-multihal`、`threadnetwork`、`bt_hci`、`rild`、camera/fingerprint/NPU/Wi-Fi 等）。 |
| D1 发行构建 | 发行目标使用 `aosp_whp_x86_64-cp4a-user`。保留 Framework/ART/Binder/图形/输入/PackageInstaller/WebView，`wsa_excluded_hardware.xml` 显式撤销 handheld 模板的错误 feature；`user` 包默认不含 host ADB、probe APK、`adbd` APEX、TCP 5555 或串口调试入口；`WsaBridge` 只获只读 `selinuxfs` 访问并在 `Hello` 报告真实 enforcing 与安全状态。 |
| 虚拟机与隔离 | Windows 11 x64 + **Hyper-V WHP（`WinHvPlatform.dll`）**，由原生 Windows x64 `crosvm.exe`（从 AOSP 17 `external/crosvm` 锁定 commit 构建）以 `run-mp --hypervisor whpx` 运行。**进程分离**：`crosvm.exe`（含 `gfxstream_backend.dll` 与 `libslirp-0.dll`）与 WinUI 3 窗口宿主为独立进程，全程在 **普通用户（Medium Integrity）** 权限下运行，无需管理员令牌。 |
| 引导与存储 | 采用 `crosvm` 直接 Linux 内核引导（`kernel` + 合成 `initrd.img` 尾部附 Linux `#BOOTCONFIG\n`），不依赖 U-Boot/GRUB 或单机关闭 Secure Boot。两块独立 VirtIO 原始 NTFS 稀疏 GPT 磁盘固定 PCI 地址（`00:01.0` OS 盘含 `super/boot/vendor_boot/init_boot/vbmeta/metadata/misc/frp`；`00:02.0` 独立 `userdata` 盘），fstab 与 SELinux 引用 `/dev/block/by-name/*`。D1 更新仅替换 OS 盘系统分区，保留 `metadata/misc/frp` 与独立加密 `userdata`（FBE AES-256-XTS/HCTR2 + `keymint.rust_nonsecure`）。 |
| 图形与硬件加速 | 来宾使用 `virtio-gpu` + `minigbm` Gralloc + `ranchu HWC3`（`DisplayFinderMode=drm`）+ `vulkan.ranchu` + `ANGLE`（`androidboot.hardware.egl=angle`, `androidboot.hardware.vulkan=ranchu`, `androidboot.hardware.gltransport=virtio-gpu-asg`, `androidboot.cpuvulkan.version=0`）。宿主 `gfxstream_backend.dll` 以 `GuestVulkanOnly: enabled` 直连 Windows 原生 `vulkan-1.dll`（实测 Intel Arc 140V Vulkan 1.4），无需宿主 EGL/ANGLE DLL，彻底告别 SwiftShader 与软件渲染。 |
| 跨进程零拷贝呈现 | **核心路径（替代原 H.264 与 GPU-P E2）**：独立 WinUI 3 进程（`D3D11.4` + `DXGI` `FLIP_DISCARD` + `SwapChainPanel`）为每个 Android 显示器创建 3-slot 共享 `ID3D11Texture2D`（`DXGI_FORMAT_B8G8R8A8_UNORM`, `D3D11_RESOURCE_MISC_SHARED_NTHANDLE \| D3D11_RESOURCE_MISC_SHARED`）与 2 个共享 `ID3D11Fence`（`vkDoneFence`、`d3dDoneFence`），并在握手阶段经 `WsaZcAttachReqV2`（`"WSA4"`）交换 `VkPhysicalDeviceIDProperties::deviceLUID` 与 `DXGI_ADAPTER_DESC::AdapterLuid`，必要时经 `IDXGIFactory4::EnumAdapterByLuid` 自动重绑 D3D11 至同一 GPU（兼容多显卡/独显+核显机型），再经同用户 `DuplicateHandle` 将私有未命名 NT Handle 交付 `crosvm` 内 `gfxstream_backend.dll`（`WsaZeroCopySink`）。`gfxstream` 通过 `VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT` 与 `VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT`（时间线信号量）导入显存与 Fence。每帧仅在 GPU 上 `vkCmdBlitImage` 并 signal `vkDoneFence`，经 Named Pipe 发送 24 字节元数据；WinUI 3 呈现线程在 GPU 上 `Wait(vkDoneFence)` → `CopyResource` → 单调递增 `Signal(d3dDoneFence)` → `SwapChain->Present`。**0 字节像素过 IPC、0 CPU 回读、0 H.264 编解码**，且在邮箱跳帧时预先单调释放旧序号，数学保证跨 GPU 零死锁。 |
| 网络接入与动态同步（F5） | Windows `crosvm run-mp` 内置用户态 **`libslirp`（`libslirp-0.dll`）** NAT（子网 `10.0.2.0/24`，网关 `10.0.2.2`，DNS `10.0.2.3`，DHCP `10.0.2.4+`），普通用户即可工作，无需创建 Hyper-V vSwitch 或管理员权限；始终保持 `disable_access_to_host=true`（禁止来宾直连任意宿主回环端口）。在此之上 F5 通过 `whp-net-dynamic.patch` 实现三项动态适配：1）`slirp` worker 拦截 `10.0.2.3:53` 并按 Windows 当前活跃默认路由网卡 DNS（`GetBestInterface` + `GetAdaptersAddresses`）实时转发并支持 `WSA_SLIRP_CTRL_PIPE` 热刷；2）`device_virtio_net` 协商 `VIRTIO_NET_F_STATUS` + `BACKEND_REQ` 并通过 `WSA_NET_CTRL_PIPE` 驱动来宾 `eth0` 载波通断与切网脉冲；3）`wsa-daemon` `NetworkMonitor` 监听宿主路由/网卡/系统代理变化，经 `\\.\pipe\<host-guid>\vsock-22357` 单目标白名单隧道与协议 v1.8 `SetNetworkConfig` 同步到 `WsaBridge` IPv4 `127.0.0.1:18080` + `Settings.Global.HTTP_PROXY`。 |
| 宿主权限与本地桥 | 彻底摆脱原 Hyper-V Socket `AF_HYPERV` 必须管理员令牌（`WSAEACCES`）的限制。Windows `crosvm` 通过 `--host-guid <GUID> --vsock cid=3` 将来宾主动拨出的 `AF_VSOCK(VMADDR_CID_HOST=2, port=P)` 直接桥接到同用户 Medium Integrity 宿主 Named Pipe `\\.\pipe\<GUID>\vsock-<P>`；另可选 `virtio-console` Named Pipe 作为补充诊断/辅助通道。`WsaBridge` 与宿主桥全程非管理员、零 ADB 通信。 |
| 常驻守护进程与空闲内存回收（F3） | 无 WinUI 依赖的普通用户守护进程 `wsa-daemon.exe` 托管 `crosvm.exe` 进程树（Job Object `KILL_ON_JOB_CLOSE`）、独占唯一 `WsaBridge` 长连接与 `GeometryTxEngine`，通过本地 Named Pipe（`PIPE_REJECT_REMOTE_CLIENTS`）为按需拉起的 `wsa-window-host.exe`、系统托盘/应用启动器与 `wsa-ctl.exe` 提供统一 RPC；关全部 Android 窗口时 UI 进程自动退出而 VM 保持热驻（二次开窗 < 1 s）。来宾开机自动加载 GKI `virtio_balloon.ko`，空闲时 `MemoryGovernor` 经 `crosvm` 控制管道触发 WHPX `WHvUnmapGpaRange` + `OfferVirtualMemory` 充气并调用 `EmptyWorkingSet` 归还宿主物理页，新开应用前同步放气回 `0 MiB` 恢复满额内存。 |
| 宿主窗口与高 DPI | Windows 端延续解包、自包含 x64 **WinUI 3 Window + C++/WinRT + `SwapChainPanel` + D3D11.4/DXGI**（完全移除 Media Foundation `mfplat`/`mfcore` 依赖）。进程声明 Per-Monitor V2，swapchain backbuffer 匹配 HWND 物理像素并设置 `IDXGISwapChain2::SetMatrixTransform(1 / CompositionScale)` 消除 XAML 二次缩放裁切；`CompositionScaleChanged` 即时更新矩阵，Android density 固定初始值不被宿主 DPI 覆盖。 |
| 多窗口零拷贝（C3） | `crosvm` 暴露最多 16 个 `virtio-gpu` 硬件 scanout 并支持动态 `AddDisplays`/`RemoveDisplays`/`hidden=true` 与独立 `refresh-rate`；每个 WinUI 3 `WindowRuntime` 对应独立 Android `displayId`、独立 `WsaZeroCopySink` 共享纹理 NT Handle 环、独立焦点门控与输入路由（`displayId` + 目标 UID + `geometryVersion`）。Resize 触发真实 Android 显示几何变更与新代际共享纹理重建，不拉伸旧帧；关闭时精确回收 task、display 与 GPU 纹理/Fence。 |
| 来宾锁屏 | 产品属性设置 `ro.lockscreen.disable.default=true`，全新 userdata 上不显示锁屏以免默认显示器进入 sleeping 阻断启动；会话访问控制由 Windows 登录会话与同用户私有 Named Pipe / 未命名 NT Handle 负责。 |
| 首版范围边界与 v2 路线决策 | 首版（至 E1）及 F1–F5 已验证基线支持纯 DEX、x86_64 原生 JNI、WebView、GLES 3.2 与 Vulkan 1.4 硬件渲染、多窗口零拷贝高刷显示、常驻守护进程/内存回收、原生多点触控/触控笔与动态网络同步；v2 计划（[实施计划](implementation.md#g-v2-桌面互通生态扩展与-msix-打包发行规划中)）中：1）**ARM64 转译（G4）已选定路线 1**——Android 原生 `NativeBridge` + 外部脚本导入匹配版本的 Google `libndk_translation`（Berberis ARM64，不将闭源二进制入库），仅覆盖主流 64 位 `arm64-v8a` 并保留原生 x86_64 ART 与零拷贝图形栈，配套 Host / WSA `x86_64` / WSA+`arm64-v8a` 三方基准对比；2）**MSIX 打包（G5）**优先面向本地/侧载分发（拆分只读 `os.img` 与 `LocalState` 可写用户数据，暂不纳入 Microsoft Store 审核）。 |

## 分层

- **WHP 虚拟化与设备层**：Windows `WinHvPlatform.dll` + `crosvm.exe`（多进程 broker：`main`、`block`、`net`、`slirp`、`vsock`），直接加载 AOSP GKI `6.18.32` 内核与 VirtIO 驱动，普通用户权限启动，零管理员特权。
- **GPU 与零拷贝画面层**：来宾 `SurfaceFlinger` / `ranchu HWC3` / `minigbm` / `vulkan.ranchu` / `ANGLE` → `virtio-gpu` → 宿主 `gfxstream_backend.dll`（原生 `vulkan-1.dll`）→ `WsaZeroCopySink`（`D3D11_TEXTURE` NT Handle + `D3D12_FENCE` 时间线信号量）→ 独立 WinUI 3 `SwapChainPanel`（D3D11.4 + DXGI `FLIP_DISCARD`）。无任何 H.264 编解码器或逐帧 CPU 拷贝。
- **AOSP 集成层**：平台签名、非 privileged 的 `system_ext` 常驻应用 `WsaBridge`（独立 SELinux 域 `wsa_bridge_app`），内部拆分为 `BridgeSession`、`WindowRegistry`、`DisplayCoordinator`、`TaskController`、`InputRouter`、`ProxyTunnel`、`ClipboardController`、`SharedFolderController`、`WsaSharedDocumentsProvider`（`org.wsa.bridge.shared`）与无界面 `WsaImeService`，实现宿主桥协议 v1.9（含 `ListApps`、单向二进制 `FastInput`/`FastTouchMove`、多点触控/触控笔 `kind="touch"`、`SetNetworkConfig` 隔离系统代理同步、双向纯文本剪贴板同步及严格隔离在 `/storage/emulated/0/Download/WindowsShared` 的受控文件共享）、PackageInstaller 安装、按 `displayId` 启动与销毁 task、动态几何协调与按独占硬件 `displayId` 隔离的键鼠/多指触控/触控笔/IME 输入注入。
- **Windows 宿主层**：共享无 UI 核心库 `host/core/`（`BridgeProtocol`、`DisplayControl`、`NetControl`、`GeometryTxEngine`、`ZeroCopyCore`、`DaemonRpc`）；常驻守护进程 `host/daemon/wsa-daemon.exe`（`VmSupervisor`、`MemoryGovernor`、`NetworkMonitor` + `ScopedProxyForwarder`、`ClipboardSync`、`SharedFolderSync`、`BridgeGateway`、`TrayIcon`）与薄 CLI `host/ctl/wsa-ctl.exe`（含 `net`、`clipboard`、`shared` 及实时零拷贝纹理 `screenshot` / 交互注入子命令）；统一单/多窗 WinUI 3 宿主 `host/window-host/`（`AndroidWindow` + `WindowHostApp`，支持独立与守护进程按需挂载模式及原生 App Launcher）驱动每个独立 `HWND`、共享纹理环、PMv2 高 DPI 矩阵、键鼠/滚轮/多点触控与触控笔（含压感、接触椭圆、倾角与橡皮擦）/TSF 中文 IME 与单向 `FastInput`；自动化验收剥离在 `host/tests/AcceptanceSuite.cpp`；.NET 10 `Wsa.Host.Bridge` / `wsa-hostctl` 提供 C1 协议验收。上游补丁以标准 unified diff 保存在 `runtime-patches/{crosvm,gfxstream}/`。

## 窗口契约

每个受管 WinUI 3 `HWND` 对应一个独立 Android 应用 task 与独立硬件合成 `displayId`；任务内弹窗与 Activity 仍由 Android 管理。`windowId` 由 Windows 分配；`taskId` 与 `displayId` 由来宾分配。所有运行时状态、共享纹理环、Fence 与输入门控均按 `windowId` 严格隔离。

| 宿主动作 | 契约 |
|---|---|
| 打开 / 关闭窗口 | 为窗口准备独立显示目标与零拷贝共享纹理环，在目标 `displayId` 启动 task（拒绝回落到默认屏）；关闭时回收该窗口的 task、显示目标与全部 GPU 共享纹理/Fence，不影响其他窗口。 |
| 调整大小 / DPI | 用物理客户区像素尺寸更新 Android 显示几何与共享纹理代际（拖动合并，结束后必提交最终尺寸）；帧与输入严格绑定 `geometryVersion`，不以像素拉伸冒充 resize。 |
| 最大化 / 全屏 | Windows 管理最大化与无边框全屏并保留还原位置/尺寸；来宾按新客户区几何重排布局，不破坏其他窗口。 |
| 刷新率跟随 | Android 显示器 VSync 频率与宿主 WinUI 3 呈现节奏跟随显示器刷新率（支持 60 Hz 与 120 Hz）。 |
| 方向与锁竖屏 | 尊重应用方向约束；锁竖屏应用保持 portrait 布局与合理留边，不横向拉伸。 |
| 焦点 / 最小化 | 按绑定 `displayId` + 目标 UID 路由键鼠；失焦清理按键/按压状态；最小化保留 task，恢复后即时恢复零拷贝画面。 |

完整控制消息、帧格式与错误码见 [宿主桥协议](protocol.md)。

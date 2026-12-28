# 架构与技术决策

## 基线

| 决策 | 选择及边界 |
|---|---|
| AOSP | 固定官方 `android-17.0.0_r2`；同步后保存锁定每个项目提交的 manifest。更新基线时记录平台标签、内核版本和迁移验证结果。 |
| 参考设备 | `aosp_cf_x86_64_only_phone`，以该标签实际列出的 release 配置为准，开发使用 `userdebug`。在 Linux/KVM 上验证 Framework 行为，不在 Hyper-V 上直接运行这套设备镜像。 |
| 产品设备 | 新建 `aosp_hyperv_x86_64`，单独维护产品配置、VINTF、init 与 SELinux 策略。为 Hyper-V 提供 UEFI 引导、内核、早期存储驱动和来宾 HAL；不假定 Cuttlefish 的 virtio 设备可直接替换。 |
| D1 发行构建 | 发行目标使用 `aosp_hyperv_x86_64-cp4a-user`。源码树保留 Framework/ART/Binder/图形/输入/PackageInstaller/WebView，但从 Cuttlefish phone 继承中关闭 camera、fingerprint、NPU、sensor、Wi-Fi、telephony、NFC、USB host、嵌套虚拟化和对应 emulation-only app；`wsa_excluded_hardware.xml` 显式撤销 handheld 模板的错误 feature。`user` 包默认不复制宿主 ADB 或 probe APK，adbd APEX、TCP 5555 和串口 logcat debug path 均不启用；开发 `userdebug` 行为保留。桥仅获只读 `selinuxfs` 访问，用 `Hello` 报告真实 enforcing 状态，不开放 shell。去掉 adbd APEX 后，只保留 ART/system_server 必需的同 SONAME runtime client/pairing libs，另保留无条件 JNI 注册所需的 GNSS Java class；不恢复 daemon、HAL 或调试入口。 |
| 虚拟机 | Windows 11 x64 + Hyper-V Gen 2。启动及系统镜像和独立 userdata VHDX 分离；启停与清理脚本只操作本项目创建的 VM 和磁盘。 |
| 启动探针 | B1 使用宿主附带的 WSL 6.18 内核验证 UEFI/VMBus/StorVSC/双 VHDX 设备层，仅作为开发基线；产品仍须构建或确认具备同等能力的 AOSP 内核，不把 WSL 内核视为发行依赖。 |
| 开发签名 | B1 未签名 GRUB/探针内核只在 `WsaHyperVB1` 单机关闭 Secure Boot。宿主安全策略不变；发行前必须建立独立 EFI 签名链或选择可信加载器。 |
| B2 产品内核 | AOSP `6.18.32` Hyper-V 内核内置 VMBus、StorVSC、NetVSC、vsock、输入、VKMS、BTF 和 system DMA-BUF heap。不能仅验证内核配置；Codec2 必须在 `/dev/dma_heap/system` 实际存在。 |
| B2/D1 存储 | system VHDX 使用稳定 GPT `PARTLABEL`：`system/product/system_ext/vendor/vendor_dlkm/odm/odm_dlkm/system_dlkm/metadata/misc/frp`；独立 userdata VHDX 的分区名为 `userdata`。fstab、FRP 和 SELinux 只引用 `/dev/block/by-name/*`。Hyper-V init 的小范围运行时补丁会识别 VMBus SCSI LUN，并为两块盘都建立全局 by-name 链接，不依赖 `sda/sdb` 探测顺序。D1 更新只替换 OS 分区 1–9；`metadata` 保存 FBE key，必须连同 `misc`、`frp` 从已运行 system VHDX 保留，不能整文件覆盖。 |
| B2 图形 | Hyper-V VKMS 只有 primary `card0`，没有 Cuttlefish 的 render node；仅 Hyper-V 产品将该节点标为 `gpu_device`，并保留 minigbm/HWC 文件、属性与 service contexts。Cuttlefish 参考产品标签不变。 |
| E1 GPU-P | Android 内核启用 Hyper-V synthetic PCI `PCI_HYPERV`、dxgkrnl 和 `/dev/dxg`；VM 预配 3 GiB low / 32 GiB high MMIO、guest-controlled cache 与宿主 partition budget。GPU-P vendor 路径排除 Cuttlefish Vulkan APEX，直接安装 `vendor/lib64/hw/vulkan.nexus.so`、libdxg/IGC/GMM；ANGLE 只在 `ro.hardware.vulkan=nexus` 下加载它。当前 Minigbm/Cros AHB native fd 不是 dxg resource fd，`QueryResourceInfoFromNtHandle` EINVAL 是 Gralloc 兼容阻塞，不能用私有 Vulkan image 或软件 buffer 代替。2026-12-29 选定方案 A：自研 DXG Gralloc（Nexus 导出 Vulkan 显存，`D3DKMTLock2` 提供 CPU 访问）、sync file 适配，以及 ranchu HWC3 no-op 主显示器；见 [GPU-P 技术方案](gpu-p-design.md)。 |
| E3 原始帧显示（计划） | GPU-P 构建中，每个窗口的虚拟显示器由 GPU 合成，WsaBridge 原生读取画面，并以 64×64 变化块经 `0x5754` 发送原始 RGBA，取代 H.264；宿主上传到 D3D11 纹理后，按所在显示器的 vblank 呈现。Android 主显示器刷新率取所有窗口刷新率的整数倍，因为 SurfaceFlinger 按主显示器刷新率的整数分频决定虚拟显示器帧率。该链路仍复制像素，不属于 E2 零拷贝。 |
| B2 网络探针 | Default Switch 的 HNS 隔离 guest→host/gateway；不要把宿主 HTTP listener 当作验收前提。B2 默认从 Windows 物理默认路由取下一跳，普通 APK 经 Guest NetVSC 发出真实 HTTP 请求，可由参数覆盖端点。 |
| C1 控制通道 | 来宾代理 `org.wsa.bridge` 是平台签名、非 privileged 的 `system_ext` 常驻应用，运行在独立 SELinux 域 `wsa_bridge_app`，在 `AF_VSOCK` 端口 `0x5753` 监听；宿主用 `AF_HYPERV` 连接 VM GUID 与映射出的服务 GUID。协议见 [宿主桥协议](protocol.md)。主机到来宾的连接不需要注册服务 GUID，因此不改动宿主注册表。 |
| C2 宿主窗口 | Windows 端使用 **WinUI 3 Window + C++/WinRT + `SwapChainPanel` + D3D11 + DXGI + Media Foundation 硬件 H.264 解码**。画面从硬件 MFT 输出到 D3D11 NV12 纹理，再经 video processor 和 DXGI composition swap chain 呈现；禁止用 `Image`/`SoftwareBitmap` 逐帧走 UI 线程。进程声明 Per-Monitor V2，swapchain backbuffer 使用 HWND 物理客户区；guest/source 则按比例下采样到 16 像素边界、单边不超过 2560（当前软件 AVC 已实测拒绝 2720、2800 宽度）。video processor 显式用完整 source/destination/output rect 填满 backbuffer，`IDXGISwapChain2::SetMatrixTransform` 同时按 `1 / CompositionScale` 抵消 WinUI 的第二次 DPI 缩放，保证实际 HWND 内容与 backbuffer 1:1；`CompositionScaleChanged` 会立即重设 matrix。Android density 属于 guest UI 约束，跨宿主 monitor 保持初始值，不随 Windows DPI 二次改写；只提交实际物理像素几何。raw HWND 几何每秒兜底一次，因此 maximize/presenter 事件丢失时也会提交真实 guest geometry。 |
| C2 画面与输入 | 来宾 `DisplayManager` 创建私有、可信、独立焦点的虚拟显示器，`MediaCodec` H.264 输出到 Surface；控制/输入走 `0x5753`，画面走独立 `0x5754`。首版编码按每像素/30 换算为约 1 Mbps，并用 5 秒 GOP；新流显式请求 sync frame。单窗口宿主现在协商 v1.3（保留 v1.2 动态几何语义），Windows 原生 resize/maximize/restore 经 `UpdateGeometry` 改变 Android display 和编码器代际，而不是缩放旧帧；v1.3 增加受限 Intent string extras 与无 ADB 安全状态。C2 在 control thread 停止/join 旧视频线程、在 UI thread 创建/销毁 D3D/MFT 代际，首帧等待最多 90 秒。视频接收保持阻塞，停止时用 atomic socket close 唤醒；AF_HYPERV 不使用 idle `SO_RCVTIMEO`，否则静态画面会被 `WSAECONNABORTED`。输入同时限定 `displayId`、目标 UID 与几何版本。C2 关闭时不回留 task、显示器和流。 |
| C2 性能后路 | 当前基线 4-vCPU、`720x1280 @ 320 dpi / 30 fps`：30.9 fps、0% 丢帧、P95 27.194 ms，已满足阈值，因此继续保留 D3D11 路径。若未来同场景数据显示 `WinUI 3`/`SwapChainPanel` 呈现为首要瓶颈，可换 D3D12 后端或纯 Win32 + DirectX；必须保留协议、独立 `displayId`/输入路由及替换前后数据。 |
| C3 多窗口生命周期 | `wsa-c2-window` 的 C3 分支使用一个控制连接和多个 `WindowRuntime`；每个 runtime 独立拥有 WinUI `Window/HWND`、`SwapChainPanel`、视频连接、D3D11/MFT 解码器、几何版本、焦点状态和性能计数。单窗口 C2 复用同一 v1.2 几何约束；C3 只额外负责多 runtime 的隔离。`UpdateGeometry` 保留 Android task/display，先准备新编码器，resize 时旧 virtual-display Surface 继续可见，随后直接原子替换为新 Surface，并关闭旧视频连接。pointer `move/up/cancel` 只在该 runtime 有真实 pressed 状态时发送；geometry transition 可等待 180 秒，首帧最多 90 秒，2 秒重启健康只要求 socket/decoder 未停止，避免静态 app 有首帧后因不继续动画而被误销毁；性能验收仍要求 10 秒连续帧。最后一个 HWND 保持到 UI-thread finalize，避免 WinUI apartment 已退出后再做关闭。 |
| 宿主权限 | Windows 只允许管理员级令牌连接 VM 的 Hyper-V Socket（非管理员令牌得到 `WSAEACCES`）。这是宿主侧的访问控制，不绕过：宿主代理以管理员身份或作为服务运行。影响：C2 的 WinUI 3 窗口客户端若以普通用户运行，须经由提升权限的宿主代理转发，而不是自行连接来宾。 |
| 来宾锁屏 | Hyper-V 产品设置 `ro.lockscreen.disable.default=true`：全新 userdata 上不显示 Android 锁屏。原因：锁屏会让默认显示器进入 sleeping，宿主启动的 Activity 立即被暂停、task 不可见；Windows 已负责会话锁定。影响：来宾自身不再有锁屏屏障，访问控制依赖 Windows 登录与 Hyper-V Socket 的管理员限制。已有 userdata 不受该属性影响。 |
| 首版 APK | 纯 DEX 或带 x86_64 原生库，且不强依赖 GMS、Play Integrity 或受保护媒体。未声明的硬件功能不承诺兼容。 |

## 分层

- **Hyper-V 设备层**：串口诊断；内核具备 Android 用户空间所需能力，并支持 VMBus、Hyper-V 存储/网卡和 vsock。启动存储与挂载所需驱动应在早期可用。使用来宾虚拟以太网，由 Windows 管理 Wi-Fi；不模拟扫描、SSID 或 Wi-Fi Direct。
- **AOSP 集成层**：用受限的系统服务创建显示器、管理 task、转发输入；来宾代理承载宿主协议。系统权限只授予需要它的组件，并按目标显示器检查调用。业务逻辑放在集成层，只有现有平台接口不足时才改 Framework。
- **Windows 宿主层**：VM 管理器负责创建、启停和镜像更新；WinUI 3 客户端管理窗口及用户操作，底层仍对应受管 HWND；宿主代理提供受控 RPC。C3 共享一个控制连接，但不会把 HWND、display、视频流、输入状态或统计数据合并。Hyper-V Socket 走宿主 `AF_HYPERV` 到来宾 `AF_VSOCK`，不依赖开放 ADB。
- **画面层**：C2/C3 使用 Annex-B H.264、D3D11/DXGI 硬件解码和 `SwapChainPanel`；来宾目前是软件 `MediaCodec` H.264 编码。采集/编码、跨 VM 传输和宿主呈现分别计时；每路画面带窗口/几何版本，16 帧实时队列可丢旧帧。几何变化先得到 guest 的实际版本，随后原子替换对应窗口的编码 Surface、重启视频连接和 MFT；其他窗口不重启。未授权或受保护表面不桥接，不依赖 GPU-P。

## 窗口契约

每个受管 `HWND` 对应一个 Android 应用 task 和独立虚拟显示器；任务内弹窗和 Activity 仍由 Android 管理。窗口主键由 Windows 分配；`taskId`、`displayId` 由来宾分配，不作为跨 VM 重启的持久标识。重连后通过新的会话重新同步映射，拒绝旧会话的事件和帧。C3 的所有运行时状态均按 `windowId` 隔离。

| 宿主动作 | 契约 |
|---|---|
| 打开 / 关闭窗口 | 创建输出 Surface 和虚拟显示器，再在目标显示器启动 task；关闭时回收该窗口的 task、显示器和流，不影响其他窗口。来宾拒绝在目标显示器启动时显式返回错误，不回落到默认屏。 |
| 启动可见性 | C2/C3 的虚拟显示器任务一旦出现在正确 `displayId` 即完成 `OpenApp`；`RunningTaskInfo.isVisible` 可能要等待宿主接入视频流，不把它当作控制阶段握手前提。C1 默认显示器仍等待可见；StreamHello、首帧和输入验收负责确认 C2/C3 真正可交互。 |
| 调整大小 / DPI | 用客户区像素尺寸和有效 DPI 请求调整显示器与输出 Surface；拖动时合并请求，结束后必发最终尺寸。来宾应答实际生效的几何和版本，帧与输入使用同一版本。 |
| 最大化 / 全屏 | Windows 分别管理最大化和无边框全屏，保留退出后的原窗口位置与尺寸；来宾收到新客户区几何。Android 沉浸模式独立，不强制隐藏系统栏。 |
| 旋转 | 区分宿主显示器方向变化与单个应用窗口的横竖布局切换。尊重应用方向限制；遇到不可调整或锁方向的应用，按比例留边，不拉伸。 |
| 焦点 / 最小化 | 按已绑定的 `displayId` 路由键鼠；失焦时清理按下状态。最小化可暂停画面，但不结束 task。客户区留边不转成应用点击。 |

协议定义 `Hello`、`OpenApp`、`UpdateGeometry`、`SetFocus`、`Input`、`CloseWindow` 和错误响应。消息有长度上限，控制请求有超时；未知主版本拒绝连接。来宾以 VM 会话和有效窗口映射约束操作，不提供任意 shell 或宿主文件访问。C1 使用 v1.0 默认显示器；固定 C2 可用 v1.1 独立 `0x5754` 画面；可 resize 的单窗口 C2 和多窗口 C3 使用 v1.2 动态几何与每窗流重启。`expectedGeometryVersion` 同时约束 `StreamHello` 与输入，防止 resize 期间旧连接或旧坐标进入新 display。完整格式见 [宿主桥协议](protocol.md)。

蓝牙、摄像头、音频、剪贴板和文件共享都不是首版窗口里程碑的前置条件。其中蓝牙若要兼容未修改 APK，需单独设计 Android 蓝牙栈接口；Windows 的高层 BLE API 不能直接充当 Android HCI 控制器。

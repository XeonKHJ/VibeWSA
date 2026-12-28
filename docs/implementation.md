# 实施计划

按依赖顺序执行。任务框仅在 [对应验收](verification.md) 已通过、证据已写入 [交接记录](status.md) 后勾选。

## A. 可重复构建与 Android 对照

- [x] **A1：准备环境、固定源码。** WSL、KVM、Hyper-V、`android-17.0.0_r2` 同步及 revision manifest 已通过；构建选择为 `aosp_cf_x86_64_only_phone-cp4a-userdebug`。证据见 [交接记录](status.md#a1--2026-12-23--通过)。
- [x] **A2：自编 Cuttlefish 和窗口行为探针。** `aosp_cf_x86_64_only_phone-cp4a-userdebug` 严格构建、Cuttlefish 启动、双显示器独立 task、真实配置回调、输入隔离、锁竖屏、纯 DEX、x86_64 JNI 与 WebView 均已通过；官方 host package 混合启动流程由仓库脚本固化。证据见 [交接记录](status.md#a2--2026-12-24--通过)。

A2 已提供 [测试夹具](../aosp-overlays/wsa-tests/README.md)。未裁剪的全量 AOSP 模块图在 30 GiB WSL 中无法完成分析，因此 A2 与 B2 的已验证构建都先运行 `tools/prune-aosp-for-runtime.sh`，添加可逆的 `.find-ignore`，排除 CTS、平台测试、测试目录和汽车专用构建配置；Android 运行时、Framework 与虚拟设备生产代码保持不变。执行脚本的 `--unprune` 可恢复全量扫描。

### 环境准备

宿主前提、依赖安装、源码同步、源码树准备及各任务的构建与验收命令，按顺序写在 [复现手册](reproduce.md)。新环境从该手册第 0 节开始；完成第 3 节后，`tools/verify-aosp-tree.sh` 必须全部通过。

仓库只维护项目自己的产品配置、AOSP 补丁脚本、镜像工具、宿主代码和测试夹具；AOSP 源码在独立构建目录同步，并以 [锁定 manifest](../manifests/android-17.0.0_r2.lock.xml) 核对。

## B. Hyper-V 启动与 APK 基线

- [x] **B1：UEFI 到早期用户空间。** 专用 `WsaHyperVB1` Gen 2 VM、COM1 串口、GRUB UEFI、Hyper-V 内核、VMBus、静态 PID 1 和 system/data 双 VHDX 已通过；仅该开发 VM 关闭 Secure Boot，宿主安全配置未修改。证据见 [交接记录](status.md#b1--2026-12-24--通过)。
- [x] **B2：启动自编 AOSP。** 定义产品及镜像打包流程；接通 system、vendor 和独立 userdata，完成必要 HAL、VINTF、init、SELinux 和虚拟网卡配置。达到 `sys.boot_completed=1` 后，用开发通道安装并运行测试 APK；重启并验证数据。依赖：A2、B1。验收：B2。
  - 结果：Hyper-V Gen 2、双 VHDX、UEFI、AOSP Hyper-V 内核、系统分区、SELinux Enforcing、ADB、DEX HTTP、x86_64 JNI、WebView 和 reboot 后数据增长已实际通过；最终摘要为 `result=PASS`。
  - 必须保留的产品决策：独立 metadata/misc/FRP 分区、system DMA-BUF heap、VKMS `card0` 的 Hyper-V 专用 `gpu_device` 标签、CuttlefishService/Cuttlefish Bluetooth 排除。详细根因与命令见 [交接记录](status.md#b2--2026-12-25--通过)。
  - 网络验收端点必须随主机路由变化；HNS 禁止 guest 直接连宿主地址，默认探针改走宿主物理默认网关下一跳，`probe-hyperv-b2.ps1 -NetworkProbeUrl` 可显式覆盖。

## C. 宿主桥与独立窗口

- [x] **C1：控制通道。** Hyper-V Socket 传输（无需注册表登记、仅管理员、无人监听时超时、EOF 语义）已实测；平台签名的来宾代理 `WsaBridge` 与宿主 `wsa-hostctl` 按 [宿主桥协议](protocol.md) 实现握手、安装、启动、关闭、会话接管和请求校验。冷启动验收 26/26 通过，Socket 阶段没有 ADB；B2 在新镜像上回归通过。证据见 [交接记录](status.md#c1--2026-12-25--通过)。
  - 必须保留的产品决策：`wsa_bridge_app` 只带 `unconstrained_vsock_violators`（不授予 `connect`）；`ro.lockscreen.disable.default=true`；宿主连接需要管理员。
- [x] **C2：单应用窗口。** 来宾在 `displayId=2` 创建私有可信虚拟显示器与 `MediaCodec` H.264 Surface；Windows 在 WinUI 3 `HWND` 中用 **C++/WinRT + `SwapChainPanel` + D3D11/DXGI + Media Foundation 硬件解码** 呈现。画面使用独立 `0x5754` 流，`SetFocus` 与按 display/UID 限定的键鼠输入已通过；单窗口还协商 v1.2，支持原生 resize/maximize/restore 和真实 Android geometry 代际。原固定尺寸 Hyper-V 验收为 30.9 fps、0% 丢帧、P95 27.194 ms，C1/B2 回归通过。证据见 [交接记录](status.md#c2--2026-12-26--通过)。
  - 性能基线决定保留当前宿主呈现栈；没有证据要求改为 D3D12 或纯 Win32。首个 C2 验收 VM 使用 4 vCPU，软件编码器与硬件解码器的职责记录在 [架构](architecture.md)。
- [x] **C3：双窗口与窗口生命周期。** v1.2、双 `WindowRuntime`、guest encoder/display 代际替换、真实 resize/DPI、最大化、无边框全屏、横竖布局、焦点和资源回收已在真实 Hyper-V 通过；6-vCPU 双窗热稳态为 29.1/29.6 fps、0 丢帧、P95 19.524/45.477 ms，同源码 B2/C1/C2 回归通过。依赖：C2。证据见 [交接记录](status.md#c3--2026-12-26--通过)。

## D. 发行前收敛

- [x] **D1：产品裁剪与发行检查。** Hyper-V 产品从 Cuttlefish phone 继承中显式移除未提供的 camera/fingerprint/NPU/传感器/Wi-Fi/telephony/虚拟设备等 HAL 与预装应用，并覆盖错误 hardware feature。发行 lunch 为 `aosp_hyperv_x86_64-cp4a-user`；`user` 包默认不含 host ADB 或 probe APK。真实 Hyper-V 已通过 no-ADB DEX/JNI/WebView、保留加密 userdata 的系统更新、C1 `26/26` 与双窗 C3；最终 clean release 包和 evidence 已生成。依赖：C3。验收：D1。

## E. 后续图形加速

GPU-P 不属于首版 D1 范围；D1 完成后再独立立项，避免破坏已经通过的 C3 兼容路径。

- [ ] **E1：GPU-P Android 硬件渲染。** 为 Android 6.18 内核移植并审计 Microsoft WSL `dxgkrnl`/VMBus 依赖；由 Hyper-V 宿主分配 GPU-P adapter，并让对应 Mesa/Dozen 或厂商用户态驱动通过 `/dev/dxg` 使用 Windows GPU。依赖：D1。实现范围：
  - Android 的 Gralloc、AHardwareBuffer、HWC、EGL/Vulkan 与 SurfaceFlinger 必须接入 GPU-P allocation，而不只是创建 `/dev/dxg` 节点；
  - E1 仍可保留 C3 的 H.264 通道作兼容与对照，但必须证明真实 APK 的 GLES/Vulkan 渲染和 SurfaceFlinger 合成走宿主硬件 GPU，而不是 SwiftShader/软件合成；
  - 同场景比较 C3 的来宾 CPU、帧率、P95、显存与稳定性，不能因硬件渲染回归输入、resize、窗口隔离或 SELinux。
  - **2026-12-28 阻塞：** 私有 D3DKMT/Vulkan 路径已启用，但当前 Cros/Minigbm AHB fd 不是 dxg shared-resource fd；若无 DXG-aware Gralloc/mapper 或受支持的 DMA-BUF import ABI，Framework 层无法通过。
  - **2026-12-29 选定方案 A：** 自研 DXG Gralloc。Allocator 通过 Nexus 导出 Vulkan 显存，Mapper 通过 `D3DKMTLock2` 提供 CPU 访问；同时补全 sync file 适配，并改用 ranchu HWC3 no-op 合成器。设计、阶段划分和退出条件见 [GPU-P 技术方案](gpu-p-design.md)。P0 可行性实验通过前，不写产品代码。
- [ ] **E2：共享 Surface 零编解码呈现。** 在 E1 成功后，把来宾 GPU framebuffer/Surface 与 Windows D3D11/DXGI 直接桥接，最终从 C2/C3 主链路移除 `MediaCodec` H.264 编码、H.264 MFT 解码和视频帧 socket。依赖：E1。实现范围：
  - 设计可撤销的跨 VM allocation handle、像素格式/stride 映射和 DMA-BUF/Fence 生命周期；宿主只能在来宾 GPU 绘制完成后读取共享资源；
  - Windows 通过共享资源导入 D3D11 纹理并接入现有 SwapChain/HWND，不走 raw 像素整帧复制，也不退化成 CPU `memcpy`；
  - 目标验收必须确认画面链路中没有 AVC/H.264 编码器或解码器、没有逐帧 MediaCodec/VM 视频流，并以同分辨率 C3 场景重跑双窗口、resize、全屏、输入、关闭和 B2/C1 回归。
- [ ] **E3：GPU 原始帧直传，跟随显示器刷新率。** 在 E2 解除阻塞前执行。每个窗口的虚拟显示器由 SurfaceFlinger 在 GPU 上合成，WsaBridge 原生读取画面，并以 64×64 变化块经 `0x5754` 发送原始 RGBA，取代 H.264；宿主上传到 D3D11 纹理后，按窗口所在显示器的 vblank 呈现。依赖：E1。实现范围见 [GPU-P 技术方案](gpu-p-design.md#55-e3原始帧直传)：
  - 协议 v1.4 增加 `refreshRateMilliHz`、`StreamHello.codecs`、`RawTiles` 和 `DisplayTiming`；来宾代理、宿主库和协议文档在同一提交中修改，并重跑 C1；
  - 每个窗口的显示帧率等于所在显示器当前刷新率；窗口跨显示器移动或用户修改刷新率时，帧率随之改变。Android 主显示器刷新率取所有窗口刷新率的整数倍，并在 P5b 中与宿主 vblank 锁相；
  - 这条链路仍会复制像素，因此不能宣称为 E2 的零拷贝。全动态大窗口受 hv_sock 带宽限制时，必须在验收结论中如实记录。

E1/E2/E3 只在真实 Hyper-V Gen 2 上判定；Cuttlefish 或仅出现 `/dev/dxg` 不能代替 GPU-P、Android Framework 集成或共享 Surface 的目标验证。若宿主闭源 GPU-P/用户态驱动接口无法满足共享资源导出，记录为阻塞，不把 H.264 编解码方案伪装成零拷贝。

首版验收后，再单独排期音频、宿主文件选择、剪贴板和外设代理。若 B/C/E 阶段发现设备或窗口约束，先在当前层做最小探针并记录结论，不用增加功能掩盖问题。

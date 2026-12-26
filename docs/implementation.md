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
- [x] **C2：单应用窗口。** 来宾在 `displayId=2` 创建私有可信虚拟显示器与 `MediaCodec` H.264 Surface；Windows 在 WinUI 3 `HWND` 中用 **C++/WinRT + `SwapChainPanel` + D3D11/DXGI + Media Foundation 硬件解码** 呈现。画面使用独立 `0x5754` 流，`SetFocus` 与按 display/UID 限定的键鼠输入已通过；真实 Hyper-V 验收为 30.9 fps、0% 丢帧、P95 27.194 ms，C1/B2 回归通过。证据见 [交接记录](status.md#c2--2026-12-26--通过)。
  - 性能基线决定保留当前宿主呈现栈；没有证据要求改为 D3D12 或纯 Win32。首个 C2 验收 VM 使用 4 vCPU，软件编码器与硬件解码器的职责记录在 [架构](architecture.md)。
- [x] **C3：双窗口与窗口生命周期。** v1.2、双 `WindowRuntime`、guest encoder/display 代际替换、真实 resize/DPI、最大化、无边框全屏、横竖布局、焦点和资源回收已在真实 Hyper-V 通过；6-vCPU 双窗热稳态为 29.1/29.6 fps、0 丢帧、P95 19.524/45.477 ms，同源码 B2/C1/C2 回归通过。依赖：C2。证据见 [交接记录](status.md#c3--2026-12-26--通过)。

## D. 发行前收敛

- [ ] **D1：产品裁剪与发行检查。** 从产品配置移除未提供的硬件 feature、HAL 或预装应用，每批改动复跑 APK 与窗口验收。构建 `user` 镜像，确认不依赖开发调试入口；验证替换系统镜像后 userdata 保留。依赖：C3。验收：D1。

首版验收后，再单独排期音频、宿主文件选择、剪贴板、GPU 加速和外设代理。若 B 或 C 阶段发现设备/窗口约束，先在当前层做最小探针并记录结论，不用增加功能掩盖问题。

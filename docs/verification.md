# 验收手册

以下是待执行的验收用例，不代表已经通过。开发测试如果用 ADB，记录传输方式；发行验收不得依赖开放 ADB。

| ID | 环境 | 操作与通过条件 |
|---|---|---|
| A1 | WSL 2 或 Linux 构建环境、Linux/KVM 环境、Windows 宿主 | 构建环境能访问 AOSP 源码，成功同步并导出 revision 锁定 manifest；使用 WSL 时确认源码和输出在 Linux 文件系统。单独验证运行 Cuttlefish 的账号可访问 `/dev/kvm`，不要求构建环境具备 KVM。Windows 能新建并启动专用 Gen 2 测试 VM。登记各环境的 OS、工具版本与硬件架构。 |
| A2 | Cuttlefish | 从锁定源码构建并启动 `userdebug`。在两个显示目标中启动不同 task，确认目标 `displayId`、配置变更回调，以及锁竖屏应用的实际行为；记录三类测试 APK 的安装和运行结果。 |
| B1 | Hyper-V | 冷启动专用 VM。串口日志能区分 UEFI、内核、早期用户空间三个阶段；来宾能识别预期的虚拟系统磁盘与数据盘。记录是否使用替代诊断通道。 |
| B2 | Hyper-V | `getprop sys.boot_completed` 返回 `1`、`getenforce` 返回 `Enforcing`；普通 APK 能通过虚拟网络发出请求。三类 APK 均完成一次实际操作，其中 JNI APK 验证原生调用、WebView APK 加载测试页面。写入应用数据，关机再开机后读取同一数据。 |
| C1 | Hyper-V + Windows | 仅通过 Hyper-V Socket 完成版本握手和一次安装/启动。断开后重连；未知主版本、超限消息和无效窗口标识被拒绝，服务可继续处理合法请求。 |
| C2 | Hyper-V + Windows | 在一个 Windows 窗口中启动选定 APK，非默认 `displayId` 的应用画面在目标 HWND 内显示；键盘和鼠标能操作该应用。原生 resize/maximize/restore 必须让 Android display 实际变化并重启对应流，而不是只缩放旧帧。关闭后在来宾确认对应流、显示器和受管 task 已回收。 |
| C3 | Hyper-V + Windows | 按下方双窗口用例完整执行，且 B2 的持久化用例仍通过。屏幕录制只能作辅助，须有来宾几何、display 和输入证据。 |
| D1 | Hyper-V + Windows | 用 `user` 镜像重跑 B2 和 C3 的用户可见步骤，确认无开放开发调试入口，未实现的硬件不被错误宣告。替换系统镜像后读取原有应用数据。 |
| E1 | Hyper-V GPU-P + Android + Windows | 宿主分配真实 GPU-P adapter；来宾 `/dev/dxg`、Nexus Vulkan、ANGLE/GLES、Gralloc `AHardwareBuffer` 和 SurfaceFlinger 必须分别有硬件路径证据。仅出现设备节点或 software renderer 均失败。 |
| E2 | Hyper-V GPU-P + D3D11/DXGI + Windows | 仅在存在受支持、通用的 guest allocation/fence host import ABI 后实施。资源必须直接进入 D3D11，不能通过像素复制、H.264、MediaCodec 或逐帧 VM socket。 |
| E3 | Hyper-V GPU-P + Windows | 按下方 E3 用例执行。窗口的显示帧率必须等于所在显示器当前刷新率，画面链路中不能有 AVC/H.264；全动态大窗口如受带宽限制，必须如实记录。 |

## C2：画面与宿主呈现基线

在 C2 的功能验收通过后，用同一 APK、同一 VM、同一分辨率和同一宿主场景记录：端到端平均延迟与 P95；显示帧率和丢帧数；宿主 CPU、GPU、显存与硬件解码器使用；从解码输出到 DXGI swap chain 的拷贝次数与纹理路径。实现必须确认帧实际由硬件解码器产出并由 D3D11/DXGI 呈现，而不是通过 `Image` 或 `SoftwareBitmap` 逐帧刷新。

首个 C2 基线固定为 `720x1280 @ 320 dpi`，请求 30 fps。连续 10 秒的热稳态应至少呈现 20 fps、丢帧率不超过 5%，`StreamHello` 时钟偏移校正后的来宾到宿主呈现 P95 不超过 150 ms，并且报告 `hardware_decode=true`。这是第一轮可行性门槛，不是最终游戏帧延迟承诺。目标未达到时，先区分来宾采集/编码、跨 VM 传输、解码、纹理拷贝和 `WinUI 3` 合成等阶段；只有数据定位到宿主呈现栈时，才考虑改用 D3D12 后端或纯 Win32 + DirectX。替换前后使用相同场景和统计口径，窗口、控制协议及输入映射不得因渲染后端切换而改变。

**2026-12-26 实测通过：** 4-vCPU Hyper-V 冷启动，`displayId=2`，热稳态 30.9 fps、0% 丢帧、P95 27.194 ms、`hardware_decode=true`；Host 对应 `C:\ProgramData\WsaHyperV\C2\c2-host.log` 与 `c2-summary.txt`，画面证据为 `c2-frame.png`。Socket 阶段 ADB `0/0`，只读观察记录 `C2_POINTER_OK`、`C2_TEXT=C2_OK`，关闭后 display/task 数均为 0。

**2026-12-27 原生 resize 跟进通过：** 同一单 HWND 验证 `720x1280 -> 896x704 -> 2560x1360 -> 896x704`；小工作区额外验证 `720x880 -> 656x512 -> 1440x816 -> 656x512 -> 896x704`。Android `displayId` 保持 2，geometry version 随代递增，每代获得新 StreamHello/首帧。codec replacement 等待移出 UI thread 后，在 transition 中第二次 HWND move 约 `4.1 ms` 返回且进程始终 `Responding=True`。跟进 C2 run 的 click/text/close、frame-rate 与 drop-rate 通过；软件编码器 warm-up 仍让 P95 波动，最新一次为 `175.417 ms`，超过固定性能门槛，因此不覆盖原有 30.9 fps / P95 27.194 ms 的完整 C2 基线。

**高 DPI 无黑边与无裁切检查：** 144/192-DPI 显示器上进程必须为 Per-Monitor V2。guest `1344x1056` resize 时 physical swapchain 是 `1346x1059`；最大化可把 guest/source 按比例限制为 `2560x1360`，而 physical swapchain 必须继续填满 `3840x2054`，restore 再返回 v2 尺寸。source、destination、output rect 都以当前真实 D3D 纹理/物理背缓冲为边界；physical swapchain 还必须设置 inverse `CompositionScale` matrix。以现有 `--screenshot` 在 `Present` 前保存 PNG，同时用 `PrintWindow` 捕获同一 HWND 的实际客户区：逐边无暗带，且两张图同尺寸、最佳像素位移为 `(0, 0)`（只允许动画 text 造成很小的平均灰度差）。静态 app 只要有首帧就保存；动画 app 在第 17 帧前再覆盖为稳定帧。`--composition-scale-test` 必须对 1.0x/1.5x/2.0x 全部 PASS，并恢复真实 scale；`--cross-dpi-test` 必须执行真实 HWND 几何往返、每代有新首帧且 Android density 保持初值。跨 monitor/DPI、断开/插入显示器后不得黑屏，display/task 和输入映射不得改变。只检查 D3D backbuffer、只改 swapchain 大小、依赖已失效 flip buffer，或只给黑边换背景色，均视为失败。探针下半部空白属于测试 APK 的 `LinearLayout`，不代表缺少画面；输入框仍须保留左右 Android padding，而不能贴边/截右。

**2026-12-27 动态 DPI 最终通过：** 在 192-DPI host 上，确定性 composition-scale matrix `1.0x/1.5x/2.0x`、恢复真实 scale、实际 HWND `864x1280 -> 848x1280 -> 864x1280`、geometry 版本 1..3、每代新首帧、density 恒为 `320`、`displayId=3`/task 不变及 Calendar 首帧截图均通过；C2 最终 `30.0 fps`、0% 丢帧、P95 `96.612 ms`，C3 最终双窗 `21.0/21.1 fps`、0/0 drop、P95 `126.499/105.425 ms`。真实跨两块不同 DPI monitor 的拖动仍因验收机只有一块显示器而为“未验证”。

## C3：双窗口验收

1. 打开一个响应式 APK 和一个锁竖屏 APK。记录 HWND 与两个不同 `displayId` 的映射。输入不同字符串，验证只有当前获得焦点的应用收到对应输入。
2. 拖动响应式窗口到明显不同的宽高比。来宾记录应显示实际尺寸变化，应用应换行或重排；不能只看 Windows 画面有没有变大。拖动结束后点击四角附近的测试控件，验证坐标使用最终几何。
3. 对第一个窗口依次最大化、进入全屏、恢复。恢复后位置和尺寸一致，第二个窗口没有被重建或全屏。跨不同 DPI 的显示器重复验证；若验收机只有一块屏幕，将跨屏 DPI 用例单独标为未验证。
4. 切换窗口横竖布局，并在支持旋转的宿主显示器上验证方向变化。响应式应用按新几何排版；锁竖屏应用按策略留边、不拉伸。没有相应宿主硬件时，将宿主旋转用例单独标为未验证。
5. 最小化再恢复，确认 task 未结束。最后关闭一个窗口，确认另一窗口的画面、焦点和输入照常工作。

C3 使用 [probe-hyperv-c3.ps1](../tools/probe-hyperv-c3.ps1) 建立 6-vCPU 临时 VM，并通过两个实际 HWND 运行 `.MainActivity` 与 `.LockedActivity`。验收 host 在控制/画面/输入阶段不得启动 ADB；脚本只在全部窗口关闭后连接 ADB 只读验证：

- 两个不同 display 和两个 `C3_POINTER_OK` display，`C3_ONE`/`C3_TWO`/`C3_RESIZED`/`C3_LOCKED`/`C3_SURVIVOR` 只能出现在预期窗口；
- `C3_GEOMETRY` 包含 `896x704`、`592x896` 响应式窗口和 `896x592` 锁竖屏窗口，锁定 activity 仍为 portrait；这些值是客户区向下量化到 16 像素编码边界后的真实 guest 几何；
- 两路均使用 hardware MFT，10 秒热稳态各至少 20 fps、丢帧率不超过 5%、P95 不超过 150 ms；
- 两张 PNG 非空；关闭后两个 `wsa-window-*` display 与 probe task 均为 0，AVC 0；
- 真实跨屏 DPI 只在机器有多块不同 DPI 显示器且执行过拖动时记录；否则明确为“未验证”。

**2026-12-26 实测通过：** Hyper-V Gen 2 / 6 vCPU / Secure Boot Off 的冷启动，`displayId=2/3`，响应式窗口完成 `896x704 -> 2560x1360 -> 2560x1440 -> 896x704 -> 592x896`，锁竖屏窗口完成 `640x960 -> 896x592` 且保持 portrait。全部生命周期与输入/资源回收检查通过；两窗热稳态分别为 `29.100 fps / 0% 丢帧 / P95 19.524 ms` 与 `29.600 fps / 0% 丢帧 / P95 45.477 ms`，Socket 阶段 ADB `0/0`。只读观察确认 SELinux `Enforcing`、AVC 0、关闭后 display/task 为 0。跨屏 DPI 因机器单显示器仍标为未验证。

## D1：发行构建与用户数据验收

1. `user` lunch 必须是 `aosp_hyperv_x86_64-cp4a-user`，完整 `m -j4` 后运行 `tools/audit-hyperv-release.sh`；`ro.build.type=user`、`ro.debuggable=0`、没有 ADB/TCP 属性或 adbd APEX，camera/fingerprint/NPU/sensor/Wi-Fi/telephony 等错误 feature 均为 `unavailable`。
2. 发行打包默认 `WSA_PACKAGE_INCLUDE_DEV_TOOLS=0`、`WSA_PACKAGE_INCLUDE_TEST_APKS=0`。验收目录可仅将 probe APK 显式设为 `WSA_PACKAGE_INCLUDE_TEST_APKS=1` 作为宿主测具；APK 不写入来宾 system/product/vendor 分区，Socket 阶段和整个验收过程均不得启动 ADB。
3. `probe-hyperv-d1.ps1` 必须从干净双 VHDX 冷启动，串口显示 `WSA_HYPERV_BUILD_TYPE=user`，guest TCP 5555 拒绝连接。桥 `Hello` 必须同时报告 `buildType=user`、`buildTags=dev-keys`（使用本机 validation key；AOSP target-files 后签名才会变为 `release-keys`）、`secure=true`、`debuggable=false`、`selinuxEnforced=true`、`adbTcpPort=-1`。通过桥安装并打开 DEX、x86_64 JNI 和 WebView；DEX 截图中的 `releaseType=user`、`debuggableApp=false`、`featureAudit=PASS` 和 network marker 必须通过，native/webview 截图必须可见。
4. 在 VM 停止后更新 system VHDX 的 OS 分区 `1–9`，保留 `metadata/misc/frp` 分区 10–12 并继续挂载原 data VHDX 冷启动；DEX 对同一 userdata 的 run 计数必须从 1 变为 2，视觉 marker 也必须由 amber 变 green。
5. 同一 `user` 输出另包冷启动 `probe-hyperv-c1.ps1`（不带 `-ObserveWithAdb`）和 `probe-hyperv-c3.ps1`（不带 `-ObserveWithAdb`）；C1 必须 26/26，C3 双窗口、输入、resize、关闭及性能门槛沿用 C3 原标准。运行全程 ADB 进程为 0。

**2026-12-28 实测通过：** `aosp_hyperv_x86_64-cp4a-user` release audit PASS；真实 Hyper-V 无 ADB 冷启动 `Hello` 报告 `secure=true/debuggable=false/adbTcpPort=-1`，DEX、x86_64 JNI 与 WebView 全部 PASS。系统 VHDX 更新保留 metadata/misc/FRP 分区，DEX marker 从 AMBER 变 GREEN、`run=1 -> 2`；C1 `26/26`、C3 两窗 `31.0/30.8 fps`、0/0 drop、P95 `10.799/10.605 ms` 均 PASS。真实双 DPI monitor、宿主旋转仍沿用 C3 的未验证状态。

## E1：GPU-P Android 硬件渲染

1. `build-hyperv-aosp-kernel.sh` 必须验证 Android 6.18 源 tree、注入锁定的 WSL
   `dxgkrnl`、构建后恢复源树；`System.map` 同时包含 `dxgk_open` 和既有
   Hyper-V/SELinux 符号。
2. `stage-hyperv-gpu-driver.sh` 必须通过 libdxg、DirectX-Headers、Intel CAB 和
   ODM image 的 SHA-256 清单；`vulkan.nexus.so` 安装到
   `vendor/lib64/hw`，`ro.hardware.vulkan=nexus`。
3. `probe-hyperv-e1.ps1` 必须给 Gen 2 VM 添加宿主 `Get-VMHostPartitionableGpu`
   对应的 adapter。只有 `/dev/dxg` 或 `ro.vendor.wsa.gpu_p=1` 不能代替实际
   Vulkan 提交。
4. Native probe 必须选中非 CPU Vulkan physical device、创建 Gralloc
   `AHardwareBuffer`、通过
   `VK_ANDROID_external_memory_android_hardware_buffer` 导入并提交 GPU clear；
   UI 必须看到 Intel vendor 与 `gpu-submit=success`。
5. 同一 APK 的 GLES 画面必须通过 ANGLE 由非 SwiftShader/llvmpipe/lavapipe
   renderer 渲染。应用进程与 SurfaceFlinger 都必须加载
   `vulkan.nexus.so` 和 `libdxg.so`；SELinux graphics AVC 为 0。
6. E1 仍重跑 D1/C1/C3 的关键回归，不能用 Cuttlefish、软件 encoder 或 C3
   H.264 结果代替 GPU-P。

**2026-12-28 实测阻塞：** 宿主 virtual PCI `1414:008E`、guest
`hv_pci`/`dxgkrnl`、3 GiB low / 32 GiB high MMIO、`/dev/dxg` open 和
D3DKMT adapter/device allocation 已通过；`vkCreateInstance` 和
SurfaceFlinger ANGLE 初始化不再因 APEX namespace 失败，guest 到达
boot-completed。随后 Cros/Minigbm AHB fd 被 Nexus 作为 NT handle 传给
`D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE`，`dxgkrnl` 返回 EINVAL，Nexus 在
Launcher/Settings/SystemUI/system_server RenderThread SIGSEGV，ADB install
因 Binder/package service broken pipe 失败。因此 E1 保持 **未验证**，
不得用 private Vulkan allocation 绕过 AHardwareBuffer/Gralloc/HWC 条件。

## E2：当前共享 Surface 限制

`libdxg` 的 `D3DKMTShareObjectWithHost` 结构只产出保留给 VAIL/host proxy
的 process NT handle，且当前 Nexus ABI 不引用该入口。Windows
`D3DKMTShareObjects`/D3D11 公共 API 没有提供把任意 Android guest allocation
handle、同步 fence 和生命周期导入普通宿主进程的受支持契约。因此 E2
先保持 `阻塞/未验证`，不得把 private handle、实验性 ioctl 或 H.264 路径
包装成零拷贝。

## E3：GPU 原始帧直传与显示器刷新率

设计见 [GPU-P 技术方案](gpu-p-design.md#55-e3原始帧直传)。以下用例待执行。前提是 E1 已通过，并在 E1 同一个 GPU-P 镜像上执行。

1. 宿主显示器分别设为 60 Hz 和 120 Hz，各冷启动执行一次 `probe-hyperv-e3.ps1`。`StreamHello` 必须协商为 `raw/rgba8888-tiles`；来宾没有 AVC 编码器实例，宿主没有 H.264 MFT。
2. 720×1280 全动态测试画面在 10 秒热稳态下，呈现新帧数 / 显示器 vblank 数 ≥ 98%，即 60 Hz 下 ≥ 58.8 fps、120 Hz 下 ≥ 117.6 fps。P95 来宾合成到宿主呈现 ≤ 2 个刷新周期 + 4 ms。同时记录重复帧、丢帧、每秒字节数和双方 CPU 使用率。
3. 运行中切换显示器刷新率，60→120 Hz 和 120→60 Hz 都要测试。5 秒内 Android 主显示器模式、虚拟显示器的实际帧率和宿主呈现节奏都必须跟随变化，task、`displayId` 和输入不中断。
4. 静态界面在首个全帧之后，平均带宽 < 1 MB/s。1920×1080 全动态画面在 60/120 Hz 下的结果，按 P0.6 实测带宽记录为“达标”或“带宽受限”。
5. 重跑 C3 的双窗口、resize、全屏、横竖布局、焦点、输入隔离和关闭回收，以及 B2/C1 回归。SELinux 必须为 Enforcing，graphics AVC 为 0。
6. 验收机只有一块显示器，因此不同刷新率显示器混合使用和跨显示器拖动标为“未验证”。

## 证据格式

每次写入任务 ID、日期、源码标签与 manifest 标识、内核/镜像标识、两端环境、实际命令或操作、预期/实际结果、证据位置。结果只写 **通过 / 失败 / 未验证**；部分通过时逐项标注。串口日志、截图和 APK 不提交到仓库，交接记录只保留可访问位置和必要的脱敏摘要。

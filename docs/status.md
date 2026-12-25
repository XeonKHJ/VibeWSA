# 交接记录

**状态：A1、A2、B1、B2 已通过。**

**下一项：C1 — 控制通道。** B2 已在 Windows Hyper-V Gen 2 上独立完成 UEFI、Hyper-V 内核、AOSP 启动、ADB、SELinux、DEX 网络、JNI、WebView 和重启后的 userdata 持久化验收。

| 项目 | 当前记录 |
|---|---|
| AOSP 源码 | WSL 的 `~/aosp/src`；`android-17.0.0_r2`；1,086 个项目；约 177 GiB |
| 锁定 manifest | [android-17.0.0_r2.lock.xml](../manifests/android-17.0.0_r2.lock.xml)；SHA-256 `b8f54f6ecc2b72bbff2cc0a1295c6fd3763ea64aa267d46ffb926f32aaf09fee` |
| Cuttlefish 构建选择 | `aosp_cf_x86_64_only_phone-cp4a-userdebug`；平台 17；Build ID `CP4A.261205.010`；安全补丁 `2026-12-05` |
| WSL 2 构建环境 | Ubuntu 26.04 LTS x86_64；WSL 30 GiB RAM / 20 GiB swap；源码和输出均在 ext4；必需工具检查通过 |
| Linux/KVM 对照环境 | 普通用户已加入 `kvm`；`/dev/kvm` 可读写 |
| Windows 代理 | WSL 镜像网络；`http://localhost:1080` 能访问 AOSP 源码 |
| Windows Hyper-V 宿主 | 已提升权限；`vmms` 运行；`WsaHyperVB1` 为 Gen 2，停止后保留在 `C:\ProgramData\WsaHyperV\B1` |
| 验收结果 | A1、A2、B1、B2 通过；C1-D1 未验证 |
| 已知阻塞 | B2 无；C1 尚未验证 Hyper-V Socket 主机/来宾握手与 RPC |

### A1 — 2026-12-23 — 通过

- **WSL 环境：** Ubuntu 26.04 x86_64，运行 [check-wsl-build-env.sh](../tools/check-wsl-build-env.sh) 通过；15 GiB RAM、约 943 GiB 初始可用空间；源码与输出目录位于 WSL ext4。HTTP 代理经当前会话确认可访问 `android.googlesource.com`。
- **KVM：** 将普通用户加入 `kvm` 组后，重新打开的 WSL 进程对 `/dev/kvm` 具有读写权限。
- **源码：** 执行 `repo init --partial-clone --no-use-superproject -b android-17.0.0_r2`，并以降低并发的 `repo sync -c -j1 --fail-fast --retry-fetches=10` 完成补同步。最终 `repo status` 输出 `nothing to commit (working directory clean)`；`GIT_NO_LAZY_FETCH=1 repo sync --local-only -c -j4 --fail-fast` 成功。
- **大仓库恢复：** 代理连接中断导致 clang prebuilt 的 smart-HTTP pack 停滞；从同一官方 revision 的 Gitiles tarball 恢复。47,635 个文件逐项匹配 Git SHA-1，`HEAD` 为 `f2a51799ed27862d57ebe4e6411f4d6b41f89dd7`，恢复工具是 [seed-git-worktree-from-archive.py](../tools/seed-git-worktree-from-archive.py)。临时归档已删除。
- **构建选择：** `lunch aosp_cf_x86_64_only_phone-cp4a-userdebug` 成功解析；输出 `PLATFORM_VERSION=17`、`TARGET_ARCH=x86_64`、Build ID `CP4A.261205.010`。`cp4a` 对应安全补丁 `2026-12-05`。
- **Hyper-V：** 提升权限 PowerShell 运行 [check-windows-host.ps1](../tools/check-windows-host.ps1) 及 [probe-hyperv-generation2.ps1](../tools/probe-hyperv-generation2.ps1)。探针 VM 明确处于 Generation 2 / Running，随后精确删除测试 VM、VHDX 和空目录。
- **证据：** manifest 1,086 个项目均固定为 40 位 revision；文件哈希 `b8f54f6ecc2b72bbff2cc0a1295c6fd3763ea64aa267d46ffb926f32aaf09fee`。未提交 AOSP 源码、VHDX、APK、构建缓存或日志。
- **下一步：** 安装/确认 Cuttlefish host 依赖并执行 A2 的 `m` 构建；先用现有 15 GiB WSL 内存，若构建日志出现 OOM，按计划调整 WSL 上限。

### A2 — 2026-12-24 — 通过

- **环境：** WSL 2 / Ubuntu 26.04 x86_64，源码 `~/aosp/src`，30 GiB RAM、20 GiB swap；源码和产物均在 Linux ext4。运行环境为同一 WSL 的真实 `/dev/kvm`，宿主具有可读写权限。
- **构建命令：** 在 `lunch aosp_cf_x86_64_only_phone-cp4a-userdebug` 环境执行 `GOMEMLIMIT=12GiB GOGC=50 GOMAXPROCS=2 m -j8`。严格 Soong 图完成 `200100/200100` actions，退出码 `0`；随后执行 `m WsaDexProbe WsaNativeProbe WsaWebViewProbe` 成功。日志：`~/aosp/logs/a2-build-userdebug.log`。
- **产物：** `system.img`、`vendor.img`、`userdata.img`、`boot.img`、`init_boot.img`、`vbmeta.img`、`vendor_boot.img` 均存在；Build ID `CP4A.261205.010`。原生 probe APK 内含 `lib/x86_64/libwsa_native_probe.so`，安装后 `primaryCpuAbi=x86_64`。
- **可复现宿主流程：** 官方 `cuttlefish-base` 1.60.2 经 SHA-256 `d41ca0ff782708d7c98032eea1cb749ca86335e5139a403b848aeb0e6503d671` 校验，并仅解压到 `~/.local/share/wsa/cuttlefish-host-1.60.2`。仓库脚本 [launch-aosp-cuttlefish.sh](../tools/launch-aosp-cuttlefish.sh) 会构建 [wsa-container-marker.c](../tools/wsa-container-marker.c)，准备 `/var/tmp/cvd/lock`，用 AOSP `run_cvd` / `assemble_cvd` 和官方迁移二进制创建 symlink overlay，再通过官方 `cvd create --nostart` / `cvd start` 启动。缺少包或镜像会直接失败。
- **实际启动命令：** `AOSP_SOURCE_ROOT="$HOME/aosp/src" bash tools/launch-aosp-cuttlefish.sh`。脚本先在停止的 `cvd_1` 上完成真实 `start`，日志明确出现 `Virtual device booted successfully` 与 `VIRTUAL_DEVICE_BOOT_COMPLETED`。重启后 ADB `sys.boot_completed=1`、`getenforce=Enforcing`，fingerprint 为 `aosp_cf_x86_64_only_phone` / `CP4A.261205.010`；Cuttlefish 报告两个物理显示器 `720x1280@320` 与 `960x720@240`。
- **多显示器与几何：** DEX `MainActivity` 在 display 0，`LockedActivity` 在 display 2，分别为独立 ActivityRecord/task。display 2 的 `wm size 800x600 -d 2` 与 `wm density 240 -d 2` 触发 `onConfigurationChanged`；锁竖屏任务在 `720x960/480x640@240dpi -> 720x960/360x480@320dpi -> 600x800/300x400@320dpi -> 600x800/400x533@240dpi` 的真实回调链中始终为 portrait，rotation 3，应用没有被横向拉伸。
- **输入隔离：** 通过 `input -d 2` 写入 `DISPLAY_TWO_FINAL`、`input -d 0` 写入 `DISPLAY_ZERO_FINAL`；两张最终截图及同一时刻的 UI hierarchy 分别只包含各自字符串。停止并重启 CVD 后，DEX SharedPreferences 计数从此前运行继续到 `run=11`，数据未丢失。
- **APK 基线：** DEX 实际运行并报告目标 `displayId`、尺寸和方向；JNI UI 报告 `native-ok abi=x86_64`；WebView 本地页面执行 JavaScript，渲染 `webview-ok 259x412`。SELinux 始终为 `Enforcing`，未关闭宿主安全功能或全局来宾 SELinux。
- **证据：** 合并验收日志 `~/aosp/logs/a2-final-acceptance.txt`；截图与 SHA-256 清单在 `~/aosp/logs/a2-evidence/`，包括 `a2-final-input-display{0,2}.png`、`a2-final-webview.png`、`a2-native.png`。运行期日志、APK、AOSP 产物和 VHDX 均未提交仓库。
- **下一步：** B1。先在 Hyper-V Gen 2 上建立串口可观察的冷启动环境，并单独通过 UEFI、内核、早期用户空间和虚拟磁盘识别验收。

### B1 — 2026-12-24 — 通过

- **环境：** Windows 11 x64，已提升权限，Hyper-V `vmms` 运行。最终 VM `WsaHyperVB1` 为 Generation 2、2 vCPU、1 GiB 内存；分别挂载 512 MiB system ESP VHDX 和 256 MiB data VHDX，COM1 连接到 `\\.\pipe\WsaHyperVB1Com1`。
- **构建产物：** 在 WSL 执行 [build-hyperv-b1-artifacts.sh](../tools/build-hyperv-b1-artifacts.sh)；使用宿主提供的 `C:\Program Files\WSL\tools\kernel`（Linux `6.18.33.2-microsoft-standard-WSL2`）做一次性的最小 Hyper-V 设备探针，静态编译 [hyperv-b1-init.c](../tools/hyperv-b1-init.c) 为 PID 1，生成 gzip/newc initramfs 与本地提取的 GRUB 2.14 `BOOTX64.EFI`。内核配置确认 `EFI_STUB/HYPERV/HYPERV_STORAGE/HYPERV_NET/HYPERV_VSOCKETS/SCSI/BLK_DEV_SD/SERIAL_8250_CONSOLE/RD_GZIP` 全部为 `y`。
- **内存安排：** 本机为 A2 分配了 30 GiB WSL；第一次 Hyper-V 启动因宿主余量不足而被 `0x8007000E` 拒绝，未记为通过。完成产物构建后先停止 Cuttlefish、执行 `wsl --shutdown`，释放约 15 GiB 宿主内存，再以 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-b1.ps1 -SkipArtifactBuild` 启动。脚本现在会在剩余内存低于 1536 MiB 时给出同一顺序的明确错误。
- **签名策略：** 仅对 `WsaHyperVB1` 使用 `Set-VMFirmware -EnableSecureBoot Off`，因为 GRUB 和探针内核未经 Microsoft UEFI 签名；未修改宿主 Secure Boot、Hyper-V 全局策略或 Windows 安全配置。发行镜像与最终产品内核必须另行制定并验证签名链。
- **串口证据：** 日志先出现 `WSA_B1_PHASE=UEFI_GRUB_OK`，随后是 `Linux version 6.18.33.2-microsoft-standard-WSL2`，再进入 `WSA_B1_PHASE=EARLY_USERSPACE pid=1`；PID 1 在 `/sys/firmware/efi` 处确认 UEFI，发现 14 个 VMBus 设备，并明确报告 `WSA_B1_DISKS=PASS system=sda data=sdb`。最终 `WSA_B1_RESULT=PASS reason=uefi_kernel_vmbus_two_disks_early_userspace`。
- **Hyper-V 配置：** 验收后 VM 保持 Generation 2、Secure Boot `Off`、运行状态 `Off`，并保留两块 SCSI VHDX 供 B2 继续接入。脚本只操作明确命名的 `WsaHyperVB1` 和 `C:\ProgramData\WsaHyperV\B1`。
- **证据：** `C:\ProgramData\WsaHyperV\B1\b1-summary.txt`、`serial.log`、`SHA256SUMS.txt` 和 `artifacts\manifest.txt`。串口日志 SHA-256 为 `6FEE6F60AFEDCB5E714193D84F4E24E7A3358BF5DE0BC9D20E021C5BAF0AE1E3`；最终 VM、VHDX、日志均未提交仓库。
- **内核边界：** AOSP Cuttlefish 预构建 `6.18.32` 虽可做 EFI 启动，但包内未发现 `vmbus/storvsc` 符号或模块，因而不能用 B1 结果声称 AOSP 已具备 Hyper-V 驱动。B2 必须在产品 AOSP 内核配置中解决该缺口，B1 的 WSL 内核只作为宿主设备层基线。
- **下一步：** B2。建立 Hyper-V 产品内核/ramdisk，接入 system、vendor、独立 userdata，随后独立完成 Android boot、SELinux、APK 与重启持久化验收。

### B2 — 2026-12-25 — 通过

- **构建环境：** WSL 2 / Ubuntu 26.04，源码 `~/aosp/src`，目标 `aosp_hyperv_x86_64-cp4a-userdebug`。完整构建前执行 `export GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2`，再运行 `m -j4`；环境变量需由 [apply-aosp-runtime-patches.sh](../tools/apply-aosp-runtime-patches.sh) 中的补丁显式传入 AOSP 的 `env -i` Soong 子进程。干净重建完成 `10022/10022` actions，后续策略和内核增量均通过 VINTF/sepolicy 与 APEX 测试。
- **产品产物：** [build-hyperv-aosp-kernel.sh](../tools/build-hyperv-aosp-kernel.sh) 构建 Android `6.18.32` 内核，内置 VMBus/StorVSC/NetVSC/vsock/Hyper-V input/VKMS/BTF，以及 `DMABUF_HEAPS_SYSTEM`。`system DMA-BUF heap` 是软件 Codec2 的必要条件；仅保留 DRM/Gralloc 而没有 `/dev/dma_heap/system` 时，`media.swcodec` 会在 `C2AllocatorIon::setUsageMapper` 空指针崩溃。
- **磁盘布局：** [package-hyperv-aosp.sh](../tools/package-hyperv-aosp.sh) 生成 system VHDX 的 ESP、system/product/system_ext/vendor/ODM 分区、`sda10=metadata`、`sda11=misc` 和独立 `sda12=frp`；userdata 保留在第二块 VHDX。`ro.frp.pst` 指向 `/dev/block/sda12`，不能把 `/misc` 分区复用于 FRP，否则 BootControl HAL 会读取同一块设备并失败。
- **产品裁剪：** Hyper-V 条件移除 Cuttlefish 专用 `CuttlefishService`、`com.google.cf.bt` 及不适用硬件；输出目录执行过 `installclean`，并同时验证 staging、`installed-files.txt` 和最终 `vendor.img`，避免已删除 APK/APEX 的陈旧文件重新被打包。
- **启动保护：** 早期 `WTF` 处理会在 DropBox 尚未发布时递归，因此 ActivityManager 先用 `ServiceManager.checkService(Context.DROPBOX_SERVICE)` 静默退出；无 cpufreq policy 时 CpuMonitor 仅降级告警，不删除 Framework 服务。两项由 [apply-aosp-runtime-patches.sh](../tools/apply-aosp-runtime-patches.sh) 幂等应用。
- **图形策略：** Hyper-V 只从 VKMS 得到 `/dev/dri/card0`，没有 Cuttlefish 的 render node。产品复制并保留 HWC/minigbm 的 service/property/file labels，但将 `card0` 设为 `gpu_device`，使 gralloc、mediaswcodec 和 system app 能通过标准 GPU SPHAL 权限访问；Cuttlefish 原产品标签不变。`card0` 保持 `graphics_device` 时，SurfaceFlinger/Codec2 会分别报 `gralloc-mapper is missing` 或空指针崩溃。
- **Windows 运行链：** `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-b2.ps1` 先校验 SHA-256，创建 Gen 2 / 4 GiB VM、双 VHDX、Default Switch、COM1，再安装三类 APK。Windows PowerShell 5.1 的 ADB 参数必须作为真实数组传递，不能用 `ValueFromRemainingArguments` 接收逗号列表；否则 `connect IP` 会合成单个参数。
- **已证实启动结果：** 真实 Hyper-V 串口出现 `WSA_HYPERV_ANDROID_BOOT_COMPLETED`，ADB `sys.boot_completed=1`、`getenforce=Enforcing`、fingerprint 为 `aosp_hyperv_x86_64 / CP4A.261205.010`；三类 APK 均安装成功，DEX 首次 Activity 启动成功，Native APK 内含 `lib/x86_64/libwsa_native_probe.so`。
- **网络试错结论：** 在本次 Windows HNS/Default Switch 环境中，来宾不能连接或 ping 通宿主虚拟网关和 WLAN 地址，临时入站防火墙规则也未改变结果；来宾可以访问 LAN 路由器和公网。DEX 探针默认使用 Windows 物理默认路由下一跳（`-NetworkProbeUrl` 可覆盖），实测路由器 HTTP 端点返回 `network-ok code=200`。不要把 HNS 网关当作宿主 HTTP 监听地址。
- **当前证据：** WSL 日志 `~/aosp/logs/b2-build-*.log`、`b2-package-*.log`；Windows 验收与串口证据 `C:\ProgramData\WsaHyperV\B2\serial.log`、`adb-validation.log`、`network-validation.log`、`probe-final.log`、截图和 `SHA256SUMS`。VHDX 被真实启动后会写 FRP/userdata，所以每次冷验收前必须重新打包，不能复用已改变哈希的磁盘。
- **Windows 完整验收命令：** 提升权限 PowerShell 执行 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-b2.ps1 -BootTimeoutSeconds 420 -AdbTimeoutSeconds 240`。脚本使用 `C:\ProgramData\WsaHyperV\B2` 的干净 VHDX，先验证 SHA-256，再创建并启动 `WsaHyperVB2`。
- **最终结果：** `WsaHyperVB2` 为 Generation 2，Secure Boot `Off`；ADB TCP 5555 已连接，fingerprint `Android/aosp_hyperv_x86_64/wsa_hyperv_x86_64:17/CP4A.261205.010/eng:userdebug/test-keys`，`sys.boot_completed=1`，`getenforce=Enforcing`。`WsaDexProbe` 经 LAN 得到 HTTP `200`；`WsaNativeProbe` UI 为 `native-ok abi=x86_64`；`WsaWebViewProbe` UI 为 `webview-ok 512x384`。
- **重启持久化：** guest reboot 后再次等待 ADB 与 `boot_completed=1`，SELinux 仍为 `Enforcing`；DEX SharedPreferences 运行计数从 `1` 增到 `2`。脚本最终写入 `C:\ProgramData\WsaHyperV\B2\b2-summary.txt`，`result=PASS`，VM 已关闭。
- **最终证据：** `C:\ProgramData\WsaHyperV\B2\probe-final.log`、`serial.log`、`adb-validation.log`、`network-validation.log`、`b2-summary.txt`，以及 `b2-dex-network.png`、`b2-native.png`、`b2-webview.png`。启动会更新 FRP/userdata，因此最终运行后 VHDX 哈希与启动前 `SHA256SUMS` 必然不同；探针在启动前已校验干净包。
- **下一步：** C1。实现并验证 Hyper-V Socket 地址映射、版本握手、安装/启动 RPC、重连和错误请求拒绝，仍不依赖开放 ADB。

后续按任务追加简短记录：`任务 ID — 日期 — 通过/失败/未验证`，并附实际命令、证据位置、阻塞和下一步。不要把计划中的操作写成已执行。

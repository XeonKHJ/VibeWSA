# 交接记录

**状态：A1、A2、B1、B2、C1 已通过。**

**下一项：C2 — 单应用窗口。** C1 已在 Windows Hyper-V Gen 2 上冷启动验收：宿主只通过 Hyper-V Socket 完成握手、安装、启动、关闭、断线重连和非法请求拒绝；B2 在含来宾代理的新镜像上回归通过。

| 项目 | 当前记录 |
|---|---|
| AOSP 源码 | WSL 的 `~/aosp/src`；`android-17.0.0_r2`；1,086 个项目；约 177 GiB |
| 锁定 manifest | [android-17.0.0_r2.lock.xml](../manifests/android-17.0.0_r2.lock.xml)；SHA-256 `b8f54f6ecc2b72bbff2cc0a1295c6fd3763ea64aa267d46ffb926f32aaf09fee` |
| Cuttlefish 构建选择 | `aosp_cf_x86_64_only_phone-cp4a-userdebug`；平台 17；Build ID `CP4A.261205.010`；安全补丁 `2026-12-05` |
| WSL 2 构建环境 | Ubuntu 26.04 LTS x86_64；WSL 30 GiB RAM / 20 GiB swap；源码和输出均在 ext4；必需工具检查通过 |
| Linux/KVM 对照环境 | 普通用户已加入 `kvm`；`/dev/kvm` 可读写 |
| Windows 代理 | WSL 镜像网络；`http://localhost:1080` 能访问 AOSP 源码 |
| Windows Hyper-V 宿主 | 已提升权限；`vmms` 运行；`WsaHyperVB1` 为 Gen 2，停止后保留在 `C:\ProgramData\WsaHyperV\B1` |
| C2 宿主呈现方案 | 已决策先用 WinUI 3 Window + C++/WinRT + `SwapChainPanel` + D3D11 + DXGI + 硬件视频解码；C2 后以实测基线决定是否换 D3D12 或纯 Win32 + DirectX，尚未实现 |
| 验收结果 | A1、A2、B1、B2、C1 通过；C2-D1 未验证 |
| 复现 | 按 [复现手册](reproduce.md) 执行；源码树由 `tools/verify-aosp-tree.sh` 校验，B2 已按当前仓库状态在独立 VM 重新通过（[记录](#复现性维护--2026-12-25--通过)），C1 步骤见复现手册第 7 节 |
| 已知阻塞 | 无；日常 `WsaHyperVB2` 仍是 C1 之前的镜像，不含来宾代理 |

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

- **构建环境：** WSL 2 / Ubuntu 26.04，源码 `~/aosp/src`，目标 `aosp_hyperv_x86_64-cp4a-userdebug`。完整构建前执行 `export GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2`，再运行 `m -j4`；环境变量需由 [apply-aosp-runtime-patches.sh](../tools/apply-aosp-runtime-patches.sh) 中的补丁显式传入 AOSP 的 `env -i` Soong 子进程。执行 `installclean` 后在 A2 已有 `out/` 上增量构建，完成 `10024/10024` actions（`~/aosp/logs/b2-build-clean-no-cuttlefish-service.log`，24:27）；Hyper-V 产品尚未在空 `out/` 上构建过。后续策略和内核增量均通过 VINTF/sepolicy 与 APEX 测试。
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

### 复现性维护 — 2026-12-25 — 通过

目标：让仓库能按顺序复现 A1–B2，并把复现步骤写成 [复现手册](reproduce.md)。本节记录审计中发现的问题、修复方法和实测结果。

- **审计结论（修复前）：** 锁定 manifest 与当前树逐字节相同；143 个被修改的 AOSP 文件可由补丁脚本从原始 `HEAD` 逐字节重建；6,410 个裁剪标记均来自裁剪脚本；overlay 内容一致。不能复现的部分有：
  - 内核脚本按 Gitiles 归档 SHA-256 校验。四次下载分别为 265,719,086、265,726,420、265,719,388 和 265,713,422 字节，但 97,859 个条目的路径、类型、权限和内容全部相同，差异只来自归档生成时间。
  - `qemu-img` 是调试时手工解包的，打包脚本没有自动获取它。
  - Cuttlefish host 包的下载和校验没有脚本。
  - 没有按顺序的复现手册；文档把裁剪写成可选，并把 B2 写成干净构建。
- **修复：**
  - [build-hyperv-aosp-kernel.sh](../tools/build-hyperv-aosp-kernel.sh) 改为校验上游 commit `7db742ad9d16a7d148b90d8d776f0dcf046bd2c0` 的 Git tree `362bfcc94bc96853b5beafcd85afc44628d2ac53`。先解压到 `.partial` 目录，校验通过后再移入；已有源码每次运行时也会重新校验。
  - [package-hyperv-aosp.sh](../tools/package-hyperv-aosp.sh) 会自动下载并解包 GRUB 和 qemu-utils（含运行库），并用 `ldd` 确认没有缺失的库。
  - [prune-aosp-for-runtime.sh](../tools/prune-aosp-for-runtime.sh) 增加只读的 `--list`。`out/` 被删除后，脚本会重新记录已有但不属于上游的空标记。
  - 新增 [fetch-cuttlefish-host.sh](../tools/fetch-cuttlefish-host.sh) 与只读检查 [verify-aosp-tree.sh](../tools/verify-aosp-tree.sh)。
  - [probe-hyperv-b2.ps1](../tools/probe-hyperv-b2.ps1) 的 COM1 管道名改为跟随 `-VmName`，因此可以用独立 VM 验收而不影响日常的 `WsaHyperVB2`。
  - B2 构建记录更正为在 A2 的 `out/` 上执行 `installclean` 后的增量构建。
- **验收中发现并修复的问题：**
  - **overlay 行尾。** Windows 工作副本中有 12 个 overlay 文件是 CRLF，Git 索引中是 LF。`.gitattributes` 只在检出时转换，所以 B2 首次验收用的是 CRLF 测试 APK 源文件。修复后这些文件转为 LF 并重新暂存；在 Hyper-V 目标下重建探针 APK（`~/aosp/logs/repro-probes-lf.log`）后，DEX APK 不变，Native/WebView APK 字节变化。`verify-aosp-tree.sh` 已增加 CR 检查。
  - **ADB 服务残留。** 探针执行 `adb start-server` 后，`adb fork-server` 会继承输出句柄。以 `| Tee-Object` 运行时，摘要已写出，但外层命令一直不返回，需要手工停止 PID 22556。修复后脚本记录运行前 5037 端口是否在监听；如果 ADB 服务是脚本自己启动的，结束时执行 `adb kill-server`。
- **实测结果（WSL 2 Ubuntu 26.04，除非另注）：**
  - `bash tools/verify-aosp-tree.sh` 在实际 B2 树上 7 项 PASS，用时 1 分 19 秒。在临时仓库副本中把一个 overlay 改为 CRLF 后，脚本报告 overlay 差异和 CR 两项 FAIL，并以退出码 1 结束；早先对源码树做的负向测试同样得到 2 项 FAIL，测试后源码树已恢复干净。
  - 在空目录重新下载、校验并完整构建内核，用时 1506 秒。配置与 `System.map` 与 B2 相同；`bzImage` 只在构建序号（1 对 6）和构建时间上不同。
  - 在空的工具目录中打包，用时 51 秒。工具版本与原缓存相同；`SHA256SUMS` 中的非 VHDX 项与 B2 一致；两次打包的 Android 分区与 userdata 相同；ESP、`sda10` metadata 分区和 GPT 头部不同。
  - `fetch-cuttlefish-host.sh` 输出 `cuttlefish-base.deb: OK`，解包内容与 A2 所用相同。
  - 删除标记列表后重新运行裁剪脚本，用时 291 秒。前后都是 6,413 个 `.find-ignore`，重新生成的 6,410 项列表与原列表相同。
  - **[WSL]** `OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/B2-repro WSA_PACKAGE_OVERWRITE=1 bash tools/package-hyperv-aosp.sh`。**[Windows 管理员]** `wsl --shutdown` 后运行 `tools\probe-hyperv-b2.ps1 -VmName WsaHyperVB2Repro -WorkRoot C:\ProgramData\WsaHyperV\B2-repro -Cleanup`。两次运行均为 `result=PASS`：Gen 2、Secure Boot Off、`boot_completed=1`、SELinux `Enforcing`、fingerprint `CP4A.261205.010`、网络经 `http://192.168.50.1/` 得到 HTTP 200、JNI `abi=x86_64`、WebView PASS，DEX 计数在重启前后从 `1` 变为 `2`。
  - 第二次运行使用修复后的脚本，并通过 `*>&1 | Tee-Object` 运行。外层命令 317 秒后自行返回 `probe_exit=0`，此时没有 `adb.exe` 进程、5037 端口未监听，`WsaHyperVB2Repro` 已删除，`WsaHyperVB1` 和 `WsaHyperVB2` 保持 Off。
- **证据：** 内核与打包测试日志、manifest、配置、`SHA256SUMS` 和工具 deb 清单位于 `~/aosp/logs/repro-2026-12-25/`，包括 `b2-repro-package.log` 和 `b2-repro-package-2.log`。Windows 侧证据位于 `C:\ProgramData\WsaHyperV\B2-repro\`：`b2-summary.txt`、`probe-run.log`、`probe-run-2.log`、`serial.log`、`adb-validation.log`、`network-validation.log` 和截图。启动过的 repro VHDX 已删除；`C:\ProgramData\WsaHyperV\B2` 与日常 VM 未改动。
- **未验证：** 在一台全新机器上从头到尾执行全部步骤；在空 `out/` 上直接构建 Hyper-V 产品。用户级工具版本没有锁定，已验证的版本记录在复现手册第 10 节。
- **下一步：** C1。

### C1 — 2026-12-25 — 通过

目标：宿主不经 ADB，只通过 Hyper-V Socket 完成版本握手、安装和启动，并验证断线重连与非法请求拒绝。协议见 [宿主桥协议](protocol.md)，设计取舍见 [架构](architecture.md)。

- **传输层试探（开发 VM `WsaHyperVC1Dev`，B2 镜像）：** **[WSL]** 用 gcc 静态编译 [vsock-echo.c](../tools/vsock-echo.c)，经 ADB 以 root 在来宾运行；**[Windows 管理员]** 用 Python `socket.AF_HYPERV` 连接。结果如下：
  - 宿主连来宾不需要在 `GuestCommunicationServices` 注册表中登记服务 GUID。连接约 2 ms 建立，来宾看到 `peer_cid=2`。
  - 端口无人监听时，Hyper-V 不会立即拒绝，而是等到连接超时（`HVSOCKET_CONNECT_TIMEOUT`）后报 `WSAETIMEDOUT 10060`。
  - 任一端关闭或来宾进程退出时，对端读到 EOF。
  - 非管理员令牌报 `WSAEACCES 10013`。
- **实现：**
  - 来宾代理 [wsa-bridge](../aosp-overlays/wsa-bridge/README.md)：平台签名的 Java 应用 `org.wsa.bridge`，位于 `system_ext`，`persistent`，不是 privileged。它在 vsock 端口 `0x5753` 监听，通过 PackageInstaller 会话安装，并以 `NEW_TASK` 启动 launcher Activity。
  - 宿主端：.NET 10 库 `Wsa.Host.Bridge` 和命令行工具 `wsa-hostctl`（[host/README.md](../host/README.md)）。
  - 验收脚本：[probe-hyperv-c1.ps1](../tools/probe-hyperv-c1.ps1)。与 B2 共用的 VM 辅助函数提取到 [WsaHyperV.psm1](../tools/WsaHyperV.psm1)。
- **试错与修复：**
  1. **SELinux neverallow。** `m WsaBridge selinux_policy` 在 `system/sepolicy/private/domain.te:2427` 失败：AOSP 只允许 AVF 域创建、绑定和接受 vsock（`~/aosp/logs/c1-bridge-module.log`）。参照 goldfish 和 Trusty 的来宾—宿主通道，只给 `wsa_bridge_app` 加 `unconstrained_vsock_violators`，并且不授予 `connect`。之后模块构建 04:26 通过（`c1-bridge-module-2.log`），完整 `m -j4` 05:12 通过（`c1-build.log`）。修改 `BoardConfig.mk` 后的首次 Soong 分析约 30 分钟。
  2. **锁屏导致启动的应用不可见。** 第 1 次运行（`probe-run.log`）中，连接、握手、Ping 和安装都通过，但 `OpenApp` 报“no visible task”。经 ADB 查明：冷启动后锁屏处于显示状态（`isKeyguardShowing=true`），默认显示器被置为 sleeping，新 task 被立即暂停。B2 没有遇到这个问题，是因为它经 ADB 执行了 `wm dismiss-keyguard`。诊断时在开发镜像上执行 `locksettings set-disabled true`，随后 26 项全部通过（`diagnostic-keyguard-disabled.log`，不计为验收）。修复方式是在产品属性中设置 `ro.lockscreen.disable.default=true`；它只在 userdata 首次初始化时生效。同时 `LAUNCH_FAILED` 的报错会带上 task 的 `sleeping`/`visible` 状态。重建只重新生成 Kati，用时 03:24（`c1-build-2.log`）。
  3. **AVC 计数误报。** 第 1 次运行的观察项得到 1 条 AVC，实际匹配的是 adbd 记录的 grep 命令本身，已改为 `[a]vc` 模式。第 2 次运行得到 0，但同时有 `grep: *denied: No such file or directory`。原因是 Windows PowerShell 5.1 不转义原生命令参数中的双引号；已用临时脚本在 5.1.26100 下复现：双引号版被拆成两个参数，单引号版保持完整。远端命令改为单引号后，第 3 次运行得到可信的 0。
- **最终验收（2026-12-25）：**
  - **[WSL]** `OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/C1 WSA_PACKAGE_OVERWRITE=1 bash tools/package-hyperv-aosp.sh`（`c1-package-3.log`）。
  - **[Windows 管理员]** `wsl --shutdown` 后运行 `powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-c1.ps1 -ObserveWithAdb -Cleanup`。
  - 第 2、3 次运行都是全新打包的冷启动，`wsa-hostctl c1-acceptance` 均为 26/26 PASS，`adb_processes_during_socket_phase=0/0`。来宾代理在启动完成后监听，第 3 次运行时宿主在其开始监听后 0.4 秒完成握手，全程没有手动解锁。
  - 安装 `WsaDexProbe.apk` 用时 6.9 秒，`versionCode=37`；`OpenApp` 得到 task 9、display 0。之后依次拒绝不存在、为 0、已占用或越界的窗口标识，未绑定的 `SetFocus`、未知类型 `0x99` 和 SHA-256 不符的安装，同一连接仍能回应 Ping。
  - 断开后立即重连得到新会话，旧会话的窗口 1 被拒绝；重新打开并关闭窗口（`taskRemoved=true`）；新会话接管后，旧连接收到 `SESSION_REPLACED`。
  - 主版本 2 得到 `UNSUPPORTED_VERSION`，回复中带受支持的版本 `{"major":1,"minor":0}`。握手前请求、65,537 字节的 JSON、1,048,577 字节的数据帧、错误 magic 和握手超时都被拒绝并断开连接。之后新连接仍能打开、关闭窗口 2。
  - Socket 阶段结束后，ADB 只读观察：安装者为 `org.wsa.bridge`，代理域为 `u:r:wsa_bridge_app`，SELinux `Enforcing`，代理的 AVC 拒绝为 0。
- **B2 回归：** **[WSL]** 将同一构建打包到 `B2-repro`（`c1-b2-regression-package.log`）；**[Windows 管理员]** 运行 `tools\probe-hyperv-b2.ps1 -VmName WsaHyperVB2Repro -WorkRoot C:\ProgramData\WsaHyperV\B2-repro -Cleanup`。结果 `result=PASS`，同时验证了提取共用模块后的 B2 脚本：网络经 `http://192.168.50.1/` 通过，DEX/JNI（`x86_64`）/WebView PASS，DEX 计数在重启前后从 1 变为 2。
- **证据：**
  - `C:\ProgramData\WsaHyperV\C1\`：最终运行的 `c1-summary.txt`、`c1-acceptance.log`、`c1-adb-observation.log`、`serial.log`、`probe-run-3.log`；第 2 次运行的 `*-run2.*` 与 `probe-run-2.log`；第 1 次运行的 `probe-run.log`；`diagnostic-keyguard-disabled.log`。
  - `C:\ProgramData\WsaHyperV\C1-dev\transport\`：传输层试探记录。其中非管理员试探记录含本机账户名，不提交。
  - `C:\ProgramData\WsaHyperV\B2-repro\probe-run-c1-regression.log`；WSL `~/aosp/logs/c1-*.log`。
  - 启动过的 VHDX 和 `WsaHyperVC1Dev` 已删除；`WsaHyperVB1`、`WsaHyperVB2` 和 `C:\ProgramData\WsaHyperV\B2` 未改动。
- **影响与限制：**
  - 宿主端必须以管理员运行。C2 的普通权限窗口程序需要经由提升权限的宿主代理访问。
  - 来宾默认关闭锁屏（理由见 [架构](architecture.md)）。
  - `OpenApp` 目前在默认显示器上启动，每窗口一个虚拟显示器放到 C2。`UpdateGeometry`/`SetFocus`/`Input` 在窗口校验后返回 `NOT_IMPLEMENTED`。
  - 断线后丢弃该会话的窗口映射，但保留 task；不支持重新附着旧窗口。新的 Hello 会接管旧会话。
  - userdebug 镜像仍开放 TCP 5555 的 adbd，C1 只用它做 Socket 阶段之后的只读观察。
- **未验证：** 只属于 Hyper-V Administrators 组（非完整管理员）的令牌能否连接；宿主连接保持期间来宾重启的行为。
- **下一步：** C2。宿主创建 HWND，来宾为每个窗口建立虚拟显示器和 Surface，再接入画面通道与按显示器路由的输入。

后续按任务追加简短记录：`任务 ID — 日期 — 通过/失败/未验证`，并附实际命令、证据位置、阻塞和下一步。不要把计划中的操作写成已执行。

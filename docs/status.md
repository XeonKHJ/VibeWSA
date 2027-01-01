# 交接记录

**状态：WHP + `crosvm` + `virtio-gpu / gfxstream` 跨进程零拷贝 WinUI 3 全路线里程碑（A1–A3、PoC 1–4、B1–B2、C1–C3、D1、E1、F1–F5、v2 G1–G5 及 v3 **H1、H2**，协议 v1.10 / `WsaBridge 0.10.0` + 零 Debug CRT 运行时 + `2.751 GiB` 瘦身 MSIX + 纯 Windows 可选只读 EROFS/`overlayfs` 扩展盘架构与在线 ARM64 转译插件）已全部通过实机验收与独立 Review 闭环（2027-01-01）；G6 真实物理硬件边界核查已于本机实测留证并按规范记为阻塞，保留未勾选状态；历史 Hyper-V Gen 2 A1–D1 里程碑归档于 `milestone/hyperv-gen2-d1-pass`。**

**下一项：执行 v3 实施计划 [H3（可选精简 Google Play + GMS 插件、按应用自动识别启停与空闲换出磁盘内存治理，协议 v1.11）](implementation.md#h-发行瘦身插件化扩展生态设置中心与多媒体外设直通v3)；G6 物理硬件边界核查待接入对应物理设备后按 `tools\probe-whp-g6-hardware.ps1` 与 [复现手册](reproduce.md#156-g6物理硬件边界核查与复验前置检测) 补测。**

| 项目 | 当前记录 |
|---|---|
| AOSP 源码 | WSL 的 `~/aosp/src`；`android-17.0.0_r2`；1,086 个项目；约 177 GiB（未手工修改，`verify-aosp-tree.sh` 7/7 PASS） |
| 锁定 manifest | [android-17.0.0_r2.lock.xml](../manifests/android-17.0.0_r2.lock.xml)；SHA-256 `b8f54f6ecc2b72bbff2cc0a1295c6fd3763ea64aa267d46ffb926f32aaf09fee` |
| Cuttlefish 对照 | `aosp_cf_x86_64_only_phone-cp4a-userdebug`；平台 17；Build ID `CP4A.261205.010`；安全补丁 `2026-12-05` |
| WSL 2 构建环境 | Ubuntu 26.04 LTS x86_64；WSL 30 GiB RAM / 20 GiB swap；源码和输出均在 ext4；必需工具检查通过（已清理旧 Gen 2 内核与无用产品输出释放 ~30 GiB） |
| Windows WHP 宿主 | Windows 11 x64；`HypervisorPlatform=Enabled`（`WHvGetCapability(HypervisorPresent)=1`）；GPU `Intel(R) Arc(TM) 140V GPU (16GB)` 驱动 `32.0.101.8991` / Vulkan `1.4.356`；活动显示器 `DELL S3225QC`（`3840×2160`，支持 `120 Hz` 且启用 Windows 11 DRR 动态刷新率）；Rust `1.88.0`、LLVM `23.1.7`（`clang-cl`）、VS 18 Community（MSVC `14.51.36231`）、Vulkan SDK `1.4.370.0`、Windows SDK `10.0.28000.0`、.NET 10 |
| WHP 运行时（H1） | `%LOCALAPPDATA%\WsaWhp\runtime\`（**0 个 Debug CRT DLL / 导入**）：`crosvm.exe`（`9,470,464 B`，SHA-256 `c68ea64a575c825e24ca04623580e64266e5faca17cb6ffc2da0f8e502d27114`，含 `whp-host.patch`、`whp-audio-wasapi.patch`、`whp-balloon-perf.patch`、`whp-net-dynamic.patch` 与 `whp-r8brain-release.patch`）、`gfxstream_backend.dll`（`5,815,296 B`，SHA-256 `8196b5acf79683e32be528d797353466dd35fd61d661ec7495b567de6b716b3a`）、`libslirp-0.dll`（`af8f2ed82fa4d3bd...`）、Release `/MT` `r8Brain.dll`（`230,912 B`，SHA-256 `029ebe1f0b10ddd7a26e71f0557581b50ef1e96e9b4749ae0adbd4fac90d8413`，仅依赖 `KERNEL32.dll`） |
| WHP PoC 1–4 实测 | **全部通过（2026-12-29，普通用户 Medium Integrity）**：冷启动 109.1 s / 暖启动 12.5–16.1 s、SELinux `Enforcing`、真实 Intel Arc 140V Vulkan 1.4 / ANGLE GLES 3.2（零 SwiftShader）、跨进程零拷贝 WinUI 3（60 Hz `60.09 fps / P50 0.36 ms`；120 Hz **`118.51 fps / P50 0.33 ms / P95 0.46 ms`**，零 H.264、零 CPU 拷贝、零 TDR）、`libslirp` HTTP 200/301、非管理员 `AF_VSOCK` / `virtio-console` Named Pipe |
| 历史 Gen 2 基线 | Git 标签 `milestone/hyperv-gen2-d1-pass`（`a6848e2`）：Gen 2 H.264 C2 `30.9 fps / P95 27.194 ms`，C3 双窗 `29.1–31.0 fps / P95 10.6–45.5 ms`，D1 `user` 无 ADB PASS |
| 验收进度（WHP 路线） | **A1、A2、WHP PoC 1–4、A3、B1、B2、C1、C2、C3、D1、E1、F1、F2、F3、F4、F5、G1、G2、G3、G3b、G4、G5、H1、H2 全部通过** |
| 已知未验证边界 | 1) 活动显示器 `DELL S3225QC`（`3840×2160`、最大 `120 Hz`）开启了 Windows 11 DRR（动态刷新率），空闲测量时 `DwmGetCompositionTimingInfo` 报告 `60.00 Hz`（脚本未调用 `SetDisplayConfig` 强改刷新率），因此 120 Hz 实测仍为来宾 120 Hz VSync 到宿主 Flip-Discard 全速零拷贝吞吐（`119.690–120.004 fps`），固定非 DRR 物理 120 Hz DWM 锁相与真实跨多 DPI 显示器拖动保持“未验证”；2) D1 使用仓库外自有校验密钥生成 `dev-keys` raw 构建，正式对外发布须替换为受保护外部密钥签名产生 `release-keys`；3) F2 已在 Intel Arc 140V 实机验证 `WsaZcAttachReqV2` GPU LUID 握手与对齐（`luid_matched=true`），NVIDIA/AMD 异构双卡机实机换卡热路径待有对应物理设备时复验；4) F4 已在真机 WHP 完成协议 v1.7 多指/触控笔/压感/倾角/橡皮擦与双窗零串触端到端实测，实体多点触控屏/数位笔硬件手势体验待接入物理触控设备时复验。 |

### H2（WHP） — 2027-01-01 — 通过

- **实现与构建：**
  - **来宾早期只读扩展盘 `/oem` + 第二阶段 `u:r:init:s0` 只读 `overlayfs` 与 `/oem/addon.prop`（[WSL]）：** 更新 `tools/apply-aosp-runtime-patches.sh`、`tools/package-whp-aosp.sh` 与新增 `aosp-overlays/wsa-bridge/sepolicy/wsa_addon_overlay.te`（纯 LF）：第一阶段 `first_stage_mount_android.cpp` 在内核参数含 `androidboot.wsa_addon=1` 时从 PCI `0000:00:03.0`（`vdc`）只读挂载 EROFS 至 `/oem`（未附着扩展盘时零延时、零改动）；第二阶段 `init.cpp` `SecondStageMain`（`u:r:init:s0`，紧邻 `PropertyInit()` 前，借助既有 `domain.te:33` `allow domain init:fd use;` 且仅叠加非可执行目录 `/system/lib64`、`/system/etc` 与 `/product/{priv-app,app,framework,etc,lib64}` 配合 `/system/bin/arm64` 只读 `MS_BIND`，零 `neverallow` 冲突、零 AVC）激活只读 `overlayfs`，并由 `property_service.cpp` `PropertyLoadBootDefaults()` 加载 `/oem/addon.prop` 覆写 ABI / `NativeBridge` 属性而不改动不可变 `os.img`；重编 `aosp_whp_x86_64-cp4a-user`（`verify-aosp-tree.sh` **7/7 PASS**，`audit-whp-release.sh` **8/8 PASS**），重新打包纯净 `x86_64` 镜像（`arm64_translation=0`、`os_readonly=1`、`build_type=user`）至 `%LOCALAPPDATA%\WsaWhp\images\d1-release`（`os_img_sha256=4e199b496b325099...`）与 `d1`（`os_img_sha256=423ff1d44df7c48e...`）；
  - **纯 Windows（零 WSL 运行时依赖）只读 EROFS 构建器、Ext4/ZIP64/Sparse/LP 读取器与 `wsa-ctl addon` 管理器（[Windows 原生]）：** 新增 `host/core/ErofsWriter.{h,cpp}`（4 KiB 块、64 B 扩展 inode、字典序目录块、无尾零 `security.selinux` 内联扩展属性、符号链接、多扩展合并 `ImportFromErofsImage` 与原子落盘，经上游 Linux `fsck.erofs` 零错验证）、`host/core/Ext4Reader.{h,cpp}`（只读 ZIP/ZIP64 `> 4 GiB`、Android Sparse `0xED26FF3A`、GPT、Android LP `'0PLA'` super 与 Ext4 Extent/间接块/软链，含超级块不变量、深度防环与防溢出加固）与 `host/core/AddonManager.{h,cpp}`（WinHTTP 自动代理 + HTTPS `dl.google.com`/`*.google.com` 白名单官方 Android 17 目录拉取、显式 `--accept-license` 门控、SHA-1 与 ELF64/`NativeBridgeItf` v2..9/SDK 37/软链越界校验、`binfmt_misc` 解释器路径重写至 `/oem/system/bin/*`、基于 `beforeFinalize` 钩子的安全提交与 `LocalState\addons\` 持久化，跨 MSIX 升级自动保留）；更新 `PackagePaths.{h,cpp}`、`VmSupervisor.{h,cpp}`（仅当存在启用扩展时挂载 PCI `00:03.0` `ro=true,sparse=false` 与 `androidboot.wsa_addon=1`）、`BridgeGateway.cpp`（暴露 `daemonPid`/`addonsDir`/`activeAddonImgPath`/`activeAddons`）、`host/ctl/main.cpp`（`addon {catalog,status,install,enable,disable,uninstall}` 及 PID 同步优雅停机 + 真正自动重启的 `--restart` 闭环）、`tools/msix/build-wsa-msix.ps1`（基于磁盘实算 64 位 SHA-256 的原子 `.cache`）、`tools/msix/{install,uninstall}-wsa-msix.ps1`（45 s 优雅退场等待）与 `tools/probe-whp-h2.ps1` / `tools/whp/whp_h2_runner.py`。
- **独立 Review 闭环记录（两轮代码合规 + 7 项畸形镜像对抗测试 + 无 WSL 实机模拟真人操作审查）：**
  - 提交用户本次指定的独立 Review 模型开展静态合规审计与无 WSL（`wsl --shutdown`）Windows 11 x64 WHP 实机交互审查（Medium Integrity `S-1-16-8192`、0 ADB、0 仓库文件修改）：第 1 轮验证来宾第一/二阶段 `/oem` EROFS + `overlayfs`（0 AVC）、确定性比特一致打包（双次 `SHA-256 = 7aed9cb01574141b...`）、0 Debug CRT / 0 MF 编解码器导入及全部实机 `WsaArm64Showcase` 交互（`NEON Physics`、`binfmt_misc(rc=0)`、`Vulkan ok:true`、中文 IME `测试中文种子`、3D 拖拽缩放与 `960×640 ↔ 1440×900` resize），并检出 3 项可操作缺陷：`build-wsa-msix.ps1` GZIP 缓存未先哈希磁盘 `userdata.img` 且非原子写入、`Ext4Reader.cpp` 对畸形 ext4 超级块（`inodes_per_group=0` / `s_log_block_size=22` 等）缺少校验触发 `0xC0000094` 并泄漏 `.work_arm64_*`、以及 `wsa-ctl addon ... --restart` 在校验前停机且未自动重启守护进程与 `whp_h2_runner.py` 交互/启停覆盖不足；
  - 逐项修复并重编重验后，第 2 轮复审通过 `build-wsa-msix.ps1` 篡改缓存负向测试、7 项畸形 ext4/cyclic-extent/sparse/ZIP64/LP 对抗测试（全部返回 `rc=1` 且 0 泄漏 `.work_*`）、运行中开窗状态下 4 项失败 `--restart` 均零干扰保护原 VM 与窗口、有效 `install`/`disable`/`enable`/`uninstall --restart` 均返回 `daemonRestarted=true` 且立即 `wsa-ctl status` 可用、并目视核验 `WsaArm64Showcase` 中文 `复审通过2027` + `binfmt_misc(rc=0)` + `Vulkan ok:true` 与清理后 0 残留进程，给出明确 **`VERDICT: PASS`**（本项无因锁屏/灭屏跳过的 Review 子项）。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，结束后 0 残留进程）：**
  - **H2 专项验收（`wsl --shutdown` 无 WSL 态）**：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-h2.ps1` → **`WHP H2 ACCEPTANCE PASSED`（`result=PASS`）**：
    - 官方在线目录：`system-images;android-37.2;google_apis_playstore;x86_64`（`2,466,342,817 B`，SHA-1 `cef8bd66...`）；负向门控：`consent_rejected_without_flag=true`、`corrupt_source_rejected=true`；`pe_mf_codec_imports=0`、`debugCrtDllCount=0`；
    - 阶段 1（纯净 `x86_64` MSIX `1.10.0.0`）：冷启 `41.31 s`、`guestSupportedAbis=x86_64`、`guestNativeBridge=0`、拒绝纯 ARM64 APK（`INSTALL_FAILED_NO_MATCHING_ABIS`）；
    - 阶段 2（纯 Windows 在线/本地 `arm64-addon.img` + `--restart` 自动重启）：`36,249,600 B`（91 文件、`NativeBridgeCallbacks v8`、`SHA-256 7aed9cb01574141b...`）、`WindowsApps\...\os.img` 零改动、`daemonRestarted=true`、`guestSupportedAbis=x86_64,arm64-v8a`、`guestNativeBridge=libndk_translation.so`、`WsaArm64Showcase`（含 `NEON Physics`、`binfmt_misc(rc=0)`、`Vulkan ok:true`、中文 IME `H2中文测试`、拖拽与 resize）及 `WsaBenchArm64` 零拷贝呈现；
    - 阶段 3（MSIX `1.10.0.0 → 1.10.1.0` 原地升级 + `disable`/`enable --restart`）：升级无损保留 `arm64-addon.img`；`disable --restart` 保留磁盘镜像并切回 `x86_64`，`enable --restart` 自动恢复 `x86_64,arm64-v8a`；
    - 阶段 4（`uninstall --restart` 还原与清理）：`arm64-addon.img` 删除并自动切回纯 `x86_64` 再次拒绝 ARM64 APK；MSIX 卸载 `remainingCount=0`、`localStateCleaned=true`、0 残留进程；
  - **C1 发行态回归（`d1-release` `user`）**：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1-release" -ApkPath "$env:LOCALAPPDATA\WsaWhp\images\d1\apks\WsaDexProbe.apk" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\h2-c1-reg" -NoConsole` → **`checks_passed=26/26`、`result=PASS`**（`buildType=user`、`selinuxEnforced=true`、`adbTcpPort=-1`）；
  - **G5 MSIX 回归**：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g5.ps1 -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\h2-g5-reg"` → **`WHP G5 ACCEPTANCE PASSED`（`result=PASS`、0 残留进程）**。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\{h2,h2-c1-reg,h2-g5-reg,h2-review}\`。
- **下一步：** H3 — 可选精简 Google Play + GMS 插件（`gms-addon.img`）、按应用自动识别启停与两阶段冷冻换出/停用内存治理（协议 v1.11）。

### H1（WHP） — 2027-01-01 — 通过

- **实现与构建（[Windows 原生]）：**
  - **开源 Release `/MT` `r8Brain.dll` 与零 Debug CRT 运行时：** 定位上游 `crosvm` `prebuilts` 误把 Cargo 恒设的 `DEBUG=false` 判为 Debug 从而下载依赖 `ucrtbased.dll`/`vcruntime140d.dll` 的旧 `r8Brain.dll`；新增 `tools/whp/build-r8brain-release.ps1`（校验 MIT 许可 `avaneev/r8brain-free-src` `version-6.5` / `3c930bf6825c0cfea4a813210c83b1a650c820b5` 全部 19 份源文件 SHA-256，以 MSVC `/O2 /GL /MT /LD` 编译 `r8Brain.dll` `230,912 B` + `r8Brain.lib` 并校验 4 项 C ABI 导出与仅依赖 `KERNEL32.dll`）与标准补丁 `runtime-patches/crosvm/whp-r8brain-release.patch`（`win_audio/build.rs` 支持 `WSA_R8BRAIN_DIR` 并自动清除旧 Debug CRT DLL）；在 `tools/whp/build-whp-runtime.ps1` 接入 Release `r8Brain.dll` 构建及 `dumpbin /dependents` 全量 PE 0 Debug CRT 门控，重编部署 `crosvm.exe`（`9,470,464 B`，SHA-256 `c68ea64a575c825e...`）与 `r8Brain.dll`（`230,912 B`，SHA-256 `029ebe1f0b10ddd7...`）；
  - **零外部依赖流式 GZIP 稀疏解压与瘦身 MSIX 打包：** 新增 `host/core/GzipStream.{h,cpp}`（纯 C++20 RFC 1951 DEFLATE + RFC 1952 GZIP 流式解压，支持 `> 4 GiB` `ISIZE mod 2^32`、串联多成员 GZIP、CNG `BCrypt` 流式 SHA-256、`FSCTL_SET_SPARSE` 按 `64 KiB` 子块跳过全零块写盘与 `.init_tmp` 异常清理原子提交）；更新 `tools/msix/build-wsa-msix.ps1`（门控拒绝任何 Debug CRT DLL，将 `4,280 MiB` 空白 `userdata.img` 流式无损压缩为 **`4.16 MiB`** 的 `images\userdata.img.gz` 并在暂存 `manifest.txt` 写入 `userdata_template_compressed=gzip`、`userdata_img_bytes=4487905280` 与 `userdata_img_gz_sha256`）、`VmSupervisor.{h,cpp}` + `BridgeGateway.cpp`（首次启动自动优先流式解压 `userdata.img.gz` 并向后兼容未压缩 `userdata.img`，在 `status` RPC 暴露 `userdataInitSource`/`userdataInitElapsedMs`/`userdataInitSparseWrittenBytes`）与 `host/ctl/main.cpp`（`EnsureDaemonRunningIfDefaultPipe` 增加 `WaitForSingleObject` 早退快速失败检测）。
- **独立 Review 闭环记录（代码合规 + 算法对抗 + 模拟真实人类实机操作审查）：**
  - 提交用户本次指定的独立 Review 模型开展静态审查与独立实机测试（Windows 11 x64 WHP 普通用户 Medium Integrity `S-1-16-8192`、0 ADB、0 仓库文件修改）：逐行核验 `GzipStream.cpp` 位流/窗口/越界/回滚安全并构造 7 项独立边界对抗用例（串联 3 成员多选项 GZIP、篡改 CRC-32/ISIZE/SHA-256/总长、流截断、尾挂垃圾与未压缩 `userdata.img` 回退）全部符合预期；验证 `whp-r8brain-release.patch` 幂等、19 份 `r8brain-free-src` 哈希 100% 匹配，经 `ctypes` 实测 `r8Brain.dll` 三组重采样稳态 SNR 达 **`175.05 dB`**；在实机侧载 `WsaWhp_1.10.0.0_x64.msix`（实测 `WindowsApps` 体积 **`2.751 GiB`**、运行时及运行中三进程内存模块均为 0 Debug CRT / 0 MF 编解码器）完成 `AppExecutionAlias` 首次冷启流式解压（`9.32 s`、物理占用 `123.56 MiB`）、双栏 `Settings` 点击/滚轮/中文 IME 搜索/窄宽折叠展开、`WsaAudioProbe` 440 Hz 播放（`62.40 dB SNR`）/并发缩放（`65.61 dB SNR`）/立体声与 `audio rebind` 热重绑零爆音、开始菜单 `.lnk` 启动 `WsaDexProbe` 中英文输入与关机重启 + 原地升级 `run=1(AMBER) → run=2(GREEN) → run=3(AMBER)` 持久化（`userdataInitSource="existing"`）及彻底卸载零残留核查，目视核验 13 张零拷贝截图，首轮给出明确 **`VERDICT: PASS`**（本项无因锁屏/灭屏跳过的 Review 子项）。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，结束后 0 残留进程）：**
  - **H1 专项验收**：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-h1.ps1` → **`WHP H1 ACCEPTANCE PASSED`（`result=PASS`）**：
    - 全部 7 个运行库/宿主 PE：`runtime_debug_crt_files=0`、`debug_crt_imports=[]`、`pe_mf_codec_imports=0`、`r8Brain.dll` 仅导入 `KERNEL32.dll`；
    - 坏包负向拦截：`corrupt_gzip_negative_test.rejected=true`、`exit_code=1`、`leftover_disk_files=[]`；
    - 瘦身 MSIX：`WsaWhp_1.10.0.0_x64.msix` `1.178 GiB`（`1,264,848,765 B`、`Valid` 签名），`images/userdata.img.gz` `4.16 MiB`（`4,364,936 B`），安装后 `WindowsApps` 实际占用由 `~6.9 GiB` 降至 **`2.751 GiB`（`2,953,669,360 B`）**，`debug_crt_dlls_in_windowsapps=0`；
    - 首次冷启流式稀疏解压：`userdataInitSource=gzip`、`userdataInitElapsedMs=9926 ms`、`userdataInitSparseWrittenBytes=1,660,832 B`、首启后 `LocalState\disks\userdata.img` 逻辑 `4,487,905,280 B` / NTFS 物理仅 **`116.38 MiB`**、`settings_screenshot 2240×1520 non_black_ratio=1.0`、`dex_run1=AMBER`；
    - 原地升级 `1.10.0.0 → 1.10.1.0`：`userdata_preserved=true`、`userdata_init_source=existing`、`dex_run2=GREEN`；卸载后 `remainingCount=0`、`localStateCleaned=true`、0 残留进程；
  - **G2 音频回归（验证 Release `r8Brain.dll` 与未压缩 `userdata.img` 兼容）**：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g2.ps1 -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\h1-g2-reg"` → **`PASS`**（并发 resize `88.2 ms` 音频 `64.14 dB SNR` 零断音、立体声分离度 `104.8 dB`、4 次热切换与麦克风采集全通）；
  - **G5 MSIX 全流程回归**：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g5.ps1 -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\h1-g5-reg"` → **`WHP G5 ACCEPTANCE PASSED`（`result=PASS`）**。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\msix\WsaWhp_1.10.0.0_x64.msix`、`%LOCALAPPDATA%\WsaWhp\logs\{h1,h1-g2-reg,h1-g5-reg,h1-review}\`。
- **下一步：** H2 — 纯 Windows 可选只读扩展盘架构（`LocalState\addons\` + `overlayfs`）与在线 ARM64 转译插件。

### G6（WHP） — 2026-12-31 — 阻塞（缺对应物理硬件，按规范保留未完成 `[ ]`）

- **只读硬件拓扑核查（[Windows 普通用户 Medium Integrity `S-1-16-8192`]）：** 新增只读物理硬件前置探测脚本 `tools/probe-whp-g6-hardware.ps1`（启用 `Per-Monitor V2` DPI 感知与 `Pack=1` `DWM_TIMING_INFO`，不调用 `SetDisplayConfig` 改动宿主显示设置），实测输出至 `%LOCALAPPDATA%\WsaWhp\logs\g6\g6-hardware-audit.json`：
  - **GPU 适配器**：仅检测到 1 张集成显卡 `Intel(R) Arc(TM) 140V GPU (16GB)`（`PCI\VEN_8086&DEV_64A0`，驱动 `32.0.101.8991`），无 NVIDIA（`VEN_10DE`）/ AMD（`VEN_1002`）独显或双卡 → `nvidia_amd_or_dual_gpu_hot_rebind=BLOCKED_MISSING_HARDWARE`；
  - **显示器与 DWM 刷新率**：仅连接 1 块活动显示器 `\\.\DISPLAY1`（`2880×1800`，`192 DPI / 200%`，`currentRefreshHz=60` / `maxRefreshHz=120`，`DwmGetCompositionTimingInfo` `dwmComposeHz=60`；接外接 `DELL S3225QC` 时亦处于 Windows 11 DRR 60 Hz 态）→ `fixed_non_drr_120hz_dwm_lock=BLOCKED_MISSING_HARDWARE_OR_DRR_ACTIVE`、`multi_monitor_mixed_dpi_drag=BLOCKED_MISSING_HARDWARE`；
  - **物理触控/数位笔数字化仪**：`SM_DIGITIZER=0`、`SM_MAXIMUMTOUCHES=0`、`GetPointerDevices=0` → `physical_multitouch_pen_digitizer=BLOCKED_MISSING_HARDWARE`；
  - **结论**：`g6OverallStatus=BLOCKED_MISSING_PHYSICAL_HARDWARE`，严格遵守 [AGENTS.md](../AGENTS.md)“缺环境就记为阻塞，不得标成通过”，[实施计划](implementation.md) 中 G6 保留 `[ ]` 未勾选状态，待具备对应物理设备时继续复验。
- **独立 Review 闭环记录：** 经用户本次指定的独立 Review 模型核查 `tools/probe-whp-g6-hardware.ps1` 只读合规性、独立实机复跑并通过 DXGI / PnP / DisplayConfig / RawInput HID 交叉核对全部 4 项物理硬件边界与文档阻塞记录，给出明确 **`VERDICT: PASS`**（本项无因锁屏/灭屏跳过的 Review 子项）。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\g6\g6-hardware-audit.json`。

### G5（WHP） — 2026-12-31 — 通过

- **实现与构建：**
  - **100% 只读 `os.img` 架构改造与最新 `aosp_whp_x86_64-cp4a-user` 发行构建（[WSL]）：** 升级 `tools/package-whp-aosp.sh`，将原位于 `os.img` 尾部的可写 `metadata`（64 MiB ext4）、`misc`（8 MiB）与 `frp`（8 MiB）分区迁入独立稀疏 `userdata.img`（`4280 MiB` GPT，`00:02.0`），使 `os.img`（`2640 MiB` GPT，`00:01.0`）仅包含 8 个只读 EROFS 系统分区（`system`/`product`/`system_ext`/`vendor`/`vendor_dlkm`/`odm`/`odm_dlkm`/`system_dlkm`，`manifest.txt` 标记 `os_readonly=1`），并增加 `sys_root/system/build.prop` 变体一致性断言及 `WSA_RELEASE_CERTIFICATE` 平台签名支持；基于最新全功能 overlay 完成 `aosp_whp_x86_64-cp4a-user` 全量编译（`verify-aosp-tree.sh` **7/7 PASS**，`audit-whp-release.sh` **8/8 PASS**：`ro.build.type=user`、`ro.debuggable=0`、`ro.secure=1`、`dev-keys`、0 ADB、2 项音频特性启用、18 项不支持硬件显式不可用），分别打包至 `%LOCALAPPDATA%\WsaWhp\images\d1`（含探针 APK、`os_img_sha256=7069101a85cd8165...`）与纯发行 `%LOCALAPPDATA%\WsaWhp\images\d1-release`（0 测试 APK、0 `adb.exe`、`os_img_sha256=30ab9ba79023f4fb...`）；
  - **打包态路径适配、WHP 前置检测引导 UI 与本地/侧载 MSIX 打包链路（[Windows 原生]）：** 新增 `host/core/PackagePaths.{h,cpp}`（适配 `Package.Current.InstalledLocation` 只读包路径、`ApplicationData.Current.LocalFolder` 可写用户状态目录及基于 `GetFileAttributesW` 的 `AppExecutionAlias` 版本稳定路径解析）与 `host/core/WhpPreflight.{h,cpp}`（经 `LOAD_LIBRARY_SEARCH_SYSTEM32` 加载 `WinHvPlatform.dll` 调用 `WHvGetCapability(HypervisorPresent)`，支持 `--simulate-whp-missing` / `WSA_SIMULATE_WHP_MISSING=1` 与 `OptionalFeatures.exe` 拉起）；更新 `VmSupervisor.{h,cpp}`（仅当 `os_readonly=1` 时向 `crosvm` 传递 `--block path=...,ro=true,sparse=false,pci-address=00:01.0` 直接只读挂载 `imageDir\os.img` 零复制，首次启动以 `FSCTL_SET_SPARSE` + 临时文件原子重命名初始化 `diskDir\userdata.img` 并带读错/短读清理，无调试串口的 `user` 发行版关机优先发 `crosvm powerbtn` 安全卸载 F2FS `/data` 再兜底 `crosvm stop`）、`DesktopIntegration.cpp`（打包态调用无参 `CreateToastNotifier()`、`AppxManifest` 接管 `.apk`/`wsa-toast:` 关联，`.lnk` 目标指向版本稳定别名 `%LOCALAPPDATA%\Microsoft\WindowsApps\wsa-ctl.exe`）、`wsa-ctl`（新增 `preflight` 子命令与无守护进程快速退出的 `shutdown`）与 `wsa-window-host`（新增 DPI 感知高分屏窗口缩放、暗色主题 WinUI 3 WHP 缺失引导界面及 `--whp-guide-screenshot` 离屏截图、`--packaged-entry` 启动引导与 `.apk`/`wsa-toast:` WinRT/Shell 激活）；新增 `host/msix/AppxManifest.xml.in`（声明 `WsaApp`/`WsaCtl`/`WsaDaemon` 三个独立 `AppExecutionAlias`、`.apk` 文件关联、`wsa-toast` 协议、`rescap:runFullTrust` + `rescap:unvirtualizedResources` + `desktop6:FileSystemWriteVirtualization=disabled` 确保真实开始菜单可见，并自动注入全部 23 项 Windows App SDK `inProcessServer`）与仓库外安全门控脚本 `tools/msix/{new-wsa-dev-cert.ps1,build-wsa-msix.ps1,install-wsa-msix.ps1,uninstall-wsa-msix.ps1}`（兼容 PowerShell 5.1/7 共存环境、打包完整 `crosvm` 运行时与伴随 DLL、严格 `MakeAppx` Schema 校验与 SHA-256 Authenticode 签名、安装/卸载前轮询等待进程退出）。
- **独立 Review 闭环记录（代码合规 + 模拟真实人类实机操作审查）：**
  - 提交用户本次指定的独立 Review 模型开展静态合规审计与独立 Windows 11 x64 WHP 实机真人生命周期交互审查（Medium Integrity `S-1-16-8192`、0 ADB、0 仓库文件修改）：核查 200 个追踪 + 11 个新增文件（0 私钥/证书/二进制入库、0 硬编码模型名、84 个 `.sh`/overlay 文件纯 LF、5 个宿主/运行时 PE 均 0 个 Media Foundation 编解码器导入、`os.img` 精确 8 个只读 EROFS 分区 + `userdata.img` 4 个可写分区、`WsaWhp_1.10.0.0_x64.msix` 309 项清单与签名 `Valid`）；并独立实机完成 WHP 预检与缺失快速失败/引导截图目视核查、侧载安装 `v1.10.0.0`、`--packaged-entry` 引导冷启（`21.09 s`）直挂 `WindowsApps\...\images\os.img`（`ro=true,sparse=false`、`LocalState\disks\os.img` 不存在、`userdata.img` 稀疏物理仅占 `121.12 MiB / 4280 MiB`）、双栏 Settings 全交互与 `phone ↔ tablet` / 窄宽动态缩放、经真实开始菜单 `.lnk`（`os.startfile` `0.67 s`）启动 `WsaDexProbe`（`AMBER` `run=1`）并输入中英文 `"G5 Review 你好世界 2026!"`、经打包 `.apk` 激活安装 `WsaNotifyProbe` 并完成通知权限弹窗/Windows 原生 Toast 镜像/`wsa-toast://` 冷开与复用窗口深链、`v1.10.0.0 → v1.10.1.0` 原地升级后直接运行既有 `.lnk` 验证 `GREEN`（`run=2` 持久化）以及干净卸载零残留与 `powercfg /requests` 洁净核查，首轮给出明确 **`VERDICT: PASS`**（本项无因锁屏/灭屏跳过的 Review 子项）。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，结束后 0 残留进程）：**
  - **最新 `user` 发行版 D1 只读分离回归**：`powershell -ExecutionPolicy Bypass -File tools\probe-whp-d1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1" -ReplacementImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1-release" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g5-d1-release"` → **`result=PASS`**（`d1_c1_checks=26/26`、`org.wsa.bridge/0.10.0`、`build_type=user`、`selinux_enforced=true`、`adb_tcp_port=-1`、`os_readonly_mounted=True`、`d1\os.img` 首启后字节零改写、直接切换 `d1-release\os.img` 后 `dex_before=AMBER → dex_after=GREEN`、`d1_c3` 双窗 `46.78 / 46.78 fps`、`P95 0.38 / 0.32 ms`、0 丢帧、`luid_matched=true`）；
  - **最新 `user` 发行版 E1 高刷 3D 零拷贝回归**：`powershell -ExecutionPolicy Bypass -File tools\probe-whp-e1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g5-e1-release" -NoConsole` → **`result=PASS`**（60 Hz **`60.003 fps`** / P50 `0.28 ms` / P95 `0.40 ms` / CPU `6.5%`、120 Hz **`120.000 fps`** / P50 `0.28 ms` / P95 `0.41 ms` / CPU `9.4%`、6 轮双窗 3D VRAM `41.0 → 44.5 → 15.6 MB` 无泄漏、`device_removed_hr=0x0`、`pe_mf_codec_imports=0`、`cpu_pixel_copy_bytes=0`）；
  - **G5 MSIX 打包/侧载/升级/卸载全流程验收**：`powershell -ExecutionPolicy Bypass -File tools\probe-whp-g5.ps1` → **`WHP G5 ACCEPTANCE PASSED`（`result=PASS`）**：
    - `WsaWhp_1.10.0.0_x64.msix`（`1,266,772,747 B` ≈ `1.18 GiB`，`SHA-256 d02b7b287aac034a...`，Authenticode `Valid`，`imageBuildType=user`，`osReadOnly=true`）与 `WsaWhp_1.10.1.0_x64.msix` 均通过严格 Schema 校验与签名；
    - 侧载 `v1.10.0.0` 冷启拉起双栏 Settings `24.99 s`（`2240×1520`）、`osImgPath` 位于 `C:\Program Files\WindowsApps\Org.Wsa.Whp.Subsystem_1.10.0.0_x64__yhm42h5zzm3tc\images\os.img`（`osReadOnly=true`，`LocalState` 无 `os.img` 副本）、安装 `WsaDexProbe` 得 **`AMBER`** 并生成指向 `%LOCALAPPDATA%\Microsoft\WindowsApps\wsa-ctl.exe` 的稳定开始菜单 `.lnk`；
    - 原地升级 `v1.10.0.0 → v1.10.1.0` 后 `LocalState\disks\userdata.img` 无损保留，无需重装直开 `WsaDexProbe` 显示 **`GREEN`（`run=2`）**；
    - `Remove-AppxPackage` 卸载后 `remainingCount=0`、`localStateCleaned=true`、`startMenuShortcutsCleaned=true`、`adb/crosvm/wsa-daemon/wsa-window-host` 均为 `0`。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\msix\WsaWhp_1.10.0.0_x64.msix`、`%LOCALAPPDATA%\WsaWhp\logs\{g5,g5-d1-release,g5-e1-release,g5-review}\`。
- **下一步：** G6 — 真实物理硬件边界核查与复验（按当前宿主机实际外设条件如实记录已覆盖项与缺硬件阻塞项）。

### G4（WHP） — 2026-12-31 — 通过

- **实现与构建：**
  - **零闭源入库 ARM64 `libndk_translation`（Berberis `16.0.0`）导入与 `/system` + `/product` 确定性同步打包（[WSL]）：** 新增非特权提取校验脚本 `tools/import-arm64-translator.sh`，从用户本地提供的匹配 `sdk=37`（Android 17 `x86_64-37.2_r08`）系统镜像提取 `libndk_translation.so`（`NativeBridgeCallbacks` v8）、`libberberis_exec_region.so`、21 个 `libproxy_arm64_to_x86_64_lib*.so`（含 `libEGL`/`libGLESv2`/`libGLESv3`/`libvulkan`/`libnativewindow`/`libaaudio`/`libOpenSLES`）、`ndk_translation_program_runner_binfmt_misc_arm64`、59 个 `EM_AARCH64` 来宾运行时库及 `berberis_arm_or_arm64.rc` / `binfmt_misc` 描述至仓库外 `~/aosp/arm64-translator`（`bundle_sha256=ac8847095abcac314d50848722273f885e26981fc3fe53364dd2548ce49a66f3`），并通过 4 项负向拦截单测（拒绝仓库内路径、SHA-256 篡改、SDK 不匹配、ELF `e_machine` 错位）；更新 `aosp_whp_x86_64.mk`、`init.wsa_whp.rc` 与 `tools/package-whp-aosp.sh`，使 `WSA_ENABLE_ARM64_TRANSLATION=0|1` 均确定性重写并重打包 `system.img` 与 `product.img`（`images/c2` `arm64_translation=0` `os_img_sha256=9b35b48fcfc8ead265db97919af9fe6b28a48807a489b9e90cb437b6f0ba090f`；`images/g4` `arm64_translation=1` `os_img_sha256=9601d6c340c10a75e3468c109b670eab022dee6d59674a8297241fa660845d07`），同时用 AOSP 预编译 Clang 交叉编译纯 `EM_AARCH64`（16 KiB `PT_LOAD` 对齐、零 `x86_64` 回退）的 `WsaBenchArm64.apk` 与代表性交互应用 `WsaArm64Showcase.apk`；`verify-aosp-tree.sh` **7/7 PASS**；
  - **三方同源 Clang `-O3` 基准套件、协议扩展与宿主管道退场加固（[Windows 原生 + WSL]）：** 新建共享单份 C++17 基准核心 `aosp-overlays/wsa-tests/bench/jni/wsa_bench_core.h`（5 项 CPU 核 + `BenchOpaqueZero`/`BenchDoNotOptimize` 防 DCE 屏障 + `RunGemmTileKernel` `__restrict` 向量化核 + 同源 27 立方体 8 谐波 3D 场景）、Windows 原生 `host/bench/wsa-bench-host.vcxproj`（LLVM `clang-cl /clang:-O3` D3D11 + CPU 基准）与 Android `WsaBenchX86_64.apk` / `WsaBenchArm64.apk` / `WsaArm64Showcase.apk`；在 `BridgeSession.java`、[docs/protocol.md](protocol.md)、`BridgeProtocol.{h,cpp}` 与 `BridgeGateway.cpp` 的 `0x0001 Hello` / `wsa-ctl status` 暴露 `supportedAbis` 与 `nativeBridge`；在 `WindowHostApp.cpp` 新增 `bench_begin`/`bench_collect` 零拷贝帧率与交接延迟采集及 `close_launcher` RPC，在 `wsa-ctl` 新增 `drag` 拖拽注入，并在 `ZeroCopyCore.cpp` / `DaemonRpc.cpp` 采用循环 `CancelSynchronousIo` 彻底消除 `crosvm` 常驻下 `wsa-window-host.exe` 关窗退场时的同步管道内核等待。
- **独立 Review 闭环记录（两轮代码合规 + 模拟真实人类实机操作审查）：**
  - 提交用户本次指定的独立 Review 模型开展代码/安全审计与独立 WHP 实机交互审查（Medium Integrity `S-1-16-8192`、0 ADB）：第 1 轮确认 ARM64 `NativeBridge` + GKI `binfmt_misc` + Vulkan/零拷贝 + 多窗交互链路通过，并检出 `MeasureKernel` 缺少防 DCE 屏障导致 `wsa_x86_64.int_branch` 的 `cold_first_ms=0`、Host `clang-cl` `/O2` 与来宾 Clang `-O3` GEMM 向量化编译选项未对齐（及报告脚注百分比写死）、`package-whp-aosp.sh` 仅重建 `system.img` 未同步重建 `product.img` 导致 `ro.product.product.cpu.abilist` 未同步共 3 项问题；全部修复重编重打包并验证后，第 2 轮复审完成静态/WSL 可复现核查与独立 WHP 实机真人操作（纯 ARM64 `WsaArm64Showcase.apk` 快捷方式/`.ico`、NEON 物理、`binfmt_misc` 独立 `EM_AARCH64` 子进程、Vulkan Ranchu、中英文标点输入法上屏着色、3D 拖拽旋转/滚轮缩放、`1440×900 → 720×1180 → 1280×800` 横竖屏动态 resize、返回键/关闭重开、与原生 `x86_64` 双栏 `Settings` 同屏多窗无串扰及卸载清理），给出明确 **`VERDICT: PASS`**（本项无因锁屏/灭屏跳过的 Review 子项）。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，结束后 0 残留进程）：**
  - **默认未转译镜像负向校验（`images/c2`，`arm64_translation=0`）**：`guestSupportedAbis=x86_64`、`ro.{product,system.product,product.product}.cpu.abilist=x86_64`、`guestNativeBridge=0`，安装纯 ARM64 `WsaBenchArm64.apk` 按预期拒绝并返回 `INSTALL_FAILED_NO_MATCHING_ABIS`；
  - **G4 专项验收与三方同源 Benchmark（`images/g4`，`arm64_translation=1`）**：`powershell -ExecutionPolicy Bypass -File tools\probe-whp-g4.ps1` → **`WHP G4 ACCEPTANCE PASSED`（`result=PASS`）**：
    - `boot_seconds=21.66`、`guestSupportedAbis=x86_64,arm64-v8a`（`/system` 与 `/product` 完全一致）、`guestNativeBridge=libndk_translation.so`、`/proc/sys/fs/binfmt_misc/{arm64_exe,arm64_dyn}` 均 `enabled`；
    - **CPU 五项同源基准（Host Windows x64 vs WSA `x86_64` vs WSA `arm64-v8a`，五项校验和 100% 一致）**：`int_branch` `1484.02` / `1343.41` / **`833.58 Mops/s`**（62.0% vs WSA `x86_64`）、`fp32_gemm_256` `38.14` / `24.72` / **`24.56 GFLOPS`**（99.4%，冷热 `8.50 → 4.10 ms`）、`fp64_gemm_192` `20.09` / `12.11` / **`13.07 GFLOPS`**（107.9%，冷热 `13.77 → 3.25 ms`）、`simd_f32x4` `45.66` / `43.33` / **`27.30 GFLOPS`**（63.0%，冷热 `6.46 → 3.23 ms`）、`lz_sha256` `703.92` / `698.00` / **`371.55 MiB/s`**（53.2%，冷热 `58.09 → 48.45 ms`）；
    - **3D 零拷贝图形与启动内存**：60 Hz 三端 `60.00 / 60.00 / 60.00 fps`（ARM64 交接 P50/P95 `0.274 / 0.370 ms`，`cpuCopyBytes=0`），120 Hz 三端 `120.00 / 120.01 / 120.01 fps`（ARM64 P50/P95 `0.296 / 0.402 ms`）；冷启动首帧 `121.45 / 803.56 / 701.06 ms`，热启动首帧 `90.66 / 472.48 / 294.26 ms`，来宾进程 RSS `149.28 MB`（`x86_64`）vs `182.09 MB`（`arm64-v8a`）；`selinux=Enforcing`、`avc_denials=0`、`daemon_exit_code=0`、0 残留进程；
  - **C1 / F3 / G3b 同构建回归（`images/g4`）**：`tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\g4"` **26/26 PASS**、`tools\probe-whp-f3.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\g4"` **PASS**（热启 `0.61 s`、空闲工作集净回收 `4598.6 MiB`）、`tools\probe-whp-g3b.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\g4"` **PASS**（双栏 `split_x=814`）。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\g4\{g4-summary.json,g4-benchmark-report.md,*.png}`。
- **下一步：** G5 — MSIX 安装包打包与 100% 只读 `os.img` 系统盘分离（基于最新 `user` 发行态的 D1/E1 回归 + 本地侧载安装/升级保数据/卸载清理及独立 Review 闭环）。

### G3b（WHP） — 2026-12-31 — 通过

- **实现与构建：**
  - **来宾 AOSP 原生平板大屏扩展、`tablet,nosdcard` 特征与双栏 `Settings` 加固（[WSL]）：** 在 `aosp-overlays/wsa_whp_x86_64/aosp_whp_x86_64.mk` 继承 `$(SRC_TARGET_DIR)/product/large_screen_common.mk`、显式打包 `androidx.window.extensions` 与 `androidx.window.sidecar`（含 `/system_ext/etc/permissions/androidx.window.{extensions,sidecar}.xml` `<library>` 声明）、配置 `PRODUCT_CHARACTERISTICS := tablet,nosdcard` 及 `persist.wm.extensions.enabled=true` / `persist.wm.extensions.activity_embedding_guard_with_android_15=false` / `persist.settings.large_screen_opt.enabled=true`；新建平台签名静态产品 RRO `aosp-overlays/wsa_whp_x86_64/overlay/settings/`（`wsa_whp_overlay_settings`，将双栏折合阈值对齐至 `600dp` 宽 / `400dp` 高以适配桌面任意比例拖拽，并在无电话模块平板配置下关闭 `config_show_emergency_settings`、`config_show_emergency_gesture_settings`、`config_show_emergency_info_in_device_info` 与 `config_show_sim_info`）；在 `BridgeApplication.java` 确保开机即时置位 `DEVICE_PROVISIONED=1` / `USER_SETUP_COMPLETE=1` 并在 `BridgeSession.java`（及 [docs/protocol.md](protocol.md)）的 `Hello` 响应补充 `characteristics`、`largeScreenOpt`、`windowExtensionsEnabled`；在 `tools/apply-aosp-runtime-patches.sh` 为 `BluetoothUtils`、`SavedBluetoothDeviceUpdater`、`BluetoothDeviceUpdater`、`BluetoothDevicesSlice`、`DiscoverableFooterPreferenceController`、`PreviouslyConnectedDevicePreferenceController` 与 `SavedDeviceGroupController` 补齐无蓝牙空适配器保护；`verify-aosp-tree.sh` **7/7 PASS**（177 个修改文件字节级可复现），构建并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`（`os_img_sha256=7c782321c30e99dc6de25f2713d057804e26a0145588b47dd78601c51efe839e`）；
  - **Windows 宿主平板 / 手机窗口模式预设与实时切换（[Windows 原生]）：** 在 `wsa-daemon`（`--window-mode tablet|phone`，默认 `tablet` `1120×760dp` 横屏双栏，非默认测试管道自动将 `window_mode.txt` 隔离于 `--log-dir`）、`wsa-ctl`（`window-mode [status|tablet|phone] [--apply-open]`、`launch --mode tablet|phone`，并对全部未知/残缺 CLI 参数严格返回退出码 `2`）、系统托盘菜单与 WinUI 3 应用启动器（实时推送同步 `Mode: Tablet (2-Pane)` ↔ `Mode: Phone (Portrait)` 按钮、单飞防重入、每窗口 `geometryMutex` 串行化，以及最小化窗口通过 `GetWindowPlacement`/`SetWindowPlacement` 更新 `rcNormalPosition` 确保还原不回弹旧尺寸）完整打通双模式切换。
- **独立 Review 闭环记录（两轮代码合规 + 模拟真实人类实机操作审查）：**
  - 提交用户本次指定的独立 Review 模型开展代码/安全审计与独立 WHP 实机交互测试（Medium Integrity `0x2000`、0 ADB）：第 1 轮在实机交互中捕获双栏 `Settings` 点击左栏第 2 项 `Connected devices` 触发 `BluetoothUtils.isAudioSharingSupported()` 空指针崩溃、最小化窗口执行模式切换后 `SW_RESTORE` 回弹旧尺寸、启动器打开状态下外部 CLI/托盘切模式未实时刷新 `Mode:` 按钮文本与快速双击竞态、`wsa-ctl` 非法参数未报错即拉起窗口，以及验收脚本 `finally` 未删除 `work-disks` 临时盘共 5 项问题（并在后续全顶层分类遍历自检中一并清除无电话模块 `Safety & emergency` 异常）；逐项修复并重跑回归后，第 2 轮复审完成代码合规核查与实机全套真人操作（无 `--console-pipe`/`--prevent-standby` 常规用户启动、9 组畸形 CLI 拦截、双栏 `Settings` 含 `Connected devices`/`About tablet` 全分类点击+滚轮+中英文搜索+返回、3 窗口并发含最大化+最小化窗口实时切模式与 `SW_RESTORE` 零回弹、UIA 点击启动器 `Mode:` 按钮与外部 CLI 实时联动及快速双击压测、重启守护进程持久化校验与零残留退出），给出明确 **`VERDICT: PASS`**（本项无因锁屏/灭屏跳过的 Review 子项）。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，结束后 0 残留进程）：**
  - **G3b 专项验收**：`powershell -ExecutionPolicy Bypass -File tools\probe-whp-g3b.ps1` → **`WHP G3b ACCEPTANCE PASSED`（`result=PASS`）**：
    - `boot_seconds=22.84`、`protocol=1.10`、`guestCharacteristics=tablet,nosdcard`、`androidx.window.extensions` 与 `androidx.window.sidecar` 系统库及 `org.wsa.whp.overlay.settings` RRO 均激活；
    - 默认 `wsa-ctl launch com.android.settings --wait-frame` 在非默认硬件屏 `displayId=2` 以 `2240×1520 @ 320dpi`（精确 `1120×760dp`、`sw=760dp`）直开原生双栏 `ActivityEmbedding`（`split_x=814`、`This tablet`），左栏顶层全分类点击（含 `Connected devices`）右栏就地更新（`right_pane_changed_ratio=0.4243`、`all_categories_zero_crash=true`）；
    - 动态拉窄至 `880px`（`440dp < 600dp`）自动折叠为单栏带返回键，拉宽至 `2160px`（`1080dp >= 600dp`）自动重新展开双栏（`split_x=785`）；
    - 在线切换 `window-mode phone --apply-open`（`824×1616`、`412dp` 单栏竖屏，含最小化窗口还原无回弹）、新开手机模式窗口、切回 `tablet --apply-open`（`2240×1520` 双栏）及单次 `--mode phone` 覆盖均通过；`selinux=Enforcing`、`avc_denials=0`、`daemon_exit_code=0`、0 残留进程；
  - **C1 / C3 / G3 / F3 同构建回归**：`tools\probe-whp-c1.ps1` **26/26 PASS**、`tools\probe-whp-c3.ps1`（双窗零拷贝 + `LockedActivity` 锁竖屏回归）**PASS**、`tools\probe-whp-g3.ps1` **PASS**、`tools\probe-whp-f3.ps1` **PASS**。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\{g3b,g3b-c1-reg,g3b-c3-reg,g3b-g3-reg,g3b-f3-reg,g3b-human-review}\`。
- **下一步：** G4 — ARM64（`arm64-v8a`）二进制转译集成（路线 1：`NativeBridge` + 外部导入 `libndk_translation`）与三方同源性能基准（Host Windows x64 vs WSA `x86_64` vs WSA+`arm64-v8a`）及独立 Review 闭环。

### G3（WHP） — 2026-12-31 — 通过

- **实现与构建：**
  - **协议 v1.10 与来宾 `WsaBridge 0.10.0` + `WsaNotifyProbe`（[WSL]）：** 更新 [docs/protocol.md](protocol.md) 至 v1.10（`0x0010 InstallBegin` 支持空/省略 `packageName` 并在 `0x0012 InstallCommit` 经 `ApkLiteParseUtils` 自动解析返回真实 `packageName` + `label`，`0x0013 ListApps` 增加 `versionCode` / `isSystem`，新增 `0x0014 UninstallApp`、`0x0015 GetAppIcon` 二进制 PNG 帧、`0x0050 GetNotifications` 40 KiB 有界分页与 `0x0051 NotificationAction` 激活/消除及 `UNINSTALL_FAILED` / `PACKAGE_NOT_FOUND` 错误码）；在 `aosp-overlays/wsa-bridge/` 新增 `WsaNotificationListenerService.java`（自授权开启通知监听，激活 `PendingIntent` 时绑定目标 `displayId` 与 `MODE_BACKGROUND_ACTIVITY_START_ALLOW_ALWAYS` 并支持双向取消），新增测试探针 `aosp-overlays/wsa-tests/notify/`（`WsaNotifyProbe`）；`verify-aosp-tree.sh` **7/7 PASS**，编译并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`（`os_img_sha256=9d411d78961ba7ce8ae593d4415d47c38a35ae5bf555fcb95e7b7efae0acfd4d`、`system_sha256=57c4e9df66688484...`）；
  - **Windows 宿主桌面集成与运行时加固（[Windows 原生]）：** 更新 `host/core/BridgeProtocol.{h,cpp}` 与 `host/src/Wsa.Host.Bridge/`（v1.10，含 `InstallFileBegin` 前预读校验与异常 `InstallFileCommit` 会话清理）；新增 `host/daemon/DesktopIntegration.{h,cpp}`（在 `%APPDATA%\Microsoft\Windows\Start Menu\Programs\WSA\` 自动同步 `.lnk` 快捷方式与 WIC 生成的 `48×48` 32-bpp DIB + `128×128` PNG 双尺寸 `.ico`，自愈维护默认管道 `WSA Android Launcher.lnk` 与 `HKCU\Software\Classes\AppUserModelId\Org.Wsa.Whp.Subsystem`，按用户注册 `HKCU\Software\Classes\.apk` → `wsa-ctl install-apk "%1"` 与 `wsa-toast://` → `wsa-ctl toast-activate "%1"`，将 Android 通知镜像为 Windows 11 原生 `ToastNotification` 并含 `0x87AF0813` 瞬态索引重试及双向消除）；在 `wsa-ctl` 新增 `install`（可选包名 + `--launch`）、`install-apk`、`uninstall`、`desktop {status,sync,register,unregister}`、`notifications {status,sync,activate,dismiss}` 与 `toast-activate`；在 `WindowHostApp` 为启动器展示真实应用图标、支持原地刷新 `Uninstall` 按钮及 1 帧静态界面 2 s 焦点唤醒兜底；同时在 `runtime-patches/gfxstream/wsa_zerocopy_sink.cpp` 修复 `wsa-window-host.exe` 重启后陈旧管道 `err=233` 即时重连（重编 `gfxstream_backend.dll` SHA-256 `8196b5acf79683e3...`），并在 `runtime-patches/crosvm/whp-host.patch` 修复 `virtio_gpu::get_edid()` `None` 回退保留 `scanout_id` 配合 `BridgeGateway` 启动前 `ListApps` 预检与 `450ms/350ms` 热插拔稳态回收（重编 `crosvm.exe` SHA-256 `339078648cefc7cc...`）；默认 `wsa-daemon` 保持 `--prevent-standby` 关闭（`powercfg /requests` 0 项），仅自动化测试按需传入。
- **独立 Review 闭环记录（三轮代码合规 + 模拟真实人类实机操作审查）：**
  - 提交用户本次指定的独立 Review 模型开展代码/安全审计与独立 WHP 实机交互测试（Medium Integrity `0x2000`、0 ADB）：第 1 轮检出启动器点击 `Uninstall` 关闭重建窗口触发旧 `Closed` 回调清空 `m_launcherWindow` 提前退出、`OpenApp` 失败未调用 `RemoveDisplay` 回收 `scanoutId`、非默认 `--daemon-pipe` 覆写全局 `WSA Android Launcher.lnk` 参数及 `InstallFile` 中途读盘异常未复位来宾会话共 4 项问题；第 2 轮通过真实 UIA 点击启动器 `Uninstall` 按钮等验证前 3 项修复生效，并捕获亚毫秒级 `AddDisplay → RemoveDisplay` 撕裂来宾 DRM `GET_DISPLAY_INFO → GET_EDID` 热插拔序列导致后续新窗卡顿的竞态；修复 `crosvm` `get_edid(scanout_id)`、`ListApps` 预检与热插拔稳态窗口后，第 3 轮终审完成连续 3 轮异常包名热插拔压测及中文文件名 `.apk` 双击安装、`.lnk` 秒开、双通知点击冷开/复用焦点、拖动 resize、UIA 点击启动器卸载清理与零残留退出全套真人交互实测，给出明确 **`VERDICT: PASS`**（本项无因锁屏/灭屏跳过的 Review 子项）。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，结束后 0 残留进程）：**
  - **G3 专项验收**：`powershell -ExecutionPolicy Bypass -File tools\probe-whp-g3.ps1` → **`WHP G3 ACCEPTANCE PASSED`（`result=PASS`）**：
    - `boot_seconds=28.61`、`protocol=1.10`、`preinstalled_shortcuts_count=9`、无包名重命名 `.apk` 经 `HKCU\.apk` 命令模板双击安装并自动同步 `.lnk` + 双尺寸 `.ico`（`48×48` 32-bpp DIB + `128×128` PNG，`LoadImageW` `win32_hicon_ok=true`）；
    - 开始菜单 `.lnk` 秒开 **`1.045 s`** 首帧呈现；来宾发送 2 条通知镜像至 Windows 11 通知中心，关窗后点击 Toast #1 **冷开新窗**直达深链载荷 `ALPHA_DEEP_LINK_OK`，窗口已开时点击 Toast #2 **复用现有窗口**聚焦送达 `BETA_EXISTING_WINDOW_OK`（`activeWindows=1`），来宾主动取消全部通知后宿主同步移除 `toastsRemoved=3`；
    - `wsa-ctl uninstall` 干净卸载来宾包并同步删除 `.lnk` 与 `.ico`；3 次异常包名启动 `RemoveDisplay` 回收后正常开窗首帧呈现（`failed_launch_scanout_reclaim=PASS`）；`selinux=Enforcing`、`avc_denials=0`、`daemon_exit_code=0`、0 残留进程；
  - **C1 协议 v1.10 回归（必跑）**：`tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g3-c1-reg"` → **`checks_passed=26/26`、`result=PASS`**（`server=org.wsa.bridge/0.10.0`、`minor=10`、0 AVC）；
  - **F3 守护进程与内存回收回归**：`tools\probe-whp-f3.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g3-f3-reg"` → **`PASS`**（二次热启 **`0.62 s`**、`balloon=1485 MiB`、工作集 **`4673.8 → 105.7 MiB`（净回收 `4568.1 MiB`）**、自动放气 `0 MiB`、0 残留、0 AVC）。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\{g3,g3-c1-reg,g3-f3-reg,g3-review-r1,g3-review-r2,g3-review-r3}\`。
- **下一步：** G3b — 原生平板大屏模式（`androidx.window.extensions` / `sidecar` 系统扩展、`PRODUCT_CHARACTERISTICS := tablet,nosdcard`、`Settings` 大屏双栏 `ActivityEmbedding` 与宿主平板/手机窗口模式切换及独立 Review 闭环）。

### G2（WHP） — 2026-12-31 — 通过

- **实现与构建：**
  - **来宾 AOSP `virtio-snd` ALSA + AIDL Audio HAL 与蓝牙裁切空指针修复（[WSL]）：** 在 `aosp-overlays/wsa_whp_x86_64/` 启用真实音频输出与麦克风输入（`BoardConfig.mk` `androidboot.audio.tinyalsa.ignore_output=false`、`simulate_input=false`；`init.wsa_whp.rc` `wait_for_prop vendor.dlkm.modules.ready "true"` 确保 GKI `virtio_snd.ko` 在 `vendor.audio-hal-aidl` 启动前注册为 ALSA Card 0 `pcmC0D0p`/`pcmC0D0c` 并屏蔽 `snd_aloop`；新增经 XSD 校验的 `audio/{audio_policy_configuration.xml,primary_audio_policy_configuration.xml}` 与 `LOCAL_USE_VENDOR_AUDIO_CONFIGURATION := true`；`wsa_excluded_hardware.xml`、`audit-whp-release.sh` 与 `WsaDexProbe` 放开并校验 `android.hardware.audio.output` 及 `android.hardware.microphone`），新增交互式探针 `aosp-overlays/wsa-tests/audio/`（`WsaAudioProbe`，带 `ScrollView` 自适应滚动布局、实时示波/电平条、440 Hz/立体声 440+880 Hz/系统提示音、`RECORD_AUDIO` 运行时权限弹窗及 48 kHz 双声道 + 16 kHz 单声道 `AudioRecord`），并在 `tools/apply-aosp-runtime-patches.sh` 为无蓝牙产品补齐 `SettingsLib/LocalMediaManager.java` 与 `Settings/sound/{AudioSwitchPreferenceController,MediaOutputPreferenceController,HandsFreeProfileOutputPreferenceController}.java` 空蓝牙守护；`verify-aosp-tree.sh` **7/7 PASS**（170 个修改文件字节级可复现），构建并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`（`os_img_sha256=1e6e3a5819423544fa4a7c440f4de052765fb022540b34ce9b834505d44b32a4`）；
  - **Windows `crosvm` WASAPI 后端、热切换与控制管道（[Windows 原生]）：** 新增标准补丁 `runtime-patches/crosvm/whp-audio-wasapi.patch`（11 文件，89,870 B，幂等通过 `apply-whp-host-patches.py`）：1）修复来宾 1024 帧周期对宿主 WASAPI 480 帧周期的 `while playback_resampler_buffer.is_next_period_available()` 多周期排空以锁定 `1.0x` 实时消费；2）配置 100 ms 共享 WASAPI 缓冲与 `50..60 ms` 有界前导缓冲 + 12 ms 定时兜底 + 2 周期 TX 宽限等待，吸收零拷贝窗口 resize 期间 40–80 ms 表面重建而零断音；3）建立常驻 `COINIT_MULTITHREADED` FIFO 工作线程 `wsa_wasapi_init` + `IMMDevice::Activate(IID_IAudioClient)`，将阻塞达 250–285 ms 的 `IAudioClient::Stop()/Release()` 与重开卸载出 `virtio-snd` 执行线程；4）修复 `DeviceCapturer::get_buffer` 空指针切片 UB、增加 20 ms `select2` 超时与 200 ms 拔麦停滞回退、`impl Drop for DeviceCapturer` 调用 `Stop()`、非 `Device` 早退守卫及 `CaptureResamplerBuffer` `i16` 饱和截断；5）暴露同用户私有控制管道 `WSA_SND_CTRL_PIPE=\\.\pipe\<host-guid>\wsa-snd-ctrl`，并在 `wsa-daemon`（默认启用 `--virtio-snd backend=winaudio,capture=true,...`，支持 `--no-audio` / `--no-audio-capture`）与 `wsa-ctl audio {status,rebind,set-mode}` 接入控制与遥测；同时重构 `tools/whp/run-as-medium.py`（JSON `argv` 直传 + `stdin=DEVNULL` + `--timeout` 进程树超时强杀）根治验证命令挂起；重编并部署 `crosvm.exe`（`9,470,464 B`，SHA-256 `e3fa5de8e07f75b0d3301406c6a4d14ff71f7ad74df2b08ca06aa1cd44513e83`）。
- **独立 Review 闭环记录（三轮代码合规 + 模拟真实人类实机操作审查）：**
  - 提交用户本次指定的独立 Review 模型开展代码/安全审计与独立 WHP 实机交互测试（Medium Integrity `0x2000`、0 ADB）：第 1 轮在实机导航测试中捕获无蓝牙配置下点击 Android `Settings -> Sound & vibration` 触发 `LocalMediaManager` 空指针崩溃、`win_audio` `DeviceCapturer` 空切片 UB / 拔麦事件无超时 / 退出 `Stop()` 与空闲 `noop` 状态同步，以及 `WsaAudioProbe` 横屏短窗口无 `ScrollView` 裁切共 3 项问题；第 2 轮实机验证 `Settings -> Sound & vibration` 打开/滚动/返回/点击音量滑块实时调控 WASAPI 环回振幅（`rms 0.00215 → 0.32624`）零崩溃及 `WsaAudioProbe` `1280×900` / `1280×620` 滚动布局全部通过，并捕获 `switch_capture_to_noop_with_async_drop` 漏掉非 `Device` 状态早退判断导致 `--capture noop` 录音每周期重复注册 COM 通知；补齐该守卫并重编验证后，第 3 轮终审完成静态审计与实机全套播放/快速多轮 resize/音量滑块/设备热切/待机唤醒/4 声道硬件麦克风采集/`--capture noop` 满帧静默回退/录中热切/热重开与零残留退出实测，给出明确 **`VERDICT: PASS`**（本项无因锁屏/灭屏跳过的 Review 子项）。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，结束后 0 残留进程）：**
  - **G2 专项验收**：`powershell -ExecutionPolicy Bypass -File tools\probe-whp-g2.ps1` → **`WHP G2 ACCEPTANCE PASSED`（`result=PASS`）**：
    - `boot_seconds=21.81`、`protocol=1.9`、`pe_mf_codec_imports=0`、来宾 ALSA Card 0 `virtio-snd (pcmC0D0p + pcmC0D0c)`、空闲 WASAPI Loopback `idle_loopback_rms=0.0`；
    - **440 Hz 立体声回放与连续零拷贝 resize 并发**：宿主默认端点 `扬声器 (4- Sound Blaster X4)`（`48000 Hz` 2ch），左右声道均为 `440.0 Hz`、**`snr_db=64.49 dB`**、`zero_dropouts=0`、`crackle_spikes=0`；并发窗口 resize（`74.5 ms`，独立复审 4 次快速连续 resize `69.7–76.9 ms`）期间音频 **`snr_db=61.76–78.44 dB`、`zero_dropouts=0`、`crackle_spikes=0`**；
    - **立体声分离与实时热切换**：`L=440Hz / R=880Hz` 声道分离度 **`104.7–110.27 dB`**；播放中 `device → noop → auto → rebind`（`render_hot_switches=4`）切换期间 `noop` `rms=0.0`，重绑后立即恢复 `L=440.0 Hz (63.97–64.95 dB SNR)` / `R=880.0 Hz (64.42–67.93 dB SNR)`、`zero_dropouts=0`、来宾 `AudioTrack` `underruns=0`；
    - **麦克风运行时权限、4ch→2ch/1ch 采集与无麦 `noop` 回退**：点击运行时 `RECORD_AUDIO` 权限弹窗授权后，宿主默认端点 `麦克风阵列 (适用于数字麦克风的英特尔® 智音技术)`（`48000 Hz` 4ch）成功采集 `48k=36480f (peak=1301, nonZero=63593)` + `16k=12160f (peak=958, nonZero=10615)`，`--capture noop` 满帧回退 `48k=36480f / 16k=12160f (ok=true)`，录中 `auto → noop → auto` 热切 `ok=true`；
    - **Android `Settings -> Sound & vibration` 实机交互与安全审计**：`settings_sound_vibration=PASS`（零崩溃，媒体音量滑块实时调控宿主 WASAPI 音量）、`selinux=Enforcing`、`avc_denials=0`、`daemon_exit_code=0`、0 残留进程；
  - **C1 / F3 / G1 同构建回归**：`tools\probe-whp-c1.ps1` **26/26 PASS**、`tools\probe-whp-f3.ps1` **PASS**、`tools\probe-whp-g1.ps1` **PASS**。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\{g2,g2-human-review,g2-human-review-r2,g2-human-review-r3}\`。
- **下一步：** G3 — Windows 桌面深度集成（开始菜单快捷方式与图标同步、APK 一键/双击安装、Android 通知转发至 Windows 原生 Toast 及独立 Review 闭环）。

### G1（WHP） — 2026-12-31 — 通过

- **实现与构建：**
  - **协议 v1.9 与来宾 `WsaBridge 0.9.0`（[WSL]）：** 更新 [docs/protocol.md](protocol.md)（新增 `0x0040 GetClipboard`、`0x0041 SetClipboard`、`0x0042 SharedList` 含 `afterPath`/`nextAfterPath` 分页、`0x0043..0x0045 SharedPut*` 含 `{"abort":true}` 异常清理、`0x0046 SharedGet` 20 字节二进制小端帧、`0x0047 SharedDelete` 与 `STORAGE_UNAVAILABLE` 错误码）；在 `aosp-overlays/wsa-bridge/` 新增 `ClipboardController.java`、`SharedFolderController.java`（严格限定于 `/storage/emulated/0/Download/WindowsShared`，逐级 `Os.lstat` 拒绝符号链接/路径穿越/保留名，基于 `listFiles()` `readdir` 原地更新大小写重命名）、`WsaSharedDocumentsProvider.java`（`org.wsa.bridge.shared`，`ROOT_DOC_ID="shared:"` 接入 Android「文件」侧边栏并支持 `ContentResolver.notifyChange` 自动刷新），并在 `InputInjector.java` 为 `pointerEvent`/`injectFastPointerMove` 补齐 `TOOL_TYPE_FINGER` 与 `KeyEvent.normalizeMetaState`；`stage-aosp-overlays.sh` + `verify-aosp-tree.sh`（7/7 PASS）+ `m -j8 WsaBridge systemextimage` 并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`（`os_img_sha256=845f6199ebbedfc0...`）；
  - **Windows 宿主全栈（[Windows 原生]）：** 更新 `host/core/BridgeProtocol.{h,cpp}` 与 `host/src/Wsa.Host.Bridge/BridgeProtocol.cs`（v1.9，含逐块流式 `SharedPutFileBegin/Chunk/Commit/Abort` 与 `SharedGetChunk`），在 `host/daemon/` 新增 `ClipboardSync.{h,cpp}`（`HWND_MESSAGE` + `AddClipboardFormatListener`、先 `OpenClipboard` 防锁屏误判为空、锁屏挂起恢复、防环路序列抑制）和 `SharedFolderSync.{h,cpp}`（缺省 `%USERPROFILE%\Downloads\WSA`、`FindFirstChangeNotificationW` + 周期对账、Unicode `LCMapStringEx(LCMAP_LOWERCASE)` 大小写折叠对账防误删、256 页游标拉齐与 `FILE_ATTRIBUTE_REPARSE_POINT` 拦截），在 `BridgeGateway` 将 256 KiB 文件传输与磁盘 I/O/SHA-256 移出 `m_bridgeMutex` 保证大文件同步期间窗口输入/缩放零卡顿，修复 `ZeroCopyCore.cpp` `PIPE_UNLIMITED_INSTANCES` 消除 UI 进程退出即重拉时的 `ERROR_PIPE_BUSY`，并在 `wsa-ctl` 新增 `clipboard`、`shared`、`screenshot` 及窗内交互子命令。全部 C++ 与 .NET 项目 Release x64 0 警告 0 错误编通。
- **独立 Review 闭环记录（三轮代码合规 + 模拟真实人类实机操作审查）：**
  - 提交用户本次指定的独立 Review 模型开展代码审计与独立 WHP 实机交互测试（无 `--console-pipe`、0 ADB、Medium Integrity）：第 1 轮发现 `WsaSharedDocumentsProvider` 空根 ID 导致点击侧边栏报错、`pointerEvent` `TOOL_TYPE_UNKNOWN` 无法单击打开 `DocumentsUI` 目录卡片、仅大小写重命名触发互删、`SharedList` >52 KiB 未分页、上传读盘异常未清理会话及长持锁阻塞窗口输入、锁屏下 `IsClipboardFormatAvailable` 误判空剪贴板共 6 项问题；第 2 轮实机验证前 5 项通过（含 671 文件分页及 16 MiB 上传并发 `0.07 s` 窗口 resize），并捕获 Android FUSE `getCanonicalFile()` 回显输入大小写导致次轮大小写回滚的子问题；改为 `listFiles()` `readdir` 目录项比对后，第 3 轮终审完成代码、安全边界与实机多窗口/文件侧边栏自动刷新/双向大小写重命名/中英文剪贴板+IME 实测，给出明确 **`VERDICT: PASS`**。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，结束后 0 残留进程）：**
  - **G1 专项验收**：`tools\probe-whp-g1.ps1` → **`result=PASS`**（`protocol=1.9`、`files_app_zerocopy=PASS(691200/691200)`、`documents_provider_ui_browse=PASS`、窗内 `Ctrl+V` 粘贴 + 中文 IME + `Ctrl+A`/`Ctrl+C` 回传宿主一致且 2.0 s `clipboard_zero_echo_loop=PASS`、2.5 MiB 宿主→来宾与 1.5 MiB 来宾→宿主自动同步 SHA-256 一致、双向删除与双向大小写重命名 `CaseRenameTest.txt → CASERENAMETEST.txt → caserenametest.TXT` 跨 3 轮对账精确保持大小写与内容、NTFS Junction 与来宾软链严格拒绝、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`、`daemon_exit_code=0`）；
  - **C1 协议 v1.9 回归（必跑）**：`tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g1-c1-reg"` → **`checks_passed=26/26`、`result=PASS`**（`server=org.wsa.bridge/0.9.0`、`minor=9`、0 AVC）；
  - **F3 守护进程与内存回收回归**：`tools\probe-whp-f3.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g1-f3-reg"` → **`PASS`**（`protocol=1.9`、二次热启 **`0.68 s`**、`balloon=1536 MiB`、工作集 **`4750.3 → 53.5 MiB`（净回收 `4696.8 MiB`）**、自动放气 `0 MiB`、`pe_mf_codec_imports=0`、0 残留、0 AVC）。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\{g1,g1-c1-reg,g1-f3-reg,g1-review-r2,g1-review-r3}\`。
- **下一步：** G2 — 原生音频输出与输入（`crosvm` Windows `virtio-snd` → WASAPI + 来宾 `virtio_snd.ko` 与 Android Audio HAL 集成验收及独立 Review 闭环）。

### F5（WHP） — 2026-12-30 — 通过

- **实现与构建：**
  - **`crosvm` 动态活跃路由 DNS 与 VirtIO-Net 载波补丁（[Windows 原生]）：** 新增标准补丁 `runtime-patches/crosvm/whp-net-dynamic.patch`（6 文件，已验证 `apply-whp-host-patches.py` 幂等跳过）：1）`device_virtio_net` 协商 `VIRTIO_NET_F_STATUS` + `VhostUserProtocolFeatures::BACKEND_REQ` 并暴露 `WSA_NET_CTRL_PIPE`（`set_link`/`pulse_link`/`status`），通过 `VhostBackendReqConnection::send_config_changed()` 实时向来宾发送 VirtIO 配置变更中断；2）`net_util/src/slirp/sys/windows/handler.rs` 拦截发往 `10.0.2.3:53` 的 IPv4 UDP DNS 查询并按 Windows `GetBestInterface` + `GetAdaptersAddresses` 活动路由 DNS 转发（4 线程转发池 + RFC 1071/768 校验和 + `SERVFAIL` 回包），暴露 `WSA_SLIRP_CTRL_PIPE`（`refresh_dns`/`set_dns`/`status`）。经 `tools\whp\build-whp-runtime.ps1 -SkipGfxstream` 零错重编 `crosvm.exe`（`9,387,008 B`，SHA-256 `26b9a4c202b32685...`）；
  - **协议 v1.8 与来宾 `WsaBridge 0.8.0`（[WSL]）：** 更新 [docs/protocol.md](protocol.md)（新增 `0x0026 SetNetworkConfig`）、`Protocol.java`（`MINOR=8`、`PROXY_VSOCK_PORT=22357`、`LOCAL_PROXY_PORT=18080`）、`BridgeSession.java`、`AppOperations.java`（仅绑定 IPv4 `127.0.0.1:18080` 的 `ProxyTunnel` 通过 `Os.read`/`Os.write` 直连 `AF_VSOCK(CID=2, 22357)`，更新 `Settings.Global.HTTP_PROXY` 及 `":0"` 清零）、`AndroidManifest.xml`（`0.8.0` + `INTERNET`）与 `sepolicy/wsa_bridge_app.te`（`net_domain(wsa_bridge_app)` + `vsock_socket { connect }`）；通过 `stage-aosp-overlays.sh`、`verify-aosp-tree.sh`（7/7 PASS）、`m -j8 WsaBridge systemextimage`（含 `apex_sepolicy_tests` 全通）并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`（`os_img_sha256=8dc6a40ef944b72f...`）；
  - **Windows 宿主全栈（[Windows 原生]）：** 新增 `host/core/NetControl.{h,cpp}`、更新 `host/core/BridgeProtocol.{h,cpp}` 与 `host/src/Wsa.Host.Bridge/BridgeProtocol.cs`（v1.8）、在 `host/daemon/` 新增 `NetworkMonitor.{h,cpp}`（`NotifyRouteChange2` + `NotifyIpInterfaceChange` + `WinHttpGetIEProxyConfigForCurrentUser` + `RegNotifyChangeKeyValue` + `\\.\pipe\<host-guid>\vsock-22357` 单目标白名单转发器 `ScopedProxyForwarder`）并接入 `VmSupervisor` / `BridgeGateway` / `main.cpp`，新增 `wsa-ctl net {status,set-link,pulse,set-dns,set-proxy}` 子命令；顺带加固 `BridgeGateway::EnsureWindowHostRunning` 管道活性探测与 `WindowHostApp::Finalize` 守护进程退场看门狗。`wsa-daemon.exe`、`wsa-ctl.exe`、`wsa-window-host.exe`、`wsa-hostctl` 全部 Release x64 0 警告 0 错误编通。
- **关键试错与修复：**
  1. `wsa-window-host.exe` 在连续多轮短生命周期窗口关闭自动退出时，WinUI 3 `Application::Exit()` 清理偶发滞留导致 `EnsureWindowHostRunning` 误判进程仍在运行并苦等已停机的 `wsa-ui` 管道；在 `EnsureWindowHostRunning` 增加 `Ping(1000ms)` 探测与自动清理重拉、在 `HandleLaunch` 增加一次重试、在 `Finalize` 增加 1.5 s 守护进程退场看门狗后彻底消除；
  2. Android 17 `InetAddress.getLoopbackAddress()` 固定返回 IPv6 `::1`，导致 `ProxyTunnel` 仅监听 `[::1]:18080` 而 `127.0.0.1:18080` 被拒并令 `HttpURLConnection` 回退直连；改为显式 `InetAddress.getByAddress(new byte[]{127,0,0,1})` 并用 `Os.read`/`Os.write` 直读写 `AF_VSOCK` 后，代理隧道一次命中且 0 AVC；
  3. 同步更新 `tools/whp/whp_f4_runner.py` 协议版本断言从 `== "1.7"` 改为 `>= (1, 7)` 以兼容 v1.8+；
  4. **实机人工交互中文输入法修复（2026-12-31）**：在真实 Windows 11 微软拼音（TSF）输入“你好”时，WinUI 3 `TextBox` 触发 `TextCompositionEnded` 时 `imeBox.Text()` 仍可能保留预编辑串 `ni'hao`，旧代码同步读取并立即 `Text(L"")` 清空导致发送 `ni'hao` 且冲掉“你好”。在 `host/window-host/AndroidWindow.{h,cpp}` 补齐 `TextCompositionChanged`、改为 `DispatcherQueuePriority::Low` 延迟读取清空（若结束时仍为预编辑串则等待 45 ms 让 TSF 最终 `TextChanged` 落盘）、过滤 `VK_PROCESSKEY` 与 `imeBox` 聚焦冒泡按键，并在 `WindowHostApp.cpp` 补齐守护进程 `win_input` 错误检查；实机设置搜索框人工验证中文“你好”上屏通过。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，关闭 WSL 后 5 套实机验证全通，结束后 0 残留进程）：**
  - **F5 动态网络专项**：`tools\probe-whp-f5.ps1 -SkipBuild` → **`WHP F5 ACCEPTANCE PASSED`**（`protocol=1.8`、`pe_mf_codec_imports=0` 对 `wsa-window-host.exe` 与 `wsa-daemon.exe` 均通过）：
    - 初始 `wsa-ctl net status`：`hostOnline=true`、`hostBestIfIndex=24`、`hostDnsServers=["192.168.50.1"]` == `slirpDns.active_dns_servers=["192.168.50.1:53"]`、`virtioNet.status_acked=true`、`virtioNet.link_up=true`；
    - **动态 DNS 热切**：`set-dns 127.0.0.1:<dnsA>` → 来宾解析 `f5-route-a.wsa.local` 命中 HTTP `1` 次；热切 `set-dns 127.0.0.1:<dnsB>` + `net pulse --down-ms 250`（`notified=true`）立即触发 Android `ConnectivityService` 向 `dnsB` 重探连通性并解析 `f5-route-b.wsa.local` 命中 HTTP `1` 次；`set-dns auto` 恢复 `192.168.50.1:53`，累计拦截并应答 `31/31`；
    - **VirtIO-Net 载波同步**：`set-link down`（`notified=true`）后 HTTP 探测命中 **`0`**（完全阻断）；`set-link up`（`notified=true`）后自动恢复命中 **`1`**；
    - **隔离系统代理与零宿主回环暴露**：`set-proxy 127.0.0.1:<proxyPort>` → 来宾解析不存在域名 `http://proxy-probe.wsa.local/f5-check` 经 `127.0.0.1:18080 → AF_VSOCK 22357` 命中宿主本地代理（`proxy_requests_matched=1`、`proxy_tunnel_connections=1`）；`set-proxy off` 干净清空（`appliedProxy=""`、`tunnelPort=0`）；直连未授权宿主回环哨兵 `http://10.0.2.2:<canaryPort>/escape` 命中 **`0`**（确认 `disable_access_to_host=true` 安全边界完好）；
    - 平滑 S5 关机 `daemon_exit_code=0`、残留进程 `crosvm=0 / wsa-window-host=0 / wsa-daemon=0 / adb=0`、SELinux `Enforcing`、`wsa_bridge_avc_denials=0`；
  - **C1 协议 v1.8 回归（必跑）**：`tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f5-c1-reg"` → **`checks_passed=26/26`、`result=PASS`**，`server=org.wsa.bridge/0.8.0`，`unsupported_version_reply` 报告 `{"major":1,"minor":8}`，0 AVC；
  - **F3 守护进程与内存回收回归**：`tools\probe-whp-f3.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f5-f3-reg"` → **`PASS`**（`protocol=1.8`、暖启 **`0.94 s`**、`balloon=947 MiB`、工作集 **`4819.7 → 119.2 MiB`（净回收 `4700.5 MiB`）**、自动放气回 `0 MiB`、`launcher_opened=true`、`daemon_exit_code=0`、0 残留、0 AVC）；
  - **F4 多点触控与触控笔回归**：`tools\probe-whp-f4.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f5-f4-reg"` → **`result=PASS`**（`protocol=1.8`、`luid_matched=true`、9/9 来宾触控/触控笔/零串触检查全 PASS、0 AVC）；
  - **C3 双窗零拷贝回归**：`tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f5-c3-reg"` → **`result=PASS`**（双窗 `57.50 / 57.50 fps`、P95 `0.39 / 0.36 ms`、0 丢帧、`luid_matched=true`、9/9 来宾隔离与旋转检查 PASS、`vram_end_mb=13.9`、0 AVC）。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\{f5,f5-c1-reg,f5-f3-reg,f5-f4-reg,f5-c3-reg}\`。

### F4（WHP） — 2026-12-30 — 通过

- **实现与构建：**
  - **协议 v1.7 与来宾 `WsaBridge 0.7.0` + `WsaDexProbe`（[WSL]）：** 更新 [docs/protocol.md](protocol.md)、`Protocol.java`（`MINOR=7`、`FAST_INPUT_TOUCH_MOVE=3`、`FAST_INPUT_MAX_SIZE=296`）、`InputRouter.java`、`AppOperations.java`、`InputInjector.java`（`touchEvent` 支持 1–10 点 `down`/`pointer_down`/`move`/`pointer_up`/`up`/`cancel`、压感/接触椭圆/倾角/方向、`SOURCE_TOUCHSCREEN` / `SOURCE_STYLUS`、`TOOL_TYPE_FINGER` / `STYLUS` / `ERASER` / `MOUSE` 及零 JSON 二进制 `injectFastTouchMove`）与 `WsaDexProbe/MainActivity.java`（`log_touch=true` 时结构化记录 `F4_TOUCH`）；`stage-aosp-overlays.sh` + `verify-aosp-tree.sh`（7/7 PASS）+ `m -j8 WsaBridge WsaDexProbe systemextimage`（1m30s）并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`（`os_img_sha256=69f6d7937d5bfa09...`）；
  - **Windows 宿主全栈（[Windows 原生]）：** 更新 `host/core/BridgeProtocol.{h,cpp}`（`FastTouchMovePacket` 16 + 28×N 字节）、`host/daemon/BridgeGateway.{h,cpp}`（`win_fast_touch_move` 代理）、`host/window-host/AndroidWindow.{h,cpp}`（`ManipulationModes::None`、`PointerDeviceType::Touch/Pen` 活跃触点表、`Pressure`/`ContactRect`/`XTilt`/`YTilt`/`IsEraser` 与失焦/最小化/捕获丢失自动 `ACTION_CANCEL`）、`host/tests/AcceptanceSuite.{h,cpp}`（`RunF4Acceptance`）与 `host/src/Wsa.Host.Bridge/BridgeProtocol.cs`（`Minor=7`）；`wsa-hostctl`、`wsa-daemon.exe`、`wsa-ctl.exe`、`wsa-window-host.exe` 全部 Release x64 0 警告 0 错误编通。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，关闭 WSL 后 7 套终验门控顺序执行 `6m59s` 全部一次通过，结束后 0 残留进程）：**
  - **F4 原生多点触控与触控笔专项**：`tools\probe-whp-f4.ps1 -SkipBuild` → **`result=PASS`**（`protocol=1.7`、`luid_matched=true`、`w1_touch_events=31`、`w2_touch_events=5`、`w1_pinch_min_span_px=120.0 → w1_pinch_max_span_px=420.0`、9/9 来宾检查全 PASS：`guest_single_finger_drag`、`guest_two_finger_pinch_zoom`、`guest_three_finger_multitouch`、`guest_stylus_pressure_tilt`（压感 `0.75→0.90` / 倾角 `0.45→0.48`）、`guest_stylus_eraser`、`guest_touch_cancel`、`guest_touch_mouse_switch_scroll`、`guest_w2_own_pinch`、`guest_zero_cross_window_leak`、`pe_mf_codec_imports=0`、`cpu_pixel_copy_bytes=0`、`device_removed_hr=0x0`、`Enforcing`、`0 AVC`、`shutdown_rc=0`）；
  - **C1 协议 v1.7 回归（必跑）**：`tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-c1-reg"` → **`checks_passed=26/26`、`result=PASS`**，`server=org.wsa.bridge/0.7.0`，`unsupported_version_reply` 报告 `{"major":1,"minor":7}`，0 AVC；
  - **F3 守护进程与内存回收回归**：`tools\probe-whp-f3.ps1 -SkipBuild -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-f3-reg"` → **`PASS`**（`protocol=1.7`、暖启 **`0.63 s`**、`balloon=1536 MiB`、工作集 **`4781.8 → 67.8 MiB`（净回收 `4714.0 MiB`）**、自动放气回 `0 MiB`、`launcher_opened=true`、`daemon_exit_code=0`、0 残留进程、0 AVC）；
  - **F1/F2 回归**：`tools\probe-whp-f1.ps1 -SkipBuild -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-f1-reg"` → **`result=PASS`**（`protocol=1.7`、`listed_apps=10`、`luid_matched=true`、4K `8,294,400/8,294,400`、滚轮/返回/中文 IME/2K/4K 全 PASS、0 AVC）；
  - **C2 单窗回归**：`tools\probe-whp-c2.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-c2-reg"` → **`result=PASS`**（`32.101 fps`、`P50 0.26 ms / P95 0.40 ms`、0 丢帧、`luid_matched=true`、0 AVC）；
  - **C3 双窗回归**：`tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-c3-reg"` → **`result=PASS`**（`48.31 / 48.30 fps`、`P95 0.42 / 0.37 ms`、0 丢帧、9/9 来宾隔离与旋转检查 PASS、`vram_end_mb=13.9`、0 AVC）；
  - **E1 60/120 Hz 3D 与显存压测回归**：`tools\probe-whp-e1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-e1-reg"` → **`result=PASS`**（60 Hz **`60.001 fps`** / P95 `0.38 ms` / `6.1%` CPU；120 Hz **`120.004 fps`** / P95 `0.40 ms` / `9.3%` CPU；6 轮双窗 3D VRAM `39.0 → 43.5 → 13.8 MB` 无泄漏、`0x0` TDR、`pe_mf_codec_imports=0`、0 AVC）。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\{f4,f4-c1-reg,f4-f3-reg,f4-f1-reg,f4-c2-reg,f4-c3-reg,f4-e1-reg}\`。

### F3（WHP） — 2026-12-30 — 通过

- **实现与构建：**
  - **WHPX `virtio-balloon` 驱动加载与性能优化：** 在 `aosp-overlays/wsa_whp_x86_64/init.wsa_whp.rc` 的 `modprobe_zram` 服务中一并加载 GKI `virtio_balloon.ko`（实测开机自动加载、0 AVC 拒绝、`crosvm balloon_stats` 4 ms 返回来宾实时内存指标）；新增 `runtime-patches/crosvm/whp-balloon-perf.patch` 将 `hypervisor/src/whpx/vm.rs` 逐 4 KiB 页 `info!` 改为 `trace!` 并仅在 `BalloonTargetReached` 记录单条摘要，增量重建 `crosvm.exe`（`9,286,144 B`，SHA-256 `7d3d05759a7415b1...`）并更新打包 `images/c2`（`os_img_sha256=bce2ac023787dd28...`、`verify-aosp-tree.sh` 7/7 PASS）；
  - **常驻守护进程与薄 CLI（[Windows 原生]）：** 在 `host/core/` 新增本地 Named Pipe JSON-lines RPC（`DaemonRpc.{h,cpp}`，`PIPE_REJECT_REMOTE_CLIENTS`）；新建纯 Windows SDK（无 WinUI 依赖）的 `host/daemon/wsa-daemon.vcxproj`（`VmSupervisor` + Job Object `KILL_ON_JOB_CLOSE`、`MemoryGovernor` 非阻塞 `balloon` + `balloon_stats` 轮询 + `EmptyWorkingSet`、`BridgeGateway` 独占 `WsaBridge` 长连接与 `GeometryTxEngine`、`TrayIcon` 与 `WM_QUERYENDSESSION`）和 `host/ctl/wsa-ctl.vcxproj`；为 `host/window-host/` 增加 `--daemon-pipe` / `--ui-pipe` / `--launcher` 守护进程接入模式与原生 WinUI 3 Android App Launcher（点击秒开 + 拖放 `.apk` 安装），MSBuild Release x64 全部 0 警告 0 错误。
- **关键试错与修复：**
  1. `crosvm balloon <bytes> <pipe> --wait` 在 WHPX 路径上可能因逐页 `info!` 写盘风暴或精确页数门限超时；修复 `whp-balloon-perf.patch` 并在 `MemoryGovernor` 改用非阻塞 `crosvm balloon` + `balloon_stats` 轮询收敛后，16.3 s 稳定充气至 1536 MiB 且放气回 0 MiB；
  2. `VmSupervisor::Stop` 通过 `hvc1` 控制台管道发送 `sys.powerctl shutdown` 后若立即关闭管道句柄，会触发 `crosvm` `v_console_input` `BrokenPipe` panic；改为保持句柄直至 `crosvm` 平滑 S5 退出后再关闭后，`daemon_exit_code=0` 且 0 进程残留。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`）：**
  - **F3 专项验收**：`tools\probe-whp-f3.ps1 -SkipBuild` → 退出码 0，**`WHP F3 ACCEPTANCE PASSED`**（总耗时 `1m31s`，`pe_mf_codec_imports=0` 对 `wsa-window-host.exe` 与 `wsa-daemon.exe` 均通过）：
    - `boot_sec=19.51`（`crosvm_pid=30728`、`protocol=1.6`）、`listed_apps=9`（含 `com.android.settings` 等）；
    - Window 1（`WsaDexProbe`）`0.87 s` 首帧呈现（`luid_matched=true`、`non_black=622,889`）；关窗后 `wsa-window-host.exe` 自动退出（`ui_host_auto_exited_on_idle=true`）且 `crosvm_pid=30728` 持续常驻（`activeWindows=0`）；
    - Window 2（`com.android.settings`）**暖启 `0.84 s`** 零拷贝首帧呈现（`non_black=691,200/691,200`，零重启）；
    - 空闲内存回收（`16.34 s`）：`balloon_inflated_mb=1536 MiB`、`crosvm` 宿主工作集从 **`4685.0 MiB` → `64.9 MiB`（净回收 `4620.0 MiB`）**；
    - 回收后暖启 Window 3（`16.71 s`，含自动放气）：`balloon_post_deflate_mb=0 MiB`、`guestAvailableMb=2731 MiB`、`non_black=684,720`、`luid_matched=true`，零 OOM/崩溃/TDR；
    - App Launcher RPC `launcher_opened=true`、`shutdown` 平滑退出 `daemon_exit_code=0`、残留进程 `crosvm=0 / wsa-window-host=0 / wsa-daemon=0 / adb=0`、`wsa_bridge_avc_denials=0`；
  - **C1 协议回归**：`tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f3-c1-reg"` → **`checks_passed=26/26`、`result=PASS`**（`server=org.wsa.bridge/0.6.0`、`minor=6`、0 AVC）；
  - **C3 双窗回归**：`tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f3-c3-reg"` → **`result=PASS`**（`w1_fps=48.80 / w2_fps=48.86`、P95 `0.40 / 0.28 ms`、`luid_matched=true`、9/9 来宾隔离与旋转检查 PASS、`vram_end_mb=13.9`、0 AVC）。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\f3\{f3-summary.json,f3-window1-probe.png,f3-window2-settings.png,f3-window3-post-reclaim.png,wsa-daemon.stdout.log}` 及 `%LOCALAPPDATA%\WsaWhp\logs\{f3-c1-reg,f3-c3-reg}\`。
- **下一步：** F4 — 实现协议 v1.7 原生多点触控与触控笔（Touch / Pen）支持（WinUI 3 触控/压感采集、`WsaBridge 0.7.0` 多指 `MotionEvent` 隔离注入、F4 专项验收及全套最终回归）。

### F2（WHP） — 2026-12-30 — 通过

- **架构整改与构建：**
  - **历史遗留清理与标准 `.patch` 化：** `git rm` 移除已归档于 `milestone/hyperv-gen2-d1-pass` 的 23 个旧 Hyper-V Gen 2 文件，剔除 `Wsa.Host.Bridge` / `wsa-hostctl` 中 `AF_HYPERV` 遗留代码；将 `tools/whp/apply-whp-host-patches.py` 1,485 行内联字符串重构为 105 行幂等 `git apply` 驱动，导出标准 unified diff 至 `runtime-patches/crosvm/whp-host.patch`（57 KB）与 `runtime-patches/gfxstream/whp-host.patch`（5.4 KB）并迁入 `runtime-patches/gfxstream/wsa_zerocopy_sink.{h,cpp}`；`package-whp-aosp.sh` / `audit-whp-release.sh` 支持独立 `OUT_DIR`；
  - **GPU `AdapterLuid` 对齐（[Windows 原生]）：** 升级 `wsa_zerocopy_sink.{h,cpp}` 查询 `VkPhysicalDeviceIDProperties::deviceLUID` 并发送 40 字节 `WsaZcAttachReqV2`（`"WSA4"`），运行 `tools\whp\build-whp-runtime.ps1 -SkipCrosvm` 零错重编 `gfxstream_backend.dll`（`5,815,296 B`，SHA-256 `493530ed1b5c83ba...`）；
  - **共享底座 `host/core/` + 统一宿主 `wsa-window-host` + 外置 `host/tests/`（[Windows 原生]）：** 抽取 `host/core/{TextUtil.h,BridgeProtocol.{h,cpp},DisplayControl.{h,cpp},GeometryTxEngine.{h,cpp},ZeroCopyCore.{h,cpp}}`（`ZeroCopyHub` 支持 `IDXGIFactory4::EnumAdapterByLuid` 自动重绑与 SwapChain 重建）；合并删除旧 `host/src/wsa-c2-window/`，构建统一多窗宿主 `host/window-host/wsa-window-host.vcxproj`（`AndroidWindow` + `WindowHostApp` + `host/tests/AcceptanceSuite.cpp`，MSBuild Release x64 0 警告 0 错误，PE 审计 11 个系统 DLL / 0 个 MF 编解码 DLL）及 `wsa-hostctl`（.NET 10 Release 0 警告 0 错误）；
  - **`WsaBridge 0.6.0` 模块拆分与协议 v1.6（[WSL]）：** 将 `BridgeSession.java` 拆分为 `WindowRegistry`、`DisplayCoordinator`、`TaskController`、`InputRouter` 并新增 `0x0013 ListApps` 与 32 字节零 JSON 单向 `0x0025 FastInput`；通过 `stage-aosp-overlays.sh`、`verify-aosp-tree.sh`（7/7 PASS）、`m -j8 WsaBridge systemextimage` 并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`（`os_img_sha256=6675275c55a9d5a4...`）。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`，关闭 WSL 后串行复测 5m38s 全部一次通过）：**
  - **F1/F2 专项验收**：`tools\probe-whp-f1.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-f1-reg"` → **`result=PASS`**（`protocol=1.6`、`zerocopy_luid_matched=true` `vulkan_luid=0:13255 == d3d11_luid=0:13255`、`listed_apps=10`、`v1_6_fast_input=PASS`、`guest_scroll_ok=PASS`、`guest_back_ok=PASS`、`guest_chinese_ime_text_ok=PASS`、`guest_2k_geometry_ok=PASS`、`guest_4k_geometry_ok=PASS`、`screenshot_pixels=8294400/8294400`、`vram_start_mb=10.8 -> vram_4k_peak_mb=206.9 -> vram_end_mb=17.8`、`pe_mf_codec_imports=0`、`cpu_pixel_copy_bytes=0`、`device_removed_hr=0x0`、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`、`shutdown_rc=0`）；
  - **C1 协议 v1.6 回归（必跑）**：`tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-c1-reg"` → **`checks_passed=26/26`、`result=PASS`**，`server=org.wsa.bridge/0.6.0`、`unsupported_version_reply` 报告 `{"major":1,"minor":6}`、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`；
  - **C2 单窗回归（统一 `wsa-window-host.exe` `N=1`）**：`tools\probe-whp-c2.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-c2-reg"` → **`result=PASS`**（`presented_fps=32.108`、`drop_rate=0.000`、**P50 `0.28 ms` / P95 `0.39 ms`**、`luid_matched=true`、`non_black=777600/777600`、`cpu_pixel_copy_bytes=0`、0 AVC）；
  - **C3 双窗回归（统一 `wsa-window-host.exe` `N=2`）**：`tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-c3-reg"` → **`result=PASS`**（`w1_fps=52.10` / `w2_fps=52.10`、**P95 `0.40 / 0.36 ms`**、0 丢帧、`luid_matched=true`、9 项来宾隔离/旋转/最大化全屏检查全 PASS、`vram_end_mb=13.9`、0 AVC）；
  - **E1 60/120 Hz 3D 与多窗压测回归**：`tools\probe-whp-e1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-e1-reg"` → **`result=PASS`**（60 Hz **`60.000 fps`** / P50 `0.27 ms` / P95 `0.38 ms` / 宿主 CPU `5.6%` / 0 丢帧；120 Hz **`120.004 fps`** / P50 `0.30 ms` / P95 `0.44 ms` / 0 丢帧；6 轮双窗 3D 显存 `39.0 -> 43.5 -> 13.8 MB` 无泄漏、`device_removed_hr=0x0`、`pe_mf_codec_imports=0`、0 AVC）。
- **证据位置（不提交仓库）：** `%LOCALAPPDATA%\WsaWhp\logs\{f2-f1-reg,f2-c1-reg,f2-c2-reg,f2-c3-reg,f2-e1-reg}\`。
- **下一步：** F3 — 验证 WHPX `virtio-balloon` 空闲内存回收，构建基于 `host/core/` 的常驻守护进程 `wsa-daemon.exe`、`wsa-ctl.exe` 与桌面应用启动器并完成 F3 验收。

### F1（WHP） — 2026-12-30 — 通过

- **环境与构建：**
  - **[Windows 原生]** `tools\whp\build-whp-runtime.ps1 -SkipGfxstream` 重建 `crosvm.exe`（`9,287,168 B`，SHA-256 `55c4519427a2234a6ee048ee40144d664eead1b853ca750a4dde64ff90435709`），启用 Windows 4K UHD 软上限（`3840×2160`）并在 `edid.rs` 修复 `3840×2160@120Hz`（`1166.88 MHz`）超出 16-bit 基础 DTD 时钟上限的溢出（改发 VESA Dummy Descriptor `0x10` 并转由 24-bit DisplayID Type I 时序块承载）；同时升级 `build-whp-runtime.ps1` 自动探测 VS 内置与独立 LLVM；
  - **[Windows 原生]** `dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release`（协议 v1.5）与 MSBuild `host\src\wsa-c2-window\wsa-c2-window.vcxproj`（x64 Release）零警告构建通过；
  - **[WSL]** `aosp_whp_x86_64-cp4a-userdebug` 完整构建并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`（含 `WsaBridge` v0.5.0 / 协议 v1.5 / 无界面 `WsaImeService` 与补齐 Android 17 `OnBackInvokedCallback` 的 `WsaDexProbe`；`os.img` SHA-256 `91cabce84447dac7...`），`tools/verify-aosp-tree.sh` 全部 PASS。
- **关键试错与修复：**
  1. **WinUI 3 无 `App.xaml` 承载 `TextBox` 抛出 `0xC000027B`（`E_FAIL`）**：新增隐藏 `TextBox` 后首次 `m_window.Activate()` 在 `Microsoft.UI.Xaml.dll` 崩退。根因是纯代码 `ApplicationT<App>` 未实现 `IXamlMetadataProvider` 且未合并 `XamlControlsResources`。补齐 `XamlControlsXamlMetaDataProvider::Initialize()` + `Resources().MergedDictionaries().Append(XamlControlsResources())` 后 `C2Application` 与 `C3Application` 均一次稳定运行；
  2. **Android 17 Predictive Back 拦截 `KEYCODE_BACK`**：`WsaDexProbe` 原只覆写 `onKeyDown`，在 Android 17 上发送 `KEYCODE_BACK` 会直接被系统 Predictive Back 结束 Activity，导致后续 4K 画面无前景层。为 `WsaDexProbe` 在 `keep_open_on_back=true` 时注册 `OnBackInvokedCallback` 后，`F1_BACK_OK` 与后续 2K/4K/恢复全链路一次通过。
- **实际命令与结果（全部为 Windows 普通用户 Medium Integrity `S-1-16-8192`、0 个 `adb.exe`）：**
  - **F1 专项验收**：`powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f1.ps1 -SkipBuild` → 退出码 0，`result=PASS`（总耗时 `7.7 s`，`boot_sec=28.2`）：
    - `protocol=1.5`、`guest_default_ime=org.wsa.bridge/.WsaImeService`、`auto_android_dpi=240`、`auto_max_refresh_hz=120`（`DELL S3225QC` DRR 空闲 `dwm_refresh_hz=60.00` 下安全识别最大 `120 Hz`）；
    - `guest_scroll_ok=PASS`（`F1_SCROLL_OK displayId=2 vScroll=-3.0/2.0`）、`guest_back_ok=PASS`（`F1_BACK_OK displayId=2`）、`guest_chinese_ime_text_ok=PASS`（`C2_TEXT=你好WSA世界2026`，无软键盘弹窗）；
    - `guest_2k_geometry_ok=PASS`（`2560×1440@120Hz` 零拷贝 `gen=3`）、`guest_4k_geometry_ok=PASS`（原生 4K UHD `3840×2160@120Hz` 零拷贝 `gen=4`，证明 24-bit DisplayID EDID 生效）、`screenshot_4k=PASS`（`f1-native-4k.png`，`8,294,400 / 8,294,400` 非黑像素，目检确认清晰呈现 `你好WSA世界2026` 与 `size=3840x2160px densityDpi=480`）、`native_restore=PASS`（恢复 `960×720`）；
    - `vram_start_mb=10.8` → `vram_4k_peak_mb=206.3` → `vram_end_mb=17.8`、`zero_copy_nt_handle=true`、`cpu_pixel_copy_bytes=0`、`mf_codec_loaded=false`、`pe_mf_codec_imports=0`、`device_removed_hr=0x0`、`guest_remaining_secondary_displays=0`、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`、`shutdown_rc=0`。
  - **C1 协议 v1.5 回归（必跑）**：`tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f1-c1-reg"` → **`checks_passed=26/26`、`result=PASS`**，`server=org.wsa.bridge/0.5.0`、`unsupported_version_reply` 报告 `{"major":1,"minor":5}`、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`。
  - **C2 单窗回归**：`tools\probe-whp-c2.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f1-c2-reg"` → **`result=PASS`**（`31.603 fps`、0 丢帧、P50 `0.41 ms` / P95 `0.60 ms`、`non_black=777600/777600`、`cpu_pixel_copy_bytes=0`、0 AVC）。
  - **C3 双窗回归（含真实 4K 最大化与无边框全屏）**：`tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f1-c3-reg"` → **`result=PASS`**（实测最大化 `3840×2054` 与全屏 **`3840×2160`** 零拷贝均 PASS；双窗稳态 `w1_fps=56.79` / `w2_fps=56.79`、P95 `0.46 / 0.37 ms`、0 丢帧、输入零串窗、`vram_end_mb=13.9`、0 AVC）。
  - **E1 60/120 Hz 3D 复测（活动 `DELL S3225QC` DRR 屏）**：`tools\probe-whp-e1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f1-e1-120hz"` → **`result=PASS`**（60 Hz `59.988 fps` / P95 `0.54 ms` / 0 丢帧；120 Hz `119.690 fps` / P95 `0.39 ms` / 0 丢帧；6 轮双窗 3D 显存 `39.2 -> 43.5 -> 13.8 MB` 无泄漏、`device_removed_hr=0x0`、`mf_codec_loaded=false`、0 AVC；注：DRR 启用下空闲观测 `dwm_refresh_hz=60.00`，未强改显示配置）。
- **证据位置（不提交仓库）：**
  - `%LOCALAPPDATA%\WsaWhp\logs\f1\`：`f1-summary.txt`、`f1-native-4k.png`、`window-f1.stdout.log`、`guest_logcat.txt`；
  - `%LOCALAPPDATA%\WsaWhp\logs\{f1-c1-reg,f1-c2-reg,f1-c3-reg,f1-e1-120hz}\`：四套回归摘要与日志。
- **下一步：** F2 — 抽取 `host/core/` 并合并 `main.cpp` 与 `C3Application.cpp`、补齐跨显卡 `AdapterLuid` 对齐、清理已归档旧 Hyper-V Gen 2 遗留并规范化 `.patch` 补丁集、拆分 `BridgeSession.java` 与分离高频异步输入流。

### E1（WHP） — 2026-12-29 — 通过

- **环境：** Windows 11 x64 原生**普通用户 Medium Integrity**（`S-1-16-8192`，`BUILTIN\Administrators = deny-only`），0 个 `adb.exe` 进程；GPU `Intel(R) Arc(TM) 140V GPU (16GB)`（驱动 `32.0.101.8991` / Vulkan `1.4.356`），只读显示审计报告活动显示器 `3840×2160@60Hz`（DWM `60.00 Hz`，未调用 `SetDisplayConfig`）；分别在开发态 `%LOCALAPPDATA%\WsaWhp\images\c2`（`userdebug`）与发行态 `%LOCALAPPDATA%\WsaWhp\images\d1`（`user`，`-NoConsole` 无调试串口）执行全量验收。
- **性能关键修复（本次 E1 调优并固化）：**
  - 移除 `ZeroCopyPipeline.cpp` 中冗余的 `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT` 等待，避免 60 Hz DWM 延迟信号量阻塞 >60 Hz 的 Flip-Discard 呈现；
  - 在 `main.cpp` 与 `C3Application.cpp` 中，窗口打开前通过 `WSA_DISPLAY_CTRL_PIPE` 将隐藏占位主屏（`scanout 0`）缩减为 `256×256` 并同步其 EDID 刷新率至窗口目标 FPS（60 Hz / 120 Hz），消除 Android 17 `SurfaceFlinger` 隐藏主屏 720×1280 重复合成与 `Follower 60Hz` / `Pacesetter 120Hz` 调度偏差（使 120 Hz 持续 3D 帧率从 `93.1 fps` 精确跃升至 **`120.000 fps`**，60 Hz 精确锁定 **`60.000 fps`**）。
- **实际命令与结果：**
  - **[Windows 普通用户 Medium Integrity，0 ADB — `userdebug`]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-e1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\e1-userdebug"` → 退出码 0，`result=PASS`：
    - 60 Hz 持续 3D（10 s 热稳态，Intel Arc 140V ANGLE GLES 3.2 3×3 旋转着色立方体）：**`bench60_presented_fps=60.000`**（100.0%）、`drop_rate=0.000`、GPU 交接延迟 **`P50 0.28 ms` / `P95 0.44 ms`**、宿主总 CPU **`6.8%`**、`vram_peak_mb=30.8`、`working_set_mb=106.6`；
    - 120 Hz 持续 3D（10 s 热稳态）：**`bench120_presented_fps=120.000`**（100.0%）、`drop_rate=0.000`、GPU 交接延迟 **`P50 0.29 ms` / `P95 0.42 ms`**、宿主总 CPU **`7.9%`**、`vram_peak_mb=30.8`、`working_set_mb=106.4`；
    - 6 轮双窗高频并发 3D resize（`896×640 / 640×896 / 1024×768 / 720×1080`）+ 窗口关闭/重开显存稳定性压测：`vram_baseline_mb=39.0` → `vram_after_cycles_mb=43.5` → 全部关闭后回落至 **`vram_after_close_mb=13.8`**（`vram_no_leak=PASS`）、`ws_baseline_mb=106.9` → `ws_after_close_mb=108.3`、**`device_removed_hr=0x0`**（0 TDR）、0 崩溃；
    - 来宾安全审计：`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`、`shutdown_rc=0`。
  - **[Windows 普通用户 Medium Integrity，0 ADB，无调试串口 — `user` 发行版]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-e1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\e1-release" -NoConsole` → 退出码 0，`result=PASS`：
    - 60 Hz 持续 3D：**`bench60_presented_fps=59.999`**（99.998%）、`drop_rate=0.000`、**`P50 0.28 ms` / `P95 0.39 ms`**、宿主总 CPU **`6.4%`**；
    - 120 Hz 持续 3D：**`bench120_presented_fps=120.001`**（100.0%）、`drop_rate=0.000`、**`P50 0.30 ms` / `P95 0.45 ms`**、宿主总 CPU **`7.5%`**；
    - 6 轮双窗并发 3D 压测：`vram_baseline_mb=39.0` → `vram_after_cycles_mb=43.5` → **`vram_after_close_mb=13.8`**（`vram_no_leak=PASS`）、`ws_baseline_mb=106.8` → `ws_after_close_mb=108.3`、`device_removed_hr=0x0`。
  - **端到端零编解码 / 零拷贝 / 可复现性终审：**
    - PE 导入表审计：`wsa-c2-window.exe` 仅导入 10 个系统 DLL，**0 个 Media Foundation 编解码器 DLL**（`mfplat`/`mfcore`/`msmpeg2vdec` 均不存在）；运行期 `mf_codec_loaded=false`、`cpu_pixel_copy_bytes=0`；
    - `aosp-overlays/wsa-bridge/**/*.java` 检索 `MediaCodec|video/avc|0x5754` 命中 **0 处**；
    - 清理所有临时 `work-disks` 与草稿脚本后，残留 `crosvm`/`wsa-c2-window`/`adb` 进程均为 **0**；
    - **[WSL]** `tools/verify-aosp-tree.sh` 全部 **PASS**（源码树完全可从本仓库复现）。
- **与历史 Hyper-V Gen 2 基线（`milestone/hyperv-gen2-d1-pass`）量化对比：**

| 指标维度 | 历史 Hyper-V Gen 2（H.264 路线，`milestone/hyperv-gen2-d1-pass`） | 新 WHP 跨进程零拷贝路线（`aosp_whp_x86_64`，2026-12-29 实测） | 改进幅度 |
|---|---|---|---|
| 宿主运行权限 | 必须管理员（High Integrity，Hyper-V + `AF_HYPERV`） | **普通用户（Medium Integrity，`S-1-16-8192`，`Administrators=deny-only`）** | 彻底去除管理员依赖 |
| GPU 渲染路径 | 软件 VKMS + SwiftShader（GPU-P 阻塞） | **真实 Intel Arc 140V Vulkan 1.4 / ANGLE GLES 3.2（零 SwiftShader）** | 软件 → 真实硬件 GPU |
| 画面传输链路 | 来宾 `MediaCodec` H.264 软编 → `AF_HYPERV` → 宿主 MF H.264 解码 | **跨进程 Win32 NT Handle（D3D11 共享纹理）+ 双向 `ID3D11Fence` 零拷贝** | 0 编解码、0 CPU 像素拷贝 |
| 单窗动态/3D 帧率 | C2 `30.900 fps`（2D 计时器，30 fps 上限） | E1 60 Hz **`60.000 fps`**（`user` `59.999`）；120 Hz **`120.000 fps`**（`user` `120.001`） | **2× – 3.9×**（且为重度 3D） |
| 双窗并发帧率（C3） | `29.1 – 31.0 fps`（6 vCPU，软件 H.264） | **`57.50 / 57.50 fps`**（`userdebug`） / **`40.74 / 40.74 fps`**（`user`），4 vCPU | **1.4× – 2.0×** 且少 2 vCPU |
| 画面交接 P95 延迟 | C2 `27.194 ms`；C3 `10.6 – 45.5 ms` | C2 **`0.36 ms`**；C3 **`0.29 – 0.37 ms`**；E1 120 Hz 3D **`0.42 – 0.45 ms`** | **降低 60× – 100×** |
| 冷启动耗时 | ~60 – 120+ s（含 GRUB/UEFI 与 FBE 初始化） | **`17.6 – 19.8 s`**（暖启 **`9.9 – 11.4 s`**） | **缩短 3× – 6×** |
| 120 Hz 3D 宿主总 CPU | 无法达到 120 Hz（30 Hz H.264 软编高占 CPU） | **`6.4% – 7.9%`**（`crosvm + wsa-c2-window` 合计） | 极低 CPU 占用 |
| 多窗压测 VRAM / TDR | 高分辨率代际偶发软件 Codec2 首帧失败 | 6 轮双窗 3D resize/开闭后 VRAM 回归 **`13.8 MB`**，**`0x0` 零 TDR** | 显存无泄漏、零崩溃 |
| 安全与零 ADB 发行 | D1 `user` 通过（需管理员 `AF_HYPERV`） | D1 `user` 零 ADB / 无串口 / 普通用户 / SELinux `Enforcing` / 0 AVC | 同级安全 + 零提权 |

- **证据：** `%LOCALAPPDATA%\WsaWhp\logs\e1-userdebug\{e1-summary.txt,e1-3d-60hz.png,e1-3d-120hz.png,e1-stress.stdout.log}` 与 `%LOCALAPPDATA%\WsaWhp\logs\e1-release\{e1-summary.txt,e1-3d-60hz.png,e1-3d-120hz.png,e1-stress.stdout.log}`。

### D1（WHP） — 2026-12-29 — 通过

- **环境：**
  - **[WSL 2 Ubuntu 26.04]** `~/aosp/src`（`android-17.0.0_r2`，manifest `b8f54f6e...`，`verify-aosp-tree.sh` 全部 PASS，含 166 个补丁文件校验），30 GiB RAM / 20 GiB swap；自有签名密钥位于仓库外 `~/aosp/src/out/wsa-release/platform.{pk8,x509.pem}`。
  - **[Windows 11 x64 原生普通用户 Medium Integrity]** `S-1-16-8192`（`BUILTIN\Administrators = deny-only`），0 个 `adb.exe` 进程，无调试串口（`console=ttynull`，无 `hvc1`）；WHP 运行时 `crosvm.exe`（`d880559ea095...`）+ `gfxstream_backend.dll`（`312cdd90c297...`）+ `libslirp-0.dll`（`af8f2ed82fa4...`）。
- **构建、审计与打包命令：**
  - **[WSL]** `export WSA_RELEASE_CERTIFICATE=out/wsa-release/platform && lunch aosp_whp_x86_64-cp4a-user && GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2 m installclean && m -j4 WsaBridge wsa_whp_overlay_frameworks_base_core WsaDexProbe WsaNativeProbe WsaWebViewProbe droid` → 退出码 0（53,050 steps，日志 `~/aosp/logs/whp-d1-user-build.log`）。
  - **[WSL]** `bash tools/audit-whp-release.sh` → **7/7 PASS**（`ro.build.type=user`、`ro.debuggable=0`、`ro.secure=1`、`dev-keys`、无 TCP ADB/debug 属性、无 `adbd`/受禁包、20 项未实现硬件 feature 显式 `unavailable`、`WsaBridge`/ART/ranchu HWC3 完备）。
  - **[WSL]** 打包两套镜像：1) 验收包 `%LOCALAPPDATA%\WsaWhp\images\d1`（`WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 WSA_PACKAGE_INCLUDE_TEST_APKS=1`，零 `adb.exe`，`os_img_sha256=beb14c2f...`）；2) 纯发行替换包 `%LOCALAPPDATA%\WsaWhp\images\d1-release`（`WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 WSA_PACKAGE_INCLUDE_TEST_APKS=0`，零 `adb.exe`、零测试 APK，`os_img_sha256=92d0e0a6...`，`system_sha256=e164912d...` / `vendor_sha256=009dc029...` 逐字节一致，`metadata_offset_bytes=2739929088`）。
- **实际验收命令与结果：**
  - **[Windows 普通用户 Medium Integrity，0 ADB，无调试串口]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-d1.ps1 -ReplacementImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1-release"` → 退出码 0，`result=PASS`（总耗时 `3m33s`）：
    - 校验 `d1` 与 `d1-release` 全部 `SHA256SUMS` 与 `host_adb_in_package=False`；
    - **独立 `user` C1 控制验收：** `d1_c1_checks=26/26` PASS（冷启建连 `19.1 s`，安装 `0.7 s`，`Hello` 报告 `server=org.wsa.bridge/0.4.0`、`fingerprint=Android/aosp_whp_x86_64/wsa_whp_x86_64:17/CP4A.261205.010/eng:user/dev-keys`、`buildType=user`、`buildTags=dev-keys`、`secure=true`、`debuggable=false`、`selinuxEnforced=true`、`adbTcpPort=-1`）；
    - **Boot 1（首启三类 APK + 硬件 GPU）：**
      - `WsaDexProbe`（`d1-dex-before.png`）：视觉检测与人工核查均为 **AMBER** marker，`run=1`、`releaseType=user`、`debuggableApp=false`、`featureAudit=PASS`、LAN `http://192.168.50.1/` HTTP 200、`C2_OK`、`presented_fps=32.006`、`zero_copy_nt_handle=true`、`cpu_pixel_copy_bytes=0`、`mf_codec_loaded=false`、`device_removed_hr=0x0`；
      - `WsaNativeProbe`（`d1-native.png`）：**BLUE** marker，界面完整渲染 `native-ok abi=x86_64`、`vulkan-ok device=Virtio-GPU GFXStream (Intel(R) Arc(TM) 140V GPU (16GB)) vendor=0x8086 type=3 ahardwarebuffer=allocated format=37 memory-type=0 gpu-submit=success stage=wait`、`egl-ok renderer=ANGLE (Intel, Vulkan 1.4.356 ...)` OpenGL ES 3.2；
      - `WsaWebViewProbe`（`d1-webview.png`）：**PURPLE** `D1_WEBVIEW_PASS` marker 与 `webview-ok 360x540`；
    - **OS 分区替换与加密数据持久化：** 停机后仅将纯发行包 `d1-release\os.img` 分区 1–8（`[1 MiB, 2739929088)`）覆盖至工作盘，校验 64 MiB `metadata` 分区 SHA-256 逐字节一致（`af6463c1e7e5ad76==af6463c1e7e5ad76`），独立加密 `userdata.img` 保持不变；
    - **Boot 2（替换后重启 + C3 发行态回归）：**
      - `WsaDexProbe --skip-install`（`d1-dex-after.png`）：视觉检测与人工核查切换为 **GREEN** marker 且界面显示 **`run=2`**（`userdata_persistence_after_os_replace=PASS`）；
      - 同 `user` 镜像无 ADB 跑通 C3 双窗零拷贝全量回归（`d1_c3_zero_copy=PASS`：`w1_fps=40.74`、`w2_fps=40.74`、`w1_p50_ms=0.31` / **`w1_p95_ms=0.41`**、`w2_p50_ms=0.24` / **`w2_p95_ms=0.39`**、`drop_rate=0.0000`、`vram_start_mb=10.8` → `vram_peak_mb=24.8` → `vram_end_mb=13.9`、`cpu_pixel_copy_bytes=0`、`mf_codec_loaded=false`、`device_removed_hr=0x0`）。
- **备注：** 本次使用仓库外自有 D1 校验私钥生成 `dev-keys` raw 构建以验证非 `test-keys` 签名与 OS 分区替换；正式对外发行前仍须使用受保护外部密钥对 target-files 后签名产生 `release-keys`。
- **证据：** `%LOCALAPPDATA%\WsaWhp\images\{d1,d1-release}\{manifest.txt,SHA256SUMS}`、`%LOCALAPPDATA%\WsaWhp\logs\d1\{d1-summary.txt,d1-c1.stdout.log,d1-dex-before.png,d1-dex-after.png,d1-native.png,d1-webview.png,d1-c3-release.png,d1-c3-release-w2.png}` 与 WSL `~/aosp/logs/whp-d1-user-build.log`。

### C3（WHP） — 2026-12-29 — 通过

- **环境：** Windows 11 x64 原生**普通用户 Medium Integrity**（`S-1-16-8192`，`BUILTIN\Administrators = deny-only`），0 个 `adb.exe` 进程；WHP 运行时 `crosvm.exe`（SHA-256 `d880559ea0958bd5440e7a5c41b8d35e4137681e234e3a49afd0fec3a684e0e0`）+ `gfxstream_backend.dll`（`312cdd90c297...`）+ `libslirp-0.dll`（`af8f2ed82fa4...`）；镜像 `%LOCALAPPDATA%\WsaWhp\images\c2`（`aosp_whp_x86_64-cp4a-userdebug`，`os.img` `3c3a0e460523...`，含 `WsaBridge` v0.4.0、静态 vendor RRO `wsa_whp_overlay_frameworks_base_core` 与支持 E1 `continuous_3d=true` 的 `WsaNativeProbe`）。
- **关键架构修复（与 C2 共用，全部固化在仓库补丁/overlay）：**
  - **Android 17 二级硬件显示任务托管：** 股票 AOSP `config_localDisplaysMirrorContent=true` 会使热插拔硬件显示器进入镜像模式（`canHostTasks=false`），触发 `DisplayLaunchPermissionChecker` 拒绝。在 [aosp-overlays/wsa_whp_x86_64/overlay/core/](../aosp-overlays/wsa_whp_x86_64/overlay/core/res/values/config.xml) 新增静态 vendor RRO `wsa_whp_overlay_frameworks_base_core`（`config_localDisplaysMirrorContent=false`、`config_perDisplayFocusEnabled=true`），并为非特权平台签名 `WsaBridge` 声明签名级 `INTERNAL_SYSTEM_WINDOW` + `WRITE_SECURE_SETTINGS`，未改任何 Framework Java 源码。
  - **crosvm 多进程 `WSA_DISPLAY_CTRL_PIPE` 与原子 Resize / 精确 EDID：** `crosvm run-mp` 使用 `vhost_user_backend::gpu::sys::windows`，在 [apply-whp-host-patches.py](../tools/whp/apply-whp-host-patches.py) 固化：1) `Frontend::handle_wsa_display_ctrl_json` + 命名管道异步工作线程；2) `edid.rs` 清空 8 个传统 VESA 标准时序槽位（填 `0x01`），使 Linux DRM/HWC3 仅暴露精确请求的 `(width, height, refresh_rate)` 模式（实测支持 `720x1080@60`、`896x704@60`、`1920x1080@60` 与 `960x720@120`）；3) `VirtioGpu::display_info()` 直接从权威 `display_params` 派生 `(width, height)`（与 `get_edid()` 严格一致），根治 resize 期间在途旧尺寸 `SET_SCANOUT` 覆盖 `scanout.width/height` 导致 DRM `count_modes=0` 与 `vendor.hwcomposer-3` 空指针崩溃的竞态。
  - **协议 v1.4 与 WinUI 3 双窗零拷贝宿主：** [docs/protocol.md](protocol.md)、[Wsa.Host.Bridge](../host/src/Wsa.Host.Bridge/BridgeProtocol.cs) 与 [wsa-c2-window](../host/src/wsa-c2-window/README.md) 同步升级至 v1.4（`scanoutId 1..15`、`fps 1..240`、`UpdateGeometry` `streamReset: false`），彻底删除来宾 `MediaStream.java`/`WindowOutput.java` 及宿主 `VideoPipeline.{h,cpp}`，由 [ZeroCopyPipeline.cpp](../host/src/wsa-c2-window/ZeroCopyPipeline.cpp) 和 [C3Application.cpp](../host/src/wsa-c2-window/C3Application.cpp) 为每窗维护独立 `scanoutId`、独立 `SwapChainPanel` 与独立 Win32 NT Handle + 双向 `ID3D11Fence` 环。
- **实际命令与结果：**
  - **[Windows 普通用户 Medium Integrity，0 ADB]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c3.ps1` → 退出码 0，`result=PASS`（总耗时 `25.1 s`，冷启 `17.6 s`）：
    - `display1=2`（`MainActivity`，`scanoutId=1`）、`display2=3`（`LockedActivity`，`scanoutId=2`），`dwm_refresh_hz=60.00`；
    - 10 秒双窗热稳态：**`w1_fps=57.50`**（`w1_p50_ms=0.27` / **`w1_p95_ms=0.37`**、`w1_drop_rate=0.0000`）、**`w2_fps=57.50`**（`w2_p50_ms=0.17` / **`w2_p95_ms=0.29`**、`w2_drop_rate=0.0000`）；
    - `vram_start_mb=10.8`、`vram_peak_mb=24.8`、`vram_end_mb=13.8`、`working_set_mb=110.6`、`zero_copy_nt_handle=true`、`cpu_pixel_copy_bytes=0`、`mf_codec_loaded=false`、`device_removed_hr=0x0`；
    - 全量窗口生命周期与隔离全部 PASS：`responsive_resize`（`896×704`）、`maximize`（`1920×1026`）、`full_screen`（`1920×1080`）、`restore_and_portrait`（`592×896`）、`locked_window_resize`（`896×592` 硬件旋转保持 `592×896 portrait` 不拉伸）、`minimize_restore`、单窗关闭后存活窗继续收帧并接收 `C3_SURVIVOR`；来宾日志证实 `C3_ONE`/`C3_RESIZED`/`C3_SURVIVOR` 仅落 `displayId=2`，`C3_TWO`/`C3_LOCKED` 仅落 `displayId=3`（0 串窗）；关闭后 `guest_remaining_secondary_displays=0`、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`、`kernel_log_bridge_avc_denials=0`、`shutdown_rc=0`。
    - 人工视觉核查 `c3-window1.png` 与 `c3-window2.png`：分别清晰显示 `C3_ONE`（`displayId=2`）与 `C3_TWO`（`displayId=3`），无黑边、无裁切。
  - **[Windows 普通用户 Medium Integrity，C1 26/26 回归]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\c1-reg-c2"` → 退出码 0，`server=org.wsa.bridge/0.4.0`（协议 `1.4`）、`checks_passed=26/26`、`result=PASS`（`33.2 s`、`adb_processes=0`、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`、`shutdown_rc=0`）。
  - **[Windows 普通用户 Medium Integrity，B2 回归]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-b2.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\c3-b2-regression"` → 退出码 0，`result=PASS`（冷启 `19.8 s` / 暖启 `11.4 s`、`eth0_dhcp_ip=10.0.2.4/24`、`sf_hardware_gpu=True`、`dex_run1_network_200=PASS`、`native_vulkan_ahb_angle_3x=PASS`、`webview_probe=PASS`、`dex_run2_persistence=PASS`、`shutdown1_rc=0`、`shutdown2_rc=0`）。
  - **未验证：** 验收机当前仅单活动显示器，真实跨多 DPI 显示器拖动与宿主旋转保持“未验证”。
- **证据：** `%LOCALAPPDATA%\WsaWhp\logs\c3\{c3-summary.txt,c3-window1.png,c3-window2.png,window-c3.stdout.log,guest_logcat.txt}`、`%LOCALAPPDATA%\WsaWhp\logs\c1-reg-c2\c1-summary.txt`、`%LOCALAPPDATA%\WsaWhp\logs\c3-b2-regression\b2-summary.txt`。

### C2（WHP） — 2026-12-29 — 通过

- **环境：** Windows 11 x64 原生**普通用户 Medium Integrity**（`S-1-16-8192`，`BUILTIN\Administrators = deny-only`），0 个 `adb.exe` 进程；运行时与镜像同 C3（`crosvm.exe` `d880559ea095...`，`images\c2`）。
- **实际命令与结果：**
  - **[Windows]** MSBuild `host\src\wsa-c2-window\wsa-c2-window.vcxproj /p:Configuration=Release /p:Platform=x64` → 0 警告 0 错误；PE 导入检查确认 0 个 Media Foundation 编解码器 DLL 导入。
  - **[Windows 普通用户 Medium Integrity，0 ADB]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c2.ps1` → 退出码 0，`result=PASS`（总耗时 `16.4 s`，冷启 `17.8 s`）：
    - `display_id=2`、`scanout_id=1`、`target_fps=60`、`dwm_refresh_hz=60.00`、`received_frames=476`、`presented_frames=476`；
    - 10 秒热稳态（`WsaDexProbe` 33 ms 计时器 100% 呈现）：`bench_presented=320`、`bench_dropped=0`、`presented_fps=32.007`、`drop_rate=0.000`、GPU 交接延迟 **`handoff_p50_ms=0.25`** / **`handoff_p95_ms=0.36`**；
    - `vram_start_mb=10.8`、`vram_peak_mb=32.8`、`vram_end_mb=17.5`、`working_set_mb=106.6`、`zero_copy_nt_handle=true`、`cpu_pixel_copy_bytes=0`、`mf_codec_loaded=false`、`device_removed_hr=0x0`；
    - `composition_scale_test`（`1.0x`/`1.5x`/`2.0x` 逆矩阵往返并恢复 `1.50x1.50`）PASS；`native_resize`（`896×704`，`streamReset=false`）与 `native_restore`（`720×1080`）PASS；
    - 来宾日志证实 `guest_c2_pointer_displays=2`、`guest_c2_text_ok=True`（`C2_OK`）、`guest_c2_native_resize_896x704=True`、`guest_c2_bridge_hw_display=True`；关闭后 `guest_remaining_probe_tasks=0`、`guest_remaining_secondary_displays=0`、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`、`kernel_log_bridge_avc_denials=0`、`shutdown_rc=0`。
    - 人工视觉核查 `c2-frame.png`（`58,709 B`，`non_black=777600/777600`）：清晰呈现 `WsaDexProbe` 完整界面与 `C2_OK` 文本，无黑边与裁切。
- **证据：** `%LOCALAPPDATA%\WsaWhp\logs\c2\{c2-summary.txt,c2-frame.png,window-c2.stdout.log,guest_logcat.txt}`。

### C1（WHP） — 2026-12-29 — 通过

- **环境：** Windows 11 x64 原生**普通用户 Medium Integrity**（`S-1-16-8192`，`BUILTIN\Administrators = deny-only`），0 个 `adb.exe` 进程；运行时为 A3 管道更新后的 `crosvm.exe`（SHA-256 `7c2e802babae597c7c818689b3d65729447b7b3f4827e2b6f6e2f44bb5757025`）+ B2 黄金镜像 `%LOCALAPPDATA%\WsaWhp\images\b2`。
- **关键改动与上游 bug 修复：**
  - 修复上游 Windows `crosvm` `devices/device_virtio_vsock/src/sys/windows/vsock.rs` 的 RX 包溢出缺陷：Linux 6.18 `virtio-vsock` 改用 4096 B `sk_buff` RX 描述符（扣除 `skb_shared_info` 与 headroom 后单描述符可用约 3.5 KiB），上游 `TEMP_READ_BUF_SIZE_BYTES = 4 * KB` 加 44 B 包头达 4140 B 触发 `WriteZero` 丢包；已在 [apply-whp-host-patches.py](../tools/whp/apply-whp-host-patches.py) 固化为 `3 * KB`（总包 ≤ 3116 B）。
  - 在 [BridgeClient.cs](../host/src/Wsa.Host.Bridge/BridgeClient.cs) 中抽象 `IBridgeTransport`，新增 `NamedPipeTransport`（`NamedPipeClientStream` 异步超时读写 + `ConnectPipe` / `ConnectPipeAndHelloWithRetry`）并保留历史 `HyperVSocketTransport`；在 [Program.cs](../host/src/wsa-hostctl/Program.cs) 与 [C1Acceptance.cs](../host/src/wsa-hostctl/C1Acceptance.cs) 中新增 `--pipe` / `--host-guid` 支持，同步更新 [docs/protocol.md](protocol.md)。
  - 新增 [whp_c1_runner.py](../tools/whp/whp_c1_runner.py) 与 [probe-whp-c1.ps1](../tools/probe-whp-c1.ps1)。
- **实际命令与结果：**
  - **[Windows]** `dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release` → 0 警告 0 错误（3.35 s）。
  - **[Windows 普通用户 Medium Integrity，0 ADB]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1` → 退出码 0，`result=PASS`：
    - `transport=whp-named-pipe`，`checks_passed=26/26`（冷启建连与首握手 `19.3 s`，APK 流式安装 `0.4 s`，断线重连 `0.0 s`，会话替换 `SESSION_REPLACED`、`UNSUPPORTED_VERSION`、`HELLO_REQUIRED`、超大 JSON/Data `MESSAGE_TOO_LARGE`、`BAD_FRAME`、`TIMEOUT` 10 s 握手超时及违规后继续服务全部通过），全程总耗时 `34.3 s`。
    - `adb_processes=0`，`guest_getenforce=Enforcing`，`wsa_bridge_avc_denials=0`，`kernel_log_bridge_avc_denials=0`，`shutdown_rc=0`。
  - **[Windows 普通用户 Medium Integrity，B2 回归]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-b2.ps1 -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\c1-b2-regression"` → 退出码 0，`result=PASS`（冷启 `19.8 s`、暖启 `9.9 s`、`sf_hardware_gpu=True`、`native_vulkan_ahb_angle_3x=PASS`、`dex_run2_persistence=PASS`、`shutdown1_rc=0`、`shutdown2_rc=0`）。
- **证据：** `%LOCALAPPDATA%\WsaWhp\logs\c1\{c1-summary.txt,hostctl-c1.stdout.log,vm\kernel_hvc0.log}` 与 `%LOCALAPPDATA%\WsaWhp\logs\c1-b2-regression\b2-summary.txt`。

### B2（WHP） — 2026-12-29 — 通过

- **环境：**
  - **[WSL 2 Ubuntu 26.04]** 源码 `~/aosp/src`（`android-17.0.0_r2`，manifest `b8f54f6e...`，`verify-aosp-tree.sh` 8/8 PASS），30 GiB RAM / 20 GiB swap。
  - **[Windows 11 x64 原生普通用户 Medium Integrity]** `S-1-16-8192`，`BUILTIN\Administrators = deny-only`；WHP 运行时 `%LOCALAPPDATA%\WsaWhp\runtime\crosvm.exe`（SHA-256 `cfb53f9158d59d89e8d70e2008a76718cd512df19c5c9a2491ce44d4d0335ee6`，含本次新增的 Windows `devices::virtio::input` 断连 `wait_ctx.delete` 补丁，消除 1.3 GB 级日志刷屏与 CPU 空转，`main_syslog.log` 仅 15 KB）+ `gfxstream_backend.dll` + `libslirp-0.dll`。
- **产品定义与关键修复：**
  - 新增干净 WHP 产品 [aosp-overlays/wsa_whp_x86_64/](../aosp-overlays/wsa_whp_x86_64/)（`aosp_whp_x86_64`，`userdebug` / `user`），复用官方 GKI `6.18.32` 内核与 `virtio-gpu` / `minigbm` / `ranchu HWC3` / `vulkan.ranchu` / ANGLE 栈，禁用 `cvd.use_vulkan_pastel` 并条件排除 `shared/swiftshader/device_vendor.mk`（`deapexer` 证实 `/vendor/apex/com.google.cf.vulkan.pastel.apex` 仅 6.1 MB 且只含 `vulkan.ranchu.so`，无 `vulkan.pastel.so` / SwiftShader），设置 `ro.vendor.disable_rename_eth0=1` 保留 `eth0` 自动 DHCP。
  - 修复 AOSP `wsa_hyperv_x86_64` 与 `wsa_whp_x86_64` 的 `vendor/etc/ueventd.rc` Soong 安装路径冲突（`soong_config_variable("wsa_platform", ...)`），以及 `build/make/target/product/generic/Android.bp` 的 `cuttlefish_config.wsa_trimmed` 通用裁剪与 `wsa_release`（仅 `user` 裁剪 `adbd`/`logpersist`）分离，使 `userdebug` 与 `user` 的 `system_filelist_diff` 与 `check_vintf_compatible` 均通过。
  - 在 [apply-aosp-runtime-patches.sh](../tools/apply-aosp-runtime-patches.sh) 中固化三项补丁：1) `external/mesa3d/src/gfxstream/guest/vulkan_enc/ResourceTracker.cpp` `mHostDeviceExtensions` 并发初始化互斥锁 + 局部 vector 填充后移动（根治同进程 ANGLE + Direct Vulkan 竞态导致 `VK_ANDROID_external_memory_android_hardware_buffer` 偶发不可见）；2) `device/generic/goldfish/hals/hwc3/{DrmDisplay.cpp,ComposerClient.cpp}` 原地热插拔尺寸变更（保留 `displayId` 与 `Task`，供 C2/C3 使用）。
  - 新增 [package-whp-aosp.sh](../tools/package-whp-aosp.sh)（生成直接引导 `kernel`、`initrd.img`（自动去重 `#BOOTCONFIG\n` 避免 `Value is redefined`）、`kernel-cmdline.txt`、NTFS 稀疏双盘 `os.img` + `userdata.img`、`apks/`、`manifest.txt`、`SHA256SUMS`）、[audit-whp-release.sh](../tools/audit-whp-release.sh)、[whp_b2_runner.py](../tools/whp/whp_b2_runner.py) 与 [probe-whp-b2.ps1](../tools/probe-whp-b2.ps1)。
- **构建与打包命令：**
  - **[WSL]** `lunch aosp_whp_x86_64-cp4a-userdebug && GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2 m -j4 WsaDexProbe WsaNativeProbe WsaWebViewProbe WsaBridge droid` → 退出码 0（全量增量 25,076 + 1,129 steps，`check_vintf_compatible`、`sepolicy_dev_type_test`、`system_filelist_diff` 全 PASS）。
  - **[WSL]** `OUTPUT_DIRECTORY=/mnt/c/Users/redal/AppData/Local/WsaWhp/images/b2 WSA_PACKAGE_OVERWRITE=1 bash tools/package-whp-aosp.sh` → 退出码 0（`initrd.img` bootconfig=2000B）。
- **实际验收命令与结果：**
  - **[Windows 普通用户 Medium Integrity，零 ADB]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-b2.ps1` → 退出码 0，`result=PASS`：
    - 令牌校验：`Medium Integrity (S-1-16-8192, Administrators=deny-only)`；8/8 产物 `SHA256SUMS` 校验通过，使用稀疏工作副本保持黄金镜像只读不可变。
    - 冷启动：`sys.boot_completed=1` 用时 **19.8 s**；`getenforce=Enforcing`；`ro.product.name=aosp_whp_x86_64`、`ro.hardware=wsa_whp`、`ro.vendor.wsa.platform=whp`。
    - 自动网络：`eth0` 自动 DHCP 获取 `10.0.2.4/24`（`ConnectivityService` `Active default network: 100 ETHERNET CONNECTED`，路由 `0.0.0.0/0 -> 10.0.2.2`）；`WsaDexProbe` 访问 LAN `http://192.168.50.1/` 返回 `network-ok code=200` 且 `featureAudit=PASS`。
    - 硬件 GPU 与零 SwiftShader：SurfaceFlinger 报告 `GLES: Google Inc. (Intel), ANGLE (Intel, Vulkan 1.4.356 (Virtio-GPU GFXStream (Intel(R) Arc(TM) 140V GPU (16GB)) (0x000064A0)), ...), OpenGL ES 3.2`，映射仅含 `/apex/com.google.cf.vulkan/lib64/hw/vulkan.ranchu.so`、`libEGL_angle.so`、`minigbm`，零 SwiftShader / `vulkan.pastel`。
    - 三类 APK：`WsaDexProbe`（`run=1`、`featureAudit=PASS`、`network-ok code=200`）；`WsaNativeProbe` 连续 **3/3 次冷启动全部 PASS**（`native-ok abi=x86_64`、`vulkan-ok device=Virtio-GPU GFXStream (Intel(R) Arc(TM) 140V GPU (16GB)) vendor=0x8086 type=3 ahardwarebuffer=allocated format=37 memory-type=0 gpu-submit=success stage=wait`、`egl-ok renderer=ANGLE (Intel, Vulkan 1.4.356 ...)`，零 SwiftShader）；`WsaWebViewProbe`（`webview-ok`）。
    - 关机与暖重启持久化：首次干净关机 `shutdown1_rc=0`；复用同一 `os.img` + `userdata.img` 暖启动用时 **11.9 s**，`getenforce=Enforcing`，`WsaDexProbe` 计数从 `run=1` 递增至 **`run=2`** 且 `network-ok code=200`，二次干净关机 `shutdown2_rc=0`。两次启动内核日志 `avc: denied` 均为 **0**。
- **证据：** `%LOCALAPPDATA%\WsaWhp\images\b2\{manifest.txt,SHA256SUMS}`、`%LOCALAPPDATA%\WsaWhp\logs\b2\b2-summary.txt`、`boot1\{surfaceflinger_gpu.txt,dex_ui1.txt,native_ui.xml,native_maps.txt,webview_ui.xml,kernel_hvc0.log}`、`boot2\{dex_ui2.txt,kernel_hvc0.log}`。

### A3（WHP） — 2026-12-29 — 通过

- **环境与源码：** WSL 2 Ubuntu 26.04（只读导出 `~/aosp/src`，`android-17.0.0_r2` manifest `b8f54f6e...`）+ Windows 11 x64 原生编译（Rust `1.88.0`、LLVM `clang-cl 23.1.7`、VS 18 Community `18.10.3` / MSVC `14.51.36231`、Vulkan SDK `1.4.370.0`、`protoc` 21.12 SHA-256 `6edb2a02f51f65b3e2e8086a643aac5254b11d71d7d9f55387b475af696c76e5`）。
- **固化脚本与补丁：**
  - [export-whp-host-sources.sh](../tools/whp/export-whp-host-sources.sh)：校验并 `git archive` 只读导出 `external/crosvm` (`bf4364a7e23ef770fa980db2ba75d2fbb813414d`)、`external/minijail` (`df6974cef5359787156993cfd9530fae604f0cc4`)、`hardware/google/gfxstream` (`84e9068946c804d3424dd0ddb4e1e211f7c19183`) 至 `%LOCALAPPDATA%\WsaWhp\src`。
  - [wsa_zerocopy_sink.h](../tools/whp/gfxstream/wsa_zerocopy_sink.h) / [wsa_zerocopy_sink.cpp](../tools/whp/gfxstream/wsa_zerocopy_sink.cpp)：升级为多 scanout 零拷贝槽位管理器（按 `scanoutId` 独立维护 3-slot 共享 `D3D11_TEXTURE` + 双向 `D3D12_FENCE` 时间线信号量、`slotCount=0` 静默抑制零显存分配、动态 resize 重附着、`gfxstream_wsa_{bind_resource_scanout,unbind_resource,remove_scanout}` C 导出回收显存）。
  - [apply-whp-host-patches.py](../tools/whp/apply-whp-host-patches.py)：幂等应用 `gfxstream` 补丁（`clang-cl` 警告兼容、Win32 时间线信号量扩展、`DisplayVk::post` 挂钩）与 `crosvm` 补丁（Windows `device_virtio_net` 空 worker 修复、`create_multi_instance_server_pipe`、host→guest `AF_VSOCK` Named Pipe 桥与主机关闭管道发 `OP_SHUTDOWN` 修复、每 scanout 独立 EDID `serial_id`、`virtio_gpu.rs` 资源-scanout 路由与 `WSA_DISPLAY_CTRL_PIPE` JSON-lines 动态增/改/删显示控制）。
  - [build-whp-runtime.ps1](../tools/whp/build-whp-runtime.ps1) 与 [run-as-medium.py](../tools/whp/run-as-medium.py)：构建并暂存全部运行库至 `%LOCALAPPDATA%\WsaWhp\runtime\`。
- **实际命令与结果：**
  - **[WSL]** `bash /mnt/c/Users/redal/source/repos/wsa/tools/whp/export-whp-host-sources.sh` → 退出码 0（26 s）。
  - **[Windows]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\whp\build-whp-runtime.ps1` → 退出码 0，生成全部运行库及校验清单：
    - `crosvm.exe` (9,217,024 B): `1d8e8300d6496093749a83ad248ec0c480d20d3ef521e73f786d7ffdaec39dc3`
    - `gfxstream_backend.dll` (5,814,784 B): `312cdd90c29726d6ccabdd5731dcb5742b66c203cbf751a6dbacd2d55d70359c`
    - `libslirp-0.dll` (3,579,230 B): `af8f2ed82fa4d3bd96d5c4aa5ea6aaa16fea5aa0a62ae86f40d912e81c29c91a`
    - `r8Brain.dll` (213,504 B): `8b9ed42350d36cbaf8f072e147004b4460f0dd4eecc9659d00388e3dba72f2bc`
    - `ucrtbased.dll` / `vcruntime140d.dll` 同步暂存并写入 `SHA256SUMS.txt`。
  - **[WSL]** `bash /mnt/c/Users/redal/source/repos/wsa/tools/verify-aosp-tree.sh` → **全部 8 项 PASS**（`AOSP tree is reproducible from this repository.`），未修改 `~/aosp/src`。
- **证据：** `%LOCALAPPDATA%\WsaWhp\src\SOURCE_MANIFEST.txt`、`%LOCALAPPDATA%\WsaWhp\runtime\SHA256SUMS.txt`、`%LOCALAPPDATA%\WsaWhp\runtime\BUILD_INFO.txt`。

### B1（WHP） — 2026-12-29 — 通过

- **环境：** Windows 11 x64，经 [run-as-medium.py](../tools/whp/run-as-medium.py) 降权为 **Medium Integrity 非管理员令牌**（`integrity_rid=0x2000 (Medium)`，`S-1-16-8192`，`BUILTIN\Administrators` 为 deny-only）；运行时采用 A3 构建的 `%LOCALAPPDATA%\WsaWhp\runtime\crosvm.exe`。
- **构建与执行命令：**
  - **[WSL]** `bash tools/build-whp-b1-artifacts.sh /mnt/c/Users/redal/AppData/Local/WsaWhp/b1-artifacts`：使用官方 AOSP 17 GKI `6.18.32-android17-5` 内核与从 `vendor_boot.img` 提取的 5 个 VirtIO 模块（`virtio_pci_legacy_dev.ko`、`virtio_pci_modern_dev.ko`、`virtio_pci.ko`、`virtio_console.ko`、`virtio_blk.ko`），静态编译 [whp-b1-init.c](../tools/whp-b1-init.c) 为 PID 1 打包成 `initramfs.gz`（注：Android GKI 未启用 `CONFIG_DEVTMPFS`，PID 1 直接由 `/sys/class/.../dev` 执行 `mknod` 创建 `/dev/kmsg` 与 `/dev/hvc0`）。
  - **[Windows 普通用户 Medium Integrity]** `powershell -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-b1.ps1`：以 `crosvm.exe run-mp --hypervisor whpx` 挂载两块独立 16 MiB 稀疏原始磁盘直接引导内核与 initramfs。
- **实际结果：** `result=PASS`（总耗时 `4.81 s`，`crosvm_exit_code=0`）：
  - `b1-serial.log` 明确记录 `Linux version 6.18.32-android17-5-g7db742ad9d16-ab16041044`、`Run /init as init process`、`printk: legacy console [hvc0] enabled`；
  - `b1-hvc0.log` 明确记录 `WSA_B1_PHASE=EARLY_USERSPACE pid=1`、`WSA_B1_VIRTIO=PASS count=9`、`WSA_B1_CONSOLE=PASS device=/dev/hvc0`、`WSA_B1_DISKS=PASS system=vda data=vdb`、`WSA_B1_RESULT=PASS reason=whp_direct_kernel_virtio_two_disks_early_userspace`，随后 ACPI S5 干净关机；临时磁盘已自动清理。
- **证据：** `%LOCALAPPDATA%\WsaWhp\b1-artifacts\{SHA256SUMS,manifest.txt}`、`%LOCALAPPDATA%\WsaWhp\logs\b1\{b1-summary.txt,b1-serial.log,b1-hvc0.log}`。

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
- **未验证：** 在一台全新机器上从头到尾执行全部步骤；在空 `out/` 上直接构建 Hyper-V 产品。用户级工具版本没有锁定，已验证的版本记录在复现手册第 11 节。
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

### C2 — 2026-12-26 — 通过

目标：在一个 WinUI 3 `HWND` 中显示非默认 Android `displayId` 的应用画面，并验证宿主鼠标/键盘只作用于该窗口；关闭时回收 task、虚拟显示器、编码器和两端流。实现和取舍见 [架构](architecture.md)、[宿主桥协议](protocol.md) 及 [C2 宿主工具](../host/src/wsa-c2-window/README.md)。

- **最终实现：**
  - 协议先从 v1.0 增至 v1.1，再由当前单窗宿主协商 v1.2。`OpenApp` 增加 `width`、`height`、`densityDpi`、可选 `fps`；`SetFocus`、`Input` 与动态 `UpdateGeometry` 生效；C1 不带几何的 `OpenApp` 保持默认显示器行为。
  - `WsaBridge` 使用 `DisplayManager.createVirtualDisplay` 创建私有、可信、独立焦点显示器。显示器的 Surface 是 `MediaCodec` H.264 编码器输入；Activity 通过 `ActivityOptions.setLaunchDisplayId(displayId)` 启动，不能退回 display 0。
  - 视频与控制分开：控制继续走 `0x5753`，C2 Annex-B H.264 走 `0x5754`，`StreamHello` 校验活动 `sessionId/windowId`。帧头携带来宾单调时钟、Codec flags 和几何版本；断线重连会重发 codec config/keyframe。
  - 鼠标事件带 `displayId` 和目标应用 UID；键盘也带相同路由约束，只有 `focused=true` 的窗口接受输入。
  - Windows 宿主是解包、自包含的 x64 **WinUI 3 Window + C++/WinRT + `SwapChainPanel` + D3D11/DXGI**。Media Foundation 选择能启用 `AVDecVideoAcceleration_H264` 的 H.264 MFT，解码输出为 D3D11 NV12 纹理，再经 D3D 视频处理器呈现；没有 `Image`、`SoftwareBitmap` 或软件解码 fallback。当前单窗 `AppWindow` 按请求初始化，并允许原生边框 resize/maximize/restore；每次最终客户区都发送 v1.2 `UpdateGeometry`，替换 guest display/encoder/video/MFT 代际而不是缩放旧帧。
  - C2 的同步输入队列追补：连续 pointer drag `move` 只保留队尾最新坐标，`down`、`up`、`cancel`、键盘和焦点不合并；只有明确带 `coalesced=true` 的 move 等待 `WAIT_FOR_RESULT`，点击/释放仍等待 `WAIT_FOR_FINISHED`，C3 不设置该字段。跟进 run 的 click/text/close、frame-rate 与 drop-rate 均通过；软件 encoder 冷启动仍会让 benchmark P95 波动，最新一次 `175.417 ms` 未通过固定 150 ms 门槛，因此不覆盖原有完整 C2 性能 PASS。C3 复跑在高分辨率代际也仍可能遇到既有软件 Codec2 首帧偶发失败，后续 GPU-P/E2 才会从根源移除编码代际。
  - **原生 resize 跟进验证：** 最终布局先按当前桌面可用空间启动，再用真实 HWND resize/maximize/restore 验证 `720x1280 -> 896x704 -> 2560x1360 -> 896x704`；小工作区运行额外验证 `720x880 -> 656x512 -> 1440x816 -> 656x512 -> 896x704`。每代获得新 `StreamHello`/首帧，guest `displayId` 全程保持 2。最终 off-thread 等待期间第二次 HWND move 约 `4.1 ms` 返回且进程始终 `Responding=True`。证据为 `C:\ProgramData\WsaHyperV\Demo\winui-nonblocking-resize.stdout.log`、`native-resize-final.png` 以及 `winui-layout-final.stdout.log`。
  - **高 DPI 无黑边跟进通过（2026-12-27）：** 目标窗口先前的 guest `640x704` 只占物理 client `1288x1408` 的左上 1/2，根因是 DPI-unaware 虚拟化。进程启动改为 Per-Monitor V2，guest/source 与物理 backbuffer 分离，D3D video processor 显式填满 source/destination/output rect；raw HWND 每秒兜底并去重 geometry 请求，C2 旧视频 Stop/join 与 90 秒首帧等待移到 control thread。当前软件 AVC 已实测拒绝 2720x1440 和 2800x1488，但 `2560x1360` 通过，因此 guest 最终按比例限制为单边 2560、总像素不超过 4,194,304，宿主仍使用全部物理 HWND。干净重启 `WsaHyperVDemo` 后验证 `720x1280 v1 -> 1344x1056/1346x1059 v2 -> 2560x1360/3840x2054 maximize v3 -> 1344x1056/1346x1059 restore v4`，`displayId=2`、MFT 输出与 StreamHello 每代同步，MoveWindow 9.11 ms、各阶段 `Responding=True`。四张稳定 backbuffer PNG 的左右/上下 32px 暗像素均为 0%，连续暗边为 0px。证据为 `C:\ProgramData\WsaHyperV\Demo\pmv2-final5.log`、`pmv2-final5.stderr.log` 与 `pmv2-final5-{initial,resized,maximized,restored}.png`。
  - **可见合成裁切修复通过（2026-12-27）：** 用户看到的输入框右端截断不是 Android test app 的布局错误。该 app 的 `EditText` 为 `MATCH_PARENT`，左右 16 dp padding；下半部空白才是 probe 只摆三项控件的设计。真实宿主问题是 XAML `SwapChainPanel` 在 144 DPI 的 `CompositionScale=1.5` 下把已经以物理像素创建的 backbuffer 再缩放一次，导致内容右移/截右。`D3DRenderer` 现在为 DXGI composition swapchain 设置 inverse `1 / CompositionScale` matrix。`856x1280` resize、`3840x2054` maximize、`856x1280` restore 的 `PrintWindow` 客户区与 pre-`Present` backbuffer 同尺寸、最佳像素位移均为 `(0,0)`（平均差仅 0.013-0.026 灰度），输入框保留两侧 padding，边缘暗像素 0%。最终 Demo 又在 192 DPI/`CompositionScale=2.0` 直接打开 `864x1280`，最佳位移仍为 `(0,0)`、平均差 0.026，证明不是仅修 150% 特例。证据为 `C:\ProgramData\WsaHyperV\Demo\xaml-transform.log`、`xaml-transform-*.png`、`pmv2-demo-final-{frame,client}.png`。
  - **同源码 full 回归通过（2026-12-27）：** 从重新打包且哈希验证的 AOSP VHDX 冷启动 C2，`host_exit=0`、`720x1280`、30.900 fps、benchmark 丢帧率 0%、P95 93.827 ms；pointer/text/close、ADB `0/0`、SELinux `Enforcing`、AVC 0 全部 PASS。C3 为 `30.000/30.600 fps`、P95 `26.370/25.015 ms`、双窗 drop 0%、`host_exit=0`、几何/输入/关闭隔离 PASS。C1 仍为 `26/26 PASS`、ADB `0/0`、AVC 0。C2/C3 均改为 UI-thread `Application::Exit()`，CDB 确认已消除 `ExitProcess` 的 WinUI DLL-unload/AppWindow 析构崩溃。验证脚本随后删除 C1/C2/C3 VM；已额外删除六个已启动、哈希失效的 VHDX，只保留 summary/log/PNG 证据。最终 `WsaHyperVDemo` VM 与 native resize host 已重新启动并保持 `Responding=True`，日志为 `C:\ProgramData\WsaHyperV\Demo\pmv2-demo-final.log`。验收证据分别为 `C2\c2-summary.txt`、`C3\c3-summary.txt`、`C1\c1-summary.txt`。
  - **composition 修复 full 回归（2026-12-27）：** inverse DPI transform、C3 90 秒首帧/180 秒 geometry 等待、真实 pressed pointer 状态和“最后 HWND 留到 UI finalize”在新镜像上重新验证。C2 `host_exit=0`、30.400 fps、0% 丢帧、P95 27.312 ms，pointer/text/close 和 ADB `0/0` PASS。C3 `host_exit=0`、29.800/29.700 fps、0% 丢帧、P95 30.034/21.426 ms，双窗 geometry/input/close、SELinux `Enforcing`、AVC 0、observer display/task 回收均 PASS。最终证据为 `C:\ProgramData\WsaHyperV\C2\c2-summary.txt` 与 `C3\c3-summary.txt`。Demo 直接以 16 对齐的 `864x1280` 打开，避开重复触发 guest 软件 AVC 代际，`C:\ProgramData\WsaHyperV\Demo\pmv2-demo-final.log` 记录 guest/physical 均为 `864x1280`。
  - **动态 DPI/monitor 修复通过（2026-12-27）：** `SwapChainPanel.CompositionScaleChanged` 立即重设同一 DXGI swapchain 的 inverse matrix；guest density 固定初始值，不再把 Windows host DPI 二次写入 Android；resize 后直接原子替换 virtual-display Surface，不先 `setSurface(null)`；静态 app 在首帧后只要求 stream/decoder 保持 live，连续帧要求仍只用于 10 秒性能用例。确定性 `--composition-scale-test` 的 `1.0/1.5/2.0` 三个矩阵和恢复真实 scale 均 PASS；真实 192-DPI HWND `864x1280 -> 848x1280 -> 864x1280` 通过 geometry 代际 1..3、每代新首帧、density 恒为 320、displayId=3/task 身份不变、simulate/restore 与最终 Calendar 截图。随后同源码 C2 冷运行 `30.0 fps`、0 drop、P95 `96.612 ms`，pointer/text/close/screenshot、`host_exit=0` 均 PASS；C3 最终冷运行为 `21.0/21.1 fps`、0/0 drop、P95 `126.499/105.425 ms`，ADB `0/0`、几何/输入/关闭/SELinux/AVC 均 PASS；C1 仍为 `26/26 PASS`。证据为 `C:\ProgramData\WsaHyperV\Demo\calendar-final.{log,png}`、`c2-final-crossdpi.log`、`C:\ProgramData\WsaHyperV\C3\c3-summary.txt` 与 `C:\ProgramData\WsaHyperV\C1\c1-summary.txt`。
  - **物理拓扑限制与结论：** 测试过程中系统自动回到单 monitor，故本轮通过的是可重复的 1.0/1.5/2.0 composition-scale 矩阵、真实 HWND/DPI resize、拓扑变化时的窗口响应性和静态应用生命周期；没有把它伪装成真实跨两块不同 DPI monitor 拖动。后者仍标为“未验证”，宿主显示器旋转也保持未验证。
- **最终冷启动验收（真实 Hyper-V Gen 2，2026-12-26）：**
  - **[WSL]** `m WsaBridge selinux_policy`、`m WsaDexProbe`、完整 `m -j4` 通过；**[Windows]** MSVC v145 / Windows SDK 10.0.28000 / Windows App SDK 1.8.260209005 的 WinUI 3 Release x64 构建通过，0 warning。
  - **[Windows 管理员]** `wsl --shutdown` 后运行 `tools\probe-hyperv-c2.ps1 -HostWindowPath host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe -BootTimeoutSeconds 1800 -ObserveWithAdb -Cleanup`。
  - 新 VM 使用 4 vCPU、4 GiB、Gen 2、Secure Boot Off。Socket 阶段开始前与结束后的 ADB 进程均为 0（`0/0`）；控制、画面和输入没有使用 ADB。
  - `OpenApp` 返回 task 9、`displayId=2`、窗口 `720x1280 @ 320 dpi`。`WsaDexProbe` 日志确认 display 2；最终热稳态 10 秒呈现 30.9 fps、丢帧 0、host-clock 校正后的 P95 27.194 ms，`hardware_decode=true`。
  - Windows 通过协议发送 pointer down/up 到探针 EditText，探针记录 `C2_POINTER_OK`；随后发送带 Shift 的 `C2_OK`，记录 `C2_TEXT=C2_OK`。只读 ADB 观察确认两条日志。
  - `CloseWindow` 后 `taskRemoved=true`；ADB 观察确认 `wsa-window-1` 虚拟显示器数 0、探针 task 数 0、Bridge AVC 拒绝数 0。截图 `C:\ProgramData\WsaHyperV\C2\c2-frame.png` 显示独立应用画面，大小 83,010 字节。
  - Socket 阶段之后只读观察：APK 安装者为 `org.wsa.bridge`，进程域为 `u:r:wsa_bridge_app`，`getenforce=Enforcing`。
- **回归：**
  - 原生 resize 协议跟进后的同源码 C1 冷启动仍为 `26/26 PASS`、ADB `0/0`、SELinux `Enforcing`、AVC 0；旧 5 参数 .NET `UpdateGeometry` 保留，新 6 参数 overload 通过反射核对。
  - C1 的 `wsa-hostctl c1-acceptance` 以 `26/26 PASS` 运行在最终镜像上；`server=org.wsa.bridge/0.2.0`，默认 `displayId=0`，ADB 仍为 `0/0`，AVC 0。
  - B2 脚本在最终镜像上 `result=PASS`：Gen 2、Secure Boot Off、网络、DEX、JNI `x86_64`、WebView 和重启前后 DEX 计数 `1 -> 2` 均通过。
- **试错与经验：**
  1. **宿主栈溢出。** 安装线程在栈上分配 1 MiB APK chunk，触发 `0xc00000fd`；改为堆 `vector`。
  2. **旧 APK 字节。** Soong glob 变化时，一次构建修改源于进行中的分析之后，保留旧 mtime 的 staged 文件让 Ninja 使用旧 `WsaBridge.dex`。`stage-aosp-overlays.sh` 改用 checksum + `--no-times`，并增加只用于复苏旧缓存的 `WSA_OVERLAY_FORCE_MTIME=1`；最终确认 APK 中已没有 `prepend-sps-pps-to-idr-frames`。
  3. **MediaCodec SELinux。** 先允许标准 platform app 的 `mediaserver_service` 查找，随后根据 AVC 精确增加 `mediametrics_service`；最终 AVC 0，没有把 bridge 加入 `platform_app_all`。
  4. **MFT 生命周期。** 尝试过 `VT_BOOL`、直接 `IMFAttributes` QueryInterface、BeginStreaming 前于 SetInputType、同步 `ProcessOutput` 和自行分配输出纹理；分别被 SDK 类型要求、`E_NOINTERFACE`、`msmpeg2vdec` 崩溃或阻塞反证。最终只接受返回 `UINT32=1` 的 `AVDecVideoAcceleration_H264`，经 `GetAttributes` 读取只读 D3D-aware，类型配置后开始流，格式变化时重新取得并设置输出类型，且当 MFT 声明 `PROVIDES_SAMPLES` 时不传自有 sample。
  5. **Hyper-V Socket 无帧超时。** Windows `SO_RCVTIMEO` 在 AF_HYPERV 无帧时返回 `WSAECONNABORTED (10053)`，不可当作 TCP 的空闲超时。视频线程改为阻塞 `recv`；关闭时先显式关闭 socket，再 join。
  6. **进程退出死锁。** `ExitProcess` 发生时若 MFT/DXGI 对象仍存活，会留下终止中线程并耗尽 CPU。关闭现在先 flush MFT、清队列、关闭视频 socket、join，再在 UI apartment reset `VideoPipeline`，最后退出。
  7. **输入与测量。** `RunningTaskInfo.isVisible` 不等于窗口已可命中，先等首帧并再等 3 秒；探针应用的 ActionBar 使按钮/文本区域坐标为 `(360, 208)`。冷启动软件编码器启动约 10 秒；性能测量必须在首帧后重置延迟与队列，10 秒前后的输入结束后再开始热稳态采样。
  8. **队列与编码。** 4/8 帧队列分别暴露 I-frame burst 的丢帧，16 帧只加清除 warm-up 后的采样可达 0 丢帧；最终把 guest 编码调为约 1 Mbps、5 秒 GOP，在 4-vCPU VM 上同时达到 30.9 fps、0 丢帧和 P95 27.194 ms。Reconnect/窗口创建仍显式请求 sync frame。
  9. **DPI 不是一个坐标系。** Win32/PrintWindow 是物理像素，WinUI visual 仍带 `CompositionScale`，Android display density 又是独立约束。只比较 backbuffer 或只修 `SetWindowPos` 都会漏掉黑边/裁切；必须同时记录 logical client、physical HWND、source/guest、`CompositionScale` matrix 与截图位移。
  10. **不要从宿主 DPI 推导 guest density。** Android density 决定应用布局，Windows DPI 只决定宿主像素合成。跨 DPI 时重写 density 会无意改变 `320 -> 427` 布局并触发重建；现在 geometry 只改变尺寸，density 保持窗口初始值。
  11. **Surface 切换必须覆盖静态应用。** resize 时先 `setSurface(null)` 会让 old display 短暂无输出；静态 Calendar 只产首帧，不能靠持续动画判断存活。准备新 encoder 后直接原子替换 Surface；首帧后的健康条件只检查 stream/decoder live，10 秒动画 benchmark 才要求持续帧率。
  12. **性能波动与功能失败分开取证。** guest 软件 AVC 的 cold-start、I-frame burst 和 host 负载会让 P95 波动；最终结果只在 10 秒连续热稳态达到固定阈值时记为性能 PASS。不能因一次慢帧把 geometry/input/display 合并判失败，也不能用功能 PASS 覆盖性能门槛。
- **证据：**
  - Windows `C:\ProgramData\WsaHyperV\C2\`：`c2-summary.txt`、`c2-host.log`、`c2-adb-observation.log`、`c2-frame.png`、`probe-run-final-pass.log`；C1 与 B2 回归为 `c1-summary.txt`/`c1-regression.log` 和 `b2-summary.txt`/`b2-regression.log`。
  - WSL `~/aosp/logs/c2-bridge-module-*.log`、`c2-build-*.log`、`c2-package-*.log`、`c2-probe-module-*.log`。
  - 启动过的 C2 VHDX 和验证机已删除；`WsaHyperVB1`、`WsaHyperVB2` 和 `C:\ProgramData\WsaHyperV\B2` 未改动。
- **已知限制：**
  - 当前 C2 单窗口已支持 resize/maximize/restore 和 DPI 跟随；全屏、旋转硬件以及多窗口隔离仍属于 C3。
  - 来宾仍用软件 H.264 编码；Windows 端是硬件解码。C2 性能目标在 4-vCPU 验收 VM 上通过，不代表任意 2-vCPU 配置。
  - 未验证：仅 Hyper-V Administrators 非完整管理员令牌、画面/控制连接中来宾重启、DRM/受保护 Surface。C2 未实现音频、剪贴板和文件共享。
- **下一步：** C3。第二个窗口/虚拟显示器、真实 resize/DPI/focus 生命周期，以及双窗口输入隔离。

### C3 — 2026-12-26 — 通过

- **环境与构建：** **[WSL]** 在 `~/aosp/src` 暂存全部 overlay、应用 AOSP 运行时补丁并通过 `tools/verify-aosp-tree.sh`；`m WsaBridge WsaDexProbe -j4` 与完整 `m -j4` 均退出 0。随后用 `package-hyperv-aosp.sh` 生成 `C:\ProgramData\WsaHyperV\C3` 的两块 VHDX，GPT 分区、内核/GRUB/initramfs、ADB 和三个探针 APK 的清单校验均通过。**[Windows]** Release x64 WinUI 宿主由验收脚本重新构建。
- **验收命令：** **[Windows 管理员]** `wsl --shutdown` 后运行 `tools\probe-hyperv-c3.ps1 -ObserveWithAdb -Cleanup`。临时 VM 为 `WsaHyperVC3`、Gen 2、6 vCPU、Secure Boot Off；控制、视频和输入阶段 ADB 为 `0/0`。
- **双窗口与生命周期：** 宿主建立两个真实 HWND；guest 返回独立 `displayId=2/3`。`C3_ONE`、`C3_TWO`、`C3_RESIZED`、`C3_LOCKED`、`C3_SURVIVOR` 只出现在预期窗口；响应式 geometry 从 `896x704` 到最大化 `2560x1360`、全屏 `2560x1440`，恢复到 `896x704` 并最终切换到 `592x896`；锁竖屏 activity 实际宽度 `391`、外部 display `896x592`，保持 portrait。两路 hardware MFT、截图、最小化/恢复和关闭隔离均通过。
- **代际切换：** resize 保留 task/display。来宾先准备请求尺寸的新 `MediaCodec`，再以很短的临界区替换 virtual display Surface 与几何，最后关闭旧连接并释放旧编码器；`geometryVersion=1..6` 与锁定窗口的版本 `1..2` 均被 StreamHello/输入校验。这样避免在下一代编码器准备期间长期让 virtual display 无 Surface。
- **性能：** 最终热稳态 10 秒两窗分别为 `29.100 fps / 0 drops / P95 19.524 ms` 和 `29.600 fps / 0 drops / P95 45.477 ms`，超过每路 20 fps、丢帧率 5%、P95 150 ms 门槛。
- **高 DPI/可见层/优雅退出最终冷启动（2026-12-27）：** 最终 PMv2 + 2560 guest-fit + 动态 inverse CompositionScale + atomic Surface swap + WinUI UI-thread exit 源码重新打包冷启动后，`host_exit=0`，双窗 `21.000/21.100 fps`、0/0 drop、P95 `126.499/105.425 ms`，ADB `0/0`；geometry version `6/2`、输入、关闭隔离、observer AVC/SELinux 均通过。C3 acceptance 首帧等待 90 秒、geometry transition 等待 180 秒；pointer cancel/release 受真实 pressed 状态约束，最后一个 HWND 保留到 UI finalize。最终摘要为 `C:\ProgramData\WsaHyperV\C3\c3-summary.txt`。
- **清理与安全观察：** 两个 `wsa-window-*` display 与两个 probe task 在关闭后均为 0；Bridge installer 为 `org.wsa.bridge`、SELinux 域 `u:r:wsa_bridge_app`、`getenforce=Enforcing`、AVC 拒绝为 0。临时 VM 已删除。
- **同源码回归：** B2 `result=PASS`（网络、DEX、JNI `x86_64`、WebView、重启数据 `1 -> 2`）；C1 最终冷启动 `26/26 PASS`、协议 1.2、ADB `0/0`；C2 最终跨 DPI 源码 cold run 为 `30.000 fps`、0% 丢帧、P95 `96.612 ms`，hardware decode、输入/关闭/截图均通过。
- **证据：** C3 的 `C:\ProgramData\WsaHyperV\C3\c3-summary.txt`、`c3-host.log`、`c3-adb-observation.log`、`c3-window1.png`、`c3-window2.png`；同源码回归的 `C:\ProgramData\WsaHyperV\FinalRegression\c1-summary.txt`、`c2-summary.txt`、`b2-summary.txt` 及对应 host/observer 日志。WSL 构建日志为 `~/aosp/logs/c3-atomic-swap-module.log` 与 `c3-atomic-swap-build.log`。
- **未验证：** 验收机最终只有一块宿主显示器，因此真实跨两块不同 DPI monitor 的拖动仍为“未验证”；没有为宿主显示器旋转建立额外硬件结论。当前已通过的 1.0/1.5/2.0 composition-scale 确定性测试不能代替该硬件用例。
- **下一步：** D1，切换 `user` 镜像并收敛预装能力、开发调试入口和系统镜像替换后的数据保留。

### D1 — 2026-12-28 — 通过

- **环境与构建：** **[WSL]** Ubuntu 26.04、`~/aosp/src`、`aosp_hyperv_x86_64-cp4a-user`；运行 `stage-aosp-overlays.sh`、幂等 `apply-aosp-runtime-patches.sh`、release key 准备、`GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2 m -j8` 和三个 probe APK 的目标构建。最终完整构建退出 0（`~/aosp/logs/d1-final-release-build.log`，06:09），release audit 全部 PASS（`d1-final-release-audit.log`），raw build 为 `dev-keys`、`user`、`debuggable=0`；`verify-aosp-tree.sh` 从 pristine HEAD 逐字节重建全部 162 个修改文件并通过。
- **运行时依赖修复：** 去掉 adbd APEX 后，Framework/ART 仍有三组必要依赖。补丁只为 WSA Android 目标提供 ART 内的 `libadbconnection_client.so`、system 内的 ADB pairing auth/connection/server 共享库（不含 `adbd`），并在 `services.jar` R8 shrink 中保留两个仍由 JNI 无条件注册的 GNSS Java class；Cuttlefish/default 继续使用原模块，未重新开放 ADB 或 location HAL。
- **宿主修复：** `user` 静态 probe 只发送首帧时，AF_HYPERV 的阻塞 receive 必须靠关闭 socket 唤醒；`HyperVStream` 以 atomic exchange/close 取消接收。不能把 `SO_RCVTIMEO` 当 TCP 使用，否则空闲流约 5 秒后会被 `WSAECONNABORTED`。DEX marker 改为 user-only 的可见 pointer target 背景色，amber/green/blue/purple 不依赖 ADB 或 OCR。
- **真实 D1 验收：** **[Windows 管理员]** 从提升权限终端 `wsl --shutdown`，运行 `tools\probe-hyperv-d1.ps1 -WorkRoot C:\ProgramData\WsaHyperV\D1 -ReplacementWorkRoot C:\ProgramData\WsaHyperV\D1-Update -Cleanup`。临时 VM 为 Gen 2、4 vCPU、Secure Boot Off。guest TCP 5555 拒绝；Bridge Hello 报告 `buildType=user`、`buildTags=dev-keys`、`secure=true`、`debuggable=false`、`selinuxEnforced=true`、`adbTcpPort=-1`；DEX/JNI/WebView host acceptance 均通过，bridge AVC 0、host ADB 0。
- **系统更新持久化：** FBE metadata key 位于 system VHDX 的 `metadata` 分区，因此不能整文件覆盖。`Replace-WsaHyperVSystemPartitions` 更新 GPT 分区 1–9，保留分区 10 `metadata`、11 `misc`、12 `frp`，继续使用同一 data VHDX。第二次 boot 成功，DEX 计数从 `run=1` 变为 `run=2`，视觉 marker 从 AMBER 变 GREEN，`userdata_persistence=PASS`。
- **user 回归：** 同一输出分别打包 `D1-C1`、`D1-C3` 并只走 Socket。C1 `26/26 PASS`、ADB `0/0`；C3 为 `displayId=2/3`、geometry `592x896`/`896x592`、两窗 `31.0/30.8 fps`、0/0 drop、P95 `10.799/10.605 ms`、输入/resize/关闭隔离均 PASS。
- **证据：** `C:\ProgramData\WsaHyperV\D1\d1-summary.txt`、`d1-final-acceptance-r6.log`、初始/替换两份 COM1 日志、DEX AMBER/GREEN、Native BLUE、WebView PURPLE 截图；`D1-C1\c1-summary.txt`、`D1-C3\c3-summary.txt` 和两份 host 日志。干净发行包位于 `C:\ProgramData\WsaHyperV\D1-Release`，WSL 日志位于 `~/aosp/logs/d1-{final-release-build,final-release-audit,final-package,update-final-package,c1-package,c3-package,release-package}.log`。
- **下一步：** E1。GPU-P 仍需独立验证宿主 adapter、Android allocation/Gralloc/HWC/EGL/Vulkan 和 SurfaceFlinger 真正走宿主 GPU；不能用当前 H.264/D3D11 路径代替。

### E1 — 2026-12-28 — 未验证（AHardwareBuffer/Gralloc ABI 阻塞）

- **已通过的底层：** **[WSL]** 锁定 WSL `dxgkrnl` commit、`libdxg`/DirectX-Headers/Intel CAB/ODM SHA-256，完整 E1 package target build 与 `verify-aosp-tree.sh` 通过；kernel 同时包含 `dxgk_open` 与 `hv_pci_probe`。**[Windows]** `probe-hyperv-e1.ps1` 创建 4-vCPU Gen 2 VM，写入宿主 GPU 的 Min/Optimal/Max VRAM/encode/decode/compute budget、3 GiB low / 32 GiB high MMIO 与 guest-controlled cache。宿主事件确认 virtual PCI `1414:008E`，guest 枚举 `hv_pci` 与 PCI device。
- **已通过的用户态入口：** GPU-P build 排除 Cuttlefish Pastel APEX，loader 从 `vendor/lib64/hw/vulkan.nexus.so` 实际加载 Nexus。`/dev/dxg` open 成功，D3DKMT adapter/device/allocation ioctls 返回可用结果，ANGLE/SurfaceFlinger 不再在 `vkCreateInstance` 阶段失败，guest 到达 `WSA_HYPERV_ANDROID_BOOT_COMPLETED`，ADB 可连接。
- **阻塞点：** Cros/Minigbm 为 AHardwareBuffer 生成的 native handle fd 在 `D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE` (`0xc0284741`) 被 `dxgkrnl` 当作 DXG resource fd；kernel 报 `invalid fd`/EINVAL。Nexus 随后在 Launcher、Settings、SystemUI 和 system_server `RenderThread` 中 SIGSEGV（PC 位于 `vulkan.nexus.so`），ADB streamed install 收到 package Binder broken pipe。仅 private Vulkan image 能绕过 AHB，但不能代替 Gralloc/HWC/SurfaceFlinger 验收。
- **结论：** E1 保持 **未验证/阻塞**。当前可用的 Intel CAB 只有 Vulkan/IGC/GMM，没有将 Android Gralloc native handle 变成 DXG resource fd 的 Gralloc/mapper 或受支持的 DMA-BUF import ABI；不能删 Framework 服务、关闭 SELinux，也不能把 private Vulkan clear 或 H.264 路径伪装为 E1。
- **证据：** `C:\ProgramData\WsaHyperV\E1\serial.log`、`e1-acceptance-7-mmio.log`、`e1-acceptance-6-pci.log`；WSL 日志为 `~/aosp/logs/e1-{package-targets-build2,package-no-pastel,kernel-pci-script,verify-aosp-tree}.log`。失败 VM 已清理；E1 VHDX 已按冷启动验收要求重新打包，未把已启动镜像标成通过。
- **下一步：** 取得或实现具有明确 ABI 的 DXG-aware Gralloc/AHardwareBuffer mapper；只有该层把 guest AHB fd 映射为 dxg resource/sync 后，才重跑 `probe-hyperv-e1.ps1`。E2 仍被保留的 `D3DKMTShareObjectWithHost` process-handle 契约阻塞。（注：2026-12-29 经用户批准放弃 GPU-P 路线，转为下方 WHP + `crosvm` + `gfxstream` 跨进程零拷贝路线。）

### WHP 零拷贝 PoC 1–4 — 2026-12-29 — 通过

目标：在不改动仓库源码或 `~/aosp/src` 的前提下，于外部目录 `C:\wsa-whp-poc` 验证 Windows 11 x64 WHP（`crosvm --hypervisor whpx`）+ `gfxstream` + 跨进程零拷贝 WinUI 3 `SwapChainPanel` + 非管理员网络/控制通道 4 项核心风险，作为修订项目文档与重订 A–E1 计划的门控。

- **宿主与构建环境（Windows 11 x64 原生）：**
  - WHP 探针确认 `HypervisorPlatform=Enabled`、`WinHvPlatform.dll!WHvGetCapability(HypervisorPresent) hr=0x00000000, present=1`。
  - GPU：`Intel(R) Arc(TM) 140V GPU (16GB)`，驱动 `32.0.101.8991`，Vulkan `1.4.356`，支持 `VK_KHR_external_memory_win32`、`VK_KHR_external_semaphore_win32`、`VK_KHR_timeline_semaphore`。
  - 工具链：Rust `1.88.0`（`x86_64-pc-windows-msvc`）、LLVM `23.1.7`（`clang-cl`）、VS 18 Community（MSVC `14.51.36231`、CMake/Ninja）、Vulkan SDK `1.4.370.0`、`protoc 3.21.12`（SHA-256 `71852A30CF62975358EDFCBBFF93086E8857A079C8E4D6904881AA968D65C7F9`）。
  - 从 AOSP 17 锁定仓库 `git archive` 导出 `external/crosvm`（`bf4364a7e`）、`external/minijail` 与 `hardware/google/gfxstream`（`84e90689`），独立构建出 Windows 原生 `gfxstream_backend.dll`（5.78 MB）、`crosvm.exe`（9.2 MB，特性 `all-msvc64,whpx,gfxstream,gfxstream_display`）与 `libslirp-0.dll`（3.58 MB）。
  - 关键上游修复：1) 修复 Windows `crosvm` `devices/device_virtio_net/src/vhost_user/sys/windows.rs:165` 对 `[Option<...>; 3]` 仅判 `.is_some()` 导致空队列崩溃（`0xe0000097`），改为 `.and_then(|w| w.as_ref()).is_some()`；2) `gfxstream` 开启 Win32 外部时间线信号量扩展并新增环境变量门控的 `WsaZeroCopySink`（`display_vk.cpp` / `wsa_zerocopy_sink.{h,cpp}`）。
- **PoC-1（非管理员 WHP 启动 + SELinux Enforcing）— 通过：**
  - **[Windows 普通用户]** 通过 `run_as_medium.py`（`SaferComputeTokenFromLevel(SAFER_LEVELID_NORMALUSER)` + `TokenIntegrityLevel = S-1-16-8192`）将宿主管理器、`poc3-winui3.exe` 与 `crosvm.exe` 全部降至 **Medium Integrity**（`whoami /groups` 确认 `Mandatory Label\Medium Mandatory Level`、`BUILTIN\Administrators = Group used for deny only`）。
  - `crosvm.exe run-mp --hypervisor whpx` 直接引导 AOSP 17 GKI `6.18.32-android17-5` 内核 + 附带 `#BOOTCONFIG\n` 的 `initrd.img`（跳过 U-Boot），固定 VirtIO-blk PCI 地址（`00:01.0`/`00:02.0`）。
  - 首次冷启动 109.1 s、关机后暖启动 **12.5–16.1 s** 到达 `sys.boot_completed=1`（`BC=1`），`getenforce=Enforcing`，`sync; reboot -p` 干净关机（`rc=0`），加密 FBE `userdata`（AES-256-XTS/HCTR2 + `keymint.rust_nonsecure`）跨重启持久化通过。
- **PoC-2（真实宿主硬件 GPU 渲染，零 SwiftShader）— 通过：**
  - 宿主 `gfxstream_backend.dll`：`GuestVulkanOnly: enabled`、`useVulkanComposition: true`、`Graphics Adapter Intel(R) Arc(TM) 140V GPU (16GB)`、`Vulkan 1.4.370, 101.8991`。
  - 来宾 `dumpsys SurfaceFlinger`：`GLES: Google Inc. (Intel), ANGLE (Intel, Vulkan 1.4.356 (Virtio-GPU GFXStream (Intel(R) Arc(TM) 140V GPU (16GB)) (0x000064A0)), gfxstream (Intel Corporation)-26.2.99), OpenGL ES 3.2`，`ranchu HWC3`，60/75/120 Hz 均报 `HWC missed frame count: 0`。
  - `/proc/$(pidof surfaceflinger)/maps` 与 `/proc/$(pidof org.wsa.probe.nativeprobe)/maps` 均仅加载 `vulkan.ranchu.so`、`libEGL_angle.so`、`libGLESv2_angle.so`、`mapper.minigbm.so`、`libminigbm_gralloc.so`，**零 SwiftShader / llvmpipe / pastel**。
  - `WsaNativeProbe` 在硬件 GPU 上冷启动（551–660 ms）并实测渲染蓝色 `GLSurfaceView` 与 `egl-ok renderer=ANGLE (Intel, Vulkan 1.4.356 (Virtio-GPU GFXStream (Intel(R) Arc(TM) 140V GPU (16GB)) ...)) OpenGL ES 3.2`。
  - *发现待解问题*：`WsaNativeProbe` 若在同进程中早于 ANGLE 创建 `VkInstance`，`main_stdout.log` 显示 `VkDevice` 创建成功；若晚于 ANGLE 创建，则 `vkEnumerateDeviceExtensionProperties` 未返回 `VK_ANDROID_external_memory_android_hardware_buffer`（`supported=0`）。已列为 B2 必解项。
- **PoC-3（跨进程真零拷贝进入独立 WinUI 3 `SwapChainPanel`）— 通过：**
  - 微探针 `poc3_interop_probe.exe` 开启 `VK_LAYER_KHRONOS_validation` 零报错验证 Intel Arc 140V 原生支持 `VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT`（`B8G8R8A8_UNORM`）与 `VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT` 双向时间线信号量（像素校验 `EXACT_MATCH`）。
  - 独立 WinUI 3 进程 `poc3-winui3.exe`（Medium Integrity，不链接 `mfplat`/`mfcore`）为 `crosvm.exe` 进程通过 `DuplicateHandle` 交付 3 块共享 `ID3D11Texture2D` 与 2 个共享 `ID3D11Fence` 的私有未命名 NT Handle（`nt_handles=3+2`）；修复了邮箱跳帧导致的跨 GPU 时间线信号量死锁（跳帧时在等待 `vkDoneFence` 前单调递增释放 `d3dDoneFence`）。
  - 实测结果（`crosvm` 原生窗口 `hidden=true`，仅独立 WinUI 3 `SwapChainPanel` 呈现，实拍验证锁屏、Settings、壁纸与 `WsaNativeProbe` 清晰画面）：
    - **60 Hz**（`SurfaceFlinger 60.00 Hz`）：`received=128 presented=128`（0% 丢帧），`present_fps=60.09`，**P50 = 0.36 ms**，`non_black=777600/777600`。
    - **120 Hz**（`SurfaceFlinger 120.00 Hz`，Settings 持续滚动）：`received=1396 presented=1392`（99.71% 送达），**`present_fps=118.51`（98.8% of 120 Hz）**，**P50 = 0.33 ms / P95 = 0.46 ms**，`non_black=777315/777600`。
    - **零拷贝与无编解码审计**：所有运行均报 `mf_codec_loaded=false`、`zero_copy_nt_handle=true`、`cpu_pixel_copy_bytes=0`、`device_removed_hr=0x00000000`（零 TDR）。
    - *物理屏刷新率诚实披露*：外接 4K@120Hz 显示器（`DELL S3225QC`）测试时处于待机/未连接（`Status=Unknown`），Windows 活动回退模式仅支持至 `1280x1024@75Hz`；因此 60.02 Hz 与 75.03 Hz 验证了真实 DWM vblank 切换与锁相，120 Hz 验证了 Android 120.00 Hz VSync → `gfxstream` → 独立 WinUI 3 `SwapChainPanel` 的全链路 118.51 FPS 零拷贝吞吐（`Present(0,0)`）；物理 120 Hz DWM vblank 锁相将在 E1 外接屏唤醒时复验或如实标注。
- **PoC-4（`slirp` 用户态网络 + 非管理员本地控制通道）— 通过：**
  - `libslirp` NAT（Medium Integrity）：来宾真实 `virtio_net` 接口配置 `10.0.2.15/24` 经网关 `10.0.2.2` 访问局域网路由器 `192.168.50.1:80` 返回 **`HTTP/1.0 200 OK`**，访问公网 `1.1.1.1:80` 返回 **`HTTP/1.1 301 Moved Permanently`（Cloudflare）**。
  - `virtio-console` Named Pipe（`/dev/hvc20` ↔ `\\.\pipe\WsaPocCtrlChannel`）：双向收发 `GUEST_PING_WSA` ↔ `HOST_PONG:GUEST_PING_WSA` 通过。
  - **`AF_VSOCK` 映射 Windows Named Pipe**（`crosvm --host-guid <GUID> --vsock cid=3`，来宾主动拨 `VMADDR_CID_HOST=2` 端口 `22355` ↔ 宿主 `\\.\pipe\<GUID>\vsock-22355`）：普通用户令牌下成功连通并收到 `b'GUEST_VSOCK_PING'`，无需管理员权限。
- **证据位置（仓库外 `C:\wsa-whp-poc\`，不提交仓库）：** `logs\60hz\`、`logs\final\60hz\`、`logs\poc23_final\scroll_120hz\{winui3.log,poc3_scroll_120hz.png}`、`logs\poc2_native_shot\{winui3.log,main_stdout.log,poc2_native_probe_winui3.png}`。
- **下一步：** A3 — 将 `crosvm.exe`、`gfxstream_backend.dll`（含 `WsaZeroCopySink`）和 `libslirp-0.dll` 的 Windows 原生构建与补丁沉淀为仓库内可复现脚本。

后续按任务追加简短记录：`任务 ID — 日期 — 通过/失败/未验证`，并附实际命令、证据位置、阻塞和下一步。不要把计划中的操作写成已执行。

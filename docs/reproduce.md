# 复现手册

从空机器复现到当前进度（A1–E1）的操作顺序。结果与证据见 [交接记录](status.md)，验收标准见 [验收手册](verification.md)；这里只写怎么做、按什么顺序做、怎样确认做对了。

**维护规则：** 新增或改变构建、打包、部署、验收步骤时，在同一提交中更新本文件；对 AOSP 树的任何改动必须落在 `aosp-overlays/` 或 `tools/apply-aosp-runtime-patches.sh`，并让 `tools/verify-aosp-tree.sh` 通过。不能复现的手工改动不算完成。

## 验证状态

| 范围 | 如何验证 | 结果 |
|---|---|---|
| AOSP 源码树：锁定 manifest、LF overlay、6,410 个裁剪标记、143 个被修改的 AOSP 文件 | `tools/verify-aosp-tree.sh` 检查 B2 实际构建所用的树 | 全部 7 项 PASS（2026-12-25） |
| Hyper-V 内核源码与构建 | 在空目录重新下载、按 Git tree 校验并完整构建 | 通过：配置与 `System.map` 与 B2 相同；`bzImage` 只在版本号与构建时间上不同。见 [交接记录](status.md#复现性维护--2026-12-25--通过) |
| 打包工具与打包 | 空工具目录运行打包脚本，与 B2 验收包比较 | GRUB、initramfs、内核、ADB、DEX APK 逐字节相同；Android 分区与 userdata 相同 |
| B2 完整验收（当前仓库状态） | 按 LF overlay 重建测试 APK，打包到独立目录，用独立 VM `WsaHyperVB2Repro` 冷启动验收 | 两次 `result=PASS`（2026-12-25）；第二次经 `Tee-Object` 管道运行，脚本自行退出且无残留 `adb` |
| C2 完整验收（当前仓库状态） | 第 3、6、8 节构建含桥的镜像，独立 4-vCPU VM `WsaHyperVC2` 冷启动，运行 `probe-hyperv-c2.ps1 -ObserveWithAdb -Cleanup` | `result=PASS`（2026-12-26）：非默认 displayId、硬件 D3D11 解码、鼠标/键盘、关闭回收；30.9 fps、0% 丢帧、P95 27.194 ms |
| Cuttlefish host 包 | 重新下载并校验 | SHA-256 一致，解包内容与 A2 所用相同 |
| C1 完整验收（当前仓库状态） | 含来宾代理的构建打包到 `C1`，独立 VM `WsaHyperVC1` 冷启动，`probe-hyperv-c1.ps1 -ObserveWithAdb -Cleanup` | 连续两次全新打包冷启动 26/26 PASS（2026-12-25），Socket 阶段无 ADB；同一构建的 B2 回归 PASS。见 [交接记录](status.md#c1--2026-12-25--通过) |
| E1 GPU-P（当前实现） | 第 11 节构建带 `dxgkrnl`/Nexus 的 `userdebug` 镜像，再运行独立 E1 VM | 未验证：必须由 `probe-hyperv-e1.ps1` 的真实 Hyper-V hardware/AHardwareBuffer/SurfaceFlinger 证据判定 |
| **未验证** | 在一台全新机器上从头到尾执行全部步骤；在空 `out/` 上直接构建 Hyper-V 产品（B2 是在 A2 的 `out/` 上增量构建的） | 未验证 |

## 约定

- **[Windows 管理员]** 指提升权限的 PowerShell，当前目录为本仓库；**[WSL]** 指名为 `Ubuntu` 的 WSL 2 发行版中的 bash。`tools/probe-hyperv-b1.ps1` 固定调用 `wsl.exe -d Ubuntu`。
- 本仓库可放在 Windows 盘上，WSL 通过 `/mnt/c/...` 运行其中的脚本；`.gitattributes` 保证脚本与 overlay 为 LF。下文用 `WSA_REPO` 表示仓库在 WSL 中的路径，例如：

  ```bash
  export WSA_REPO=/mnt/c/Users/<you>/source/repos/wsa
  ```

- 目录：AOSP 源码 `~/aosp/src`（必须在 WSL ext4，不能在 `/mnt/c`），日志 `~/aosp/logs`，内核源码与输出 `~/aosp/kernel`，用户级工具缓存 `~/.local/share/wsa`，Windows 侧产物 `C:\ProgramData\WsaHyperV\{B1,B2,C1,C2}`。
- 本机的 WSL `/tmp` 是 15 GiB tmpfs；大体积构建或打包测试放在 `~/aosp/work`，不要放 `/tmp`。

## 0. 宿主前提

| 项目 | 已验证的配置 |
|---|---|
| Windows | Windows 11 x64，启用完整 Hyper-V，管理员权限；31.5 GiB 物理内存 |
| .NET SDK | 10.x（已验证 `10.0.401`），C1 起构建宿主工具 `wsa-hostctl` 需要；`winget install Microsoft.DotNet.SDK.10` |
| C2 Windows 编译器 | Visual Studio 2026 Community 18.10.3、MSVC v145 `14.51.36231`、Windows SDK `10.0.28000.0`；NuGet `Microsoft.WindowsAppSDK 1.8.260209005`、`Microsoft.Windows.CppWinRT 2.0.250303.1` |
| WSL | Ubuntu 26.04 LTS x86_64，`/dev/kvm` 可用；WSL 可用空间 ≥ 500 GiB |
| `%USERPROFILE%\.wslconfig` | `networkingMode=Mirrored`、`firewall=False`、`memory=30GB`、`swap=20GB`。这是机器配置，不写进构建脚本；15 GiB 时 Soong 分析会 OOM |
| 网络 | 受限网络下使用 Windows 侧 HTTP 代理 `localhost:1080`；镜像网络模式下 WSL 也用 `localhost:1080` |

修改 `.wslconfig` 后执行 `wsl --shutdown` 再重开 WSL。

- **内存：** 先按当前分配构建并保留 OOM 或内存压力证据，再调高 WSL 内存；在交接记录中注明调整前后的值和复测结果。
- **代理：** 默认 NAT 网络模式下，WSL 的 `localhost` 指向 WSL 自身，需要改用可达的 Windows 宿主地址，代理也必须监听该地址并限制访问范围。先确认端口提供的是 HTTP 还是 SOCKS5，再为当前会话设置代理，不写进构建脚本。
- **KVM：** 编译不需要 KVM，只有运行 Cuttlefish 需要。WSL 没有可用的 `/dev/kvm` 时，可继续在 WSL 中编译，并改到另一台 Linux/KVM 主机运行 Cuttlefish；这种组合尚未验证。

## 1. A1：宿主与构建环境

**[Windows 管理员]** 检查 Hyper-V，并创建、启动、删除一个临时 Gen 2 VM：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\check-windows-host.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-generation2.ps1
```

**[WSL]** 安装构建依赖并开放 KVM（`<user>` 为 WSL 用户名）：

```bash
sudo apt-get update
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y repo git curl python3 build-essential gperf zip unzip rsync
sudo DEBIAN_FRONTEND=noninteractive apt-get install -y ninja-build git-lfs gnupg flex bison gperf m4 zlib1g-dev \
  gcc-multilib g++-multilib libc6-dev-i386 lib32z1-dev libncurses-dev libx11-dev libgl1-mesa-dev \
  libxml2-utils xsltproc fontconfig libssl-dev libelf-dev bc ccache gdisk e2fsprogs file
sudo usermod -aG kvm <user>
```

重开 WSL 后检查（无代理时省略 `AOSP_PROXY`）：

```bash
AOSP_PROXY=http://localhost:1080 bash "$WSA_REPO/tools/check-wsl-build-env.sh"
```

内核构建需要的 libdw/pahole，以及打包需要的 GRUB、qemu-img、dosfstools、mtools，由脚本用 `apt-get download` 解包到 `~/.local/share/wsa`，不做系统安装。

## 2. A1：同步并锁定 AOSP

**[WSL]**

```bash
mkdir -p ~/aosp/src ~/aosp/logs && cd ~/aosp/src
# 仅受限网络：代理只在当前会话设置
export http_proxy=http://localhost:1080 https_proxy=http://localhost:1080
export HTTP_PROXY=$http_proxy HTTPS_PROXY=$https_proxy
# 经代理时 HTTP/2 连接不稳定，强制 HTTP/1.1
export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=http.version GIT_CONFIG_VALUE_0=HTTP/1.1

repo init --partial-clone --no-use-superproject \
  -u https://android.googlesource.com/platform/manifest \
  -b android-17.0.0_r2 --repo-branch=stable
repo sync -c -j8
```

网络中断时降低并发续传（A1 实际依次使用过）：

```bash
repo sync -c -j2 --jobs-network=1 --retry-fetches=5
repo sync -c -j1 --fail-fast --retry-fetches=10
```

确认源码完整，并与仓库锁定的 revision 一致：

```bash
GIT_NO_LAZY_FETCH=1 repo sync --local-only -c -j4 --fail-fast
repo manifest -r -o /tmp/aosp-lock.xml
cmp /tmp/aosp-lock.xml "$WSA_REPO/manifests/android-17.0.0_r2.lock.xml" && echo manifest-ok
```

预期 `manifest-ok`，锁定文件 SHA-256 为 `b8f54f6ecc2b72bbff2cc0a1295c6fd3763ea64aa267d46ffb926f32aaf09fee`。

**大仓库停滞：** 若某个大型 prebuilt 的 smart-HTTP pack 反复停滞，可从同一 revision 的 Gitiles 归档解包到该项目工作树，再用 [seed-git-worktree-from-archive.py](../tools/seed-git-worktree-from-archive.py) 逐文件按 Git SHA-1 校验并写入对象库：

```bash
python3 "$WSA_REPO/tools/seed-git-worktree-from-archive.py" \
  --git-dir .repo/projects/<project-path>.git --work-tree <project-path> --revision <commit>
```

A1 用它恢复了 `prebuilts/clang/host/linux-x86`（47,635 个文件，`HEAD` `f2a51799ed27862d57ebe4e6411f4d6b41f89dd7`）。

## 3. 准备 AOSP 源码树

在每次 `repo sync` 之后、每次修改 `aosp-overlays/` 或补丁脚本之后执行。四个脚本均可重复执行。

**[WSL]**

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/prune-aosp-for-runtime.sh"       # 可逆裁剪：6,410 个 .find-ignore
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"          # 复制产品、测试 APK 与 Microdroid overlay
bash "$WSA_REPO/tools/apply-aosp-runtime-patches.sh"   # 幂等补丁；再次运行只输出 already applied
bash "$WSA_REPO/tools/verify-aosp-tree.sh"             # 只读检查，必须全部 PASS
```

- **裁剪是已验证路径的一部分。** 未裁剪的完整模块图（16,716 个 `Android.bp`）在 A2 用到 50 GiB 以上内存并崩溃；补丁也是按裁剪后的模块图编写的。不裁剪的构建未验证。
- 标记清单在 `out/.wsa-find-ignore-created`。删除 `out/` 或执行 `m clean` 后，重新运行裁剪脚本即可重建清单；`--unprune` 依赖该清单恢复完整扫描，`--list` 只打印将被标记的目录。
- `verify-aosp-tree.sh` 依次确认：`repo manifest -r` 与锁定文件相同；`vendor/wsa` 与 `aosp-overlays/` 相同，且 `aosp-overlays/` 不含 CR；每个 `.find-ignore` 来自裁剪脚本或上游；每个被修改的 AOSP 文件都能由补丁脚本从原始 `HEAD` 逐字节重建，且项目内没有其他未跟踪文件。

## 4. A2：Cuttlefish 对照

**[WSL]** 构建 Cuttlefish 产品与测试 APK。A2 全量构建约 200,100 个 action；它同时生成后续步骤需要的宿主工具（如 `lz4`、`extract-ikconfig`）。

```bash
cd ~/aosp/src
source build/envsetup.sh
lunch aosp_cf_x86_64_only_phone-cp4a-userdebug
GOMEMLIMIT=12GiB GOGC=50 GOMAXPROCS=2 m -j8 2>&1 | tee ~/aosp/logs/a2-build-userdebug.log
m WsaDexProbe WsaNativeProbe WsaWebViewProbe
```

`GOMEMLIMIT/GOGC/GOMAXPROCS` 由补丁传入 Soong 的 `env -i` 子进程。若出现大量 swap，改用 `m -j4`（见故障表）。

获取官方 `cuttlefish-base` 1.60.2（校验 SHA-256，只解包到用户目录），再启动：

```bash
AOSP_PROXY=http://localhost:1080 bash "$WSA_REPO/tools/fetch-cuttlefish-host.sh"
AOSP_SOURCE_ROOT=~/aosp/src bash "$WSA_REPO/tools/launch-aosp-cuttlefish.sh"
```

A2 的验收通过 `0.0.0.0:6520` 上的 ADB 手工执行，关键命令：

```bash
adb=~/aosp/src/out/host/linux-x86/bin/adb
product=~/aosp/src/out/target/product/vsoc_x86_64_only
$adb -s 0.0.0.0:6520 shell getprop sys.boot_completed
$adb -s 0.0.0.0:6520 shell getenforce
for apk in WsaDexProbe WsaNativeProbe WsaWebViewProbe; do
  $adb -s 0.0.0.0:6520 install -r "$product/system/app/$apk/$apk.apk"
done
$adb -s 0.0.0.0:6520 shell am start --display 0 -W -n org.wsa.probe.dex/.MainActivity
$adb -s 0.0.0.0:6520 shell am start --display 2 -W -n org.wsa.probe.dex/.LockedActivity
$adb -s 0.0.0.0:6520 shell wm size 800x600 -d 2
$adb -s 0.0.0.0:6520 shell wm density 240 -d 2
$adb -s 0.0.0.0:6520 shell input -d 2 text DISPLAY_TWO_FINAL
$adb -s 0.0.0.0:6520 shell uiautomator dump /data/local/tmp/wsa-ui.xml
```

判定标准见 [验收手册](verification.md) 的 A2，实际结果见 [交接记录](status.md#a2--2026-12-24--通过)。

## 4.5 A3（WHP）：可复现 Windows WHP 宿主运行时构建（`crosvm.exe` + `gfxstream_backend.dll` + `libslirp-0.dll`）

> 以下 WHP 路线（A3 / B1 / B2 / C1 / C2 / C3 / D1 / E1）为当前活跃主线；后文第 5–11 节保留历史 Hyper-V Gen 2（H.264）基线流程以供对照复现 `milestone/hyperv-gen2-d1-pass`。

**前提（Windows 侧）：** Rust 1.88+（`%USERPROFILE%\.cargo\bin`）、LLVM `clang-cl`（`C:\Program Files\LLVM\bin`）、Visual Studio BuildTools/Community（MSVC x64 + CMake + Ninja）、Vulkan SDK 1.4.x、`protoc` 21.12（`v3.21.12`，SHA-256 `6edb2a02f51f65b3e2e8086a643aac5254b11d71d7d9f55387b475af696c76e5`，放于 `%LOCALAPPDATA%\WsaWhp\tools\protoc\bin\protoc.exe` 或经 `-ProtocPath` 指定）、Windows 启用 `HypervisorPlatform` 功能（WHP）。

**[WSL]** 从本地 `~/aosp/src` 只读 `git archive` 导出锁定 commit 的 `crosvm`、`minijail` 与 `gfxstream`（绝不改动 AOSP 树）：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/whp/export-whp-host-sources.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"   # 必须全部 PASS
```

**[Windows 普通用户]** 幂等打补丁并构建 Windows 原生 WHP 运行时，产物与 `SHA256SUMS.txt`、`BUILD_INFO.txt` 自动输出到 `%LOCALAPPDATA%\WsaWhp\runtime\`：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\whp\build-whp-runtime.ps1
```

## 4.6 B1（WHP）：非管理员直启内核到早期用户空间与双 VirtIO 盘探测

**[WSL]** 复用官方 AOSP 17 GKI `6.18.32` 内核与 `vendor_boot.img` 中的 5 个 VirtIO 模块，编译静态 PID 1（[whp-b1-init.c](../tools/whp-b1-init.c)）并生成 `initramfs.gz`：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/build-whp-b1-artifacts.sh" /mnt/c/Users/<you>/AppData/Local/WsaWhp/b1-artifacts
```

**[Windows 普通用户 Medium Integrity]** 运行 B1 验收（若当前为高完整性提示符，脚本会经 [run-as-medium.py](../tools/whp/run-as-medium.py) 自动降权至 `S-1-16-8192` 并校验 `Administrators` 为 deny-only）：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-b1.ps1
```

预期 `%LOCALAPPDATA%\WsaWhp\logs\b1\b1-summary.txt` 输出 `result=PASS`、`crosvm_exit_code=0`，`b1-hvc0.log` 包含 `WSA_B1_PHASE=EARLY_USERSPACE pid=1`、`WSA_B1_CONSOLE=PASS device=/dev/hvc0`、`WSA_B1_DISKS=PASS system=vda data=vdb` 与 `WSA_B1_RESULT=PASS`。

## 4.7 B2（WHP）：自编 `aosp_whp_x86_64` 产品与硬件 GPU / APK / 持久化验收

**[WSL]** 暂存 overlay、应用幂等补丁、校验 AOSP 树后编译 `aosp_whp_x86_64-cp4a-userdebug` 并打包直启双盘：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/apply-aosp-runtime-patches.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"

cd ~/aosp/src
source build/envsetup.sh
lunch aosp_whp_x86_64-cp4a-userdebug
GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2 m -j4 WsaDexProbe WsaNativeProbe WsaWebViewProbe WsaBridge droid

OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/b2 \
  WSA_PACKAGE_OVERWRITE=1 bash "$WSA_REPO/tools/package-whp-aosp.sh"
```

**[Windows 普通用户 Medium Integrity，零 ADB]** 关闭 WSL 释放内存后运行 B2 验收（脚本自动校验 `SHA256SUMS`、复制 NTFS 稀疏工作盘、验证 Medium Integrity 令牌、冷启动、SELinux `Enforcing`、Intel 硬件 Vulkan/AHB/GLES 与零 SwiftShader、自动 `eth0` DHCP、三类 APK、干净关机及暖重启 `run=1 -> 2` 持久化）：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-b2.ps1
```

预期 `%LOCALAPPDATA%\WsaWhp\logs\b2\b2-summary.txt` 输出 `result=PASS`、`sf_hardware_gpu=True`、`native_vulkan_ahb_angle_3x=PASS`、`dex_run2_persistence=PASS`、`shutdown1_rc=0`、`shutdown2_rc=0`。

## 4.8 C1（WHP）：非管理员命名管道控制面与 26/26 无 ADB 验收

**[Windows 普通用户]** 编译 `wsa-hostctl` Release，并以 **Medium Integrity** 令牌运行 C1 验收与 B2 回归（全程不启动 `adb.exe`）：

```powershell
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-b2.ps1 -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\c1-b2-regression"
```

预期 `%LOCALAPPDATA%\WsaWhp\logs\c1\c1-summary.txt` 输出 `checks_passed=26/26`、`result=PASS`、`token_integrity=Medium(S-1-16-8192)`、`adb_processes=0`、`guest_getenforce=Enforcing`、`wsa_bridge_avc_denials=0`、`shutdown_rc=0`，且 B2 回归同样为 `result=PASS`。

## 4.9 C2 / C3（WHP）：跨进程零拷贝单窗与双窗 WinUI 3 呈现（协议 v1.4）

协议 v1.4 彻底移除来宾 `MediaCodec` H.264 编码器 / `0x5754` 视频端口与宿主 Media Foundation MFT；每个 WinUI 3 窗口绑定独立的 `crosvm` `virtio-gpu` scanout（`WSA_DISPLAY_CTRL_PIPE` 动态热插拔）与独立的 `gfxstream` `WsaZeroCopySink` 3-slot D3D11 共享纹理 NT Handle + 双向 `ID3D11Fence` 环。

**[WSL]** 暂存 overlay（含静态 vendor RRO `wsa_whp_overlay_frameworks_base_core` 与 v0.4.0 `WsaBridge`），构建并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"

cd ~/aosp/src
source build/envsetup.sh
lunch aosp_whp_x86_64-cp4a-userdebug
GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2 m -j4 \
  WsaBridge wsa_whp_overlay_frameworks_base_core WsaDexProbe WsaNativeProbe WsaWebViewProbe droid

OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/c2 \
  WSA_PACKAGE_OVERWRITE=1 bash "$WSA_REPO/tools/package-whp-aosp.sh"
```

**[Windows 普通用户 Medium Integrity，零 ADB]** 更新 WHP 运行时（若补丁有变动）并构建 `wsa-c2-window` Release，关闭 WSL 后依次执行 C2、C3、C1 回归与 B2 回归：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\whp\build-whp-runtime.ps1
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c2.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c3.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\c1-reg-c2"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-b2.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\c3-b2-regression"
```

`probe-whp-c2.ps1` 与 `probe-whp-c3.ps1` 会自动通过 `vswhere` 定位 MSBuild 并编译 `host\src\wsa-c2-window\wsa-c2-window.vcxproj`（x64 Release），随后以 Medium Integrity 令牌校验 `zero_copy_nt_handle=true`、`cpu_pixel_copy_bytes=0`、`mf_codec_loaded=false`、`device_removed_hr=0x0`、`adb_processes=0`、输入隔离、原生几何变化与 SELinux 0 AVC 拒绝。预期摘要与截图输出至 `%LOCALAPPDATA%\WsaWhp\logs\{c2,c3}\`。

## 4.10 D1（WHP）：`aosp_whp_x86_64-cp4a-user` 发行构建与零 ADB 验收

**[WSL]** 准备仓库外发行签名密钥（首次运行 `prepare-wsa-release-key.sh` 生成至 `~/aosp/src/out/wsa-release`，不提交仓库），执行 `m installclean`、构建 `user` 变体、运行 `audit-whp-release.sh` 并分别打包带测试 APK 的 `d1` 验收包与纯发行替换包 `d1-release`（均不含 `adb.exe`）：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"

cd ~/aosp/src
source build/envsetup.sh
if [[ ! -f out/wsa-release/platform.pk8 ]]; then
  WSA_RELEASE_KEY_DIR="$HOME/aosp/src/out/wsa-release" bash "$WSA_REPO/tools/prepare-wsa-release-key.sh"
fi
export WSA_RELEASE_CERTIFICATE=out/wsa-release/platform
lunch aosp_whp_x86_64-cp4a-user
export GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2
m installclean
m -j4 WsaBridge wsa_whp_overlay_frameworks_base_core WsaDexProbe WsaNativeProbe WsaWebViewProbe droid

AOSP_SOURCE_ROOT="$AOSP_SOURCE_ROOT" bash "$WSA_REPO/tools/audit-whp-release.sh"

OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/d1 \
  WSA_PACKAGE_OVERWRITE=1 WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 WSA_PACKAGE_INCLUDE_TEST_APKS=1 \
  bash "$WSA_REPO/tools/package-whp-aosp.sh"
OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/d1-release \
  WSA_PACKAGE_OVERWRITE=1 WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 WSA_PACKAGE_INCLUDE_TEST_APKS=0 \
  bash "$WSA_REPO/tools/package-whp-aosp.sh"
```

**[Windows 普通用户 Medium Integrity，0 ADB，无调试串口]** 关闭 WSL 后运行 D1 发行验收（含独立 C1 26/26、Boot 1 AMBER/BLUE/PURPLE、从 `d1-release` 仅替换 OS 分区 1–8 且校验 64 MiB `metadata` 分区 SHA-256 不变、Boot 2 GREEN `run=2` 持久化与 C3 双窗零拷贝回归）：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-whp-d1.ps1 `
  -ReplacementImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1-release"
```

预期 `%LOCALAPPDATA%\WsaWhp\logs\d1\d1-summary.txt` 输出 `result=PASS`、`build_type=user`、`host_adb_in_package=False`、`d1_c1_checks=26/26`、`dex_before_marker=AMBER`、`native_marker=BLUE`、`webview_marker=PURPLE`、`dex_after_marker=GREEN`、`userdata_persistence_after_os_replace=PASS`、`d1_c3_zero_copy=PASS` 与 `adb_processes=0`。

## 4.11 E1（WHP）：60/120 Hz 持续 3D 高刷基准、双窗显存稳定性压测与零拷贝终审

**[Windows 普通用户 Medium Integrity，0 ADB]** 分别在开发态（`images\c2`，含来宾 SELinux `Enforcing` 与 0 AVC 检查）与发行态（`images\d1`，`-NoConsole` 无调试串口）运行 `probe-whp-e1.ps1`：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-whp-e1.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" `
  -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\e1-userdebug"

powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-whp-e1.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1" `
  -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\e1-release" `
  -NoConsole
```

脚本自动校验 Medium Integrity 令牌、0 个 `adb.exe`、`wsa-c2-window.exe` PE 导入表（0 个 Media Foundation 编解码 DLL）、只读显示设备刷新率状态与镜像 `SHA256SUMS`，随后在持续 3D OpenGL ES（`WsaNativeProbe --extra continuous_3d=true`）下依次完成：

- 60 Hz 10 秒热稳态（门控 `presented_fps >= 58.8`、0 丢帧、GPU 交接延迟与宿主稳态 CPU%）；
- 120 Hz 10 秒热稳态（门控 `presented_fps >= 117.6`、0 丢帧、GPU 交接延迟与宿主稳态 CPU%）；
- 6 轮双窗并发 3D 高频 resize（`896×640 / 640×896 / 1024×768 / 720×1080`）+ 关闭/重开压测（门控 `vram_no_leak=PASS`、`device_removed_hr=0x0`、`mf_codec_loaded=false`、`cpu_pixel_copy_bytes=0`）；
- 运行结束自动清理临时稀疏工作盘，摘要与 3D 截图保存至 `%LOCALAPPDATA%\WsaWhp\logs\{e1-userdebug,e1-release}\`。

## 4.12 F1（WHP）：原生 4K UHD、自动 DPI/高刷与桌面键鼠/中文输入法（协议 v1.5）

1. **[Windows 原生]** 重新应用 WHP 宿主补丁并增量构建 `crosvm.exe`（`build-whp-runtime.ps1` 自动探测 VS 内置 `VC\Tools\Llvm\x64\bin` 或独立 `C:\Program Files\LLVM\bin` 中同时具备 `clang-cl.exe` 与 `libclang.dll` 的路径）：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\whp\build-whp-runtime.ps1 -SkipGfxstream
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release
```

2. **[WSL]** 暂存包含 `WsaBridge` v0.5.0（协议 v1.5 + 无界面 `WsaImeService`）与 `WsaDexProbe` 的 overlay，校树并构建打包 `aosp_whp_x86_64-cp4a-userdebug`：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"

cd ~/aosp/src
source build/envsetup.sh
lunch aosp_whp_x86_64-cp4a-userdebug
export GOMEMLIMIT=10GiB GOGC=50
m -j8 WsaBridge WsaDexProbe droid
OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/c2 \
  WSA_PACKAGE_OVERWRITE=1 bash "$WSA_REPO/tools/package-whp-aosp.sh"
```

3. **[Windows 普通用户 Medium Integrity，0 ADB]** 关闭 WSL 后执行 F1 专项验收（自动编译 `wsa-c2-window.exe` 并校验原生 4K `3840×2160@120Hz` 零拷贝与截图、2K `2560×1440`、`--density auto`、`--fps auto`、滚轮 `scroll`、`KEYCODE_BACK`、无弹窗 `WsaImeService` 中文直传与 SELinux 0 AVC），并重跑协议 v1.5 必跑的 C1（26/26）及 C2/C3/E1 回归：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f1.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f1-c1-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c2.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f1-c2-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c3.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f1-c3-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-e1.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f1-e1-120hz"
```

预期 `%LOCALAPPDATA%\WsaWhp\logs\f1\f1-summary.txt` 输出 `result=PASS`、`protocol=1.5`、`guest_default_ime=org.wsa.bridge/.WsaImeService`、`guest_scroll_ok=PASS`、`guest_back_ok=PASS`、`guest_chinese_ime_text_ok=PASS`、`guest_4k_geometry_ok=PASS`、`screenshot_pixels=8294400/8294400`、`wsa_bridge_avc_denials=0`；且 C1（`26/26`）、C2、C3（含 4K 最大化/全屏）与 E1 回归全部 `result=PASS`。

## 4.13 F2（WHP）：架构模块化重构、GPU `AdapterLuid` 对齐与协议 v1.6

自 F2 起，主分支移除旧 Hyper-V Gen 2 源码与脚本（保留于只读标签 `milestone/hyperv-gen2-d1-pass`），WHP 补丁统一收口为标准 `.patch` 文件位于 `runtime-patches/{crosvm,gfxstream}/`，WinUI 3 宿主合并为统一单/多窗项目 `host/window-host/wsa-window-host.vcxproj`（共享核心 `host/core/` + 外置测试 `host/tests/AcceptanceSuite.cpp`），`WsaBridge` 升级为 `0.6.0`（协议 v1.6：`ListApps` 与 32 字节单向 `FastInput`）。同时 `package-whp-aosp.sh` 与 `audit-whp-release.sh` 支持通过 `OUT_DIR` 分离 `userdebug` / `user` 构建目录。

1. **[Windows 原生]** 通过标准补丁集增量重建 `gfxstream_backend.dll`（含 `WsaZcAttachReqV2` GPU LUID 握手），构建 `wsa-hostctl` 与统一宿主 `wsa-window-host.exe`：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\whp\build-whp-runtime.ps1 -SkipCrosvm
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
& $msbuild host\window-host\wsa-window-host.vcxproj /t:Restore,Build /p:Configuration=Release /p:Platform=x64 /m /v:minimal
```

2. **[WSL]** 暂存包含模块化 `WsaBridge 0.6.0` 的 overlay、校树并增量编译打包至 `images/c2`：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"
cd ~/aosp/src && source build/envsetup.sh && lunch aosp_whp_x86_64-cp4a-userdebug
GOMEMLIMIT=10GiB GOGC=50 m -j8 WsaBridge systemextimage
OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/c2 \
  WSA_PACKAGE_OVERWRITE=1 WSA_PACKAGE_INCLUDE_TEST_APKS=1 bash "$WSA_REPO/tools/package-whp-aosp.sh"
```

3. **[Windows 普通用户 Medium Integrity，0 ADB]** 关闭 WSL 后重跑全套回归（所有 `probe-whp-*.ps1` 默认指向 `host\window-host\bin\Release\x64\wsa-window-host.exe`）：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f1.ps1 -SkipBuild -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-f1-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-c1-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c2.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-c2-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-c3-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-e1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f2-e1-reg"
```

预期 5 套回归全部 `result=PASS`，`f1-summary.txt` 输出 `protocol=1.6`、`luid_matched=true`、`listed_apps>=1`、`pe_mf_codec_imports=0`、`wsa_bridge_avc_denials=0`，`c1-summary.txt` 输出 `server=org.wsa.bridge/0.6.0` 与 `checks_passed=26/26`。

## 4.14 F3（WHP）：常驻守护进程 `wsa-daemon`、应用启动器与 `virtio-balloon` 空闲内存回收

F3 新增常驻普通用户守护进程 `host/daemon/wsa-daemon.exe`（托管 `crosvm.exe` 生命周期、独占 `WsaBridge` 长连接并调度 WHPX `virtio-balloon` 空闲内存回收）、命令行工具 `host/ctl/wsa-ctl.exe`，以及按需拉起的守护进程模式 `wsa-window-host.exe` 与原生 WinUI 3 Android App Launcher。

1. **[Windows 原生]** 应用包含 `whp-balloon-perf.patch` 的标准补丁集增量重建 `crosvm.exe`，并构建 `wsa-daemon`、`wsa-ctl` 与 `wsa-window-host`：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\whp\build-whp-runtime.ps1 -SkipGfxstream
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
& $msbuild host\daemon\wsa-daemon.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
& $msbuild host\ctl\wsa-ctl.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
& $msbuild host\window-host\wsa-window-host.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
```

2. **[WSL]** 暂存包含 `virtio_balloon.ko` 自动加载（`init.wsa_whp.rc`）的 overlay、校树并增量编译 `vendorimage` 后打包至 `images/c2`：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"
cd ~/aosp/src && source build/envsetup.sh && lunch aosp_whp_x86_64-cp4a-userdebug
GOMEMLIMIT=10GiB GOGC=50 m -j8 wsa_whp_init_vendor_rc vendorimage
OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/c2 \
  WSA_PACKAGE_OVERWRITE=1 WSA_PACKAGE_INCLUDE_TEST_APKS=1 bash "$WSA_REPO/tools/package-whp-aosp.sh"
```

3. **[Windows 普通用户 Medium Integrity，0 ADB]** 关闭 WSL 后执行 F3 专项验收及 C1/C3 回归：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f3.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f3-c1-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f3-c3-reg"
```

4. **日常交互使用（托盘常驻 + 应用启动器）：**

```powershell
# 启动常驻守护进程（含系统托盘图标与 60 秒无窗自动内存回收）
Start-Process host\daemon\bin\Release\x64\wsa-daemon.exe -ArgumentList "--tray --console-pipe"
# 查询状态 / 列出应用 / 打开应用启动器 / 秒开应用 / 手动回收内存 / 平滑关机
host\ctl\bin\Release\x64\wsa-ctl.exe status
host\ctl\bin\Release\x64\wsa-ctl.exe launcher
host\ctl\bin\Release\x64\wsa-ctl.exe launch com.android.settings
host\ctl\bin\Release\x64\wsa-ctl.exe reclaim
host\ctl\bin\Release\x64\wsa-ctl.exe shutdown
```

预期 `%LOCALAPPDATA%\WsaWhp\logs\f3\f3-summary.json` 输出 `ui_host_auto_exited_on_idle=true`、`balloon_inflated_mb>=512`、`ws_reclaimed_mb>=500`、`balloon_post_deflate_mb=0`、`launcher_opened=true`、`daemon_exit_code=0`、`wsa_bridge_avc_denials=0` 与 0 进程残留。

## 4.15 F4（WHP）：原生多点触控与触控笔（协议 v1.7）及终验全量回归

F4 将宿主桥协议升级至 v1.7（`WsaBridge 0.7.0`），新增多指与触控笔 `kind: "touch"` 与单向零 JSON 二进制 `FastTouchMove`（`kind = 3`），并在 WinUI 3 `AndroidWindow` 支持 `PointerDeviceType::Touch` / `Pen` 最多 10 点并发触控、压感、接触椭圆、笔尖倾角、橡皮擦与失焦自动 `ACTION_CANCEL`。

1. **[WSL]** 暂存包含 `WsaBridge 0.7.0` 与 `WsaDexProbe` 的 overlay、校树并增量编译打包至 `images/c2`：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"
cd ~/aosp/src && source build/envsetup.sh && lunch aosp_whp_x86_64-cp4a-userdebug
GOMEMLIMIT=10GiB GOGC=50 m -j8 WsaBridge WsaDexProbe systemextimage
OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/c2 \
  WSA_PACKAGE_OVERWRITE=1 WSA_PACKAGE_INCLUDE_TEST_APKS=1 bash "$WSA_REPO/tools/package-whp-aosp.sh"
```

2. **[Windows 原生]** 构建 `wsa-hostctl`、`wsa-daemon`、`wsa-ctl` 与 `wsa-window-host`（Release x64）：

```powershell
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
& $msbuild host\daemon\wsa-daemon.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
& $msbuild host\ctl\wsa-ctl.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
& $msbuild host\window-host\wsa-window-host.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
```

3. **[Windows 普通用户 Medium Integrity，0 ADB]** 关闭 WSL 后执行 F4 专项验收及完整 6 套回归（C1 v1.7 / F3 / F1 / C2 / C3 / E1）：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f4.ps1 -SkipBuild
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-c1-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f3.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-f3-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f1.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-f1-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c2.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-c2-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-c3-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-e1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f4-e1-reg"
```

预期 7 套验证全部 `result=PASS`，`f4-summary.txt` 输出 `protocol=1.7`、9 项来宾多指/触控笔/零串触检查全 `PASS`、`pe_mf_codec_imports=0`、`wsa_bridge_avc_denials=0`，`c1-summary.txt` 输出 `server=org.wsa.bridge/0.7.0` 与 `checks_passed=26/26`。

## 4.16 F5（WHP）：动态活跃路由 DNS 自愈、VirtIO-Net 载波同步与隔离宿主系统代理（协议 v1.8）

F5 在保持 `libslirp` `disable_access_to_host=true` 安全边界的前提下，打通宿主网络动态适配三项能力：1）`crosvm` `slirp` 拦截 `10.0.2.3:53` 并按 Windows 当前活跃默认路由网卡 DNS 实时转发（`WSA_SLIRP_CTRL_PIPE`）；2）`crosvm` `device_virtio_net` 协商 `VIRTIO_NET_F_STATUS` 与 `BACKEND_REQ`，通过 `WSA_NET_CTRL_PIPE` 实时通断/脉冲来宾 `eth0` 载波；3）`wsa-daemon` `NetworkMonitor` 监听 Windows 路由/网卡/系统代理注册表变化，并在 `\\.\pipe\<host-guid>\vsock-22357` 提供单目标白名单转发器，经协议 v1.8 `0x0026 SetNetworkConfig` 同步至 `WsaBridge 0.8.0`（来宾仅绑定 IPv4 `127.0.0.1:18080` 经 `AF_VSOCK 22357` 透传并设置 `Settings.Global.HTTP_PROXY`）。

1. **[Windows 原生]** 应用包含 `whp-net-dynamic.patch` 的标准补丁集增量重建 `crosvm.exe`，并构建全部 4 个宿主二进制：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\whp\build-whp-runtime.ps1 -SkipGfxstream
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
& $msbuild host\daemon\wsa-daemon.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
& $msbuild host\ctl\wsa-ctl.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
& $msbuild host\window-host\wsa-window-host.vcxproj /p:Configuration=Release /p:Platform=x64 /m /v:minimal
```

2. **[WSL]** 暂存包含 `WsaBridge 0.8.0`（协议 v1.8、`ProxyTunnel` 与 SELinux `net_domain` + `vsock_socket { connect }`）的 overlay、校树并增量编译 `WsaBridge` + `systemextimage` 后打包至 `images/c2`：

```bash
export AOSP_SOURCE_ROOT=~/aosp/src
bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/verify-aosp-tree.sh"
cd ~/aosp/src && source build/envsetup.sh && lunch aosp_whp_x86_64-cp4a-userdebug
GOMEMLIMIT=10GiB GOGC=50 m -j8 WsaBridge systemextimage
OUTPUT_DIRECTORY=/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/c2 \
  WSA_PACKAGE_OVERWRITE=1 WSA_PACKAGE_INCLUDE_TEST_APKS=1 bash "$WSA_REPO/tools/package-whp-aosp.sh"
```

3. **[Windows 普通用户 Medium Integrity，0 ADB]** 关闭 WSL 后执行 F5 专项验收及 C1(v1.8)/F3/F4/C3 回归：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f5.ps1 -SkipBuild
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f5-c1-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f3.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f5-f3-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f4.ps1 -SkipBuild -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f5-f4-reg"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c3.ps1 -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\f5-c3-reg"
```

4. **日常网络诊断与手动覆盖（`wsa-ctl net`）：**

```powershell
host\ctl\bin\Release\x64\wsa-ctl.exe net status
host\ctl\bin\Release\x64\wsa-ctl.exe net pulse
host\ctl\bin\Release\x64\wsa-ctl.exe net set-dns auto
host\ctl\bin\Release\x64\wsa-ctl.exe net set-proxy auto
host\ctl\bin\Release\x64\wsa-ctl.exe net set-proxy 127.0.0.1:1080 --exclusions localhost,127.0.0.1
host\ctl\bin\Release\x64\wsa-ctl.exe net set-proxy off
```

预期 `%LOCALAPPDATA%\WsaWhp\logs\f5\f5-summary.json` 输出 `protocol="1.8"`、`virtio_net_status_acked=true`、`dns_hot_switch_pass=true`、`carrier_offline_hits=0`、`carrier_online_recovery_hits>=1`、`carrier_link_sync_pass=true`、`proxy_tunnel_connections>=1`、`host_loopback_canary_hits=0`、`scoped_proxy_sync_pass=true`、`daemon_exit_code=0`、`wsa_bridge_avc_denials=0` 与 0 残留进程，且 C1（`26/26`、`org.wsa.bridge/0.8.0`）、F3、F4、C3 全部 `PASS`。

## 5. B1：Hyper-V UEFI 到早期用户空间

需要 A2 生成的 `out/host/linux-x86/bin/extract-ikconfig`，以及 Windows 自带的 `C:\Program Files\WSL\tools\kernel`。

**[Windows 管理员]** 先释放 WSL 内存，否则 Hyper-V 可能以 `0x8007000E` 拒绝启动：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-b1.ps1
```

脚本先调用 WSL 中的 [build-hyperv-b1-artifacts.sh](../tools/build-hyperv-b1-artifacts.sh) 生成 GRUB、PID 1 与 initramfs，再创建 `WsaHyperVB1`。若构建产物后宿主内存不足，执行 `wsl --shutdown` 后加 `-SkipArtifactBuild` 重跑。脚本拒绝覆盖已存在的同名 VM 或 VHDX。预期 `C:\ProgramData\WsaHyperV\B1\b1-summary.txt` 中有 `result=PASS`，串口日志 `serial.log` 中有 `WSA_B1_RESULT=PASS`。

## 6. B2：自编 AOSP 在 Hyper-V 上启动

顺序固定：**内核 → 产品构建 → 测试 APK → 打包 → Windows 验收**。产品的 `BoardConfig.mk` 直接引用已暂存的内核；内核脚本又需要 A2 生成的 `lz4`。

**[WSL]** 构建并暂存 Hyper-V 内核。源码按上游 commit `7db742ad9d16a7d148b90d8d776f0dcf046bd2c0` 的 Git tree 校验，而不是按归档字节：

```bash
AOSP_PROXY=http://localhost:1080 bash "$WSA_REPO/tools/build-hyperv-aosp-kernel.sh"
```

成功后输出 `kernel source verified: commit 7db742ad... tree 362bfcc9...`，并写入 `~/aosp/src/vendor/wsa/wsa_hyperv_x86_64/kernel/{kernel-6.18,kernel-config.txt,System.map,manifest.txt}`。

**[WSL]** 构建 Hyper-V 产品与测试 APK：

```bash
cd ~/aosp/src
source build/envsetup.sh
lunch aosp_hyperv_x86_64-cp4a-userdebug
export GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2
m -j4 2>&1 | tee ~/aosp/logs/b2-build.log
m WsaDexProbe WsaNativeProbe WsaWebViewProbe
```

`m -j4` 同时生成 Windows 版 `adb.exe` 与 `AdbWinApi.dll`，后续打包会使用它们。

**[WSL]** 打包为两块 VHDX，并复制内核、GRUB、ADB 和 APK：

```bash
WSA_PACKAGE_OVERWRITE=1 bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

默认输出到 `/mnt/c/ProgramData/WsaHyperV/B2`，脚本最后会对 `SHA256SUMS` 执行一次 `sha256sum -c`。

**[Windows 管理员]** 冷启动验收。脚本要求 `WsaHyperVB2` 不存在、空闲内存不少于 6 GiB，并先校验 `SHA256SUMS`：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-b2.ps1 -BootTimeoutSeconds 420 -AdbTimeoutSeconds 240
```

预期 `C:\ProgramData\WsaHyperV\B2\b2-summary.txt` 中有 `result=PASS`。完成后 VM 处于关闭状态并保留，可用于日常启动。脚本结束时会停止它自己启动的 ADB 服务；运行前已在监听 5037 端口的 ADB 服务不受影响。

**不影响日常 VM 的验收。** 已有 `WsaHyperVB2` 且要保留其数据时，打包到另一个目录并使用另一个 VM 名称；`-Cleanup` 会在结束后删除该 VM，但保留 VHDX 和日志：

```bash
# [WSL]
OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/B2-repro WSA_PACKAGE_OVERWRITE=1 \
  bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

```powershell
# [Windows 管理员]
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-b2.ps1 `
  -VmName WsaHyperVB2Repro -WorkRoot C:\ProgramData\WsaHyperV\B2-repro -Cleanup
```

验收结束后可删除 `B2-repro` 中已启动过的 VHDX，只保留 `b2-summary.txt`、`serial.log`、`adb-validation.log`、`network-validation.log` 和截图。

## 7. C1：Hyper-V Socket 控制通道

第 6 节的产品构建已包含来宾代理 `WsaBridge`（`system_ext`）及其 SELinux 域 `wsa_bridge_app`，协议见 [宿主桥协议](protocol.md)。宿主工具 `wsa-hostctl` 由验收脚本用 .NET SDK 构建。

**[WSL]** 打包到独立目录（不覆盖日常使用的 `B2`）：

```bash
OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/C1 WSA_PACKAGE_OVERWRITE=1 \
  bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

**[Windows 管理员]** 冷启动验收：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-c1.ps1 -ObserveWithAdb -Cleanup
```

脚本先构建 `wsa-hostctl`，再创建 `WsaHyperVC1`，等串口出现启动完成标记后运行 `wsa-hostctl c1-acceptance`。这一阶段不启动任何 ADB 客户端，按顺序完成 26 项检查：

- 握手与 Ping；
- 经 Socket 安装 `WsaDexProbe.apk`，然后在窗口 1 启动；
- 拒绝无效窗口标识（不存在、0、已占用、越界、未绑定的 `SetFocus`）、未知类型和 SHA-256 不符的安装，之后同一连接仍能回应 Ping；
- 断开后重连得到新会话，旧会话的窗口标识被拒绝；重新打开并关闭窗口；
- 新会话接管时旧连接收到 `SESSION_REPLACED`；
- 未知主版本、握手前请求、超限 JSON 与数据帧、错误 magic、握手超时都被拒绝并断开连接；
- 之后新连接仍能打开、关闭窗口。

`-ObserveWithAdb` 只在 Socket 阶段结束后通过 ADB 只读核对。预期 `C:\ProgramData\WsaHyperV\C1\c1-summary.txt` 包含：

- `result=PASS`、`bridge_checks_passed=26/26`、`adb_processes_during_socket_phase=0/0`；
- `observer_installer=installerPackageName=org.wsa.bridge`、`observer_bridge_domain=u:r:wsa_bridge_app:...`、`observer_selinux=Enforcing`、`observer_bridge_avc_denials=0`。

逐项输出见 `c1-acceptance.log`。

**手动使用。** 对任一运行中的、含 `WsaBridge` 的 VM（[Windows 管理员]）：

```powershell
$vmId = (Get-VM WsaHyperVC1).Id
$hostctl = 'host\src\wsa-hostctl\bin\Release\net10.0-windows\wsa-hostctl.exe'
& $hostctl hello --vm-id $vmId --wait-seconds 120
```

**传输层诊断。** 怀疑问题出在内核或 Hyper-V 层，而不是代理本身时，用静态 vsock 回显程序隔离：

```bash
# [WSL] 构建，推送到开发 VM，并以 root 运行
gcc -static -O2 -Wall -o vsock-echo "$WSA_REPO/tools/vsock-echo.c"
```

```powershell
# [Windows 管理员] adb root 后推送并运行 /data/local/tmp/vsock-echo 50000，然后：
python -c "import socket; s=socket.socket(socket.AF_HYPERV, socket.SOCK_STREAM, socket.HV_PROTOCOL_RAW); s.connect(('<VmId>', '0000c350-facb-11e6-bd58-64006a7986d3')); s.sendall(b'ping'); print(s.recv(4))"
```

## 8. C2：单应用 WinUI 3 窗口

C2 建在 C1 之上：`0x5753` 控制连接只负责握手、安装、窗口、焦点、几何和输入；画面使用独立的 `0x5754` H.264 流。当前可 resize 单窗协商协议 v1.3（动态几何继承 v1.2），固定基线仍可与旧 v1.1 兼容；格式见 [宿主桥协议](protocol.md)。

**[WSL]** 准备覆盖层与来宾产物：

```bash
cd "$WSA_REPO"
AOSP_SOURCE_ROOT="$HOME/aosp/src" bash tools/stage-aosp-overlays.sh
cd "$HOME/aosp/src"
source build/envsetup.sh
lunch aosp_hyperv_x86_64-cp4a-userdebug
export GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2
m WsaBridge WsaDexProbe selinux_policy -j4
m -j4
OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/C2 WSA_PACKAGE_OVERWRITE=1 \
  bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

正常源改动不需要以下恢复选项。如果一次正在运行的 Soong 构建写出旧产物后，暂存目录中的源码内容已是新版本但 mtime 却更旧，可只在下一次 staging 时设置：

```bash
WSA_OVERLAY_FORCE_MTIME=1 AOSP_SOURCE_ROOT="$HOME/aosp/src" \
  bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
```

**[Windows 管理员]** 构建并冷启动验收：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-hyperv-c2.ps1 `
  -ObserveWithAdb `
  -Cleanup
```

脚本创建 4-vCPU、4 GiB 的 `WsaHyperVC2` Gen 2 VM，先等 `WSA_HYPERV_ANDROID_BOOT_COMPLETED`（首次 cold boot 可达 1800 秒），再构建：

```text
WinUI 3 Window
+ C++/WinRT
+ SwapChainPanel
+ D3D11 / DXGI composition swap chain
+ Media Foundation 硬件 H.264 MFT
```

C2 验收按顺序执行：

- Socket 阶段不启动 ADB；
- 协议 1.2 握手，安装 `WsaDexProbe.apk`；
- `OpenApp` 建立 `720x1280 @ 320 dpi` 的私有可信虚拟显示器，并确认 `displayId != 0`；
- 在 `0x5754` 收到 codec/config/keyframe，Microsoft H.264 MFT 使用 DXVA/D3D11 输出 NV12 纹理；
- 等首帧并稳定 3 秒后，把指针送到 probe 的 EditText，探针记录 `C2_POINTER_OK`；
- 以 `KeyEvent` 发送 `C2_OK`，探针记录 `C2_TEXT=C2_OK`；
- 连续采样 10 秒，记录 fps、丢帧、端到端延迟/P95、硬件解码证明和 PNG；
- `CloseWindow` 后确认 task、虚拟显示器和流均为 0；
- 之后才用 ADB 只读确认 installer、SELinux 域、输入日志和 AVC 数量。

如果当前 Windows 工作区放不下请求的 `720x1280`，宿主先以 WinUI 首次稳定客户区为准并记录 `initial_winui_client=...`；此时 `OpenApp` 会收到实际客户区而不是让 DWM 自动裁切固定尺寸。原性能基线只在可容纳 720x1280 的工作区比较。

脚本保持固定的 720x1280 性能口径。人工运行 `wsa-c2-window.exe` 时可用原生 Windows 边框 resize、最大化和 restore；每次最终物理客户区都经过 `FitDisplaySize`，按原比例向下量化到 16 像素边界，guest/source 单边不超过 2560、总像素不超过 4,194,304，然后通过 `UpdateGeometry` 改变 Android display、编码器与视频连接。D3D backbuffer 仍使用完整物理 HWND 尺寸，因此 `3840x2054` 最大化可以由 `2560x1360` guest 流无黑边拉满；DXGI 还应用 inverse `CompositionScale`，避免 WinUI 在物理 backbuffer 上再做 150%/200% 缩放。Android density 不由 Windows host DPI 重新计算，而保持初始值；跨 monitor 只改变物理/guest 像素几何。raw HWND 每秒兜底一次，防止 maximize/presenter 事件丢失；新代首帧最多等待 90 秒，完整 geometry transition 最多 180 秒。验收 resize 后必须在 ADB 日志看到 `C3_GEOMETRY` 的真实新尺寸与方向，并确认新 `StreamHello.geometryVersion`、首帧、输入坐标和 task/display 身份继续匹配；同时比较 `--screenshot` 与 `PrintWindow` 客户区，最佳位移必须为 `(0,0)`，否则仍算可见画面裁切。

显示器拓扑变化的最小软件回归同时使用 `--composition-scale-test` 和
`--cross-dpi-test`：前者不依赖测试机当时连接几块屏幕，在同一个 DXGI
composition swapchain 上依次写入 1.0x、1.5x、2.0x 对应的 inverse matrix，
调用 `GetMatrixTransform` 逐项校验后恢复真实 scale；后者执行真实 HWND
小幅 resize/restore，验证 Android density 不变、geometry version 递增、每代有
新帧且 display/task 身份不变。真实跨屏移动仍需额外记录
`GetDpiForWindow`、`host_output`、`composition_scale_updated`、geometry
version 和 visible/backbuffer 对齐结果；关闭/插入显示器导致窗口自动从
不存在的 monitor 回到主屏时同样必须保持 `Responding=True`。

预期 `C:\ProgramData\WsaHyperV\C2\c2-summary.txt` 至少包含：

```text
adb_processes_during_socket_phase=0/0
display_id=2
hardware_decode=true
presented_fps=30.900
drop_rate=0.000
end_to_end_p95_ms=27.194
observer_pointer=True
observer_text=True
observer_virtual_displays_after_close=0
observer_probe_tasks_after_close=0
observer_bridge_avc_denials=0
result=PASS
```

这些数是 2026-12-26 当前机器的实测值，刷新硬件或改变编码器后必须重新测，不能把固定数字复制为结果。宿主窗口详细参数和构建方式见 [C2 README](../host/src/wsa-c2-window/README.md)。

## 9. C3：双窗口与窗口生命周期

C3 使用协议 v1.3。`0x5753` 仍只有一条控制连接；每个 `WindowRuntime` 拥有独立 `windowId`、Android virtual display、`0x5754` 视频连接、HWND、D3D11/MFT 解码器和输入状态。resize 只替换发生变化窗口的 encoder Surface/视频流，不重建 task 或 display。

**[WSL]** 在完成第 8 节的覆盖层暂存和产品构建后，生成独立 C3 包：

```bash
cd "$WSA_REPO"
AOSP_SOURCE_ROOT="$HOME/aosp/src" bash tools/stage-aosp-overlays.sh
cd "$HOME/aosp/src"
source build/envsetup.sh
lunch aosp_hyperv_x86_64-cp4a-userdebug
export GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2
m WsaBridge WsaDexProbe -j4
m -j4
OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/C3 WSA_PACKAGE_OVERWRITE=1 \
  bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

**[Windows 管理员]** 从干净 VHDX 冷启动：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-hyperv-c3.ps1 `
  -ObserveWithAdb `
  -Cleanup
```

脚本创建 6-vCPU 的 `WsaHyperVC3`，构建宿主，先后打开 `WsaDexProbe/.MainActivity` 和 `.LockedActivity`：

- 验证两个 HWND、两个不同 display 和两条硬件解码流；
- 分别输入 `C3_ONE` 与 `C3_TWO`，只允许当前窗口收到；
- 把响应式窗口改为 `896x704`、`592x896`，把锁竖屏窗口改为 `896x592`，必须从来宾日志看到真实像素/方向变化；
- 最大化、无边框全屏和恢复都发送最终客户区几何，而不是只缩放 swap chain；
- 最小化后恢复，首个窗口 task 仍存在；关闭窗口 1 后窗口 2 仍能接收 `C3_SURVIVOR`；
- 最终确认两个 virtual display 和两个 probe task 都为 0，Socket 阶段 ADB `0/0`。
- 最后一次 resize/restore 后先稳定 10 秒，再做 10 秒双窗性能采样；6 vCPU 是两路 guest 软件 H.264 编码器达到 20 fps 门槛的 C3 验收配置，C2 单窗 4-vCPU 基线不变。

预期摘要位于 `C:\ProgramData\WsaHyperV\C3\c3-summary.txt`，截图分别为 `c3-window1.png`/`c3-window2.png`，完整 host 和 observer 日志为 `c3-host.log`/`c3-adb-observation.log`。当前机器只有一块宿主显示器时，跨显示器 DPI 切换按未验证记录；不得从单屏 DPI 值推断跨屏结果。

## 10. D1：`user` 发行镜像与 userdata 替换

D1 只用真实 Hyper-V 验收；不得用 Cuttlefish、ADB 或只检查 build property
代替发行结果。先在 WSL 准备覆盖层和运行时补丁：

```bash
AOSP_SOURCE_ROOT=~/aosp/src bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
AOSP_SOURCE_ROOT=~/aosp/src bash "$WSA_REPO/tools/apply-aosp-runtime-patches.sh"
cd ~/aosp/src
source build/envsetup.sh
lunch aosp_hyperv_x86_64-cp4a-user
export GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2
WSA_RELEASE_KEY_DIR="$HOME/aosp/src/out/wsa-release" \
bash "$WSA_REPO/tools/prepare-wsa-release-key.sh"
export WSA_RELEASE_CERTIFICATE=out/wsa-release/platform
m installclean
m -j8
m WsaDexProbe WsaNativeProbe WsaWebViewProbe -j4
AOSP_SOURCE_ROOT=~/aosp/src bash "$WSA_REPO/tools/audit-hyperv-release.sh"
```

签名私钥只位于 AOSP `out/`，不会进入仓库，也不复制进 VHDX。这个随机 D1 validation key 让 raw build 标为 `dev-keys`，只证明自有 key 下
`user` 构建与替换流程；AOSP 对 target-files 后签名才产生 `release-keys`，真正发行必须
替换为受保护的外部 platform key，不能把本地 validation key 公开或提交。

验收包只把三类 APK 放在宿主目录，guest image 默认仍无 ADB；发行包完全不放
host ADB 或 probe APK。分别生成初始、替换和独立回归包：

```bash
OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/D1 \
WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 \
WSA_PACKAGE_INCLUDE_TEST_APKS=1 \
WSA_PACKAGE_OVERWRITE=1 \
bash "$WSA_REPO/tools/package-hyperv-aosp.sh"

OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/D1-Update \
WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 \
WSA_PACKAGE_INCLUDE_TEST_APKS=0 \
WSA_PACKAGE_OVERWRITE=1 \
bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

在 D1 初始包和替换包的 `manifest.txt` 中必须有
`product=aosp_hyperv_x86_64-cp4a-user`、`include_dev_tools=0`，目录中不能出现
`host-tools\adb.exe`。**[Windows 管理员]** 从提升权限终端运行：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-hyperv-d1.ps1 `
  -WorkRoot C:\ProgramData\WsaHyperV\D1 `
  -ReplacementWorkRoot C:\ProgramData\WsaHyperV\D1-Update `
  -Cleanup
```

脚本只使用 Host Bridge/HVSock、COM1 和 Windows 截图，不启动 ADB。它先验证
TCP 5555 不可连接，再分别打开 DEX、JNI、WebView；DEX 可见层的 amber marker
只会在 `Build.TYPE=user`、应用非 debuggable、hardware feature audit 与网络均
通过时出现。随后 VM 关闭，替换 system VHDX 的只读 OS 分区 `1–9`，保留
`10=metadata`、`11=misc`、`12=frp` 和第二块原 data VHDX。不能用整文件
`Copy-Item` 覆盖 system VHDX：FBE key 位于 `metadata`，整盘覆盖会让 userdata
仍保留但无法解密。第二次 DEX 的 marker 必须变为 green，表示 `run=2`
从同一 userdata 读出。

最后各自重新打包 D1-C1 与 D1-C3（避免启动过的 VHDX 触发哈希保护），并只走
Socket 阶段，不加 `-ObserveWithAdb`：

```bash
OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/D1-C1 \
WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 \
WSA_PACKAGE_INCLUDE_TEST_APKS=1 \
WSA_PACKAGE_OVERWRITE=1 \
bash "$WSA_REPO/tools/package-hyperv-aosp.sh"

OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/D1-C3 \
WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 \
WSA_PACKAGE_INCLUDE_TEST_APKS=1 \
WSA_PACKAGE_OVERWRITE=1 \
bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-hyperv-c1.ps1 `
  -VmName WsaHyperVD1C1 `
  -WorkRoot C:\ProgramData\WsaHyperV\D1-C1 `
  -Cleanup

powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-hyperv-c3.ps1 `
  -VmName WsaHyperVD1C3 `
  -WorkRoot C:\ProgramData\WsaHyperV\D1-C3 `
  -Cleanup
```

完成后另打一次只含 VHDX/boot 文件的 D1-Release 包。C3 性能与输入/生命周期
门槛沿用第 9 节；D1 还必须保留 `d1-summary.txt`、Native/WebView 截图、
replace 前后的 AMBER/GREEN DEX 截图和两份 COM1 日志。

```bash
OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/D1-Release \
WSA_PACKAGE_INCLUDE_DEV_TOOLS=0 \
WSA_PACKAGE_INCLUDE_TEST_APKS=0 \
WSA_PACKAGE_OVERWRITE=1 \
bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

## 11. E1：GPU-P Android 硬件渲染

E1 需要 Windows 11 完整 Hyper-V、`Get-VMHostPartitionableGpu` 至少返回一个
可用 partitionable GPU，以及与宿主 driver 版本完全相同的本机
`dxg_on_android.cab`。脚本校验锁定 SHA-256；不要把其他 WSA/WSL 驱动包
改名冒充，也不能关闭 SELinux。

先在 **[WSL]** 注入运行时补丁和 GPU-P inputs，再构建内核。内核脚本只在
构建期间向 AOSP 内核源树注入 WSL `dxgkrnl`，完成或失败时都会恢复 pristine
源码：

```bash
export WSA_REPO=/mnt/c/Users/<you>/source/repos/wsa
export AOSP_SOURCE_ROOT=$HOME/aosp/src
export WSA_GPU_P=1

bash "$WSA_REPO/tools/stage-aosp-overlays.sh"
bash "$WSA_REPO/tools/apply-aosp-runtime-patches.sh"
WSA_KERNEL_CLEAN=1 \
WSA_KERNEL_OUT=$HOME/aosp/kernel/out-hyperv-e1 \
bash "$WSA_REPO/tools/build-hyperv-aosp-kernel.sh"
bash "$WSA_REPO/tools/stage-hyperv-gpu-driver.sh" --verify
```

随后以同一个环境构建完整 `userdebug` 产品和三个探针：

```bash
cd ~/aosp/src
source build/envsetup.sh
lunch aosp_hyperv_x86_64-cp4a-userdebug
export GOMEMLIMIT=8GiB GOGC=50 GOMAXPROCS=2 WSA_GPU_P=1
m installclean
m -j4
m libdxg WsaNativeProbe -j4
bash "$WSA_REPO/tools/verify-aosp-tree.sh"
```

打包时也必须设置 `WSA_GPU_P=1`。打包脚本会拒绝缺少
`vendor/lib64/hw/vulkan.nexus.so`、`libdxg`、IGC/GMM、Nexus/ODM manifest 或
包含 `dxgkrnl` 的 kernel manifest 的输出：

```bash
OUTPUT_DIRECTORY=/mnt/c/ProgramData/WsaHyperV/E1 \
WSA_PACKAGE_OVERWRITE=1 \
WSA_GPU_P=1 \
bash "$WSA_REPO/tools/package-hyperv-aosp.sh"
```

**[Windows 管理员]** 从提升权限终端停止 WSL 后运行：

```powershell
wsl --shutdown
powershell.exe -NoProfile -ExecutionPolicy Bypass `
  -File tools\probe-hyperv-e1.ps1 `
  -WorkRoot C:\ProgramData\WsaHyperV\E1 `
  -Cleanup
```

脚本从 `Get-VMHostPartitionableGpu` 选择 Intel Arc adapter，给独立 4-vCPU
Gen 2 VM 设置 3 GiB low / 32 GiB high MMIO、guest-controlled cache，
写入 Min/Optimal/Max GPU budget 后添加 `VMGpuPartitionAdapter`，并验证
`/dev/dxg` 的 VMBus driver。
Native probe 必须把 Gralloc `AHardwareBuffer` 导入 Nexus Vulkan、提交真实
GPU clear，再通过 ANGLE/GLES 显示画面；应用与 SurfaceFlinger 的 `/proc/*/maps`
都必须含 `vulkan.nexus.so` 与 `libdxg.so`，且 AVC 为 0。证据位于
`E1\e1-summary.txt`、`e1-native.png`、两份 process maps、adapter、COM1、dmesg、
logcat 和 SurfaceFlinger dump。只有这些硬件证据全部满足才可标 E1 通过。

当前 2026-12-28 实测仍停在 Gralloc/AHardwareBuffer 边界：宿主 PCI、guest
`PCI_HYPERV`、`/dev/dxg`、D3DKMT adapter/device 与 boot-completed 已通过，
但 Cros/Minigbm native fd 不是 dxg shared-resource fd；`0xc0284741`
`QueryResourceInfoFromNtHandle` 收到 EINVAL 后 Nexus 在多个 Android
RenderThread SIGSEGV。诊断只能证明私有 GPU-P 路径，不能把 E1 标为通过。

E2 当前没有受支持的通用宿主 import ABI：`D3DKMTShareObjectWithHost` 是
VAIL/host proxy 的保留 process-handle 契约，Nexus 不调用它，不能从普通 Windows
进程打开 guest Surface。它保持阻塞/未验证，不用 C3 的 H.264 路径冒充零拷贝。

## 12. 日常启动与连接

**[Windows 管理员]** 在 Hyper-V 管理器中启动 `WsaHyperVB2`，或执行：

```powershell
Start-VM -Name WsaHyperVB2
```

VMConnect 窗口只显示 Hyper-V 标志属于正常现象；当前构建的 Android 不在 VMConnect 控制台上绘制画面。日常 VM 使用的是打包时的镜像：2026-12-25 打包的 `B2` 不含来宾代理和锁屏默认值；需要时按第 6 节重新打包到 `B2`（会覆盖其数据盘）。用 ADB 判断是否启动完成（启动后约 1–2 分钟）：

```powershell
$adb = 'C:\ProgramData\WsaHyperV\B2\host-tools\adb.exe'
$adapter = Get-VMNetworkAdapter -VMName WsaHyperVB2 | Where-Object SwitchName -eq 'Default Switch' | Select-Object -First 1
$mac = ($adapter.MacAddress -replace '[-:]', '').ToUpperInvariant()
$ip = (Get-NetNeighbor -InterfaceAlias 'vEthernet (Default Switch)' -AddressFamily IPv4 |
    Where-Object { ($_.LinkLayerAddress -replace '[-:]', '').ToUpperInvariant() -eq $mac } |
    Select-Object -First 1).IPAddress
& $adb start-server
& $adb connect "${ip}:5555"
& $adb -s "${ip}:5555" shell getprop sys.boot_completed   # 预期 1
& $adb -s "${ip}:5555" shell getenforce                   # 预期 Enforcing
```

查看画面时先在来宾截图再拉取，不要用 PowerShell 重定向二进制输出：

```powershell
& $adb -s "${ip}:5555" shell screencap -p /data/local/tmp/screen.png
& $adb -s "${ip}:5555" pull /data/local/tmp/screen.png .
```

## 12. 迭代：改了什么，就重跑什么

| 改动 | 重新执行 |
|---|---|
| `aosp-overlays/`（产品 mk、BoardConfig、init、fstab、sepolicy、测试 APK、`wsa-bridge`） | 第 3 节 → `m -j4`（必要时加探针 APK）→ 打包 → B2、C1、C2、C3 验收 |
| 来宾代理或 [宿主桥协议](protocol.md) | 两端与协议文档同一提交修改 → 第 3 节 → `m -j4` → 打包 → C1、C2、C3 验收 |
| 只改宿主 `host/` | C1 验收（脚本会重新构建 `wsa-hostctl`） |
| C2 的 WinUI 3、`SwapChainPanel`、D3D/DXGI、解码或输入代码 | C2 功能验收，并按 [验收手册](verification.md#c2画面与宿主呈现基线) 记录同场景性能基线；后端替换不能绕过 C1 |
| C3 的多窗口、几何、AppWindow presenter 或输入代码 | C3 双窗/生命周期验收，并重跑 C2 性能与 C1 控制回归 |
| `OpenApp` 可见等待或 `LAUNCH_TIMEOUT` | C2/C3 冷启动，确认 4-vCPU 下 task 可见等待在宿主 30 秒请求上限内完成 |
| `tools/apply-aosp-runtime-patches.sh` | 第 3 节 → `m -j4` → 打包 → B2、C1、C2 验收 |
| D1 产品包、feature、`user` 属性或发布打包选项 | `m installclean` → `m -j4` → release audit → D1、C1、C3，无 ADB |
| 从产品中移除包或文件 | 构建前先执行 `m installclean`；构建后检查 `installed-files.txt` 与最终镜像，避免陈旧文件被重新打包 |
| 内核配置（`build-hyperv-aosp-kernel.sh`） | 内核 → `m -j4` → 打包 → B2 与 C1 验收 |
| 分区、GRUB 或内核命令行（`package-hyperv-aosp.sh`） | 打包 → B2 与 C1 验收 |
| Windows 验收脚本或 `tools/WsaHyperV.psm1` | B2、C1、C2 与 C3 验收 |
| `repo sync` 或更换源码标签 | 第 2 节重新生成并提交锁定 manifest → 第 3 节 → A2、B2、C1、C2 全量重建及全部验收 |

改动会影响 Soong 产品变量时（例如 `BoardConfig.mk` 中的 sepolicy 目录、`PRODUCT_PACKAGES`），会触发完整的 Soong 重新分析：本机约 30 分钟，`soong_build` 峰值约 19 GiB。只改 `PRODUCT_*_PROPERTIES` 一类 Kati 变量时，只重新生成 Kati，全量 `m -j4` 约 3.5 分钟（C1 加入锁屏默认值时实测 03:24）。只改 Java 源码、`.te` 文件或 prebuilt 文件内容时也不会重新分析，增量构建约 5 分钟。

重新验收前删除旧 VM（`Remove-VM` 不删除 VHDX 文件）：

```powershell
Stop-VM -Name WsaHyperVB2 -TurnOff -Force -ErrorAction SilentlyContinue
Remove-VM -Name WsaHyperVB2 -Force
```

- VHDX 被启动过一次后就会写入 FRP、metadata 和 userdata，不再与 `SHA256SUMS` 一致；冷启动验收前必须重新打包。重新打包到 `B2` 会覆盖日常使用的数据盘；需要保留时用第 6 节的独立目录与独立 VM 验收。
- 提交前运行 `tools/verify-aosp-tree.sh`，并在 [交接记录](status.md) 追加实际命令、结果和证据位置。

## 13. 产物的可重复性边界

| 产物 | 相同输入重复生成时 |
|---|---|
| Android 分区（system、product、system_ext、vendor、各 dlkm、ODM、misc、FRP）与 userdata | 逐字节相同 |
| `BOOTX64.EFI`、`grub.cfg`、`initramfs.cpio`、`vmlinuz`、`adb.exe`、APK | 逐字节相同（与 B2 验收包一致） |
| VHDX 文件、ESP、`metadata` 分区、GPT 头部 | 每次不同：包含 FAT 卷 ID、ext4 UUID、GPT GUID 等随机或时间值 |
| 内核源码 Gitiles 归档 | 每次下载字节不同（文件 mtime 为生成时间），内容相同；因此按 Git tree 校验 |
| 内核 `bzImage` | 配置与 `System.map` 相同；镜像字节不同，因为版本横幅包含构建序号（`.version`）、构建时间和 `user@host` |
| 测试 APK | 取决于 overlay 文件的行尾。B2 首次验收时 Windows 工作副本中的 12 个 overlay 文件为 CRLF，因此当时的 Native/WebView APK 与现在由 LF 源码生成的不同；DEX APK 相同。当前 LF 状态已重新通过 B2 验收 |
| 用户级工具 | 未锁定版本，取 Ubuntu 26.04 仓库当前版本。已验证版本：GRUB `2.14-2ubuntu2.1`（`grub-efi-amd64-bin` `2.14-2ubuntu1`）、qemu-utils `1:10.2.1+ds-1ubuntu3.4`、dosfstools `4.2-1.2build1`、mtools `4.0.49-1`、libdw `0.194-4`、pahole `1.31-2ubuntu1` |

判断是否一致时，比较 `SHA256SUMS` 中的非 VHDX 项以及 `manifest.txt` 的 `system_sha256` / `vendor_sha256`，不要直接比较 VHDX 哈希。

## 14. 故障与经验

| 现象 | 原因 | 处理 |
|---|---|---|
| `repo sync` 卡在大型 pack，或代理连接中断 | 经代理的长连接不稳定 | 强制 HTTP/1.1、降低并发；仍失败时用归档恢复工具（第 2 节） |
| Soong 分析阶段被 OOM 杀死 | 未裁剪模块图需要 50 GiB 以上内存 | 裁剪；将 WSL 调整到 30 GB 内存 / 20 GB swap；设置 `GOMEMLIMIT` |
| `-j8` 下大量 swap、R8 长时间不推进 | 8 个 Java/R8 进程约 22 GiB RSS，加上 Siso 后耗尽内存 | B2 使用 `-j4`；`-j2` 不 swap 但明显更慢 |
| Hyper-V 启动报 `0x8007000E` | WSL 占用宿主内存 | 执行 `wsl --shutdown` 后重试 |
| VMConnect 只显示 Hyper-V 标志 | Android 不向该控制台输出画面 | 用 ADB 的 `sys.boot_completed` 和截图判断 |
| 来宾访问宿主 vEthernet/WLAN 地址的 HTTP 超时 | 本机 Default Switch/HNS 拓扑；临时防火墙规则无效 | 网络探针默认使用宿主默认路由下一跳；可用 `-NetworkProbeUrl` 覆盖 |
| PowerShell 5.1 下 `adb connect IP` 被合成一个参数 | `ValueFromRemainingArguments` 合并逗号列表 | 以真实 `string[]` 传参，读取退出码和 stderr |
| 重启时 `adb reboot` 返回 `255` | 传输连接按预期断开 | 以重连后的 `get-state` 与 `sys.boot_completed` 判定 |
| SurfaceFlinger 反复重启，报 `gralloc-mapper is missing` | 删除上游 graphics sepolicy 时丢失 `same_process_hal_file` 标签 | 保留 Hyper-V 产品中的 HWC/minigbm 标签，并将 `card0` 标为 `gpu_device` |
| `media.swcodec` 在 `C2AllocatorIon::setUsageMapper` 崩溃 | 缺少 `/dev/dma_heap/system`，回退到不存在的 `/dev/ion` | 内核内置 `DMABUF_HEAPS_SYSTEM` |
| 冷启动偶发找不到 `/system`/`/metadata`，串口显示 `sda`/`sdb` 反转 | Hyper-V storvsc 异步探测两个 SCSI LUN，块设备枚举顺序无保证 | GPT 固定 PARTLABEL；fstab 只用 `/dev/block/by-name/*`；`apply-aosp-runtime-patches.sh` 让 init 把 Hyper-V VMBus SCSI 分区同步到全局 by-name |
| 双窗口中某一路收帧但不解码，或 resize 后 MFT 卡住 | 软件 H.264 对非 16 对齐尺寸做 macroblock padding；Microsoft H.264 MFT 可能返回 `MF_E_INVALIDMEDIATYPE` 或不输出 | C3 宿主把 guest 编码尺寸量化到 16 的倍数；已匹配 NV12/尺寸的格式变化视为已生效；不让单一路 MFT 异常终止进程 |
| resize 首个指针/键盘事件被 `InputManager` 拒绝 | Android WindowManager 已换 Surface，但新配置/UID target 尚未稳定 | guest 对 transient `INPUT_REJECTED` 最多重试 3 次；host 等新视频代际首帧呈现后才解除输入门控 |
| BootControl HAL 失败 | FRP 与 misc 共用分区 | FRP 使用独立 PARTLABEL `frp` |
| 已删除的 APK/APEX 仍在镜像中 | `out/` 中残留旧安装文件 | 执行 `m installclean`，并核对最终镜像 |
| 内核源码校验失败 | 源码被修改或归档损坏 | 删除缓存归档与源码目录后重新运行内核脚本 |
| 从 `/mnt/c` 运行脚本时报 `$'\r'` | 脚本被检出为 CRLF | 依靠 `.gitattributes`；不要关闭仓库的 LF 规则 |
| `verify-aosp-tree.sh` 报 `aosp-overlays/ contains CR line endings`，或 APK 哈希与上次不同 | `aosp-overlays/` 在 Windows 工作副本中变成 CRLF，再被 rsync 进 AOSP。`.gitattributes` 只在检出时转换，不会改写已在工作副本中、由 Windows 编辑器写成 CRLF 的文件 | 用 `git ls-files --eol aosp-overlays` 检查，`w/` 列必须为 `lf`；转换为 LF 后重新暂存 overlay 并重建。不要用 PowerShell `Out-String` 判断行尾，它会自行加 CR |
| 以 `\| Tee-Object` 等管道运行 B2 探针时，脚本已写出结果但外层命令不返回 | `adb start-server` 留下的 `adb fork-server` 继承了输出句柄 | 探针现在会在结束时停止自己启动的 ADB 服务；旧版本需按 PID 停止残留的 `adb.exe` |
| 内核脚本报归档 SHA-256 不符 | 旧版脚本按归档字节校验，而 Gitiles 每次重新生成归档 | 使用当前脚本，按上游 commit 的 Git tree 校验 |
| 构建报 `neverallow check failed ... domain.te ... vsock_socket (create bind connect accept)` | AOSP 只允许 AVF 服务使用 vsock，其访问策略针对 Android 托管的 VM | 来宾代理是 Android 作为来宾与宿主通信，与 goldfish、Trusty 相同；只给 `wsa_bridge_app` 加 `unconstrained_vsock_violators`，且不授予 `connect` |
| `OpenApp` 返回 `LAUNCH_FAILED ... started but is not visible (sleeping=true ...)` | Android 锁屏正在显示，默认显示器处于 sleeping，新 Activity 被立即暂停 | 产品已设 `ro.lockscreen.disable.default=true`，但它只对全新 userdata 生效；旧数据盘需重新打包，或在开发镜像上执行一次 `locksettings set-disabled true` |
| 宿主连接一直等到超时（`WSAETIMEDOUT 10060`） | 来宾端口无人监听：代理尚未启动或已崩溃；Hyper-V 不会立即拒绝 | `wsa-hostctl` 每次以 3 秒连接超时重试；超时仍连不上时用 ADB 查看 `logcat -s WsaBridge` |
| 宿主连接立即报 `WSAEACCES (10013)` | 非管理员令牌 | 在提升权限的 PowerShell 中运行 |
| 在开发 VM 上执行 `adb root` 后 `device offline` / `error: closed` | adbd 以 root 重启，TCP 连接断开 | `adb disconnect` 后重新 `adb connect` |
| 用 `grep -c` 统计 logcat 中的 AVC 时始终得到 1 | 匹配到了 adbd 记录的这条 grep 命令本身 | 用带方括号的模式，例如 `grep '[a]vc: *denied'` |
| 由 `powershell.exe` 运行的脚本向 `adb shell` 传带双引号的命令时，来宾报 `grep: *denied: No such file or directory`，计数为 0 | Windows PowerShell 5.1 不转义原生命令参数中的双引号，参数在 Windows 侧就被拆开，`adb` 再用空格拼接 | 远端命令里只用单引号；不要把这种 0 当作“没有拒绝” |
| C2 宿主在安装 APK 时出现 `0xc00000fd` stack overflow | 工作线程栈约 1 MiB，却在栈上分配了 1 MiB APK chunk | 发送 chunk 使用堆 `vector`；系统线程不要承载 MB 级临时缓冲 |
| Overlay 源码已更新，但 WsaBridge APK 中仍有旧字符串或旧行为 | 正在运行的 Soong 分析在源码修改后写出旧产物，恢复 mtime 的 staged 源码比旧产物更早 | 当前 staging 使用 checksum/不保留 mtime；只在复苏旧缓存时用 `WSA_OVERLAY_FORCE_MTIME=1` 强制下一次重建 |
| `MediaCodec` 找不到 `video/avc`，或 AVC 中出现 `media.player` / `media.resource_manager` 拒绝 | `WsaBridge` 不是 `platform_app_all`，缺少标准 platform app 的 media service `find` | 只添加 `mediaserver_service` 的查找；不要扩大到整个 platform-app 域 |
| MediaCodec 配置返回空消息或 `0xffffffea BAD_VALUE` | 日志可能隐藏旧 `prepend-sps-pps-to-idr-frames` 或其它不被 C2 软件 H.264 编码器支持的配置 | 精确检查已编入 APK 的字节串并查看 `CodecException.errorCode/diagnosticInfo`；软件编码器只配置支持的 Surface 参数 |
| Windows C2 报 `E_INVALIDARG` 配置 H.264 DXVA | `CODECAPI_AVDecVideoAcceleration_H264` 和 `AVLowLatencyMode` 是 UINT32/DWORD，不是 `VT_BOOL` | 设置 `VARIANT` 为 `VT_UI4`，值 1；再读取确认 |
| Microsoft H.264 MFT 报 `E_NOINTERFACE` 或在 `NotifyBeginStreaming` 崩溃 | 直接 QueryInterface `IMFAttributes`，或在设置 input/output type 前通知开始流 | 用 `IMFTransform::GetAttributes`；读取只读 `MF_SA_D3D11_AWARE`；先设置 D3D manager、input/output type，再发 streaming 消息 |
| C2 能收到 H.264，但 `ProcessOutput` 卡住或解码帧数为 0 | 异步 MFT / 输出 sample 生命周期处理成同步，或在格式变化 `0x100` 时误判为 `NO_SAMPLE=0x300`；`NO_SAMPLE` 与 `FORMAT_CHANGE` 不能只做位掩码 | 读取 `MF_TRANSFORM_ASYNC` 并启用 `ASYNC_UNLOCK`；按 `NeedInput`/`HaveOutput` 事件处理；格式变化先 accept new output type，只有精确 `dwStatus==NO_SAMPLE` 才返回 |
| C2 画面流连接约 5 秒后报 `WSAECONNABORTED 10053` | AF_HYPERV 的 `SO_RCVTIMEO` 与 TCP 不同，空闲超时会中止连接 | 视频流使用阻塞 recv，`Stop()` 显式关闭 socket 唤醒线程 |
| 宿主关闭窗口或验收进程后留下高 CPU `wsa-c2-window` | MFT/WinUI 对象和派生线程还活着，进程通过 `ExitProcess` 时陷在终止路径 | 先 flush MFT、清队列、关闭视频 socket、join；在 UI apartment reset `VideoPipeline` 后再退出。旧的不可终止诊断进程可在 CDB 中按具体 PID 执行 `.kill`，不要按进程名杀 |
| 首帧存在，但 pointer 不触发 button，键盘没有落到 EditText | task visible 不等于窗口可命中；目标坐标还忽略了 56dp ActionBar | 等首帧并稳定 3 秒；探针 button/EditText 的坐标为 208 px（320 dpi）。pointer down->50 ms->up，之后等 250 ms 再发键 |
| C2 性能出现低帧率或 P95 恶化 | 4/8/16 帧队列和软件 H.264 I-frame burst 没按真实窗口调优；同一时刻还留有旧调试进程 | 当前验证用 4 vCPU + 16 帧实时队列，并在输入完成后清空 warm-up/backlog；先确认 `0/0` ADB 和没有旧 `wsa-c2-window`，再记录同一 10 秒场景 |
| 高 DPI resize/maximize 后右下侧出现黑边或内容被裁切 | WinUI `CompositionScale` 再缩放已经以物理像素创建的 backbuffer；只改 swapchain 大小或 source rect 不能覆盖两个坐标系 | backbuffer 使用真实 HWND 物理客户区，video processor 同时设置 source/destination/output rect；composition swapchain 应用 `1 / CompositionScale`，并由 `CompositionScaleChanged` 更新；用 pre-`Present` PNG 与 `PrintWindow` 校验 `(0,0)` 位移 |
| 跨 DPI resize 后 Android 布局突然变形或静态应用黑屏 | Windows DPI 被二次写入 Android density，并在 display resize 时先移除旧 Surface；静态应用只产首帧，2 秒持续帧健康检查会误杀重启连接 | guest density 保持窗口初始值；先准备新 encoder，再直接原子替换 virtual-display Surface；首帧后只检查 stream/decoder live，连续帧门槛仅用于性能用例 |
| `audit-hyperv-release.sh` 在 `user` 输出发现 adbd/ADB property | product 仍直接或经 Cuttlefish/base_system 继承了开发包 | 只在 `userdebug` 包启用 adbd/TCP；执行 `m installclean` 清除旧 system 输出后再构建，不能把旧 `out/` 文件从 installed list 之外手工包装 |
| D1 DEX marker 一直是红色 | Build 仍非 `user`、APK 为 debuggable、PackageManager 仍宣告禁止的 feature，或网络未返回 200 | 先看串口 `WSA_HYPERV_BUILD_TYPE`，再比较截图中的 releaseType/debuggableApp/featureAudit/network；不要把 UI 截图非空单独当作 D1 通过 |
| D1 去掉 adbd APEX 后 ART zygote 或 system_server 启动时崩溃 | ART 的 JDWP client、system_server 的 ADB pairing 库仍有运行时依赖，R8 还可能删掉 native JNI 要找的 Java class | 用 WSA-only runtime libraries 保持同 SONAME；不恢复 `adbd`。分别检查 `libadbconnection_client.so`、三个 pairing `.so` 和 GNSS JNI target classes |
| D1 marker 文本或颜色没有出现在截图中 | Android overlay child 被 activity 内容或编码第一帧遮挡 | `user` 只把 amber/green marker 放在可见 pointer target 的背景上；`userdebug` 不改变 C2/C3 几何 |
| D1 静态 probe 收到首帧后关闭卡住 | AF_HYPERV 的 `recv` 阻塞，`shutdown()` 不足以唤醒另一线程；若改为 `SO_RCVTIMEO` 又会在空闲时主动中止连接 | 保持视频流阻塞 recv；`CancelReceive()` 用 atomic exchange 后真正 `closesocket`，join 网络线程 |
| D1 替换 system 后 userdata 无法挂载或 DEX marker 仍是 amber | 整盘覆盖替换了 FBE key 所在的 `metadata`，或重建了 data VHDX | D1 runner 只更新 OS 分区 1–9，保留 metadata/misc/FRP 10–12 和同一路径 data VHDX；run 2 的 green marker 是持久化证据 |
| C2 冷启动超过 420 秒 | 首次 APEX/data/FBE 初始化在当前 Hyper-V/I/O 下可达约 12 分钟 | C2 probe 默认 1800 秒；不能用 Cuttlefish 时长代替 |
| `package-hyperv-aosp.sh` 已完成 qemu-img，却卡在 WSL `sha256sum -c SHA256SUMS` 的 D+ 状态 | 对 `/mnt/c` 上的多 GiB VHDX 做第二次 drvfs 哈希时可能长期阻塞在 Plan 9 RPC | 保留脚本已生成的 `SHA256SUMS`；在 Windows 管理员 PowerShell 中用 `Get-FileHash` 独立核对所有项。任何一项不符都不得启动验收，也不得标成打包通过 |

## 15. WHP 活跃主线复现（`aosp_whp_x86_64` + `crosvm` / `gfxstream` + `wsa-daemon` + G1+）

活跃主线全程在启用 `HypervisorPlatform`（`WinHvPlatform.dll`）的 Windows 11 x64 **普通用户（Medium Integrity，无需管理员权限、0 ADB）** 下构建与验收：

### 15.1 导出并构建 Windows WHP 运行时（`crosvm.exe` + `gfxstream_backend.dll` + `libslirp-0.dll` + Release `r8Brain.dll`）

**[WSL]** 从锁定的 AOSP 17 树导出 `crosvm` 与 `gfxstream` 源码到 `%LOCALAPPDATA%\WsaWhp\src`：

```bash
export WSA_REPO=/mnt/c/Users/<you>/source/repos/wsa
AOSP_SOURCE_ROOT=~/aosp/src bash "$WSA_REPO/tools/whp/export-whp-host-sources.sh"
```

**[Windows 普通用户 PowerShell]** 应用仓库内 `runtime-patches/{crosvm,gfxstream}/*.patch`、校验并编译开源 MIT `r8brain-free-src`（`version-6.5`）为 Release `/MT` `r8Brain.dll`（仅依赖 `KERNEL32.dll`），并构建全部运行时到 `%LOCALAPPDATA%\WsaWhp\runtime`（自动经 `dumpbin /dependents` 门控 0 个 Debug CRT DLL/导入）：

```powershell
# 若需通过本机 HTTP/HTTPS 代理首次拉取 r8brain-free-src 源码，可先在当前终端临时设置 $env:HTTPS_PROXY（切勿写入脚本）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\whp\build-whp-runtime.ps1
```

### 15.2 构建并打包 `aosp_whp_x86_64` 来宾镜像（含 `WsaBridge`）

**[WSL]** 暂存 `aosp-overlays/`、校验源码树可复现性，增量或全量构建 `aosp_whp_x86_64` 并打包至 `%LOCALAPPDATA%\WsaWhp\images\c2`：

```bash
cd "$WSA_REPO"
AOSP_SOURCE_ROOT=~/aosp/src bash tools/stage-aosp-overlays.sh
AOSP_SOURCE_ROOT=~/aosp/src bash tools/verify-aosp-tree.sh

cd ~/aosp/src
source build/envsetup.sh
lunch aosp_whp_x86_64-cp4a-userdebug
# 首次全量或切换 PRODUCT_CHARACTERISTICS 时用 m -j8；仅增量更新 WsaBridge/Settings RRO 时：
m -j8 WsaBridge wsa_whp_overlay_settings androidx.window.extensions androidx.window.sidecar systemextimage productimage

cd "$WSA_REPO"
# 默认纯 x86_64 镜像（WSA_ENABLE_ARM64_TRANSLATION=0）：
WSA_PACKAGE_OVERWRITE=1 \
OUTPUT_DIRECTORY="/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/c2" \
AOSP_SOURCE_ROOT=~/aosp/src \
bash tools/package-whp-aosp.sh

# （可选，G4）从用户本地提供的匹配版本（sdk=37）官方 Android x86_64 系统镜像提取并校验 libndk_translation 至仓库外目录，打包启用 ARM64 转译的镜像：
bash tools/import-arm64-translator.sh \
  --input "/path/to/x86_64-37.2_r08-or-system.img" \
  --output ~/aosp/arm64-translator \
  --expected-sdk 37
WSA_ENABLE_ARM64_TRANSLATION=1 \
WSA_ARM64_TRANSLATOR_DIR=~/aosp/arm64-translator \
WSA_PACKAGE_OVERWRITE=1 \
OUTPUT_DIRECTORY="/mnt/c/Users/<you>/AppData/Local/WsaWhp/images/g4" \
AOSP_SOURCE_ROOT=~/aosp/src \
bash tools/package-whp-aosp.sh
```

### 15.3 构建 Windows 原生宿主组件（`wsa-daemon`、`wsa-ctl`、`wsa-window-host`、`wsa-media-bridge`、`wsa-bench-host`、`wsa-hostctl`）

**[Windows 普通用户 Developer PowerShell]**

```powershell
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release
msbuild host\daemon\wsa-daemon.vcxproj /p:Configuration=Release /p:Platform=x64 /m
msbuild host\ctl\wsa-ctl.vcxproj /p:Configuration=Release /p:Platform=x64 /m
msbuild host\media-bridge\wsa-media-bridge.vcxproj /p:Configuration=Release /p:Platform=x64 /m
msbuild host\window-host\wsa-window-host.vcxproj /t:Restore,Build /p:Configuration=Release /p:Platform=x64 /m
msbuild host\bench\wsa-bench-host.vcxproj /p:Configuration=Release /p:Platform=x64 /m
```

### 15.4 运行 WHP Medium Integrity 实机验收与日常交互

启动 WHP 验收前建议先执行 `wsl --shutdown` 释放宿主内存；所有验收脚本若在提升终端启动，会自动通过 `tools\whp\run-as-medium.py` 降权至真实桌面 Medium Integrity（`S-1-16-8192`）执行：

```powershell
wsl --shutdown

# C1 控制通道协议验收（26/26，0 ADB）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-c1.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\c2" `
  -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\c1"

# F3 守护进程、热启与 virtio-balloon 空闲内存回收验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f3.ps1 -SkipBuild

# F4 多点触控与触控笔 / F5 动态网络与隔离代理验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f4.ps1 -SkipBuild
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-f5.ps1 -SkipBuild

# G1 双向剪贴板与受控文件共享（%USERPROFILE%\Downloads\WSA <-> /storage/emulated/0/Download/WindowsShared）验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g1.ps1

# G2 原生音频输出与输入（virtio-snd <-> Windows WASAPI 回放、并发 resize、设备热切、麦克风采集与 Settings 声音页）验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g2.ps1

# G3 Windows 桌面深度集成（开始菜单 .lnk/.ico 同步、无包名 .apk 双击安装、Android 通知 -> Windows Toast 点击直达与卸载清理）验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g3.ps1

# G3b 原生平板大屏双栏（ActivityEmbedding、tablet,nosdcard 特征、动态拖拽折合/展开与平板/手机窗口模式切换）验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g3b.ps1

# G4 ARM64（arm64-v8a）二进制转译（NativeBridge + libndk_translation + GKI binfmt_misc）、纯 ARM64 交互应用与三方同源性能基准（Host Windows x64 / WSA x86_64 / WSA + arm64-v8a）验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g4.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\g4" `
  -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g4"

# G5（基于最新 user 发行态只读 os.img）D1/E1 发行回归与 MSIX 打包/签名/侧载/原地升级保数据/卸载零残留全流程验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-d1.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1" `
  -ReplacementImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1-release" `
  -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g5-d1-release"
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-e1.ps1 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1" `
  -LogDir "$env:LOCALAPPDATA\WsaWhp\logs\g5-e1-release" `
  -NoConsole
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g5.ps1

# H1（MSIX 安装包瘦身与运行时洁净化：0 Debug CRT、userdata.img.gz 流式稀疏解压、WindowsApps < 3.2 GiB、坏包拦截与升级保数据）验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-h1.ps1

# H2（纯 Windows 可选只读扩展盘架构 LocalState\addons\ + EROFS/overlayfs 与在线 ARM64 转译插件，零 WSL 运行时依赖）验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-h2.ps1

# H5（D3D11VA/DXVA 硬件视频解码、Windows 摄像头直通与 XInput/DirectInput 游戏手柄双窗零串扰）验收
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-h5.ps1
```

### 15.5 本地/侧载 MSIX 打包、签名、安装、原地升级与卸载（G5 / H1，100% 只读 `os.img` + 压缩 `userdata.img.gz`）

1. **[WSL]** 按第 4.10 节构建并审计 `aosp_whp_x86_64-cp4a-user`（`audit-whp-release.sh` 8/8 PASS），由 `tools/package-whp-aosp.sh` 导出 `os_readonly=1` 的纯发行镜像包至 `%LOCALAPPDATA%\WsaWhp\images\d1-release`（0 ADB、0 测试 APK；`os.img` 仅含 8 个只读 EROFS 分区，`metadata`/`misc`/`frp` 并入独立稀疏 `userdata.img`）。
2. **[Windows 管理员，仅首次信任本地签名公钥]** 生成仓库外自签名证书（`%LOCALAPPDATA%\WsaWhp\certs\`，严禁落盘于 Git 仓库）并将公钥 `.cer` 导入本机 `LocalMachine\TrustedPeople`：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\msix\new-wsa-dev-cert.ps1 -TrustLocalMachine
```

3. **[Windows 普通用户 Medium Integrity]** 打包并签名瘦身 MSIX 安装包（`build-wsa-msix.ps1` 自动校验 `runtime\` 0 Debug CRT DLL 并将 `4,280 MiB` 空白 `userdata.img` 模板压缩为 `~4.16 MiB` 的 `images\userdata.img.gz`，安装后 `WindowsApps` 体积约 `2.75 GiB`，首次启动流式解压至稀疏 `LocalState\disks\userdata.img`）、侧载安装或原地覆盖升级，使用完可干净卸载：

```powershell
# 打包并 Authenticode SHA-256 签名（输出至 %LOCALAPPDATA%\WsaWhp\msix\WsaWhp_<Version>_x64.msix）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\msix\build-wsa-msix.ps1 `
  -Version 1.10.0.0 `
  -ImageDir "$env:LOCALAPPDATA\WsaWhp\images\d1-release"

# 普通用户权限侧载安装或原地升级（自动停机并无损保留 LocalState 用户数据与开始菜单稳定别名快捷方式）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\msix\install-wsa-msix.ps1 `
  -MsixPath "$env:LOCALAPPDATA\WsaWhp\msix\WsaWhp_1.10.0.0_x64.msix"

# 安装后可直接通过开始菜单 “WSA Android Subsystem” 或任意终端 AppExecutionAlias 操作（0 ADB）：
wsa-ctl.exe preflight
wsa-ctl.exe launcher
wsa-ctl.exe launch com.android.settings --wait-frame
wsa-ctl.exe install-apk "C:\path\to\app.apk"

# 模拟 WHP 未开启引导界面（无需改动宿主 Hyper-V 配置）：
wsa-ctl.exe preflight --simulate-whp-missing
wsa-window-host.exe --simulate-whp-missing

# 彻底卸载并清理 LocalState 与开始菜单快捷方式：
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\msix\uninstall-wsa-msix.ps1
```

### 15.5.1 H2：纯 Windows 可选只读扩展盘与在线 ARM64 转译插件管理（无需 WSL）

纯 `x86_64` MSIX 安装后，无需 WSL 即可通过 `wsa-ctl addon` 在 Windows 侧直接管理位于 `LocalState\addons\`（跨 MSIX 升级自动保留）的可选只读 EROFS 扩展盘（通过 PCI `00:03.0` → `/oem` → 第二阶段只读 `overlayfs` 生效，不改写 `WindowsApps\...\os.img`）：

```powershell
# 查询官方 Google Android 17 x86_64 SDK 目录（自动复用宿主系统代理）与当前扩展状态
wsa-ctl.exe addon catalog
wsa-ctl.exe addon status

# 在线下载官方镜像并构建 arm64-addon.img（必须显式同意许可，--restart 在校验构建完毕后自动停机应用并重启守护进程）
wsa-ctl.exe addon install arm64 --accept-license --restart

# 或从本地已下载的官方 ZIP / system.img 提取构建（完全离线、零 WSL 依赖）
wsa-ctl.exe addon install arm64 --source "$env:LOCALAPPDATA\WsaWhp\downloads\api37_2_system.img" --restart

# 临时停用（保留磁盘镜像）、重新启用或彻底卸载还原纯 x86_64
wsa-ctl.exe addon disable arm64 --restart
wsa-ctl.exe addon enable arm64 --restart
wsa-ctl.exe addon uninstall arm64 --restart
```

### 15.5.2 H3：纯 Windows 可选精简 Google Play + GMS 插件与两阶段内存治理（协议 v1.11，无需 WSL）

与 H2 共享只读 EROFS/`overlayfs` 扩展盘机制（安装 `arm64` 与 `gms` 时自动合并为 `LocalState\addons\active-addons.img` 而不改动 `WindowsApps\...\os.img`）。**认证边界**：开源自签虚拟化环境不支持依赖硬件强认证的 Play Integrity `MEETS_DEVICE_INTEGRITY` / `MEETS_STRONG_INTEGRITY` 与 Widevine L1。**设备序列号合规**：`initrd.img` 的 `#BOOTCONFIG` 不再写死含连字符的旧序列号；`tools/package-whp-aosp.sh` 在 `kernel-cmdline.txt` 提供符合 Android CDD 3.2.2（`^[A-Za-z0-9]{6,20}$`）的回退值 `androidboot.serialno=WSAWHP000001`，而 `wsa-daemon.exe` 首次启动时自动生成并原子持久化每实例 16 位大写字母数字序列号至 `LocalState\disks\device_serial.txt`（如 `WSAWHP...`），供 Google Checkin 与 Play 商店账号登录使用。

```powershell
# 在线从官方 Google Android 17 google_apis_playstore 镜像构建最小 Pico/Core gms-addon.img（必须显式同意许可）
wsa-ctl.exe addon install gms --accept-license --restart

# 或从本地已下载的官方 PlayStore ZIP 离线构建（纯 Windows，0 WSL）
wsa-ctl.exe addon install gms --source "$env:LOCALAPPDATA\WsaWhp\downloads\x86_64-37.2_r08.zip" --restart

# 查询 GMS 状态（进程数、cgroup v2 冻结数、VmRSS / VmSwap、zram0 与上次温恢复延迟）
wsa-ctl.exe gms status
wsa-ctl.exe gms status --package org.example.app

# 单应用 3 态持久化策略（auto | force_on | force_off）与两阶段空闲阈值（单位：秒）
wsa-ctl.exe gms policy org.example.app force_off
wsa-ctl.exe gms policy org.example.app auto
wsa-ctl.exe gms config --freeze-delay 30 --disable-delay 300

# 手动控制（freeze 冷冻+MADV_PAGEOUT 换出，unfreeze 温恢复，disable 0 进程 0 RAM，auto 交回自动治理）
wsa-ctl.exe gms freeze
wsa-ctl.exe gms unfreeze
wsa-ctl.exe gms disable
wsa-ctl.exe gms auto

# 彻底卸载 GMS 插件并还原（不影响已安装的 arm64 插件）
wsa-ctl.exe addon uninstall gms --restart

# 运行完整 H3 验收（普通用户 Medium Integrity，0 ADB，建议先执行 wsl --shutdown）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-h3.ps1
```

### 15.5.3 H4：原生 WinUI 3「WSA 设置中心」、持久化配置与脱敏诊断导出

安装 MSIX 后可通过系统托盘菜单 `"WSA Settings..."`、开始菜单 `"WSA Settings"` 快捷方式、应用启动器工具栏 `"Settings"` 按钮或 CLI 打开暗色高 DPI 4 分页设置中心（扩展插件 / 应用与 GMS 策略 / 性能与内存 / 桌面与系统）：

```powershell
# 打开 WSA 设置中心（可选指定初始分页：addons | apps | performance | system）
wsa-ctl.exe settings
wsa-ctl.exe settings --tab performance
wsa-ctl.exe settings --tab system --screenshot .\wsa-settings-system.png
wsa-ctl.exe settings --close

# 查看或原子修改持久化配置（写入 LocalState\config\settings.json；CPU/内存变更在下次重启生效，空闲回收/窗口模式即时生效）
wsa-ctl.exe config get
wsa-ctl.exe config set --cpus 6 --mem 6144 --idle-reclaim 45 --window-mode tablet

# 导出脱敏诊断日志压缩包（仅含状态快照与运行日志，自动屏蔽私钥/证书与 userdata）
wsa-ctl.exe diagnostics export .\wsa-diagnostics.zip

# 运行完整 H4 验收（普通用户 Medium Integrity，0 ADB，建议先执行 wsl --shutdown）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-h4.ps1
```

### 15.5.4 H5：D3D11VA 硬件视频解码、Windows 摄像头与游戏手柄直通（协议 v1.12）

`wsa-daemon` 启动时自动拉起独立隔离进程 `wsa-media-bridge.exe`（负责承载 Media Foundation / D3D11VA / DXVA 解码与按需摄像头采集，使 `wsa-window-host.exe`、`crosvm.exe`、`gfxstream_backend.dll` 等核心显示/运行时 PE 严格保持 `0` 个 MF/H.264 导入），并通过 `AF_VSOCK` 端口 `22358`（视频解码 Codec2 AIDL `c2.wsa.{avc,hevc,vp9,av1}.decoder`）与 `22359`（虚拟 Camera2 AIDL HAL）向来宾提供服务；手柄轮询（XInput / DirectInput）在 `wsa-daemon` 中走宿主桥协议 v1.12（`kind="gamepad"` / `FastInput kind=4`）且严格按获焦窗口隔离。

```powershell
# 查询或重置硬件视频解码与摄像头状态（含 D3D11VA Surface 计数、平均宿主解码耗时与物理摄像头列表）
wsa-ctl.exe media status
wsa-ctl.exe media reset-stats

# 查询或热切摄像头模式（auto：有实体且授权则直通、否则回退合成；physical；synthetic；disabled）
wsa-ctl.exe camera status
wsa-ctl.exe camera set-mode auto
wsa-ctl.exe camera set-mode synthetic
wsa-ctl.exe camera set-mode disabled

# 查询 XInput/DirectInput 手柄状态，或通过宿主桥向指定获焦窗口测试注入按键/摇杆/焦点切换
wsa-ctl.exe gamepad status
wsa-ctl.exe focus 1 true
wsa-ctl.exe gamepad button 1 a tap
wsa-ctl.exe gamepad axes 1 --lx 0.75 --ly -0.50 --lt 0.80 --fast

# 运行完整 H5 验收（普通用户 Medium Integrity，0 ADB，自动校验 PE 零 MF 导入、H.264 1080p/4K + HEVC 1080p 软硬解对比、Camera2 合成/物理/禁用态抗风暴与双窗手柄零串扰；建议先执行 wsl --shutdown）
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-h5.ps1
```

### 15.6 G6：物理硬件边界核查与复验前置检测

在具备对应物理外设（固定非 DRR 120 Hz 显示器、NVIDIA/AMD 独显或双卡、实体触控/数位笔、多 DPI 双屏）的宿主机上，可先以只读方式运行普通用户硬件拓扑探测脚本（不改动显示设置），确认哪些 G6 子项具备物理测试条件：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-whp-g6-hardware.ps1
```

报告输出至 `%LOCALAPPDATA%\WsaWhp\logs\g6\g6-hardware-audit.json`；任何缺硬件的子项按规范记为阻塞，不得标为通过。

日常启动常驻守护进程与操作剪贴板/共享目录/原生音频（0 ADB）：

```powershell
# 后台启动 wsa-daemon（默认开启 virtio-snd WASAPI 音频回放与麦克风直通；可用 --no-audio 或 --no-audio-capture 关闭）
Start-Process host\daemon\bin\Release\x64\wsa-daemon.exe -ArgumentList "--tray"

# 打开原生应用启动器或直接拉起 Android 应用（默认平板大屏双栏模式，可通过 window-mode 或 --mode tablet|phone 切换）
host\ctl\bin\Release\x64\wsa-ctl.exe launcher
host\ctl\bin\Release\x64\wsa-ctl.exe window-mode status
host\ctl\bin\Release\x64\wsa-ctl.exe launch com.android.settings --wait-frame
host\ctl\bin\Release\x64\wsa-ctl.exe window-mode phone --apply-open
host\ctl\bin\Release\x64\wsa-ctl.exe window-mode tablet --apply-open
host\ctl\bin\Release\x64\wsa-ctl.exe launch com.android.documentsui --width 960 --height 720 --density 200 --wait-frame

# 安装任意本地 .apk（自动解析包名、同步开始菜单快捷方式与 .ico 图标，等价双击 .apk）及卸载清理
host\ctl\bin\Release\x64\wsa-ctl.exe install-apk "C:\path\to\app.apk"
host\ctl\bin\Release\x64\wsa-ctl.exe desktop status
host\ctl\bin\Release\x64\wsa-ctl.exe notifications status
host\ctl\bin\Release\x64\wsa-ctl.exe uninstall org.example.app

# 查看/同步剪贴板与受控共享目录状态、查询或热重绑 WASAPI 音频端点、截取当前窗口零拷贝 GPU 画面、平滑关机
host\ctl\bin\Release\x64\wsa-ctl.exe clipboard status
host\ctl\bin\Release\x64\wsa-ctl.exe shared sync
host\ctl\bin\Release\x64\wsa-ctl.exe audio status
host\ctl\bin\Release\x64\wsa-ctl.exe audio rebind
host\ctl\bin\Release\x64\wsa-ctl.exe screenshot 1 "$env:TEMP\wsa-win1.png"
host\ctl\bin\Release\x64\wsa-ctl.exe shutdown
```

# 实施计划

按依赖顺序执行。任务框仅在 [对应验收](verification.md) 已通过、证据已写入 [交接记录](status.md) 后勾选。

## A. 可重复构建与 Android 对照

- [x] **A1：准备环境、固定源码。** WSL、KVM、Hyper-V、`android-17.0.0_r2` 同步及 revision manifest 已通过；构建选择为 `aosp_cf_x86_64_only_phone-cp4a-userdebug`。证据见 [交接记录](status.md#a1--2026-12-23--通过)。
- [x] **A2：自编 Cuttlefish 和窗口行为探针。** `aosp_cf_x86_64_only_phone-cp4a-userdebug` 严格构建、Cuttlefish 启动、双显示器独立 task、真实配置回调、输入隔离、锁竖屏、纯 DEX、x86_64 JNI 与 WebView 均已通过；官方 host package 混合启动流程由仓库脚本固化。证据见 [交接记录](status.md#a2--2026-12-24--通过)。

A2 已提供 [测试夹具](../aosp-overlays/wsa-tests/README.md)。若 WSL 内存不足以解析未裁剪的全量 AOSP 模块图，只使用 `tools/prune-aosp-for-runtime.sh` 添加可逆的 `.find-ignore`，先排除 CTS、平台测试、测试目录和汽车专用构建配置；保留 Android 运行时、Framework 与虚拟设备生产代码。执行脚本的 `--unprune` 可恢复全量扫描。

### 环境准备

- **WSL 2 构建：** 使用 x86_64 Linux 发行版；把源码和 `out` 放在 WSL 的 Linux 文件系统（例如家目录），不要放在挂载的 Windows 盘上。编译不需要 KVM；运行 Cuttlefish 前要检查当前 Linux 环境的 `/dev/kvm` 是否可用、构建账号是否有权限。WSL 不满足时，可继续在 WSL 编译，改用另一台可用 KVM 的 Linux 主机运行 Cuttlefish。
- **构建内存：** 先以 WSL 当前分配运行并保留 OOM 或内存压力证据；若构建因内存不足失败，可提高 Windows 用户目录下 `.wslconfig` 的 WSL 2 内存上限，执行 `wsl --shutdown` 后再构建。调整值是机器配置，不写进仓库构建脚本；在交接记录中注明调整前后分配和复测结果。
- **源码访问：** Google 等外网服务访问受限时，可使用 Windows 宿主上的 `localhost:1080` 代理。WSL 2 镜像网络模式可先试 `localhost:1080`；默认 NAT 模式下，WSL 的 `localhost` 指向 WSL 自身，需使用实际可达的 Windows 宿主地址，且代理必须监听该地址并限制访问范围。先确认端口提供的是 HTTP 还是 SOCKS5，再为当前会话配置相应代理，验证能访问 `android.googlesource.com` 后同步。

在当前环境先运行仓库检查：

```powershell
# Windows 提升权限终端
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\check-windows-host.ps1
powershell.exe -NoProfile -ExecutionPolicy Bypass -File tools\probe-hyperv-generation2.ps1
```

```bash
# WSL；AOSP_PROXY 只在当前会话设置，不写入构建脚本
AOSP_PROXY=http://localhost:1080 bash tools/check-wsl-build-env.sh
```

在 WSL 或其他 Linux 构建环境的空源码目录开始：

```bash
repo init --partial-clone -u https://android.googlesource.com/platform/manifest -b android-17.0.0_r2
repo sync -c -j8
repo manifest -r -o aosp-manifest.lock.xml
source build/envsetup.sh
# 确定该标签存在的 release config 后再执行：
# lunch aosp_cf_x86_64_only_phone <release-config> userdebug
# m
```

仓库只维护项目自己的产品配置、镜像工具、宿主代码和测试夹具；AOSP 源码在独立构建目录同步。第一次成功构建后，将实际选用的 release config 写入交接记录，不靠猜测固定它。

## B. Hyper-V 启动与 APK 基线

- [x] **B1：UEFI 到早期用户空间。** 专用 `WsaHyperVB1` Gen 2 VM、COM1 串口、GRUB UEFI、Hyper-V 内核、VMBus、静态 PID 1 和 system/data 双 VHDX 已通过；仅该开发 VM 关闭 Secure Boot，宿主安全配置未修改。证据见 [交接记录](status.md#b1--2026-12-24--通过)。
- [x] **B2：启动自编 AOSP。** 定义产品及镜像打包流程；接通 system、vendor 和独立 userdata，完成必要 HAL、VINTF、init、SELinux 和虚拟网卡配置。达到 `sys.boot_completed=1` 后，用开发通道安装并运行测试 APK；重启并验证数据。依赖：A2、B1。验收：B2。
  - 结果：Hyper-V Gen 2、双 VHDX、UEFI、AOSP Hyper-V 内核、系统分区、SELinux Enforcing、ADB、DEX HTTP、x86_64 JNI、WebView 和 reboot 后数据增长已实际通过；最终摘要为 `result=PASS`。
  - 必须保留的产品决策：独立 metadata/misc/FRP 分区、system DMA-BUF heap、VKMS `card0` 的 Hyper-V 专用 `gpu_device` 标签、CuttlefishService/Cuttlefish Bluetooth 排除。详细根因与命令见 [交接记录](status.md#b2--2026-12-25--通过)。
  - 网络验收端点必须随主机路由变化；HNS 禁止 guest 直接连宿主地址，默认探针改走宿主物理默认网关下一跳，`probe-hyperv-b2.ps1 -NetworkProbeUrl` 可显式覆盖。

## C. 宿主桥与独立窗口

- [ ] **C1：控制通道。** 验证 Hyper-V Socket 的宿主/来宾地址映射、来宾驱动和断线行为；实现握手、安装/启动应用 RPC、请求校验和最小权限。依赖：B2。验收：C1。
- [ ] **C2：单应用窗口。** Windows 创建 HWND；来宾创建显示器与 Surface、按目标显示器启动 task。加入独立画面通道和按显示器路由的输入，先跑通一个窗口，不把整屏画面当作产物。依赖：C1。验收：C2。
- [ ] **C3：双窗口与窗口生命周期。** 实现真实 resize、DPI 变更、最大化、无边框全屏、横竖布局、焦点和资源回收。用双应用验证画面与输入隔离，并记录应用不支持的行为。依赖：C2。验收：C3，且 B2 的数据持久化回归仍通过。

## D. 发行前收敛

- [ ] **D1：产品裁剪与发行检查。** 从产品配置移除未提供的硬件 feature、HAL 或预装应用，每批改动复跑 APK 与窗口验收。构建 `user` 镜像，确认不依赖开发调试入口；验证替换系统镜像后 userdata 保留。依赖：C3。验收：D1。

首版验收后，再单独排期音频、宿主文件选择、剪贴板、GPU 加速和外设代理。若 B 或 C 阶段发现设备/窗口约束，先在当前层做最小探针并记录结论，不用增加功能掩盖问题。

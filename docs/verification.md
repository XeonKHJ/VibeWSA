# 验收手册（WHP 零拷贝路线）

以下是待执行与已通过的验收用例。开发测试如果用 ADB 或诊断串口，须记录传输方式；**发行验收（D1）与桥协议控制阶段（C1/C2/C3/E1）均不得依赖开放 ADB，且 Windows 宿主侧必须以普通用户（Medium Integrity，非管理员）运行。**

> 历史 Hyper-V Gen 2（H.264 路线）A1–D1 验收记录保留于 [交接记录](status.md) 与 Git 标签 `milestone/hyperv-gen2-d1-pass`（`a6848e2`），仅作对照基线，**不得**替代下方 WHP 平台验收。

| ID | 环境 | 操作与通过条件 |
|---|---|---|
| A1 | WSL 2 构建环境 + Windows 宿主 | 沿用已通过基线：锁定 `android-17.0.0_r2` manifest、WSL ext4 构建环境。 |
| A2 | Cuttlefish (Linux/KVM) | 沿用已通过基线：`aosp_cf_x86_64_only_phone-cp4a-userdebug` 及三类探针 APK。 |
| A3 | Windows 11 x64（原生构建） + WSL | 运行仓库可复现脚本从锁定 AOSP 17 commit 导出并构建 `gfxstream_backend.dll`、`crosvm.exe` 与校验 `libslirp-0.dll`；生成 `SHA256SUMS`；不修改 `~/aosp/src`（`tools/verify-aosp-tree.sh` 全部 PASS）。 |
| B1 | Windows 11 x64 WHP（普通用户 Medium Integrity） | `crosvm.exe run-mp --hypervisor whpx` 直接引导内核与最小探针 initramfs 到早期用户空间；串口/virtio-console 明确区分内核启动、PID 1 早期用户空间与 `vda`/`vdb` 双 VirtIO 磁盘识别；确认宿主令牌为 Medium Integrity（`Administrators` 为 deny-only）。 |
| B2 | Windows 11 x64 WHP（普通用户） + `aosp_whp_x86_64-cp4a-userdebug` | 冷启动达到 `sys.boot_completed=1`、`getenforce=Enforcing`；`SurfaceFlinger` 与应用加载 `vulkan.ranchu.so` / `libEGL_angle.so` / `minigbm` 且零 SwiftShader；`WsaNativeProbe` 通过 Vulkan `AHardwareBuffer` GPU 提交与 ANGLE GLES；`slirp` 自动连网使普通 APK 返回 HTTP 200；三类 APK（DEX/x86_64 JNI/WebView）全部通过；关机重启后应用数据计数从 `1` 变为 `2`。 |
| C1 | Windows 11 x64 WHP（普通用户） + `WsaBridge` | 全程零 ADB、普通用户令牌下，仅通过 WHP 本地控制通道（`AF_VSOCK` 映射 Named Pipe）完成 `wsa-hostctl c1-acceptance` 全部 26/26 项（握手、安装、启动、关闭、会话接管、非法请求拒绝、重连）；SELinux `Enforcing` 且 Bridge AVC 拒绝为 0；重跑 B2 回归。 |
| C2 | Windows 11 x64 WHP（普通用户） + 独立 WinUI 3 进程 | 独立 WinUI 3 `SwapChainPanel` 进程通过 Win32 共享纹理 NT Handle + `ID3D11Fence` 零拷贝呈现非默认 `displayId` 画面；进程内无 Media Foundation H.264 MFT、来宾无 `MediaCodec` H.264 编码器；键鼠按 `displayId`/UID 精准路由；原生 resize/maximize/restore 真实更新 Android 几何与共享纹理代际；PMv2 高 DPI 与 `CompositionScale` 逆矩阵无黑边/裁切；60/120 Hz 刷新率验证通过；关闭后 task、display、纹理与 Fence 全量回收。 |
| C3 | Windows 11 x64 WHP（普通用户） + 双窗 WinUI 3 | 同一 WHP VM 并行运行响应式与锁竖屏双 WinUI 3 窗口（各自独立 `displayId` 与共享纹理 NT Handle 环）；完整验证双窗输入隔离、原生 resize、最大化、无边框全屏、最小化/恢复、横竖切换（锁竖屏不拉伸）、单窗关闭隔离与资源回收；同源码重跑 C1 与 B2 回归。 |
| D1 | Windows 11 x64 WHP（普通用户） + `aosp_whp_x86_64-cp4a-user` | `user` 构建通过 release audit（`ro.debuggable=0`、无 `adbd`/TCP 5555、错误硬件 feature 为 `unavailable`）；全程零 ADB、非管理员冷启动验证 `Hello` 安全状态、DEX/JNI/WebView 与真实硬件 GPU；替换 OS 盘系统分区并保留 `metadata` + 加密 `userdata` 后重启验证 `run=1 -> 2` 与 marker 变色；同 `user` 构建无 ADB 重跑 C1（26/26）与 C3 双窗口零拷贝回归。 |
| E1 | Windows 11 x64 WHP（普通用户） + 压测与终审 | 完成下方 E1 全部高刷节奏、重度 3D 负载、并发多窗显存无泄漏/零 TDR、端到端零编解码/零拷贝/非管理员/SELinux 终审，以及与历史 Hyper-V Gen 2 C3 基线的量化对比表；清理全部临时镜像与进程。 |

## PoC 1–4 实测门控（2026-12-29 已通过）

在启动仓库文档修订与迁移前，已于独立目录 `C:\wsa-whp-poc` 对 4 项核心风险完成真实 Windows 11 x64 WHP（Medium Integrity）实测：
- **PoC-1**：普通用户（`S-1-16-8192`, `Administrators=deny-only`）启动 `crosvm.exe run-mp --hypervisor whpx`，AOSP 17 首次冷启动 109.1 s、暖启动 12.5–16.1 s，`sys.boot_completed=1`、`getenforce=Enforcing`。
- **PoC-2**：`SurfaceFlinger` 与应用均在 Intel Arc 140V（Vulkan 1.4.356 / ANGLE OpenGL ES 3.2 / `vulkan.ranchu.so` / `minigbm` / `ranchu HWC3`）硬件执行，零 SwiftShader。*(实测发现 `WsaNativeProbe` 在同进程后于 ANGLE 初始化时存在 AHB 扩展暴露竞态，已纳入 B2 必解项。)*
- **PoC-3**：独立进程 `crosvm.exe`（`gfxstream_backend.dll` + `WsaZeroCopySink`）与 `poc3-winui3.exe`（WinUI 3 `SwapChainPanel`）通过跨进程 `DuplicateHandle` 私有 Win32 NT Handle（`D3D11_TEXTURE_BIT` 3-slot + `D3D12_FENCE_BIT` 双向时间线）完成真零拷贝呈现：60 Hz 实测 `60.09 fps / P50 0.36 ms`，120 Hz 实测 **`118.51 fps (98.8%) / P50 0.33 ms / P95 0.46 ms`**，`mf_codec_loaded=false`、`cpu_pixel_copy_bytes=0`、`device_removed_hr=0x00000000`。*(注：测试时外接 4K@120Hz 屏处于待机 `Status=Unknown`，因此 60.02/75.03 Hz 验证了真实 DWM vblank 锁相，120 Hz 验证了来宾 120 Hz VSync 到宿主零拷贝吞吐，外接屏唤醒后的物理 120 Hz DWM 锁相须在 E1 复验或如实标注。)*
- **PoC-4**：普通用户下 `libslirp` NAT 出网到达局域网网关（`HTTP/1.0 200 OK`）与公网 `1.1.1.1`（`HTTP/1.1 301`）；`virtio-console` Named Pipe 与 `AF_VSOCK(CID=2)` 映射 Windows Named Pipe 均双向连通。

## C2 / C3：零拷贝画面与多窗口验收细则

1. **零拷贝与无编解码硬条件**：
   - 宿主 WinUI 3 进程模块列表中不得出现 `mfplat.dll`、`mfcore.dll`、`msmpeg2vdec.dll` 等视频解码器；来宾不得创建 `MediaCodec` AVC 编码器实例；
   - 渲染主路径 `cpu_pixel_copy_bytes == 0`，只允许一次性验收截图回读 backbuffer；跨进程纹理与同步必须使用公开 Win32 NT Handle（`D3D11_TEXTURE` + `D3D12_FENCE`）。
2. **高 DPI 与原生 Resize**：
   - 保持 PMv2、`CompositionScale` 逆矩阵校验（1.0x/1.5x/2.0x 矩阵往返 PASS），`PrintWindow` 与 pre-`Present` 截图无黑边与右端裁切；
   - 原生 resize/maximize/fullscreen/restore 必须真实改变 Android `displayId` 几何并切换共享纹理代际，同时保持 task 与 `displayId` 身份。
3. **双窗口隔离（C3）**：
   - 响应式窗口 + 锁竖屏窗口分别绑定不同 `displayId` 与独立共享纹理 NT Handle 环；
   - `C3_ONE`/`C3_TWO`/`C3_RESIZED`/`C3_LOCKED`/`C3_SURVIVOR` 严格不串窗；锁竖屏保持 portrait 不拉伸；关闭任一窗口后另一窗口正常渲染与交互，关闭后零残留 display/task/VRAM 句柄。
   - 若验收机仅有一块活动显示器，真实跨多 DPI 显示器拖动与宿主旋转继续明确标为“未验证”。

## D1：WHP `user` 发行验收细则

1. `aosp_whp_x86_64-cp4a-user` 构建完成并通过 release audit：`ro.build.type=user`、`ro.debuggable=0`、无 `adbd` APEX、无 TCP 5555、错误硬件 feature 全部 `unavailable`。
2. 全程普通用户（Medium Integrity）、零 ADB 冷启动，验证 `Hello` 安全状态字段（`buildType=user`, `secure=true`, `debuggable=false`, `selinuxEnforced=true`, `adbTcpPort=-1`）、DEX/x86_64 JNI/WebView、`slirp` HTTP 200 及真实硬件 Vulkan/GLES 证据。
3. 停机后仅替换 OS 盘系统分区、保留 `metadata/misc/frp` 与独立加密 `userdata` 盘重启，验证 DEX `run=1 -> 2` 与视觉 marker 变色。
4. 同 `user` 构建全程零 ADB 重跑 C1（26/26）与 C3 双窗口零拷贝回归。

## E1：高刷、重度 3D 压测与端到端审计细则

1. **高刷节奏基准（60 Hz 与 120 Hz）**：全动态渲染 + 持续 3D GLES/Vulkan 场景下执行 10 秒热稳态测量：
   - 呈现新帧数 / 目标刷新率 ≥ 98%（60 Hz ≥ 58.8 fps，120 Hz ≥ 117.6 fps）；
   - 记录 GPU 交接 P50 / P95 延迟（ms）、丢帧率、宿主 CPU 与 GPU 占用；
   - 如实区分“物理显示器 DWM vblank 锁相”与“来宾 VSync + 无锁吞吐”状态，严禁将待机回退模式冒充物理 120 Hz 锁相。
2. **重度 3D 与多窗并发稳定性**：持续运行硬件 3D 渲染负载并叠加双窗高频并发 resize、打开/关闭循环，监测工作集内存与专用/共享 GPU 显存（VRAM）变化，要求显存回收归稳态、零 TDR（`GetDeviceRemovedReason() == S_OK`）、零 RenderThread / `gfxstream` / `crosvm` 崩溃。
3. **端到端安全与零拷贝终审**：确认零 AVC/H.264 编解码器、零 CPU 像素拷贝、全程普通用户 Medium Integrity、SELinux `Enforcing`、0 AVC 拒绝，并输出与历史 Hyper-V Gen 2 C3 基线的量化对比数据。

## 证据格式

每次写入任务 ID、日期、源码标签与 manifest 标识、宿主与来宾环境（含 Windows 令牌完整性级别）、实际命令或操作、预期/实际结果、独立 Review 结论（按 [AGENTS.md](../AGENTS.md#独立-review-闭环门控) 由用户当次 Goal 指定的 Review 模型完成代码审查与模拟人类实机操作复核，文档中不写死固定模型名）及证据位置。结果只写 **通过 / 失败 / 未验证**；部分通过时逐项标注。磁盘镜像、日志、截图和 APK 不提交到仓库。

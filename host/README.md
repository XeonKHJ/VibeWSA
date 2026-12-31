# Windows 宿主组件

所有宿主组件均在 **Windows 11 x64 普通用户权限（Medium Integrity，`S-1-16-8192`）** 下运行，通过 `crosvm` 非管理员本地命名管道与来宾 `WsaBridge`、`virtio-gpu / gfxstream` 零拷贝渲染通道通信，不依赖管理员权限或 ADB。

## 模块划分

| 目录 / 项目 | 说明 |
|---|---|
| `host/core/` | 无 UI 耦合的核心运行时库：`TextUtil`、`BridgeProtocol`（WSAB v1.10 帧、无包名 APK 安装/`UninstallApp`/`GetAppIcon`/`GetNotifications`/`NotificationAction`、单向 `FastInput`/`FastTouchMove`、`SetNetworkConfig`、双向剪贴板 `GetClipboard`/`SetClipboard` 与受控文件共享 `Shared*`）、`DisplayControl`（`WSA_DISPLAY_CTRL_PIPE`）、`NetControl`（`WSA_NET_CTRL_PIPE` / `WSA_SLIRP_CTRL_PIPE`）、`GeometryTxEngine`（原子跨通道几何事务）、`ZeroCopyCore`（D3D11.4 共享 NT Handle + 双时间线 Fence + 多卡 `AdapterLuid` 对齐 + 按需零拷贝纹理截图）、`DaemonRpc`（本地 Named Pipe JSON-lines RPC）、`PackagePaths`（MSIX `InstalledLocation`/`LocalFolder` 与 `AppExecutionAlias` 路径适配）、`WhpPreflight`（`WinHvPlatform.dll` `HypervisorPlatform` 检测与 `OptionalFeatures.exe` 引导） |
| `host/daemon/` | 常驻普通用户守护进程（`wsa-daemon.exe`，纯 Windows SDK 无 WinUI 依赖）：`VmSupervisor`（支持 `os_readonly=1` 只读 `os.img` `ro=true,sparse=false` 零复制挂载、稀疏 `userdata.img` 原子初始化与 `user` 版 `powerbtn` 平滑关机）、`MemoryGovernor`（WHPX `virtio-balloon` 空闲内存回收与自动放气）、`NetworkMonitor`（Windows 活跃路由 DNS / VirtIO-Net 载波 / `AF_VSOCK 22357` 隔离系统代理同步）、`ClipboardSync`（Win32 `AddClipboardFormatListener` 双向纯文本剪贴板与锁屏挂起恢复）、`SharedFolderSync`（`%USERPROFILE%\Downloads\WSA` ↔ `/storage/emulated/0/Download/WindowsShared` 双向隔离同步，拒绝符号链接/重解析点与路径穿越）、`DesktopIntegration`（开始菜单 `.lnk` + 双尺寸 `.ico` 自动同步、打包态稳定 `AppExecutionAlias` 与 `AppxManifest` 托管关联、Android 通知 ↔ Windows 11 原生 Toast 通知双向同步）、`BridgeGateway`（独占 `WsaBridge` 会话）、`TrayIcon`（系统托盘与关机拦截） |
| `host/ctl/` | 薄命令行控制工具（`wsa-ctl.exe`），通过本机 RPC 驱动 `wsa-daemon` 执行 `preflight`、`status`、`list-apps`、`install`、`install-apk`、`uninstall`、`launch`（含 `--mode tablet\|phone`）、`window-mode [status\|tablet\|phone] [--apply-open]`、`launcher`、`close`、`screenshot`、`resize`、`tap`/`drag`/`text`/`key`/`scroll`、`mem`、`reclaim`、`deflate`、`net {status,set-link,pulse,set-dns,set-proxy}`、`clipboard {status,get,set,sync}`、`shared {status,sync}`、`audio {status,rebind,set-mode}`、`desktop {status,sync,register,unregister}`、`notifications {status,sync,activate,dismiss}`、`toast-activate`、`shutdown` |
| `host/window-host/` | 统一单/多窗 WinUI 3 宿主（`wsa-window-host.exe`），支持原生多点触控与触控笔（Touch/Pen）、平板大屏双栏 / 手机竖屏窗口模式切换、高 DPI 自适应 WHP 缺失引导界面、`--packaged-entry` MSIX 开始菜单/文件/协议启动入口、独立运行及 `--daemon-pipe`/`--ui-pipe`/`--launcher` 守护进程按需挂载模式（含带真实应用图标、窗口模式切换与原地卸载刷新的原生 Android App Launcher、一键打开共享文件夹、拖放安装 APK 及零拷贝帧率/交接延迟基准遥测 RPC） |
| `host/msix/` | 本地/侧载 MSIX 清单模板（`AppxManifest.xml.in`，声明 `WsaApp`/`WsaCtl`/`WsaDaemon` 独立 `AppExecutionAlias`、`.apk` 文件关联、`wsa-toast` 协议、`rescap:runFullTrust` + `rescap:unvirtualizedResources` 与自动生成的 Windows App SDK `inProcessServer` 扩展），配合 `tools/msix/*.ps1` 完成证书生成、打包签名、普通用户侧载安装/原地升级与卸载清理 |
| `host/bench/` | G4 Windows x64 原生基准对照程序（`wsa-bench-host.exe`，与来宾共享 `aosp-overlays/wsa-tests/bench/jni/wsa_bench_core.h` C++17 核心，支持 `--mode cpu` 五项计算核与 `--mode gpu --hz 60\|120` 原生 D3D11 3D 渲染基线） |
| `host/tests/` | 独立自动化验收与压测套件（`AcceptanceSuite.{h,cpp}`），通过公开 API 驱动 `WindowHostApp` 执行 C2 / C3 / E1 / F1 / F2 / F4 验收 |
| `host/src/Wsa.Host.Bridge/` | C# 宿主桥协议库（v1.10，供 `wsa-hostctl` 与 C1 验收使用） |
| `host/src/wsa-hostctl/` | C# 命令行控制与 C1 协议验收工具（`wsa-hostctl.exe`） |

## 构建

```powershell
# C# 宿主桥与 C1 验收工具（需 .NET SDK 10）
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release

# 常驻守护进程、CLI 与 WinUI 3 零拷贝窗口宿主（需 Visual Studio 2022/18 C++ & Windows App SDK）
msbuild host\daemon\wsa-daemon.vcxproj /p:Configuration=Release /p:Platform=x64 /m
msbuild host\ctl\wsa-ctl.vcxproj /p:Configuration=Release /p:Platform=x64 /m
msbuild host\window-host\wsa-window-host.vcxproj /t:Restore,Build /p:Configuration=Release /p:Platform=x64 /m
msbuild host\bench\wsa-bench-host.vcxproj /p:Configuration=Release /p:Platform=x64 /m
```

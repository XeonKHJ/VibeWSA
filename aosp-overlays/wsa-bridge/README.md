# WsaBridge（来宾代理）

Android 侧的宿主桥服务，实现 [宿主桥协议](../../docs/protocol.md)（v1.9，服务版本 `0.9.0`），内部按单一职责拆分为 `BridgeSession`、`WindowRegistry`、`DisplayCoordinator`、`TaskController`、`InputRouter`、`AppOperations`（含受控 `ProxyTunnel`）、`ClipboardController`、`SharedFolderController`、`WsaSharedDocumentsProvider`、`InputInjector`、`HardwareDisplayWindow` 与 `WsaImeService`。由 `tools/stage-aosp-overlays.sh` 暂存到 `vendor/wsa/wsa-bridge`，并由 `aosp_whp_x86_64` 产品预装到 `system_ext`。

| 项目 | 选择 | 原因 |
|---|---|---|
| 形式 | `android:persistent="true"` 的系统应用，`BridgeApplication.onCreate` 启动监听线程 | 系统在用户解锁后自动拉起，崩溃后由 ActivityManager 重启；不需要 Activity 或前台服务 |
| 签名与权限 | 平台签名，`privileged: false`；`INTERNAL_SYSTEM_WINDOW` + `WRITE_SECURE_SETTINGS` 在硬件显示器投递窗口并同步精确 DPI | 安装、任务、后台启动、硬件显示器投递、输入注入及 `IWindowManager.setForcedDisplayDensityForUser` 都受 signature/角色保护；不需要 privileged 白名单，也不需要任何虚拟显示器或媒体编解码权限 |
| 包可见性 | 只声明 `MAIN/LAUNCHER` 的 `<queries>` | 能解析可启动应用，不申请 `QUERY_ALL_PACKAGES` |
| SELinux | 独立域 `wsa_bridge_app`（`sepolicy/`，经 `SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS` 编入） | 除 `app_domain` / `net_domain` 基线外只增加自身 `vsock_socket`（监听控制口与连接受控代理隧道口 `22357`）权限与 `app_api_service`；已移除 `mediaserver_service` 与 `mediametrics_service`，不加入 `platform_app_all` |
| 安装 | PackageInstaller 会话，`setAppPackageName` 约束包名；APK 字节只来自宿主连接 | PackageInstaller 默认（`fw.revocable_fd=false`）经 system_server 的 FileBridge 写入暂存文件，应用域无需写 `apk_tmp_file` |
| 启动 | `getLaunchIntentForPackage` 或已导出的指定 Activity，`FLAG_ACTIVITY_NEW_TASK`（C2/C3 附加 `FLAG_ACTIVITY_MULTIPLE_TASK`）；C2/C3 由 `ActivityOptions.setLaunchDisplayId` 投递到对应硬件 `displayId` | 支持同包多窗独立任务与显示器；目标硬件显示器失败不回退 |
| C2/C3 显示 | 零编解码、零虚拟显示器：`HardwareDisplayWindow` 通过 `DisplayAddress.Physical.getPort() == scanoutId` 绑定宿主热插拔的 `virtio-gpu` 硬件显示器（`displayId != 0`） | 画面由 SurfaceFlinger + `ranchu HWC3` + `gfxstream` 跨进程零拷贝共享 GPU 纹理直出到 WinUI 3 `SwapChainPanel`，无 `MediaCodec` H.264 与 `0x5754` |
| C2/C3/F1–F4 输入与 IME | `SetFocus` 门控 + 独占硬件 `displayId` 隔离注入 + 无界面 `WsaImeService` + v1.6/v1.7 单向 `FastInput`（含多点触控与触控笔） | 独占硬件屏（`displayId != 0`）按 `displayId` 隔离注入，既杜绝跨窗口串输入，又支持窗内跨 UID 子 Activity/系统弹窗（如 Settings 搜索 `com.android.settings.intelligence`、权限框、文件选择器）；高频 `pointer move`、滚轮 `scroll` 与多指/触控笔 `touch_move` 支持零 JSON 分配单向二进制 `FastInput`，离散事件走强同步 JSON（v1.7 `kind="touch"` 支持最多 10 点并发触控、压感、接触尺寸、倾角与橡皮擦）；支持 `ListApps`（`0x0013`）查询可启动应用列表 |
| 动态几何 | 宿主经 `WSA_DISPLAY_CTRL_PIPE` 热更新 `virtio-gpu` scanout 分辨率/刷新率（支持至原生 4K `3840×2160`，像素上限 `4096×2160`）；`UpdateGeometry` 在原地等待 HWC3 同步并同步 DPI，返回 `streamReset=false` | 保留 `displayId` 与 Android Task，不重建连接与虚拟显示器 |
| 发行观察 | `Hello` 报告 build/debuggable/SELinux/ADB-port；`OpenApp.stringExtras` 仅转为 Activity string extra | v1.3/v1.4；D1 不开放 ADB/shell |

日志标签 `WsaBridge`：监听端口、会话建立/替换/结束、安装与硬件显示器窗口映射、被拒绝的请求。

修改协议时同时更新 [docs/protocol.md](../../docs/protocol.md) 和宿主 [Wsa.Host.Bridge](../../host/README.md)。

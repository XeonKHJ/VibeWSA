# WsaBridge（来宾代理）

Android 侧的宿主桥服务，实现 [宿主桥协议](../../docs/protocol.md)。由 `tools/stage-aosp-overlays.sh` 暂存到 `vendor/wsa/wsa-bridge`，并由 `aosp_hyperv_x86_64` 产品预装到 `system_ext`。

| 项目 | 选择 | 原因 |
|---|---|---|
| 形式 | `android:persistent="true"` 的系统应用，`BridgeApplication.onCreate` 启动监听线程 | 系统在用户解锁后自动拉起，崩溃后由 ActivityManager 重启；不需要 Activity 或前台服务 |
| 签名与权限 | 平台签名，`privileged: false` | 安装、任务、后台启动、输入注入及可信虚拟显示器权限都带 `signature`/角色保护；平台签名即可获得，不需要 privileged 白名单 |
| 包可见性 | 只声明 `MAIN/LAUNCHER` 的 `<queries>` | 能解析可启动应用，不申请 `QUERY_ALL_PACKAGES` |
| SELinux | 独立域 `wsa_bridge_app`（`sepolicy/`，经 `SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS` 编入） | 除 `app_domain` 基线外只增加自身 `vsock_socket` 的监听/接受权限、`app_api_service`、`mediaserver_service` 与 `mediametrics_service` 查找；不连出 vsock，不加入 `platform_app_all` |
| 安装 | PackageInstaller 会话，`setAppPackageName` 约束包名；APK 字节只来自宿主连接 | PackageInstaller 默认（`fw.revocable_fd=false`）经 system_server 的 FileBridge 写入暂存文件，应用域无需写 `apk_tmp_file`（该权限被 neverallow 禁止） |
| 启动 | `getLaunchIntentForPackage` 或已导出的指定 Activity，`FLAG_ACTIVITY_NEW_TASK`；C1 默认显示器、C2 由 `ActivityOptions` 指定独立显示器 | 不借助系统权限启动未导出组件，目标显示器失败不回退 |
| C2 显示 | `DisplayManager` 私有可信虚拟显示器 + `MediaCodec` H.264 输入 Surface | 应用由 `ActivityOptions` 启动到独立 `displayId`；编码后的 Annex-B NAL 经 `0x5754` 画面连接发送 |
| C2 输入 | `SetFocus` 门控 + `InputManager.injectInputEvent(..., targetUid)` | 事件同时限定 `displayId` 和目标 UID；`coalesced` drag move 只等待注入结果，关键输入仍等待分发完成 |
| 动态几何 | `VirtualDisplay.resize` 保留 display/task；新 `MediaCodec` Surface 按 generation 替换 | v1.2 单窗 C2/C3 共用；`expectedGeometryVersion` 拒绝旧 StreamHello/输入，只关闭和重连发生变化的窗口 |
| 发行观察 | `Hello` 报告 build/debuggable/SELinux/ADB-port；`OpenApp.stringExtras` 仅转为 Activity string extra | v1.3；D1 不开放 ADB/shell |
| 编码延迟 | 保持原 VBR/约 1 Mbps；首个 C2 小流可显式 `lowLatency=true` 使用 `latency=0` + `max-bframes=0`，C3 省略该字段，5 秒 GOP | resize/最大化/全屏时宿主显式发送 `lowLatency=false`，避免部分软件 AVC 因不支持 latency 卡住 |

日志标签 `WsaBridge`：监听端口、会话建立/替换/结束、安装与窗口映射、被拒绝的请求。

修改协议时同时更新 [docs/protocol.md](../../docs/protocol.md) 和宿主 [Wsa.Host.Bridge](../../host/README.md)。

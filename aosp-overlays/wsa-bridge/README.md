# WsaBridge（来宾代理）

Android 侧的宿主桥服务，实现 [宿主桥协议](../../docs/protocol.md)。由 `tools/stage-aosp-overlays.sh` 暂存到 `vendor/wsa/wsa-bridge`，并由 `aosp_hyperv_x86_64` 产品预装到 `system_ext`。

| 项目 | 选择 | 原因 |
|---|---|---|
| 形式 | `android:persistent="true"` 的系统应用，`BridgeApplication.onCreate` 启动监听线程 | 系统在用户解锁后自动拉起，崩溃后由 ActivityManager 重启；不需要 Activity 或前台服务 |
| 签名与权限 | 平台签名，`privileged: false` | 所需权限 `INSTALL_PACKAGES`、`REAL_GET_TASKS`、`REMOVE_TASKS`、`START_ACTIVITIES_FROM_BACKGROUND` 都带 `signature` 保护级别，平台签名即可获得；不需要 privileged 白名单 |
| 包可见性 | 只声明 `MAIN/LAUNCHER` 的 `<queries>` | 能解析可启动应用，不申请 `QUERY_ALL_PACKAGES` |
| SELinux | 独立域 `wsa_bridge_app`（`sepolicy/`，经 `SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS` 编入） | 除 `app_domain` 基线外只增加自身 `vsock_socket` 的监听/接受权限和 `app_api_service` 查找；不连出 vsock，不加入 `platform_app_all` |
| 安装 | PackageInstaller 会话，`setAppPackageName` 约束包名；APK 字节只来自宿主连接 | PackageInstaller 默认（`fw.revocable_fd=false`）经 system_server 的 FileBridge 写入暂存文件，应用域无需写 `apk_tmp_file`（该权限被 neverallow 禁止） |
| 启动 | `getLaunchIntentForPackage` 或已导出的指定 Activity，`FLAG_ACTIVITY_NEW_TASK`，C1 固定在默认显示器 | 不借助系统权限启动未导出组件 |

日志标签 `WsaBridge`：监听端口、会话建立/替换/结束、安装与窗口映射、被拒绝的请求。

修改协议时同时更新 [docs/protocol.md](../../docs/protocol.md) 和宿主 [Wsa.Host.Bridge](../../host/README.md)。

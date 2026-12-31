# A2 Android 探针

这三个模块只用于验证 Cuttlefish 和后续 Hyper-V 产品的 APK 基线：

| 模块 | 验证内容 |
|---|---|
| `WsaDexProbe` | 纯 Java/DEX、displayId、真实几何与配置变化、输入焦点、数据持久化；`LockedActivity` 验证锁竖屏策略 |
| `WsaNativeProbe` | JNI；APK 只预期包含 `x86_64` 原生库 |
| `WsaWebViewProbe` | Framework WebView 和本地 HTML 资源 |
| `WsaAudioProbe` | `virtio-snd` / WASAPI 原生立体声回放（440 Hz / L-R 分离 / 系统提示音）、动态实时电平动画与 `AudioRecord`（48 kHz 立体声 + 16 kHz 单声道）运行时麦克风权限采集 |
| `WsaNotifyProbe` | G3 桌面集成探针：独立用户 APK 免包名直装/卸载、彩色矢量应用图标提取（`.ico`/`.lnk`）、Android 通知转发至 Windows Toast 及点击直达窗口深链校验 |

`WsaDexProbe` 同时输出旧的 `C2_*` 标记和 C3 的
`C3_GEOMETRY`、`C3_POINTER_OK`、`C3_TEXT`，每条 C3 输入/几何日志都带
`displayId` 和 `activity`，用于区分响应式窗口与 `LockedActivity`。

在宿主仓库中修改源码，再复制到 AOSP 树的专用 `vendor/wsa/wsa-tests` 目录：

```bash
AOSP_SOURCE_ROOT="$HOME/aosp/src" bash tools/stage-aosp-overlays.sh
```

在 AOSP lunch 环境中单独构建：

```bash
m WsaDexProbe WsaNativeProbe WsaWebViewProbe WsaAudioProbe WsaNotifyProbe
```

APK 是构建产物，不提交仓库。

Hyper-V B2 使用 `aosp_hyperv_x86_64-cp4a-userdebug`；D1 发行验收使用同一产品的
`-user` variant。`user` 验证包只把探针 APK 放在宿主目录，由 Hyper-V Socket
桥安装到 `userdata`；不启动或打包 ADB。DEX probe 还会在可见画面中输出
`Build.TYPE`、可调试标志、unsupported feature audit、network 结果和
`run` 持久化 marker。

构建完成后，可在 WSL 的 Linux/KVM 环境使用仓库根目录的启动器：

```bash
AOSP_SOURCE_ROOT="$HOME/aosp/src" bash tools/launch-aosp-cuttlefish.sh
```

启动器要求预先校验并解压的 `cuttlefish-base` 1.60.2，可用 `AOSP_PROXY=http://localhost:1080 bash tools/fetch-cuttlefish-host.sh` 获取；会组合 AOSP `run_cvd`/`assemble_cvd` 与包中迁移出的宿主二进制。完整顺序见 [复现手册](../../docs/reproduce.md#4-a2cuttlefish-对照)，A2 的命令和结果见 [交接记录](../../docs/status.md#a2--2026-12-24--通过)。

# 宿主桥协议 v1.12

Windows 宿主与来宾 Android 之间的控制协议。实现：来宾 [WsaBridge](../aosp-overlays/wsa-bridge/README.md)，宿主 [Wsa.Host.Bridge](../host/README.md)。本文是两端的共同规范；改协议时两端与本文同一提交更新。

## 传输

- 来宾控制面在 `AF_VSOCK` 端口 **`0x5753`（22355）** 上监听，地址为 `VMADDR_CID_ANY`。
- **WHP 非管理员传输（活跃主线）：** 宿主 `crosvm` 进程通过 `--host-guid <GUID>` 与 `WSA_VSOCK_HOST_PORTS=22355` 以当前普通用户令牌（Medium Integrity，拒绝远程客户端）创建多实例命名管道 **`\\.\pipe\<host-guid>\vsock-guest-22355`**，将每条宿主命名管道连接独立桥接到一条 `virtio-vsock` 流至来宾端口 `0x5753`。宿主客户端无需管理员权限即可直连；主机关闭管道时 `crosvm` 向来宾发送 `VIRTIO_VSOCK_OP_SHUTDOWN`（来宾 `read` 返回 0 EOF）；来宾尚未开始监听时 `crosvm` 收到 `VIRTIO_VSOCK_OP_RST` 后关闭管道，宿主在启动等待期间对“连接 + `Hello`”组合重试。
- **Hyper-V Gen 2 历史传输（只读对照，`milestone/hyperv-gen2-d1-pass`）：** 宿主用管理员令牌经 `AF_HYPERV`（`HV_PROTOCOL_RAW`）连接 `(VmId, ServiceId)`，端口 `0x5753` 对应 **`00005753-facb-11e6-bd58-64006a7986d3`**；历史上 C2/C3 H.264 画面流使用端口 `0x5754`。
- 控制连接只携带控制与输入消息，不经过网络栈，不依赖 ADB。

实测行为（历史 Hyper-V Gen 2 `AF_HYPERV` 与现行 WHP 命名管道对比）：

| 情况 | Hyper-V `AF_HYPERV`（历史） | WHP 命名管道 `\\.\pipe\<host-guid>\vsock-guest-22355`（活跃） |
|---|---|---|
| 宿主连接来宾监听端口 | 无需注册 `GuestCommunicationServices`；约 2 ms 建连；来宾见 `peer_cid=2` | 普通用户直接连接命名管道；`crosvm` 发起 `OP_REQUEST` 并收到来宾 `OP_RESPONSE` 后建连；来宾见 `peer_cid=2` |
| 来宾端口无人监听 | 等到 `HVSOCKET_CONNECT_TIMEOUT` 后报 `WSAETIMEDOUT (10060)` | 管道先被 `crosvm` 接受，随后收到来宾 `OP_RST` 立即关闭（宿主在 `Hello` 收到 EOF 并重试） |
| 宿主关闭连接 | 来宾 `read` 返回 0（EOF） | `crosvm` 发送 `VIRTIO_VSOCK_OP_SHUTDOWN` (`flags=3`)，来宾 `read` 返回 0（EOF） |
| 来宾关闭连接或进程退出 | 宿主 `recv` 返回 0（EOF） | `crosvm` 关闭该条管道实例，宿主 `Read` 返回 0（EOF）或 `ERROR_BROKEN_PIPE` |
| 非管理员令牌连接 | 立即报 `WSAEACCES (10013)`（需管理员） | **Medium Integrity（`S-1-16-8192`）正常连接与通信，无需管理员权限** |

## 帧

所有整数为小端序。每帧 16 字节头加负载：

| 偏移 | 类型 | 字段 | 说明 |
|---|---|---|---|
| 0 | u32 | `magic` | `0x42415357`（字节序列 `W S A B`） |
| 4 | u16 | `type` | 消息类型，见下表 |
| 6 | u16 | `flags` | 必须为 0 |
| 8 | u32 | `requestId` | 宿主为每个请求分配，非 0；响应与错误回填同一值 |
| 12 | u32 | `length` | 负载字节数 |

- JSON 负载（UTF-8 对象）上限 **64 KiB**；`InstallData`、`SharedPutData`、`SharedGet` 响应、`GetAppIcon` 响应及历史 `VideoFrame` 二进制负载上限 **1 MiB**。来宾在读取负载**之前**按类型检查 `length`，超限即回 `MESSAGE_TOO_LARGE` 并断开，不读取或缓存超限数据。
- 来宾收到帧头后，负载必须在 30 秒内收齐，否则断开。连接建立后 10 秒内必须收到 `Hello`。
- 宿主对每个请求设置超时：一般请求 30 秒，`InstallCommit` 180 秒。来宾单次写超时 30 秒；同时最多保留 4 条连接（含尚未握手的），超出的连接被立即关闭。

## 消息

| type | 名称 | 方向 | 负载 | 成功响应负载 |
|---|---|---|---|---|
| `0x0001` | `Hello` | 宿主→来宾 | `{"major":1,"minor":N,"client":"..."}` | `{"major":1,"minor":min(N,12),"server":"...","sessionId":"<16 hex>","maxJson":65536,"maxData":1048576,"sdk":37,"fingerprint":"...","buildType":"user\|userdebug","buildTags":"dev-keys\|release-keys\|test-keys","secure":true,"debuggable":false,"selinuxEnforced":true,"adbTcpPort":-1,"characteristics":"tablet,nosdcard","largeScreenOpt":true,"windowExtensionsEnabled":true,"supportedAbis":"x86_64[,arm64-v8a]","nativeBridge":"0\|libndk_translation.so","gmsInstalled":bool,"gmsState":"not_installed\|disabled\|frozen\|active","cameraSupported":bool,"hwVideoDecoders":[...]}` |
| `0x0002` | `Ping` | 宿主→来宾 | 空 | `{}` |
| `0x0010` | `InstallBegin` | 宿主→来宾 | v1.0–v1.9：`{"packageName":"...","size":N,"sha256":"<64 hex>"}`；v1.10+：`packageName` 可省略或为 `""`（由来宾从 APK 清单自动解析） | `{}` |
| `0x0011` | `InstallData` | 宿主→来宾 | APK 字节片段 | 无（出错时回 `Error`） |
| `0x0012` | `InstallCommit` | 宿主→来宾 | `{}` | `{"packageName":"...","versionCode":N,"label":"..."}`（v1.10 新增 `label`） |
| `0x0013` | `ListApps` | 宿主→来宾 | `{}`（需 `minor >= 6`） | `{"apps":[{"packageName":"...","activity":"...","label":"...","versionCode":N,"isSystem":bool,"detectedRequiresGms":bool,"gmsPolicy":"auto\|force_on\|force_off","effectiveRequiresGms":bool},...]}`（v1.10 新增 `versionCode`/`isSystem`；v1.11 新增 GMS 探测与策略字段，并在禁用态仍保留 Play Store 入口） |
| `0x0014` | `UninstallApp` | 宿主→来宾 | v1.10（需 `minor >= 10`）：`{"packageName":"..."}` | `{"packageName":"...","uninstalled":true}` |
| `0x0015` | `GetAppIcon` | 宿主→来宾 | v1.10（需 `minor >= 10`）：`{"packageName":"...","activity":"可选","size":128}`（`size` ∈ `32..256`） | 二进制帧 `0x8015`：原始 PNG 图标字节（≤ 1 MiB） |
| `0x0020` | `OpenApp` | 宿主→来宾 | C1：`{"windowId":W,"packageName":"...","activity":"可选"}`；可选 `stringExtras` 最多 8 项；v1.4+ WHP 零拷贝窗口：再加 `scanoutId`（1..15）、`width`、`height`（最高 4K `3840×2160`，总像素 ≤ 8,847,360）、`densityDpi` 与可选 `fps`（1..240） | C1：原响应（`displayId=0`）；v1.4+ 零拷贝窗口：再含 `scanoutId`、`width`、`height`、`densityDpi`、`fps`、`geometryVersion`、`zeroCopy:true`（`displayId!=0`） |
| `0x0021` | `CloseWindow` | 宿主→来宾 | `{"windowId":W}` | `{"windowId":W,"taskRemoved":true,"streamClosed":false,"displayReleased":bool}` |
| `0x0022` | `UpdateGeometry` | 宿主→来宾 | v1.4+：`{"windowId":W,"width":X,"height":Y,"densityDpi":D,"expectedGeometryVersion":G}` | `{"windowId":W,"width":X,"height":Y,"densityDpi":D,"displayId":N,"geometryVersion":G2,"streamReset":false}` |
| `0x0023` | `SetFocus` | 宿主→来宾 | `{"windowId":W,"focused":true}` | `{"windowId":W,"focused":true}` |
| `0x0024` | `Input` | 宿主→来宾 | `{"windowId":W,"geometryVersion":G,"kind":"pointer|scroll|key|text|touch|gamepad",...}`；v1.5 新增 `scroll` 与 `text`；v1.7 新增多点触控与触控笔 `touch`（`pointers[]`、`actionIndex`、压感/接触尺寸/倾角、`toolType`）；v1.12 新增手柄 `gamepad`（`button_down`/`button_up`/`motion`） | `{"windowId":W,"accepted":true,"kind":"..."}` |
| `0x0025` | `FastInput` | 宿主→来宾 | v1.6 32 字节单向高频输入（`kind=1` pointer_move / `kind=2` scroll）；v1.7 扩展变长二进制多指移动帧（`kind=3` touch_move，16 + 28×N 字节，上限 296 字节）；v1.12 扩展 44 字节定长手柄轴帧（`kind=4` gamepad），均不回包 | 无（单向 Fire-and-Forget） |
| `0x0026` | `SetNetworkConfig` | 宿主→来宾 | v1.8（需 `minor >= 8`）：`{"httpProxy":{"enabled":bool,"host":"...","port":N,"useVsockTunnel":bool,"exclusionList":"..."}}` | `{"httpProxyEnabled":bool,"appliedProxy":"host:port\|","tunnelPort":N}` |
| `0x0040` | `GetClipboard` | 宿主→来宾 | v1.9（需 `minor >= 9`）：`{"knownSeq":N}` | `{"changed":bool,"seq":N,"origin":"guest\|host\|none","hasText":bool,"text":"..."}` |
| `0x0041` | `SetClipboard` | 宿主→来宾 | v1.9（需 `minor >= 9`）：`{"text":"..."}`（空串清空） | `{"seq":N,"length":M,"unchanged":bool}` |
| `0x0042` | `SharedList` | 宿主→来宾 | v1.9（需 `minor >= 9`）：`{}` 或分页游标 `{"afterPath":"..."}` | `{"storageReady":bool,"guestRoot":"/storage/emulated/0/Download/WindowsShared","truncated":bool,"nextAfterPath":"...","entries":[{"path":"...","isDir":bool,"size":N,"mtimeMs":T},...]}` |
| `0x0043` | `SharedPutBegin` | 宿主→来宾 | v1.9（需 `minor >= 9`）：目录 `{"path":"...","isDir":true,"mtimeMs":T}`；文件 `{"path":"...","isDir":false,"size":N,"mtimeMs":T,"sha256":"<64 hex>"}` | 目录：`{"path":"...","isDir":true,"size":0,"mtimeMs":T}`；文件：`{}` |
| `0x0044` | `SharedPutData` | 宿主→来宾 | v1.9：共享文件二进制字节块（≤ 1 MiB，与 `SharedPutBegin` 同 `requestId`） | 无（出错留到 `SharedPutCommit` 返回） |
| `0x0045` | `SharedPutCommit` | 宿主→来宾 | v1.9：正常提交 `{}`；宿主读盘中止清理 `{"abort":true}`（与 `SharedPutBegin` 同 `requestId`） | 提交：`{"path":"...","isDir":false,"size":N,"mtimeMs":T}`；中止：`{"path":"...","aborted":true}` |
| `0x0046` | `SharedGet` | 宿主→来宾 | v1.9（需 `minor >= 9`）：`{"path":"...","offset":N,"maxBytes":M}` | 二进制帧 `0x8046`：20 字节小端头 `[u32 flags(bit0=eof), u64 totalSize, u64 mtimeMs]` + 原始文件字节（总长 ≤ 1 MiB） |
| `0x0047` | `SharedDelete` | 宿主→来宾 | v1.9（需 `minor >= 9`）：`{"path":"..."}` | `{"path":"...","deleted":bool}` |
| `0x0050` | `GetNotifications` | 宿主→来宾 | v1.10（需 `minor >= 10`）：`{"afterSeq":N}` | `{"listenerConnected":bool,"latestSeq":M,"activeCount":K,"hasMore":bool,"events":[{"seq":S,"action":"posted\|removed","key":"...","packageName":"...","appLabel":"...","id":I,"tag":"...","title":"...","text":"...","subText":"...","postTimeMs":T,"ongoing":bool,"hasContentIntent":bool},...]}` |
| `0x0051` | `NotificationAction` | 宿主→来宾 | v1.10（需 `minor >= 10`）：`{"action":"activate\|dismiss","key":"...","displayId":D}` | `{"key":"...","packageName":"...","activated":bool,"intentSent":bool,"dismissed":bool,"autoCancelled":bool}` |
| `0x0052` | `GetGmsStatus` | 宿主→来宾 | v1.11（需 `minor >= 11`）：`{}`、可选 `{"packageName":"..."}` 或 `{"includeApps":true}` | `{"gmsInstalled":bool,"gmsState":"not_installed\|disabled\|frozen\|active","manualHold":bool,"activeGmsRefCount":N,"activeGmsPackages":[...],"gmsPackages":[{"packageName":"...","installed":bool,"enabled":bool,"procCount":N,"frozenCount":N,"primaryPid":P,"rssKb":R,"swapKb":S},...],"gmsPid":P,"gmsProcCount":N,"gmsFrozenCount":F,"gmsRssKb":R,"gmsSwapKb":S,"freezerSupported":bool,"zramTotalKb":T,"zramUsedKb":U,"lastResumeLatencyMs":L,"stage1FreezeDelaySec":S1,"stage2DisableDelaySec":S2,"policies":{...}}` |
| `0x0053` | `SetGmsControl` | 宿主→来宾 | v1.11（需 `minor >= 11`）：可选组合 `{"action":"enable\|freeze\|unfreeze\|disable\|auto\|query","packageName":"...","policy":"auto\|force_on\|force_off","stage1FreezeDelaySec":1..3600,"stage2DisableDelaySec":2..86400}` | 同 `GetGmsStatus` 返回更新后的完整状态快照（含温恢复延迟 `lastResumeLatencyMs`） |
| `0x8000 \| type` | 响应 | 来宾→宿主 | 见上 | |
| `0xFFFF` | `Error` | 来宾→宿主 | `{"code":"...","message":"...","fatal":bool}` | |

`InstallBegin`、全部 `InstallData` 与 `InstallCommit` 使用同一个 `requestId`；同一会话同时只能有一个安装，`size` 取值 `1..1 GiB`。`InstallData` 不逐片应答；中途出现的错误（如超出声明大小）留到 `InstallCommit` 统一返回，所以每次安装只有一个结果。来宾在提交前校验总字节数与 SHA-256，并用 `packageName` 约束安装结果（包名不符则安装失败）。断开时未提交的安装被放弃。

`OpenApp.stringExtras` 只接受最多 8 个字符串键值；键为 1..64 个 ASCII 字母、数字、`.`、`_` 或 `-`，值最长 4096 字符。来宾只把它们写入目标 Activity 的 `Intent` extra，不执行 shell、文件访问或组件路由，适用于发布验收时传入只读网络探针 URL。

### v1.1 C2 显示扩展

只有 C2 宿主发送 `width`、`height`、`densityDpi` 时，`OpenApp` 才创建独立私有虚拟显示器。宽高取 `64..4096`，总像素不超过 4,194,304；DPI 取 `72..640`；`fps` 取 `1..60`，缺省 30。响应中的 `displayId` 必须不为 0；来宾不能退回默认显示器。未指定几何的 `OpenApp` 保留 C1 行为并在默认显示器启动，供 C1 回归使用。

`OpenApp` 成功后，宿主用同一个 VM 再连接 `0x5754`，发送 `StreamHello`。来宾确认 `sessionId` 与 `windowId` 属于当前活动会话后，先回 `0x8030`，再发送 `VideoFrame`。一个窗口最多保留一条视频流；重复连接会替换旧流并关闭旧连接。

C2 初始小流可发送 `lowLatency=true`，将 AVC encoder 配置为 `latency=0/max-bframes=0`。高频 resize/最大化在 `UpdateGeometry.lowLatency=false` 时必须创建默认配置的新代际；高分辨率软件 AVC 可能不支持该约束，强制保留会在代际切换后只产一帧或卡住。C3 从初次 `OpenApp` 即省略该字段。

`VideoFrame` 是来宾主动消息，连接头的 `requestId` 为单调递增序号。负载全部为小端序：

| 偏移 | 类型 | 字段 |
|---|---|---|
| 0 | u64 | `presentationTimeUs` |
| 8 | u32 | `codecFlags`，沿用 `MediaCodec.BufferInfo.flags` |
| 12 | u32 | `geometryVersion` |
| 16 | bytes | Annex-B H.264 NAL 数据 |

编码器配置帧带 `BUFFER_FLAG_CODEC_CONFIG`；同步帧带 `BUFFER_FLAG_KEY_FRAME`。宿主断线后可重连同一窗口；来宾请求新的同步帧并在其前面发送编码器配置。

`guestMonotonicUs` 与 Surface 编码器的 `presentationTimeUs` 使用来宾单调时钟。宿主用 `StreamHello` 往返时长的一半估计时钟偏移后，记录端到端到达/呈现延迟；这份数据是 C2 性能基线，而不是跨重启的持久时间。

### v1.2 动态几何扩展

只有协商到 `minor >= 2` 的客户端可发送 `UpdateGeometry`。宽高、DPI 和最大像素限制沿用 `OpenApp`；Windows 宿主把客户区编码尺寸向下取整到 16 的倍数，避免软件 H.264 Macroblock padding 在硬件 MFT 中形成永不输出的流。`expectedGeometryVersion` 必须等于宿主最后确认的版本。旧请求到达时返回 `BAD_REQUEST`，不重新设置显示器，也不重启流。省略 `lowLatency` 等价于 `false`；该字段变化也会触发新的编码器代际。

几何提交顺序固定如下：

1. 来宾为新尺寸创建并启动新的 H.264 编码器，但暂不改变当前 virtual display。
2. 下一代编码器就绪后，在同一个 virtual display 上按顺序调用 `VirtualDisplay.resize(width,height,densityDpi)` 与 `setSurface(newSurface)`，不先显式 detach 为 `null`；Android task、`displayId` 和旧 display 的可见 Surface 保持到原子替换边界。
3. 来宾增加 `geometryVersion`，关闭旧视频连接，记录实际几何，停止旧编码器，然后返回 `streamReset=true`。
4. 宿主收到成功响应后，停止旧 `VideoPipeline`，用响应中的 `geometryVersion` 建立新 `0x5754` 连接。`StreamHello.expectedGeometryVersion` 必须匹配当前版本，否则拒绝连接。
5. 新连接先收到匹配几何的 `StreamHello`、编码器配置和 keyframe；这些项发生前不向 Android 注入新版本输入。

与当前几何完全相同时，来宾返回同一 `geometryVersion`、`streamReset=false`，宿主不得重建 decode/present pipeline。DPI 变化即使像素尺寸未变也会增加版本，因为 Android density/config 会变化。

v1.2 `Input` 的 `geometryVersion` 必须等于窗口当前版本。失配输入返回 `INPUT_REJECTED`，避免 resize 期间的坐标用旧尺寸送到新 display。`VideoFrame` 的 geometry version 必须与该连接的 `StreamHello` 一致；宿主丢弃失配帧而不是缩放旧帧。`coalesced` 只标记宿主已把连续 drag move 合并为当前最新坐标；来宾可把该 move 的注入同步降为等待结果，`down`、`up`、`cancel` 和键盘仍等待完成。

### v1.4 WHP 硬件显示器与跨进程零拷贝扩展（活跃主线）

WHP 路线彻底移除来宾 `MediaCodec` H.264 编码器、私有 `VirtualDisplay` 及 `0x5754` 视频流端口（保留上述历史 v1.1/v1.2 说明仅供 `milestone/hyperv-gen2-d1-pass` 对照）。协商 `minor >= 4` 后，独立应用窗口改由宿主 `crosvm` + `gfxstream` `WsaZeroCopySink` 驱动真实 `virtio-gpu` 硬件 scanout 并经 Win32 NT Handle + 共享时间线 Fence 零拷贝呈现：

1. **创建显示与绑定窗口：** 宿主先经 `crosvm` 控制管道（`WSA_DISPLAY_CTRL_PIPE`）发送 `{"cmd":"add","width":W,"height":H,"dpi":D,"refresh_rate":FPS}` 分配独立 `scanoutId`（`1..15`），再向 `WsaBridge` 发送带 `scanoutId`、`width`、`height`、`densityDpi` 与 `fps`（`1..240`，缺省 60）的 `OpenApp`。`WsaBridge` 通过 `DisplayAddress.Physical.getPort() == scanoutId` 定位对应的非默认 Android 物理显示器（`displayId != 0`），同步精确 `densityDpi`，在该 `displayId` 上启动目标 Activity 并返回 `zeroCopy: true`、`geometryVersion: 1`；不回退到默认显示器。
2. **原地动态几何变更：** 宿主窗口缩放/最大化/全屏时，先经 `WSA_DISPLAY_CTRL_PIPE` 发送 `{"cmd":"resize","scanout_id":S,"width":W,"height":H,"dpi":D,"refresh_rate":FPS}` 触发 `virtio-gpu` DRM 热插拔与 `ranchu HWC3` 原地 `updateParameters`（保留 `displayId` 与 Android `Task`），再向 `WsaBridge` 发送 `UpdateGeometry`。`WsaBridge` 等待 `DisplayManager.getDisplay(displayId)` 的真实尺寸同步为 `W x H`、更新 `densityDpi`、递增 `geometryVersion` 并返回 `streamReset: false`。`gfxstream` `WsaZeroCopySink` 在下一帧自动以新尺寸重附着 3 槽共享 D3D11 NT Handle 纹理环与双时间线 Fence，无需重建任何连接。
3. **关闭回收：** 宿主先调用 `CloseWindow` 让来宾移除 `Task` 并清除强制 DPI 覆写，再经 `WSA_DISPLAY_CTRL_PIPE` 发送 `{"cmd":"remove","scanout_id":S}` 触发 `crosvm` 移除硬件 scanout 并回调 `gfxstream_wsa_remove_scanout(S)` 释放该窗口全部 Vulkan/D3D11 共享显存。
4. **C1 兼容：** 未指定 `scanoutId` 与几何的 `OpenApp` 保持 C1 行为在默认显示器（`displayId = 0`）启动。

### v1.5 原生 4K 显示上限与桌面输入扩展（滚轮 / IME UTF-8 文本直传）

1. **原生 4K 像素上限：** `OpenApp` 与 `UpdateGeometry` 的单窗口总像素上限从 4,194,304 提升至 **8,847,360**（`4096×2160`，覆盖完整 4K UHD `3840×2160 = 8,294,400`），与 `crosvm` 4K UHD 软上限及 24-bit DisplayID Type I EDID 时序对齐。
2. **鼠标滚轮输入（`kind: "scroll"`）：** `{"windowId":W,"geometryVersion":G,"kind":"scroll","x":X,"y":Y,"vScroll":V,"hScroll":H,"metaState":M}`，其中 `x/y` 在 `0..width`/`0..height` 内，`vScroll`/`hScroll` 为有限浮点数（`-100..100`，至少一项非 0，正值向上/右，与 Android `MotionEvent.AXIS_VSCROLL`/`AXIS_HSCROLL` 同号）。来宾以 `InputDevice.SOURCE_MOUSE`、`MotionEvent.ACTION_SCROLL` 精准路由至该窗口的 `displayId` 与目标应用 UID。
3. **UTF-8 / 中文 IME 文本直传（`kind: "text"`）：** `{"windowId":W,"geometryVersion":G,"kind":"text","text":"..."}`（UTF-8 字符串，长度 `1..4096`）。来宾内置无弹窗输入法服务 `org.wsa.bridge/.WsaImeService`（`onEvaluateInputViewShown() == false`），核验当前活动 `EditorInfo.packageName` 属于目标窗口包名后调用 `InputConnection.commitText(text, 1)`，支持中文、日韩文、符号与 Emoji 直传到 `EditText` / `WebView` / Jetpack Compose；无活动文本输入框时，ASCII 文本自动回退到 `KeyCharacterMap.VIRTUAL_KEYBOARD` 按键注入，非 ASCII 返回非致命 `INPUT_REJECTED`。
4. **返回键与侧键：** 宿主可将鼠标右键、鼠标侧键 `XButton1`、`Alt+Left` 或 `BrowserBack` 映射为标准 `kind: "key"` 的 `KEYCODE_BACK`（`keyCode=4`）注入当前聚焦窗口。

### v1.6 已安装应用查询与单向二进制高频输入扩展

1. **已安装应用列表（`0x0013 ListApps`）：** 需协商 `minor >= 6`。来宾通过 `PackageManager.queryIntentActivities(ACTION_MAIN + CATEGORY_LAUNCHER)` 枚举所有可启动应用（排除 `org.wsa.bridge` 自身），按应用显示名排序返回 `{"apps":[{"packageName":"...","activity":"...","label":"..."},...]}`，供 F3 守护进程 `wsa-ctl list-apps` 与桌面启动器使用，零 ADB。
2. **高频输入单向二进制帧（`0x0025 FastInput`）：** 需协商 `minor >= 6`，固定 32 字节小端负载（单帧上限强制 32 字节），**不回响应帧**，用于高频拖动 `pointer move` 与滚轮 `scroll`，彻底消除每帧 JSON 编解码与同步 RTT 阻塞（离散 `down`/`up`/`cancel`/`key`/`text` 仍走 `0x0024 Input` 强同步 RPC）：

| 偏移 | 类型 | 字段 | 说明 |
|---|---|---|---|
| 0 | u32 | `windowId` | 目标窗口 ID |
| 4 | u32 | `geometryVersion` | 窗口当前几何版本；与来宾不符或窗口未聚焦时静默丢弃 |
| 8 | u8 | `kind` | `1 = pointer_move`、`2 = scroll` |
| 9 | u8[3] | `reserved` | 填 0 |
| 12 | f32 | `x` | 来宾像素 X（`0..width`） |
| 16 | f32 | `y` | 来宾像素 Y（`0..height`） |
| 20 | f32 | `vScroll` | `kind=2` 时为垂直滚轮增量；`kind=1` 时为压力 `pressure` |
| 24 | f32 | `hScroll` | `kind=2` 时为水平滚轮增量；`kind=1` 时填 0 |
| 28 | u32 | `metaState` | Android 修饰键位掩码 |

### v1.7 原生多点触控与触控笔扩展（Touch / Pen）

1. **多指/触控笔离散与完整事件（`0x0024 Input`，`kind: "touch"`，需 `minor >= 7`）：**
   - 负载：`{"windowId":W,"geometryVersion":G,"kind":"touch","action":"down|pointer_down|move|pointer_up|up|cancel","actionIndex":I,"source":"touchscreen|stylus","metaState":M,"pointers":[{"id":P,"toolType":"finger|stylus|eraser|mouse","x":X,"y":Y,"pressure":PR,"touchMajor":MAJ,"touchMinor":MIN,"orientation":ORI,"tilt":TILT},...]}`；
   - `pointers` 包含当前所有活跃触点（`1..10` 个，同一快照内 `id` 互异，`x` ∈ `0..width`，`y` ∈ `0..height`）；`pointer_down` 与 `pointer_up` 需至少 2 个触点且 `actionIndex` ∈ `0..count-1` 标识增减触点；
   - `source` 为 `"touchscreen"`（`SOURCE_TOUCHSCREEN`）或 `"stylus"`（`SOURCE_STYLUS | SOURCE_TOUCHSCREEN`）；`toolType` 映射 `TOOL_TYPE_FINGER` / `TOOL_TYPE_STYLUS` / `TOOL_TYPE_ERASER` / `TOOL_TYPE_MOUSE`；同时填充 `PointerCoords.pressure`、`touchMajor`、`touchMinor`、`orientation` 与 `AXIS_TILT`；
   - 窗口失焦、最小化或几何切换时，宿主自动补发 `action: "cancel"` 清理活跃触点；来宾严格按该窗口独占 `displayId` 注入，窗口间零串触。
2. **高频多指移动单向二进制帧（`0x0025 FastInput`，`kind = 3`，需 `minor >= 7`）：**
   - 用于 60/120 Hz 多指捏合拖动与触控笔连续书写 `ACTION_MOVE`，负载长度 `16 + pointerCount * 28` 字节（`pointerCount` ∈ `1..10`，上限 296 字节），小端序、不回响应帧，几何版本失配或失焦时静默丢弃：
     - 16 字节头：`u32 windowId`、`u32 geometryVersion`、`u8 kind=3`、`u8 source`（`0=touchscreen, 1=stylus`）、`u8 pointerCount`、`u8 reserved`、`u32 metaState`；
     - 随后 `pointerCount` 项 28 字节触点：`u16 pointerId`、`u8 toolType`（`1=finger, 2=stylus, 3=mouse, 4=eraser`）、`u8 reserved`、`f32 x`、`f32 y`、`f32 pressure`、`f32 touchMajor`、`f32 touchMinor`、`f32 tilt`。

### v1.8 宿主动态网络与受控代理同步扩展

1. **受控全局代理同步（`0x0026 SetNetworkConfig`，需 `minor >= 8`）：**
   - 当 Windows 宿主启用系统 HTTP 代理（包括 `localhost`/`127.0.0.1` 代理如 `127.0.0.1:1080`）时，保持 `libslirp` 的 `disable_access_to_host=true` 安全边界不变，由宿主 `wsa-daemon` 在同用户命名管道 `\\.\pipe\<host-guid>\vsock-22357` 启动单一白名单转发器（仅允许出站连接至当前受控 Windows 代理端点，拒绝任意宿主 loopback 访问），并下发 `SetNetworkConfig`（`httpProxy.enabled=true`, `useVsockTunnel=true`）；
   - 来宾 `WsaBridge` 在本机环回 `127.0.0.1:18080` 启动轻量 `ProxyTunnel`（将接受的环回 TCP 连接桥接至 `AF_VSOCK(CID=2, port=0x5755/22357)`），并通过 `Settings.Global.HTTP_PROXY` 写入 `127.0.0.1:18080`（触发 Android 17 `ConnectivityService` 立即广播 `PROXY_CHANGE_ACTION`）；若为局域网/公网直连代理（`useVsockTunnel=false`）则直接写入 `host:port`；关闭代理时写入 `":0"` 清空全局代理并停止隧道；
   - 会话异常断开时，若本会话曾启用过 `useVsockTunnel` 隧道，`WsaBridge` 自动停用隧道并清空 `":0"`，防止来宾残留失效代理。

### v1.9 双向剪贴板与受控文件共享扩展

1. **双向纯文本剪贴板同步（`0x0040 GetClipboard`、`0x0041 SetClipboard`，需 `minor >= 9`）：**
   - 来宾 `WsaBridge` 持有平台签名权限 `READ_CLIPBOARD_IN_BACKGROUND` 与 `SUPPRESS_CLIPBOARD_ACCESS_NOTIFICATION`，在主线程监听 `ClipboardManager` 变化并维护单调递增 `seq` 与来源标记 `origin`（`"guest"` / `"host"` / `"none"`）。
   - 宿主监听 Win32 `AddClipboardFormatListener`（`CF_UNICODETEXT`），变更或窗口激活/`Ctrl+V` 时调用 `SetClipboard` 推送到 Android（上限 16,384 UTF-16 字符且 UTF-8 ≤ 32 KiB，代理对跨编码边界安全截断）；宿主按需或定期以 `knownSeq` 调用 `GetClipboard` 拉取来宾新复制的文本并写回 Windows 剪贴板。两端均对比序号与内容摘要抑制自身回显，杜绝死循环；空闲内存回收（`idleReclaimed=true` 且无活动窗口）期间暂停来宾侧轮询。
2. **受控隔离目录共享（`0x0042 SharedList`、`0x0043..0x0045 SharedPut*`、`0x0046 SharedGet`、`0x0047 SharedDelete`，需 `minor >= 9`）：**
   - 严格限定在宿主受控目录（缺省 `%USERPROFILE%\Downloads\WSA`）与来宾独立目录 `/storage/emulated/0/Download/WindowsShared` 之间双向同步，**绝不暴露宿主整个用户盘或任意来宾路径**。
   - 路径校验：所有 `path` 必须为规范化相对路径（`/` 分隔，深度 ≤ 16，总长 ≤ 512 字节）；两端严格拒绝空段、`.`、`..`、`\`、控制字符、Windows 保留设备名（`CON`/`NUL`/`COM1` 等）、内部暂存前缀 `.wsa_tmp_*` 以及任何符号链接（来宾逐级 `Os.lstat` 检查 `S_ISLNK`，宿主检查 `FILE_ATTRIBUTE_REPARSE_POINT`）与 `canonicalPath` 越界。
   - 流式传输与原子落盘：`SharedList` 支持可选 `afterPath` 分页游标直至 `truncated=false`；文件上传（`SharedPutBegin` + 零或多帧 `SharedPutData` + `SharedPutCommit`）使用同一 `requestId` 流式分块（宿主逐帧加锁可与窗口输入并发交错）写入最大 512 MiB 文件，若宿主读盘异常可发 `SharedPutCommit({"abort":true})` 立即清理暂存文件；正常提交校验字节数与 SHA-256、`fsync` 后原子重命名至目标路径并触发 `MediaScannerConnection` 与 `WsaSharedDocumentsProvider`（`org.wsa.bridge.shared`，根 `documentId="shared:"`）内容变更通知；文件下载（`SharedGet`）返回带 20 字节二进制小端头（`eof`、`totalSize`、`mtimeMs`）的原始字节块（无 Base64 膨胀）。

### v1.10 Windows 桌面深度集成扩展（免包名安装、应用卸载、图标提取与通知桥接）

1. **免包名 APK 直装与卸载（`0x0010 InstallBegin` 增强、`0x0014 UninstallApp`，需 `minor >= 10`）：**
   - 协商 `minor >= 10` 时，宿主在双击/拖放任意文件名 `.apk` 安装时可省略 `InstallBegin.packageName`（或传 `""`）；来宾在校验完整字节数与 SHA-256 后，通过系统 `ApkLiteParseUtils` 解析 APK 清单真实包名（严格拒绝覆盖 `org.wsa.bridge` 自身），提交 `PackageInstaller` 并返回真实 `packageName`、`versionCode` 与 `label`。若宿主显式提供非空 `packageName`，则保持原精确包名约束不变。
   - `0x0014 UninstallApp` 允许卸载非系统用户应用（拒绝卸载 `org.wsa.bridge` 及未更新的内置系统应用，失败返回 `UNINSTALL_FAILED`），宿主随后自动清理对应的 Windows 开始菜单 `.lnk` 与缓存 `.ico`/`.png`。
2. **应用图标无损提取（`0x0015 GetAppIcon` 与 `0x0013 ListApps` 扩展，需 `minor >= 10`）：**
   - `ListApps` 为每项补充 `versionCode` 与 `isSystem`；宿主按 `(packageName, versionCode)` 缓存图标，缺省或版本更新时发送 `GetAppIcon`（`size` ∈ `32..256`，默认 `128`），来宾将应用启动器 `Drawable` 光栅化为 `ARGB_8888` PNG 并以二进制响应帧 `0x8015`（≤ 1 MiB）直接返回，宿主据此生成多尺寸 Windows `.ico` 与开始菜单快捷方式（`%APPDATA%\Microsoft\Windows\Start Menu\Programs\WSA\`）。
3. **Android 通知监听与点击直达窗口（`0x0050 GetNotifications`、`0x0051 NotificationAction`，需 `minor >= 10`）：**
   - 来宾 `WsaBridge` 内置 `WsaNotificationListenerService`（通过平台签名 `MANAGE_NOTIFICATION_LISTENERS` 自动授权绑定），记录应用通知发布/更新（`action="posted"`）与移除（`action="removed"`）单调递增事件流（过滤自身与空内容系统常驻占位通知）。
   - 宿主以 `afterSeq` 增量拉取 `GetNotifications`（单包 UTF-8 JSON ≤ 40 KiB，超量置 `hasMore=true` 分页）并转发为 Windows 原生 Toast 通知；用户点击 Windows Toast 时，宿主聚焦该应用已打开的 WSA 窗口（未打开则自动拉起零拷贝窗口）并携带目标窗口 `displayId` 调用 `NotificationAction({"action":"activate","key":"...","displayId":D})`，在目标 `displayId` 上直接触发通知 `contentIntent`（`PendingIntent`）；关闭通知则调用 `action="dismiss"` 同步清除来宾通知。

### v1.11 可选 GMS 生命周期与两阶段渐进式内存治理扩展（H3）

1. **按应用自动探测与 3 态覆盖（`0x0052 GetGmsStatus`、`0x0053 SetGmsControl`、`0x0013 ListApps` 扩展，需 `minor >= 11`）：**
   - 当可选只读扩展盘 `gms-addon.img` 已挂载时，来宾 `WsaBridge` 在启动后默认将 GMS 核心包（`com.google.android.gms`、`com.android.vending`、`com.google.android.gsf` 等）置于 Stage 2 禁用态（0 进程、0 常驻内存），同时在 `ListApps` 与 `GetAppIcon` 中保留 Google Play Store 快捷入口；
   - 每次 `OpenApp` 启动应用前，`GmsGovernor` 自动检查包名与 APK 清单元数据（`com.google.android.gms.version`、`com.google.firebase.*`、`com.google.android.geo.API_KEY`）、申请权限（`com.google.android.c2dm.*` / `com.google.android.gms.*` / `com.android.vending.*`）与共享库，并结合持久化的单应用 3 态覆盖策略（`auto` / `force_on` / `force_off`）判定 `effectiveRequiresGms`；
   - 不依赖 GMS 的应用打开时不唤醒 GMS；需要 GMS 的应用递增活跃 GMS 窗口引用计数，并在启动 Activity 前自动恢复 GMS（从 `frozen` 态同步解冻 `< 100 ms`，或从 `disabled` 态启用）。
2. **两阶段渐进式空闲内存治理：**
   - 活跃 GMS 窗口引用计数归零后，经 `stage1FreezeDelaySec`（缺省 30 s）进入 **Stage 1（`frozen`）**：经平台签名权限 `FORCE_STOP_PACKAGES` 保护的 `ActivityManagerService.wsaManagePackageFreeze` 对 GMS 进程组执行粘性 cgroup v2 Freezer 冻结（`cgroup.freeze = 1` + Binder 冻结）及全量 `process_madvise(MADV_PAGEOUT)` 换出至来宾 `/dev/block/zram0`，并配合宿主 `EmptyWorkingSet` 裁减工作集，保留进程实现 `< 100 ms` 温恢复；
   - 经 `stage2DisableDelaySec`（缺省 300 s）或全部 WSA 窗口关闭触发宿主空闲回收时进入 **Stage 2（`disabled`）**：自动解冻、`forceStopPackage` 并以 `COMPONENT_ENABLED_STATE_DISABLED_USER` 停用 GMS 核心包（0 进程、0 客体内存、0 后台唤醒）。

### v1.12 多媒体外设与手柄直通扩展（H5）

1. **手柄输入直通（`0x0024 Input` `kind="gamepad"` 与 `0x0025 FastInput` `kind=4`，需 `minor >= 12`）：**
   - 宿主轮询 Windows XInput / DirectInput 控制器（或接受自动化测试注入），仅向当前获焦 Android 窗口的 `windowId` 发送手柄事件；切换窗口焦点时宿主先向原窗口补发按键抬起与归中摇杆，防止跨窗口按键粘连或串窗。
   - `0x0024 Input` 新增 `kind: "gamepad"`：
     - 按键事件：`{"windowId":W,"geometryVersion":V,"kind":"gamepad","action":"button_down|button_up","controllerId":0..3,"keyCode":K,"repeatCount":0}`，来宾以 `InputDevice.SOURCE_GAMEPAD | InputDevice.SOURCE_DPAD` 注入绑定该窗口 `displayId` 的 `KeyEvent`（支持 `KEYCODE_BUTTON_A/B/X/Y/L1/R1/L2/R2/THUMBL/THUMBR/START/SELECT/MODE` 与 `KEYCODE_DPAD_UP/DOWN/LEFT/RIGHT`）；
     - 摇杆/扳机轴事件：`{"windowId":W,"geometryVersion":V,"kind":"gamepad","action":"motion","controllerId":0..3,"axisX":..,"axisY":..,"axisZ":..,"axisRz":..,"axisLTrigger":..,"axisRTrigger":..,"axisHatX":..,"axisHatY":..}`（各轴须为有限浮点，摇杆/十字键范围 `[-1.0, 1.0]`、扳机 `[0.0, 1.0]`），来宾以 `InputDevice.SOURCE_JOYSTICK | InputDevice.SOURCE_GAMEPAD` 注入绑定该窗口 `displayId` 的 `MotionEvent.ACTION_MOVE`。
   - `0x0025 FastInput` 新增 `kind = 4`（44 字节小端定长二进制帧：`[u32 windowId, u32 geometryVersion, u8 kind=4, u8 controllerId, u16 reserved, f32 axisX, f32 axisY, f32 axisZ, f32 axisRz, f32 axisLTrigger, f32 axisRTrigger, f32 axisHatX, f32 axisHatY]`），用于高频率无 JSON 分配摇杆同步，未获焦或 `geometryVersion` 失配静默丢弃。
2. **专用 `AF_VSOCK` 多媒体数据通道（不占用主控制帧，主画面零拷贝链路保持 0 MF/H.264）：**
   - `AF_VSOCK (CID=2, port=22358 / 0x5756)`：来宾 `android.hardware.media.c2-service-wsa`（`c2.wsa.{avc,hevc,vp9,av1}.decoder`）至宿主隔离进程 `wsa-media-bridge.exe` 的 D3D11VA/DXVA 硬件解码二进制通道（魔数 `WSAV` `0x56415357`）；
   - `AF_VSOCK (CID=2, port=22359 / 0x5757)`：来宾 `android.hardware.camera.provider-V1-wsa-service` 至 `wsa-media-bridge.exe` 的 Windows Media Foundation 摄像头直通按需采集通道（魔数 `WSAC` `0x43415357`，关闭会话即刻释放物理摄像头，缺设备或指定模式时平滑回退至合成测试源）。
   - `Hello` 响应同步补充只读能力观测字段 `cameraSupported`（bool）与 `hwVideoDecoders`（字符串数组）。

### v1.3 发行观察扩展

`minor >= 3` 的客户端可在 `OpenApp` 发送 `stringExtras`，约束沿用上表；只有目标 Activity 收到这些 Intent 字符串。`Hello` 还返回真实 `buildType`、build tags、`ro.secure`、APK/bridge `debuggable`、SELinux enforcing 状态和有效 ADB TCP 端口。没有配置端口时 `adbTcpPort=-1`。这些只读字段让发行验收不依赖开放 ADB 或 guest shell。

## 会话与窗口

- 第一帧必须是 `Hello`。`major` 不等于 1 时回 `UNSUPPORTED_VERSION`（附 `supported`）并断开；`minor` 取双方较小值。固定几何 C2 宿主可要求 `minor >= 1`，动态单窗或多窗宿主至少要求 `minor >= 2`；当前 D1/C2/C3 宿主要求 `minor >= 3`，确保 launch extra 和安全状态可观察。v1.0 对端不能创建独立窗口。
- 每次 `Hello` 成功产生新的 `sessionId`。来宾同时只保留一个会话；新会话握手成功后，旧连接收到 `SESSION_REPLACED` 并被关闭。
- `windowId` 由宿主分配，取值 `1..2147483647`，只在所属会话内有效。断开后来宾丢弃该会话的窗口映射（task 不被结束）；新会话引用旧会话的 `windowId` 会被拒绝。
- 带 `windowId` 的请求先校验窗口：`windowId` 缺失、不是整数、为 0 或越界，`OpenApp` 使用本会话已占用的标识，或其他请求使用本会话中不存在的标识，均回 `INVALID_WINDOW`。
- v1.0（C1）中 `OpenApp` 在默认显示器启动应用的启动器 Activity（或指定的已导出 Activity）。v1.1（C2）指定几何时创建私有、可信、独立焦点的虚拟显示器，使用 `MediaCodec` H.264 输入 Surface，并按响应中的 `displayId` 启动；目标显示器启动失败时返回错误，不回落到默认屏。
- `OpenApp` 等待 Activity task 可见最多 25 秒，低于宿主 30 秒请求上限；4-vCPU 冷启动或首次 dex2oat 超过旧 10 秒窗口时不得误判为“display off”。
- `SetFocus(true)` 会同时清除该会话其他窗口的焦点。它是桥内输入门控，不改变 Android 全局焦点策略。`Input` 只接受当前 `focused=true` 的 C2/C3 窗口；输入事件同时携带该窗口 `displayId` 和目标应用 UID，使它们不能进入其他窗口。
- 每个 C2/C3 窗口最多有一条视频连接；单个窗口的重连只替换自己的连接，不影响其他窗口。
- C2/C3 虚拟窗口在 `CloseWindow`、会话被替换或控制连接结束时移除对应 task、关闭画面流并释放显示器。没有指定 C2 几何的 C1 旧窗口仍沿用“断线后保留 task，只丢映射”的行为。

## 错误码

| code | fatal | 含义 |
|---|---|---|
| `BAD_FRAME` | 是 | magic 不符或 `flags` 非 0 |
| `MESSAGE_TOO_LARGE` | 是 | `length` 超过该类型上限 |
| `HELLO_REQUIRED` | 是 | 握手前收到其他消息 |
| `UNSUPPORTED_VERSION` | 是 | 主版本不支持 |
| `TIMEOUT` | 是 | 握手或负载未在时限内到达 |
| `SESSION_REPLACED` | 是 | 新会话已接管 |
| `BAD_REQUEST` | 否 | JSON 无效、字段缺失或取值非法 |
| `UNKNOWN_TYPE` | 否 | 未定义的消息类型（负载已按 64 KiB 上限读出并丢弃） |
| `INVALID_WINDOW` | 否 | 见上 |
| `INSTALL_FAILED` | 否 | 安装校验或 PackageInstaller 失败 |
| `UNINSTALL_FAILED` | 否 | 拒绝卸载桥自身/内置系统应用，或 PackageInstaller 卸载失败 |
| `PACKAGE_NOT_FOUND` | 否 | 请求的目标包或组件未安装 |
| `LAUNCH_FAILED` | 否 | 包或 Activity 不存在、未导出，或 task 未出现 |
| `INPUT_REJECTED` | 否 | 窗口未获焦点、geometry version 失配、InputManager 拒绝或目标事件无法注入 |
| `STORAGE_UNAVAILABLE` | 否 | 来宾共享外部存储（`/storage/emulated/0`）尚未挂载就绪 |
| `NOT_IMPLEMENTED` | 否 | 已定义但当前版本未实现 |
| `INTERNAL` | 否 | 来宾内部错误 |

非致命错误后连接保持，后续合法请求照常处理。

## 权限边界

来宾代理只提供上表操作：不执行 shell 命令、不读写任意来宾系统路径（文件共享严格沙盒化在 `/storage/emulated/0/Download/WindowsShared` 并拒绝一切符号链接与路径穿越）、不暴露 ADB。安装内容只来自本连接传入的字节；代理拒绝安装或替换自身包。

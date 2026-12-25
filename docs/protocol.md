# 宿主桥协议 v1

Windows 宿主与来宾 Android 之间的控制协议。实现：来宾 [WsaBridge](../aosp-overlays/wsa-bridge/README.md)，宿主 [Wsa.Host.Bridge](../host/README.md)。本文是两端的共同规范；改协议时两端与本文同一提交更新。

## 传输

- 来宾在 `AF_VSOCK` 端口 **`0x5753`（22355）** 上监听，地址 `VMADDR_CID_ANY`。
- 宿主用 `AF_HYPERV`（`HV_PROTOCOL_RAW`）连接 `(VmId, ServiceId)`。`VmId` 是 Hyper-V VM 的 GUID（`(Get-VM).Id`）；`ServiceId` 由 vsock 端口按 Linux `hv_sock` 规则映射：GUID 的 Data1 为端口号，其余固定为 `facb-11e6-bd58-64006a7986d3`。端口 `0x5753` 对应 **`00005753-facb-11e6-bd58-64006a7986d3`**。
- 只用这一条流连接做控制。画面通道（C2）使用另一条连接，不与控制复用。
- 不经过网络栈，不依赖 ADB。

实测行为（2026-12-25，Windows 11 宿主 + 本项目 Hyper-V 内核，`tools/vsock-echo.c` 与 Python `socket.AF_HYPERV` 探针）：

| 情况 | 结果 |
|---|---|
| 宿主连接来宾监听端口 | 无需在宿主注册表 `GuestCommunicationServices` 下注册服务 GUID；约 2 ms 建立连接。来宾 `accept` 看到 `peer_cid=2`（`VMADDR_CID_HOST`），本端 CID 为 `VMADDR_CID_ANY` |
| 来宾端口无人监听 | 不会立即被拒绝，而是等到 `HVSOCKET_CONNECT_TIMEOUT` 后报 `WSAETIMEDOUT (10060)`。宿主轮询时把单次连接超时设为 3 秒并重试 |
| 宿主关闭连接 | 来宾 `read` 返回 0（EOF） |
| 来宾关闭连接或来宾进程退出 | 宿主 `recv` 返回 0（EOF） |
| 非管理员令牌连接 | 立即报 `WSAEACCES (10013)`；宿主侧只有管理员级进程能连接 VM 的 Hyper-V Socket |

## 帧

所有整数为小端序。每帧 16 字节头加负载：

| 偏移 | 类型 | 字段 | 说明 |
|---|---|---|---|
| 0 | u32 | `magic` | `0x42415357`（字节序列 `W S A B`） |
| 4 | u16 | `type` | 消息类型，见下表 |
| 6 | u16 | `flags` | 必须为 0 |
| 8 | u32 | `requestId` | 宿主为每个请求分配，非 0；响应与错误回填同一值 |
| 12 | u32 | `length` | 负载字节数 |

- JSON 负载（UTF-8 对象）上限 **64 KiB**；`InstallData` 二进制负载上限 **1 MiB**。来宾在读取负载**之前**按类型检查 `length`，超限即回 `MESSAGE_TOO_LARGE` 并断开，不读取或缓存超限数据。
- 来宾收到帧头后，负载必须在 30 秒内收齐，否则断开。连接建立后 10 秒内必须收到 `Hello`。
- 宿主对每个请求设置超时：一般请求 30 秒，`InstallCommit` 180 秒。来宾单次写超时 30 秒；同时最多保留 4 条连接（含尚未握手的），超出的连接被立即关闭。

## 消息

| type | 名称 | 方向 | 负载 | 成功响应负载 |
|---|---|---|---|---|
| `0x0001` | `Hello` | 宿主→来宾 | `{"major":1,"minor":0,"client":"..."}` | `{"major":1,"minor":0,"server":"...","sessionId":"<16 hex>","maxJson":65536,"maxData":1048576,"sdk":37,"fingerprint":"..."}` |
| `0x0002` | `Ping` | 宿主→来宾 | 空 | `{}` |
| `0x0010` | `InstallBegin` | 宿主→来宾 | `{"packageName":"...","size":N,"sha256":"<64 hex>"}` | `{}` |
| `0x0011` | `InstallData` | 宿主→来宾 | APK 字节片段 | 无（出错时回 `Error`） |
| `0x0012` | `InstallCommit` | 宿主→来宾 | `{}` | `{"packageName":"...","versionCode":N}` |
| `0x0020` | `OpenApp` | 宿主→来宾 | `{"windowId":W,"packageName":"...","activity":"可选"}` | `{"windowId":W,"taskId":T,"displayId":D,"component":"..."}` |
| `0x0021` | `CloseWindow` | 宿主→来宾 | `{"windowId":W}` | `{"windowId":W,"taskRemoved":true}` |
| `0x0022` | `UpdateGeometry` | 宿主→来宾 | `{"windowId":W,...}` | v1.0 未实现 |
| `0x0023` | `SetFocus` | 宿主→来宾 | `{"windowId":W}` | v1.0 未实现 |
| `0x0024` | `Input` | 宿主→来宾 | `{"windowId":W,...}` | v1.0 未实现 |
| `0x8000 \| type` | 响应 | 来宾→宿主 | 见上 | |
| `0xFFFF` | `Error` | 来宾→宿主 | `{"code":"...","message":"...","fatal":bool}` | |

`InstallBegin`、全部 `InstallData` 与 `InstallCommit` 使用同一个 `requestId`；同一会话同时只能有一个安装，`size` 取值 `1..1 GiB`。`InstallData` 不逐片应答；中途出现的错误（如超出声明大小）留到 `InstallCommit` 统一返回，所以每次安装只有一个结果。来宾在提交前校验总字节数与 SHA-256，并用 `packageName` 约束安装结果（包名不符则安装失败）。断开时未提交的安装被放弃。

## 会话与窗口

- 第一帧必须是 `Hello`。`major` 不等于 1 时回 `UNSUPPORTED_VERSION`（附 `supported`）并断开；`minor` 取双方较小值。
- 每次 `Hello` 成功产生新的 `sessionId`。来宾同时只保留一个会话；新会话握手成功后，旧连接收到 `SESSION_REPLACED` 并被关闭。
- `windowId` 由宿主分配，取值 `1..2147483647`，只在所属会话内有效。断开后来宾丢弃该会话的窗口映射（task 不被结束）；新会话引用旧会话的 `windowId` 会被拒绝。
- 带 `windowId` 的请求先校验窗口：`windowId` 缺失、不是整数、为 0 或越界，`OpenApp` 使用本会话已占用的标识，或其他请求使用本会话中不存在的标识，均回 `INVALID_WINDOW`。
- v1.0（C1）中 `OpenApp` 在默认显示器启动应用的启动器 Activity（或指定的已导出 Activity），并把 `windowId` 映射到实际 task。每窗口独立虚拟显示器在 C2 实现；届时来宾拒绝在目标显示器启动时返回错误，不回落到默认屏。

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
| `LAUNCH_FAILED` | 否 | 包或 Activity 不存在、未导出，或 task 未出现 |
| `NOT_IMPLEMENTED` | 否 | 已定义但当前版本未实现 |
| `INTERNAL` | 否 | 来宾内部错误 |

非致命错误后连接保持，后续合法请求照常处理。

## 权限边界

来宾代理只提供上表操作：不执行 shell 命令、不读写宿主指定的来宾路径、不暴露 ADB。安装内容只来自本连接传入的字节；代理拒绝安装或替换自身包。

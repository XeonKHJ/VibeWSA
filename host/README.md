# Windows 宿主组件

需要 .NET SDK 10（已验证 `10.0.401`）。构建：

```powershell
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release
```

| 项目 | 内容 |
|---|---|
| `src/Wsa.Host.Bridge` | [宿主桥协议](../docs/protocol.md) 的宿主端：`AF_HYPERV` 端点（`HyperVSocketEndPoint`）、帧编解码、请求超时、安装与窗口请求 |
| `src/wsa-hostctl` | 命令行工具；`c1-acceptance` 执行 C1 验收序列 |
| `src/wsa-c2-window` | WinUI 3/C++/WinRT 窗口；C2 单窗与 C3 双窗共用 `SwapChainPanel` + D3D11/DXGI + Media Foundation 硬件 H.264 解码，控制/画面走独立 Hyper-V Socket。构建、CLI 与验收见 [README](src/wsa-c2-window/README.md) |

`wsa-hostctl` 必须在**管理员**权限下运行：Windows 拒绝非管理员令牌连接 VM 的 Hyper-V Socket（`WSAEACCES`）。VM GUID 用 `(Get-VM <名称>).Id` 获取：

```powershell
$vmId = (Get-VM WsaHyperVB2).Id
$hostctl = 'host\src\wsa-hostctl\bin\Release\net10.0-windows\wsa-hostctl.exe'
& $hostctl hello --vm-id $vmId --wait-seconds 120
& $hostctl install --vm-id $vmId --apk C:\ProgramData\WsaHyperV\B2\apks\WsaDexProbe.apk --package org.wsa.probe.dex
& $hostctl open --vm-id $vmId --window 1 --package org.wsa.probe.dex
```

每次调用都是一个独立会话；连接关闭后，来宾丢弃该会话的窗口映射（应用 task 保留）。完整验收用 [probe-hyperv-c1.ps1](../tools/probe-hyperv-c1.ps1)，见 [复现手册](../docs/reproduce.md)。

C2 窗口必须在管理员 PowerShell 中运行，直到后续宿主特权代理（D 阶段）完成。其 Hyper-V Socket 控制流复用 `org.wsa.bridge`：固定单窗可要求 v1.1，当前可 resize 单窗与双窗口要求 v1.3；v1.2 仍是动态几何语义，v1.3 增加发行观察与受限 launch extra。每个窗口的画面端口均为 `0x5754`。

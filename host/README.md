# Windows 宿主组件

所有宿主组件均在 **Windows 11 x64 普通用户权限（Medium Integrity，`S-1-16-8192`）** 下运行，通过 `crosvm` 非管理员本地命名管道与来宾 `WsaBridge`、`virtio-gpu / gfxstream` 零拷贝渲染通道通信，不依赖管理员权限或 ADB。

## 模块划分

| 目录 / 项目 | 说明 |
|---|---|
| `host/core/` | 无 UI 耦合的核心运行时库：`TextUtil`、`BridgeProtocol`（WSAB v1.6 帧与 32 字节单向 `FastInput`）、`DisplayControl`（`WSA_DISPLAY_CTRL_PIPE`）、`GeometryTxEngine`（原子跨通道几何事务）、`ZeroCopyCore`（D3D11.4 共享 NT Handle + 双时间线 Fence + 多卡 `AdapterLuid` 对齐） |
| `host/window-host/` | 统一单/多窗 WinUI 3 宿主（`wsa-window-host.exe`），由 `AndroidWindow` + `WindowHostApp` 驱动任意数量独立原生窗口 |
| `host/tests/` | 独立自动化验收与压测套件（`AcceptanceSuite.{h,cpp}`），通过公开 API 驱动 `WindowHostApp` 执行 C2 / C3 / E1 / F1 / F2 验收 |
| `host/src/Wsa.Host.Bridge/` | C# 宿主桥协议库（v1.6，供 `wsa-hostctl` 与 C1 验收使用） |
| `host/src/wsa-hostctl/` | C# 命令行控制与 C1 协议验收工具（`wsa-hostctl.exe`） |

## 构建

```powershell
# C# 宿主桥与 C1 验收工具（需 .NET SDK 10）
dotnet build host\src\wsa-hostctl\wsa-hostctl.csproj -c Release

# WinUI 3 零拷贝窗口宿主（需 Visual Studio 2022/18 C++ & Windows App SDK）
msbuild host\window-host\wsa-window-host.vcxproj /t:Restore,Build /p:Configuration=Release /p:Platform=x64 /m
```

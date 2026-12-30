# `wsa-window-host`（统一 WinUI 3 跨进程零拷贝窗口宿主）

`wsa-window-host.exe` 是 Windows 11 x64 普通用户（Medium Integrity）下运行的统一单窗 / 多窗 WinUI 3 宿主，底层复用 [host/core/](../core/)，自动化验收与压测外置在 [host/tests/AcceptanceSuite.cpp](../tests/AcceptanceSuite.cpp)。

## 职责划分

- **`host/core/TextUtil.h`**：UTF-8/UTF-16 转换、4K UHD 尺寸对齐（`FitDisplaySize`，8 像素宽度对齐）与 QPC 微秒计时。
- **`host/core/BridgeProtocol.{h,cpp}`**：WSAB v1.6 协议客户端（非管理员命名管道、`ListApps`、以及 32 字节单向二进制 `FastInput`）。
- **`host/core/DisplayControl.{h,cpp}`**：`crosvm` `WSA_DISPLAY_CTRL_PIPE` JSON-lines 动态硬件显示控制客户端（`add`/`resize`/`remove`/`list`）。
- **`host/core/GeometryTxEngine.{h,cpp}`**：串行化的跨通道几何事务状态机（`DisplayControl::ResizeDisplay` → `ControlClient::UpdateGeometry`）。
- **`host/core/ZeroCopyCore.{h,cpp}`**：D3D11.4 共享纹理 NT Handle + 双时间线 `ID3D11Fence` 零拷贝呈现引擎，并在握手时通过 `WsaZcAttachReqV2`（`"WSA4"`）与 `IDXGIFactory4::EnumAdapterByLuid` 强制与 `gfxstream` Vulkan 绑定至同一 GPU `AdapterLuid`。
- **`host/window-host/AndroidWindow.{h,cpp}`**：单个原生 WinUI 3 窗口（PMv2 DPI、`CompositionScaleChanged`、防抖 resize、键鼠/滚轮/返回键、TSF 隐藏 `TextBox` 中文输入法、v1.6 单向 `FastInput`）。
- **`host/window-host/WindowHostApp.{h,cpp}`**：统一多窗 WinUI 3 应用宿主（单窗即 `N = 1`，多窗即 `N >= 2`）。

## 构建

```powershell
msbuild host\window-host\wsa-window-host.vcxproj /t:Restore,Build /p:Configuration=Release /p:Platform=x64 /m
```

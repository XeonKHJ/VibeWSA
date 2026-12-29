# C2/C3/E1/F1 Windows WHP Zero-Copy Host Window

This directory contains the unpackaged, self-contained x64 C++/WinRT WinUI 3 host window
for **Windows 11 x64 Hyper-V WHP (`crosvm --hypervisor whpx` + `virtio-gpu / gfxstream`)**.
It runs completely under **Medium Integrity (non-admin, `S-1-16-8192`)** with **zero H.264/AVC
codec** (`mfplat.dll`, `mfcore.dll`, `msmpeg2vdec.dll` are not linked or loaded) and **zero CPU
pixel copy** on the render path.

## Architecture

- **Process separation**: `crosvm.exe` + `gfxstream_backend.dll` run in one non-admin process;
  `wsa-c2-window.exe` runs in a separate non-admin WinUI 3 process.
- **Cross-process GPU zero-copy (`ZeroCopyHub` / `ZeroCopyWindowSurface`)**:
  - Connects to `gfxstream`'s `WsaZeroCopySink` over `--zerocopy-pipe` (`\\.\pipe\<guid>\wsa-zerocopy`).
  - Suppresses Android primary background `scanoutId=0` with `slotCount=0` (0 VRAM).
  - For each active window (`scanoutId >= 1`), creates 3 shared D3D11 `BGRA8_UNORM` textures
    (`D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED`) and 2 shared
    `ID3D11Fence` timeline semaphores (`vkDoneFence`, `d3dDoneFence`), duplicates the NT handles
    into `crosvm.exe` (`OpenProcess(PROCESS_DUP_HANDLE)`), and synchronizes GPU-to-GPU via
    `ID3D11DeviceContext4::Wait` / `CopyResource` / `Signal` into a per-window `IDXGISwapChain2`
    bound to a WinUI 3 `SwapChainPanel`.
- **Dynamic hardware display control (`DisplayControlClient`)**:
  - Speaks JSON lines over `--display-ctrl-pipe` (`\\.\pipe\<guid>\wsa-display-ctrl`) to add,
    resize, and remove hardware `virtio-gpu` scanouts (`scanoutId 1..15`) up to native 4K UHD
    (`3840×2160`) at 60/120 Hz.
  - Supports `--density auto` (tracks monitor DPI via `QueryWindowAndroidDpi`) and `--fps auto`
    (DRR-safe maximum monitor refresh rate via `EnumDisplaySettingsW`).
- **Control channel (`ControlClient`) & desktop input**:
  - Speaks [Protocol v1.5](../../../docs/protocol.md) over `--control-pipe`
    (`\\.\pipe\<guid>\vsock-guest-22355`), opening each app directly on its hardware display
    (`scanoutId`) and keeping task/display identity across in-place `UpdateGeometry`
    (`streamReset: false`).
  - Forwards pointer, mouse wheel (`kind: "scroll"`), Back navigation (right-click / `XButton1` /
    `Alt+Left` / `BrowserBack`), and Windows native TSF Chinese/Unicode IME commits via an
    invisible `TextBox` (`kind: "text"` → guest headless `WsaImeService`), with backwards
    compatibility when connected to v1.4 guests.

## Build

```powershell
$msbuild = 'C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe'
& $msbuild host\src\wsa-c2-window\wsa-c2-window.vcxproj `
  /restore /p:Configuration=Release /p:Platform=x64 /m
```

Output: `host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe`.

## Run (Medium Integrity, non-admin)

- **C2 single-window acceptance**: `tools\probe-whp-c2.ps1`
- **C3 dual-window lifecycle acceptance**: `tools\probe-whp-c3.ps1`
- **D1 release `user` zero-ADB acceptance**: `tools\probe-whp-d1.ps1`
- **E1 60/120 Hz + 3D multi-window VRAM stress**: `tools\probe-whp-e1.ps1`
- **F1 native 4K UHD, auto-DPI/FPS, scroll, Back, and Chinese IME**: `tools\probe-whp-f1.ps1`

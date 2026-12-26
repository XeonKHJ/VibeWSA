# C2 Windows host window

This directory contains the unpackaged, self-contained x64 C++/WinRT C2 host.
It owns one WinUI 3 `Window` and one `SwapChainPanel`; H.264 is decoded by a
hardware-only Media Foundation MFT into a D3D11 texture and converted/presented
through D3D11 video processing and a DXGI composition swap chain.

## Build

Requirements:

- Visual Studio 2026 Community 18.10.3 with Desktop development with C++ and
  MSVC 14.51.36231 (`v145`)
- Windows SDK 10.0.28000.0
- NuGet package `Microsoft.WindowsAppSDK` **1.8.260209005**
- NuGet package `Microsoft.Windows.CppWinRT` **2.0.250303.1**

Restore and build from the repository root:

```powershell
$msbuild = 'C:\Program Files\Microsoft Visual Studio\18\Community\MSBuild\Current\Bin\MSBuild.exe'
& $msbuild host\src\wsa-c2-window\wsa-c2-window.vcxproj `
  /restore /p:Configuration=Release /p:Platform=x64 /m
```

The result is under
`host\src\wsa-c2-window\bin\Release\x64`. It is unpackaged and
`WindowsAppSDKSelfContained=true`; run it from that directory with the
self-contained Windows App SDK files that MSBuild copied beside the executable.

## Run

Hyper-V Socket access requires an elevated process:

```powershell
$vmId = (Get-VM WsaHyperVB2).Id
& .\host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe `
  --vm-id $vmId `
  --apk C:\ProgramData\WsaHyperV\B2\apks\WsaDexProbe.apk `
  --package org.wsa.probe.dex `
  --width 720 --height 1280 --density 320
```

Optional arguments are `--activity`, `--width`, `--height`, `--density`, `--fps`,
`--acceptance`, `--duration-seconds`, and `--connect-wait-seconds`.
`--h264-dump` writes the received Annex-B stream to a file for decoder diagnosis.
`--acceptance` sends focus, touches the probe input target at
`(width/2, 104*densityDpi/160)`, then types `C2_OK` (`C2_POINTER_OK` and
`C2_TEXT=C2_OK` are the expected guest log markers), observes
video frames, requests window closure, prints `performance` counters, and exits
zero only when all checks pass:

```powershell
& .\host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe `
  --vm-id $vmId `
  --apk C:\path\to\probe.apk `
  --package org.wsa.probe.dex `
  --acceptance --duration-seconds 10 `
  --screenshot C:\evidence\c2-frame.png
```

The control connection uses guest port `0x5753`; the video connection uses
`0x5754`. A missing hardware D3D11 device or hardware H.264 MFT is fatal. There is
no software decode, `Image`, or `SoftwareBitmap` fallback. Input is scoped by the
single `windowId` and normal mouse, pointer, arrow, editing, modifier, digit,
letter, and F-key events are mapped to Android key/motion events.

The guest software encoder can take more than 10 seconds for its first cold
frame, so acceptance waits up to 30 seconds for the first presented frame, then
clears warm-up latency/backlog and measures a full 10-second interval. The C2
probe VM uses 4 vCPUs; `New-WsaHyperVVm` keeps its 2-vCPU default for B2/C1.
AF_HYPERV video receive is blocking, and shutdown closes the socket before
joining the network thread.

Run-time validation still requires a C2-enabled guest image. C2 does not add the
privileged-agent/UAC separation; validation may run this executable elevated.

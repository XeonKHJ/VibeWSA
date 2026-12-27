# C2/C3 Windows host window

This directory contains the unpackaged, self-contained x64 C++/WinRT C2 host.
The default C2 mode owns one WinUI 3 `Window`; adding `--second-activity` selects
C3 mode with a second `Window`. Each window has its own `SwapChainPanel`, D3D11
renderer, hardware-only Media Foundation H.264 MFT, counters, focus state and
`0x5754` stream. C3 shares one `0x5753` control connection.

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
`--acceptance`, `--duration-seconds`, `--connect-wait-seconds`, and
`--composition-scale-test` / `--cross-dpi-test`. `--network-url URL` adds the
bounded protocol `stringExtras.network_url` value for release probes. `--static-app`
keeps the functional first-frame/screenshot/close checks while omitting continuous
animation performance gates for Native/WebView-style static content.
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

`--screenshot-delay-seconds N` postpones capture until at least N seconds after
the decoder starts. D1 uses this after a probe has completed its network and
release-feature UI update instead of capturing the initial loading frame.

The control connection uses guest port `0x5753`; the video connection uses
`0x5754`. A missing hardware D3D11 device or hardware H.264 MFT is fatal. There is
no software decode, `Image`, or `SoftwareBitmap` fallback. Input is scoped by the
single `windowId` and normal mouse, pointer, arrow, editing, modifier, digit,
letter, and F-key events are mapped to Android key/motion events.

C2 negotiates protocol 1.3 and follows the native WinUI/AppWindow client size;
the v1.2 dynamic geometry wire shape remains unchanged.
Dragging the Windows border, maximizing and restoring request a real Android
virtual-display geometry update; the encoder, video stream and MFT are replaced
at the new geometry version instead of stretching the old pixels. The initial
client starts from `--width`/`--height`, but the first stable XAML layout is
authoritative when Windows clamps the window to the available working area.
Later guest sizes are aspect-preserving, rounded down to a 16-pixel encoder
boundary, limited to 2560 pixels per side and 4,194,304 total pixels. The 2560
limit matches the current AOSP software AVC encoder: 2720- and 2800-wide
geometry was rejected by the guest. On scaled Windows displays, Win32 reports
the physical HWND client and the swapchain uses that size; Android may use the
smaller fitted source geometry. A raw HWND poll once per second backs up
AppWindow/XAML events, including missed maximize transitions, and duplicate
requests are coalesced until the physical target changes.
The replacement D3D/MFT objects are created and destroyed on the UI thread, but
C2 stops/joins the old pipeline and waits for the first frame (up to 90 seconds)
and two-second stream health on the control thread, so the HWND remains
responsive during codec generation replacement.
The process opts into Per-Monitor V2 DPI awareness. SwapChain backbuffers use the
physical Win32 client size, while the decoder consumes the 16-aligned guest stream;
the D3D video processor sets complete source, destination and output rectangles
so DPI scaling and resize rounding do not leave black right/bottom bands. Diagnostic
screenshots are copied from the backbuffer before `Present`, after 16 frames of the
current pipeline generation, to avoid flip-chain and stale-generation false blacks.
Because `SwapChainPanel` composes in DIP space, the physical backbuffer also receives
an `IDXGISwapChain2` matrix transform of `1 / CompositionScaleX/Y`. Without that
inverse scale, XAML renders an already-physical surface a second time at 150%/200%
DPI and crops the right/bottom content; a correct backbuffer screenshot alone would
not detect that visible-layer failure. `CompositionScaleChanged` reapplies the
matrix immediately so monitor removal, insertion and cross-monitor moves do not
leave the last swapchain transform active. `--composition-scale-test` verifies
1.0x, 1.5x and 2.0x inverse-matrix round trips on the same renderer and restores
the monitor's actual scale; it does not require a particular physical monitor
topology. Static apps that emit only a few frames receive a first-frame screenshot;
animated apps retain the later stable-generation screenshot.
Android density remains the initial requested value when a window changes host
monitor; only physical/guest dimensions change. The renderer's
`CompositionScaleChanged` handler and the guest virtual display do the DPI
translation rather than writing a second Windows DPI factor into Android.

Pointer drag moves use a coalescing input queue: consecutive `move` events retain
only the latest position, while `down`, `up`, `cancel`, keyboard and focus events
keep their order. The guest waits for finished dispatch for critical events but
only for injection acceptance for drag moves, avoiding a one-round-trip backlog
when the mouse emits faster than Android can draw.
The first C2 encoder may use the `lowLatency` option, while geometry transitions
explicitly switch later generations to the stable default software-AVC
configuration.

## C3 two-window mode

Open a second activity in the same installed APK:

```powershell
& .\host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe `
  --vm-id $vmId `
  --apk C:\ProgramData\WsaHyperV\C3\apks\WsaDexProbe.apk `
  --package org.wsa.probe.dex `
  --activity .MainActivity `
  --second-activity .LockedActivity
```

`--second-width`, `--second-height`, `--second-density`, and `--second-fps`
configure the second display. Native resize, maximize, restore, DPI changes and
minimize are mapped to v1.2 `UpdateGeometry`; `F11` toggles
`AppWindowPresenterKind::FullScreen`. The Android task/display identity remains
stable while only the affected stream and decoder are restarted.

Automated C3 mode is:

```powershell
& .\host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe `
  --vm-id $vmId `
  --apk C:\ProgramData\WsaHyperV\C3\apks\WsaDexProbe.apk `
  --package org.wsa.probe.dex `
  --activity .MainActivity --second-activity .LockedActivity `
  --c3-acceptance --duration-seconds 10 `
  --screenshot C:\evidence\c3-window1.png `
  --second-screenshot C:\evidence\c3-window2.png
```

It validates two distinct displays/HWNDs, isolated input, responsive and locked
layouts, maximize/fullscreen/restore, minimize/restore, independent close, per-
window hardware decode and per-window frame statistics. Use
`tools\probe-hyperv-c3.ps1 -ObserveWithAdb -Cleanup` for the complete Hyper-V
VM lifecycle and guest-side log/display/task checks.
The C3 script uses six vCPUs and a ten-second post-geometry warm-up before the
ten-second dual-encoder benchmark; the original single-window C2 baseline stays
on four vCPUs.

The guest software encoder can take more than 10 seconds for its first cold
frame, so acceptance waits up to 90 seconds for the first presented frame and up
to 180 seconds for a complete geometry/video generation. It then warms up for ten
seconds before initial input, and allows another ten seconds after input to settle
before clearing warm-up latency/backlog and measuring a full 10-second interval.
Pointer cancel/release events are emitted only after an actual down in that
runtime. The final HWND remains alive until UI-thread finalize so the last WinUI
dispatcher is not torn down from a background thread. The C2 probe VM uses 4
vCPUs; `New-WsaHyperVVm` keeps its 2-vCPU default for B2/C1.
`--cross-dpi-test` performs a real HWND size round trip with Android density held
constant and verifies a new frame for each geometry generation. Use it with
`--composition-scale-test` to cover host scale independently of physical monitor
topology. Restart health after geometry requires a first frame and a live
stream/decoder; static apps are not required to keep producing animation frames.
The C2/C3 benchmark path still requires the original continuous-frame thresholds.
AF_HYPERV video receive is blocking, and shutdown closes the socket before
joining the network thread.

Run-time validation requires a C2- or C3-enabled guest image. The window host
does not add the privileged-agent/UAC separation; validation may run this
executable elevated.

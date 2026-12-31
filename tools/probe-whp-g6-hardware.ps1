<#
.SYNOPSIS
Read-only hardware boundary audit for WHP Phase G6 (never mutates display refresh rate, DRR, or GPU settings).
Enumerates physical GPUs, active monitors/DPI/DWM refresh rates, and touch/pen digitizers under Medium Integrity,
and writes a structured JSON readiness/blocker report to %LOCALAPPDATA%\WsaWhp\logs\g6\g6-hardware-audit.json.
#>
[CmdletBinding()]
param(
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\g6"),
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        & python $RunAsMedium --timeout 60 $psExe -NoProfile -ExecutionPolicy Bypass -File $PSCommandPath -LogDir $LogDir -AlreadyMedium
        exit $LASTEXITCODE
    }
}

New-Item -ItemType Directory -Force -Path $LogDir | Out-Null

Add-Type -TypeDefinition @"
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

public static class WsaG6HardwareProbe
{
    [DllImport("user32.dll")]
    public static extern bool SetProcessDpiAwarenessContext(IntPtr value);

    [DllImport("user32.dll")]
    public static extern int GetSystemMetrics(int nIndex);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool GetPointerDevices(ref uint deviceCount, IntPtr pointerDevices);

    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    public struct UNSIGNED_RATIO { public uint Numerator; public uint Denominator; }

    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    public struct DWM_TIMING_INFO
    {
        public uint cbSize;
        public UNSIGNED_RATIO rateRefresh;
        public ulong qpcRefreshPeriod;
        public UNSIGNED_RATIO rateCompose;
        public ulong qpcVBlank;
        public ulong cRefresh;
        public uint cDXRefresh;
        public ulong qpcCompose;
        public ulong cFrame;
        public uint cDXPresent;
        public ulong cRefreshFrame;
        public ulong cFrameSubmitted;
        public uint cDXPresentSubmitted;
        public ulong cFrameConfirmed;
        public uint cDXPresentConfirmed;
        public ulong cRefreshConfirmed;
        public uint cDXRefreshConfirmed;
        public ulong cFramesLate;
        public uint cFramesOutstanding;
        public ulong cFrameDisplayed;
        public ulong qpcFrameDisplayed;
        public ulong cRefreshFrameDisplayed;
        public ulong cFrameComplete;
        public ulong qpcFrameComplete;
        public ulong cFramePending;
        public ulong qpcFramePending;
        public ulong cFramesDisplayed;
        public ulong cFramesComplete;
        public ulong cFramesPending;
        public ulong cFramesAvailable;
        public ulong cFramesDropped;
        public ulong cFramesMissed;
        public ulong cRefreshNextDisplayed;
        public ulong cRefreshNextPresented;
        public ulong cRefreshesDisplayed;
        public ulong cRefreshesPresented;
        public ulong cRefreshStarted;
        public ulong cPixelsReceived;
        public ulong cPixelsDrawn;
        public ulong cBuffersEmpty;
    }

    [DllImport("dwmapi.dll")]
    public static extern int DwmGetCompositionTimingInfo(IntPtr hwnd, ref DWM_TIMING_INFO pTimingInfo);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct MONITORINFOEX
    {
        public int cbSize;
        public int rcMonitorLeft, rcMonitorTop, rcMonitorRight, rcMonitorBottom;
        public int rcWorkLeft, rcWorkTop, rcWorkRight, rcWorkBottom;
        public uint dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string szDevice;
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool GetMonitorInfo(IntPtr hMonitor, ref MONITORINFOEX lpmi);

    public delegate bool MonitorEnumProc(IntPtr hMonitor, IntPtr hdcMonitor, IntPtr lprcMonitor, IntPtr dwData);

    [DllImport("user32.dll")]
    public static extern bool EnumDisplayMonitors(IntPtr hdc, IntPtr lprcClip, MonitorEnumProc lpfnEnum, IntPtr dwData);

    [DllImport("shcore.dll")]
    public static extern int GetDpiForMonitor(IntPtr hmonitor, int dpiType, out uint dpiX, out uint dpiY);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    public struct DEVMODEW
    {
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string dmDeviceName;
        public ushort dmSpecVersion, dmDriverVersion, dmSize, dmDriverExtra;
        public uint dmFields;
        public int dmPositionX, dmPositionY;
        public uint dmDisplayOrientation, dmDisplayFixedOutput;
        public short dmColor, dmDuplex, dmYResolution, dmTTOption, dmCollate;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)]
        public string dmFormName;
        public ushort dmLogPixels;
        public uint dmBitsPerPel, dmPelsWidth, dmPelsHeight, dmDisplayFlags, dmDisplayFrequency;
        public uint dmICMMethod, dmICMIntent, dmMediaType, dmDitherType, dmReserved1, dmReserved2, dmPanningWidth, dmPanningHeight;
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    public static extern bool EnumDisplaySettingsW(string lpszDeviceName, int iModeNum, ref DEVMODEW lpDevMode);

    public static void EnablePerMonitorV2Dpi()
    {
        try { SetProcessDpiAwarenessContext(new IntPtr(-4)); } catch { }
    }

    public static double GetDwmComposeHz()
    {
        var ti = new DWM_TIMING_INFO { cbSize = (uint)Marshal.SizeOf(typeof(DWM_TIMING_INFO)) };
        if (DwmGetCompositionTimingInfo(IntPtr.Zero, ref ti) == 0 && ti.rateCompose.Denominator > 0)
        {
            return Math.Round((double)ti.rateCompose.Numerator / ti.rateCompose.Denominator, 2);
        }
        return 0.0;
    }

    public static uint GetPointerDeviceCount()
    {
        uint c = 0;
        if (GetPointerDevices(ref c, IntPtr.Zero)) return c;
        return 0;
    }

    public static List<Dictionary<string, object>> EnumMonitors()
    {
        var list = new List<Dictionary<string, object>>();
        EnumDisplayMonitors(IntPtr.Zero, IntPtr.Zero, (hMon, hdc, rect, data) =>
        {
            var mi = new MONITORINFOEX { cbSize = Marshal.SizeOf(typeof(MONITORINFOEX)) };
            if (GetMonitorInfo(hMon, ref mi))
            {
                uint dx = 96, dy = 96;
                GetDpiForMonitor(hMon, 0, out dx, out dy);
                var cur = new DEVMODEW { dmSize = (ushort)Marshal.SizeOf(typeof(DEVMODEW)) };
                uint curHz = 0, maxHz = 0, w = 0, h = 0;
                if (EnumDisplaySettingsW(mi.szDevice, -1, ref cur))
                {
                    curHz = cur.dmDisplayFrequency;
                    maxHz = curHz;
                    w = cur.dmPelsWidth;
                    h = cur.dmPelsHeight;
                    var m = new DEVMODEW { dmSize = (ushort)Marshal.SizeOf(typeof(DEVMODEW)) };
                    for (int idx = 0; EnumDisplaySettingsW(mi.szDevice, idx, ref m); ++idx)
                    {
                        if (m.dmPelsWidth == w && m.dmPelsHeight == h && m.dmDisplayFrequency > maxHz)
                            maxHz = m.dmDisplayFrequency;
                    }
                }
                list.Add(new Dictionary<string, object>
                {
                    { "device", mi.szDevice },
                    { "primary", (mi.dwFlags & 1) != 0 },
                    { "width", w },
                    { "height", h },
                    { "dpiX", dx },
                    { "scalePct", (int)Math.Round(dx * 100.0 / 96.0) },
                    { "currentRefreshHz", curHz },
                    { "maxRefreshHz", maxHz }
                });
            }
            return true;
        }, IntPtr.Zero);
        return list;
    }
}
"@

$gpus = @(Get-CimInstance Win32_VideoController | ForEach-Object {
    [ordered]@{
        name = $_.Name
        pnpDeviceId = $_.PNPDeviceID
        driverVersion = $_.DriverVersion
        status = $_.Status
        isNvidia = ($_.Name -match "NVIDIA" -or $_.PNPDeviceID -match "VEN_10DE")
        isAmd = ($_.Name -match "AMD|Radeon" -or $_.PNPDeviceID -match "VEN_1002")
        isIntel = ($_.Name -match "Intel" -or $_.PNPDeviceID -match "VEN_8086")
    }
})

[WsaG6HardwareProbe]::EnablePerMonitorV2Dpi()
$monitors = [WsaG6HardwareProbe]::EnumMonitors()
$dwmHz = [WsaG6HardwareProbe]::GetDwmComposeHz()
$digitizerMask = [WsaG6HardwareProbe]::GetSystemMetrics(94)
$maxTouches = [WsaG6HardwareProbe]::GetSystemMetrics(95)
$cMonitors = [WsaG6HardwareProbe]::GetSystemMetrics(80)
$pointerDevCount = [WsaG6HardwareProbe]::GetPointerDeviceCount()

$hasFixed120HzDwm = ($dwmHz -ge 118.0)
$hasNvidiaOrAmd = (@($gpus | Where-Object { $_.isNvidia -or $_.isAmd }).Count -gt 0)
$hasMultiGpu = ($gpus.Count -ge 2)
$hasPhysicalTouchOrPen = ($digitizerMask -ne 0 -or $maxTouches -gt 0 -or $pointerDevCount -gt 0)
$distinctDpis = @($monitors | ForEach-Object { $_["dpiX"] } | Select-Object -Unique)
$hasMultiMonitorMixedDpi = ($monitors.Count -ge 2 -and $distinctDpis.Count -ge 2)

$boundaries = [ordered]@{
    fixed_non_drr_120hz_dwm_lock = [ordered]@{
        ready = $hasFixed120HzDwm
        status = if ($hasFixed120HzDwm) { "READY" } else { "BLOCKED_MISSING_HARDWARE_OR_DRR_ACTIVE" }
        reason = if ($hasFixed120HzDwm) { "DWM compose rate is ${dwmHz} Hz" } else { "Active DWM compose rate is ${dwmHz} Hz (DRR or 60Hz mode active; script does not mutate user display settings via SetDisplayConfig)" }
    }
    nvidia_amd_or_dual_gpu_hot_rebind = [ordered]@{
        ready = ($hasNvidiaOrAmd -or $hasMultiGpu)
        status = if ($hasNvidiaOrAmd -or $hasMultiGpu) { "READY" } else { "BLOCKED_MISSING_HARDWARE" }
        reason = if ($hasNvidiaOrAmd -or $hasMultiGpu) { "Detected $($gpus.Count) GPU(s)" } else { "Only single integrated GPU present ($($gpus[0].name)); no NVIDIA/AMD discrete or dual-GPU hardware attached" }
    }
    physical_multitouch_pen_digitizer = [ordered]@{
        ready = $hasPhysicalTouchOrPen
        status = if ($hasPhysicalTouchOrPen) { "READY" } else { "BLOCKED_MISSING_HARDWARE" }
        reason = if ($hasPhysicalTouchOrPen) { "Digitizer mask=$digitizerMask maxTouches=$maxTouches pointerDevices=$pointerDevCount" } else { "No physical touch/pen digitizer detected (SM_DIGITIZER=$digitizerMask, SM_MAXIMUMTOUCHES=$maxTouches, GetPointerDevices=$pointerDevCount)" }
    }
    multi_monitor_mixed_dpi_drag = [ordered]@{
        ready = $hasMultiMonitorMixedDpi
        status = if ($hasMultiMonitorMixedDpi) { "READY" } else { "BLOCKED_MISSING_HARDWARE" }
        reason = if ($hasMultiMonitorMixedDpi) { "Detected $($monitors.Count) monitors with distinct DPIs" } else { "Only $cMonitors active monitor(s) connected (distinct DPIs=$($distinctDpis -join ','))" }
    }
}

$allReady = $hasFixed120HzDwm -and ($hasNvidiaOrAmd -or $hasMultiGpu) -and $hasPhysicalTouchOrPen -and $hasMultiMonitorMixedDpi
$report = [ordered]@{
    timestampUtc = [DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ")
    gpus = $gpus
    monitors = $monitors
    dwmComposeHz = $dwmHz
    smDigitizer = $digitizerMask
    smMaximumTouches = $maxTouches
    smCMonitors = $cMonitors
    pointerDeviceCount = $pointerDevCount
    boundaries = $boundaries
    g6OverallStatus = if ($allReady) { "READY_FOR_PHYSICAL_VERIFICATION" } else { "BLOCKED_MISSING_PHYSICAL_HARDWARE" }
}

$outJson = Join-Path $LogDir "g6-hardware-audit.json"
$jsonText = $report | ConvertTo-Json -Depth 6
[System.IO.File]::WriteAllText($outJson, $jsonText + "`n", (New-Object System.Text.UTF8Encoding($false)))
Write-Output $jsonText

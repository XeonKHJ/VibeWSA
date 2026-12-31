<#
.SYNOPSIS
Runs WHP G2 acceptance (virtio-snd -> Windows WASAPI playback, WASAPI loopback FFT/SNR/stereo verification, live endpoint hot-switch, concurrent zero-copy resize, and microphone capture pass-through) under Medium Integrity (0 ADB).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\c2"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\g2"),
    [string]$DaemonExe = "",
    [string]$CtlExe = "",
    [string]$WindowHostExe = "",
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_g2_runner.py"

if (-not $DaemonExe) {
    $DaemonExe = Join-Path $RepoRoot "host\daemon\bin\Release\x64\wsa-daemon.exe"
}
if (-not $CtlExe) {
    $CtlExe = Join-Path $RepoRoot "host\ctl\bin\Release\x64\wsa-ctl.exe"
}
if (-not $WindowHostExe) {
    $WindowHostExe = Join-Path $RepoRoot "host\window-host\bin\Release\x64\wsa-window-host.exe"
}

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-g2.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-DaemonExe", $DaemonExe,
            "-CtlExe", $CtlExe,
            "-WindowHostExe", $WindowHostExe,
            "-AlreadyMedium"
        )
        & python $RunAsMedium @psArgs
        exit $LASTEXITCODE
    }
}

& python $Runner `
    --runtime-dir $RuntimeDir `
    --image-dir $ImageDir `
    --log-dir $LogDir `
    --daemon-exe $DaemonExe `
    --ctl-exe $CtlExe `
    --window-host-exe $WindowHostExe
exit $LASTEXITCODE

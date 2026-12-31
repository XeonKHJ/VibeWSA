<#
.SYNOPSIS
Runs WHP D1 release user-build zero-ADB acceptance under Medium Integrity (non-admin).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1"),
    [string]$ReplacementImageDir = "",
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\d1"),
    [string]$WindowExe = "",
    [string]$HostCtl = "",
    [string]$NetworkUrl = "",
    [switch]$SkipShaVerify,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_d1_runner.py"

if (-not $WindowExe) {
    $WindowExe = Join-Path $RepoRoot "host\window-host\bin\Release\x64\wsa-window-host.exe"
}
if (-not $HostCtl) {
    $HostCtl = Join-Path $RepoRoot "host\src\wsa-hostctl\bin\Release\net10.0-windows\wsa-hostctl.exe"
}

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-d1.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-WindowExe", $WindowExe,
            "-HostCtl", $HostCtl,
            "-AlreadyMedium"
        )
        if ($ReplacementImageDir) { $psArgs += @("-ReplacementImageDir", $ReplacementImageDir) }
        if ($NetworkUrl) { $psArgs += @("-NetworkUrl", $NetworkUrl) }
        if ($SkipShaVerify) { $psArgs += "-SkipShaVerify" }
        & python $RunAsMedium --timeout 600 @psArgs
        exit $LASTEXITCODE
    }
}

$pyArgs = @(
    $Runner,
    "--runtime-dir", $RuntimeDir,
    "--image-dir", $ImageDir,
    "--log-dir", $LogDir,
    "--window-exe", $WindowExe,
    "--hostctl", $HostCtl
)
if ($ReplacementImageDir) { $pyArgs += @("--replacement-image-dir", $ReplacementImageDir) }
if ($NetworkUrl) { $pyArgs += @("--network-url", $NetworkUrl) }
if ($SkipShaVerify) { $pyArgs += "--skip-sha-verify" }

& python @pyArgs
exit $LASTEXITCODE

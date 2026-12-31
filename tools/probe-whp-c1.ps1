<#
.SYNOPSIS
Runs WHP C1 non-admin control-channel acceptance (26/26, zero ADB) under Medium Integrity.
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\b2"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\c1"),
    [string]$HostCtl = "",
    [string]$ApkPath = "",
    [int]$WaitSeconds = 240,
    [switch]$SkipShaVerify,
    [switch]$NoConsole,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_c1_runner.py"

if (-not $HostCtl) {
    $HostCtl = Join-Path $RepoRoot "host\src\wsa-hostctl\bin\Release\net10.0-windows\wsa-hostctl.exe"
}

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-c1.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-HostCtl", $HostCtl,
            "-WaitSeconds", "$WaitSeconds",
            "-AlreadyMedium"
        )
        if ($ApkPath) { $psArgs += @("-ApkPath", $ApkPath) }
        if ($SkipShaVerify) { $psArgs += "-SkipShaVerify" }
        if ($NoConsole) { $psArgs += "-NoConsole" }
        & python $RunAsMedium --timeout 360 @psArgs
        exit $LASTEXITCODE
    }
}

$pyArgs = @(
    $Runner,
    "--runtime-dir", $RuntimeDir,
    "--image-dir", $ImageDir,
    "--log-dir", $LogDir,
    "--hostctl", $HostCtl,
    "--wait-seconds", "$WaitSeconds"
)
if ($ApkPath) { $pyArgs += @("--apk", $ApkPath) }
if ($SkipShaVerify) { $pyArgs += "--skip-sha-verify" }
if ($NoConsole) { $pyArgs += "--no-console" }

& python @pyArgs
exit $LASTEXITCODE

<#
.SYNOPSIS
Run WHP B2 acceptance probe (aosp_whp_x86_64-cp4a-userdebug) under Windows Medium Integrity (non-admin).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\b2"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\b2"),
    [string]$NetworkProbeUrl = "",
    [switch]$SkipShaVerify,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$RunAsMedium = Join-Path $RepoRoot "tools\whp\run-as-medium.py"
$RunnerPy = Join-Path $RepoRoot "tools\whp\whp_b2_runner.py"

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host "Re-launching probe-whp-b2.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psArgs = @(
            "powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $MyInvocation.MyCommand.Path,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-AlreadyMedium"
        )
        if ($NetworkProbeUrl) { $psArgs += @("-NetworkProbeUrl", $NetworkProbeUrl) }
        if ($SkipShaVerify) { $psArgs += "-SkipShaVerify" }
        & python $RunAsMedium @psArgs
        exit $LASTEXITCODE
    }
}

$pyArgs = @(
    $RunnerPy,
    "--runtime-dir", $RuntimeDir,
    "--image-dir", $ImageDir,
    "--log-dir", $LogDir
)
if ($NetworkProbeUrl) { $pyArgs += @("--network-url", $NetworkProbeUrl) }
if ($SkipShaVerify) { $pyArgs += "--skip-sha-verify" }

& python @pyArgs
exit $LASTEXITCODE

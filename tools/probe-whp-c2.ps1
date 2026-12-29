<#
.SYNOPSIS
Runs WHP C2 single-window cross-process zero-copy WinUI 3 acceptance under Medium Integrity (non-admin, zero ADB, zero H.264).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\c2"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\c2"),
    [string]$WindowExe = "",
    [string]$ApkPath = "",
    [int]$Fps = 60,
    [int]$DurationSeconds = 10,
    [int]$WaitSeconds = 180,
    [switch]$SkipShaVerify,
    [switch]$NoConsole,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_c2_runner.py"

if (-not $WindowExe) {
    $WindowExe = Join-Path $RepoRoot "host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe"
}

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-c2.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-WindowExe", $WindowExe,
            "-Fps", "$Fps",
            "-DurationSeconds", "$DurationSeconds",
            "-WaitSeconds", "$WaitSeconds",
            "-AlreadyMedium"
        )
        if ($ApkPath) { $psArgs += @("-ApkPath", $ApkPath) }
        if ($SkipShaVerify) { $psArgs += "-SkipShaVerify" }
        if ($NoConsole) { $psArgs += "-NoConsole" }
        & python $RunAsMedium @psArgs
        exit $LASTEXITCODE
    }
}

$pyArgs = @(
    $Runner,
    "--mode", "c2",
    "--runtime-dir", $RuntimeDir,
    "--image-dir", $ImageDir,
    "--log-dir", $LogDir,
    "--window-exe", $WindowExe,
    "--fps", "$Fps",
    "--duration-seconds", "$DurationSeconds",
    "--wait-seconds", "$WaitSeconds"
)
if ($ApkPath) { $pyArgs += @("--apk", $ApkPath) }
if ($SkipShaVerify) { $pyArgs += "--skip-sha-verify" }
if ($NoConsole) { $pyArgs += "--no-console" }

& python @pyArgs
exit $LASTEXITCODE

<#
.SYNOPSIS
Runs WHP E1 high-refresh (60/120 Hz) + heavy 3D multi-window VRAM stress & end-to-end zero-copy audit under Medium Integrity.
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\e1"),
    [string]$WindowExe = "",
    [int]$DurationSeconds = 10,
    [int]$StressCycles = 6,
    [switch]$SkipShaVerify,
    [switch]$NoConsole,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_e1_runner.py"

if (-not $WindowExe) {
    $WindowExe = Join-Path $RepoRoot "host\window-host\bin\Release\x64\wsa-window-host.exe"
}

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-e1.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-WindowExe", $WindowExe,
            "-DurationSeconds", "$DurationSeconds",
            "-StressCycles", "$StressCycles",
            "-AlreadyMedium"
        )
        if ($SkipShaVerify) { $psArgs += "-SkipShaVerify" }
        if ($NoConsole) { $psArgs += "-NoConsole" }
        & python $RunAsMedium --timeout 720 @psArgs
        exit $LASTEXITCODE
    }
}

$pyArgs = @(
    $Runner,
    "--runtime-dir", $RuntimeDir,
    "--image-dir", $ImageDir,
    "--log-dir", $LogDir,
    "--window-exe", $WindowExe,
    "--duration-seconds", "$DurationSeconds",
    "--stress-cycles", "$StressCycles"
)
if ($SkipShaVerify) { $pyArgs += "--skip-sha-verify" }
if ($NoConsole) { $pyArgs += "--no-console" }

& python @pyArgs
exit $LASTEXITCODE

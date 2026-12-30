<#
.SYNOPSIS
Builds wsa-window-host (Release x64) and runs WHP F4 acceptance (Protocol v1.7 native multi-touch,
2-finger pinch-zoom via binary FastTouchMove, 3-finger touch, stylus pressure/tilt/eraser, cancel,
touch<->mouse switching, and dual-window touch isolation) under Medium Integrity.
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\c2"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\f4"),
    [string]$WindowExe = "",
    [switch]$SkipBuild,
    [switch]$SkipShaVerify,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_f4_runner.py"

if (-not $WindowExe) {
    $WindowExe = Join-Path $RepoRoot "host\window-host\bin\Release\x64\wsa-window-host.exe"
}

if (-not $AlreadyMedium) {
    if (-not $SkipBuild) {
        $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        $msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
        if (-not $msbuild) { throw "MSBuild.exe not found via vswhere" }
        & $msbuild (Join-Path $RepoRoot "host\window-host\wsa-window-host.vcxproj") /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
        if ($LASTEXITCODE -ne 0) { throw "MSBuild failed with exit code $LASTEXITCODE" }
    }
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-f4.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-WindowExe", $WindowExe,
            "-SkipBuild",
            "-AlreadyMedium"
        )
        if ($SkipShaVerify) { $psArgs += "-SkipShaVerify" }
        & python $RunAsMedium @psArgs
        exit $LASTEXITCODE
    }
}

$pyArgs = @(
    $Runner,
    "--runtime-dir", $RuntimeDir,
    "--image-dir", $ImageDir,
    "--log-dir", $LogDir,
    "--window-exe", $WindowExe
)
if ($SkipShaVerify) { $pyArgs += "--skip-sha-verify" }

& python @pyArgs
exit $LASTEXITCODE

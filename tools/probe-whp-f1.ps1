<#
.SYNOPSIS
Builds wsa-c2-window (Release x64) and runs WHP F1 acceptance (native 4K UHD, auto-DPI/FPS,
mouse wheel scroll, Back navigation, and Chinese UTF-8 IME text commit) under Medium Integrity.
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\c2"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\f1"),
    [string]$WindowExe = "",
    [string]$Fps = "auto",
    [string]$Density = "auto",
    [switch]$SkipBuild,
    [switch]$SkipShaVerify,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_f1_runner.py"

if (-not $WindowExe) {
    $WindowExe = Join-Path $RepoRoot "host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe"
}

if (-not $AlreadyMedium) {
    if (-not $SkipBuild) {
        $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        $msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
        if (-not $msbuild) { throw "MSBuild.exe not found via vswhere" }
        & $msbuild (Join-Path $RepoRoot "host\src\wsa-c2-window\wsa-c2-window.vcxproj") /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
        if ($LASTEXITCODE -ne 0) { throw "MSBuild failed with exit code $LASTEXITCODE" }
    }
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-f1.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-WindowExe", $WindowExe,
            "-Fps", $Fps,
            "-Density", $Density,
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
    "--window-exe", $WindowExe,
    "--fps", $Fps,
    "--density", $Density
)
if ($SkipShaVerify) { $pyArgs += "--skip-sha-verify" }

& python @pyArgs
exit $LASTEXITCODE

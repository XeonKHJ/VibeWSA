<#
.SYNOPSIS
Runs WHP H4 acceptance (Native WinUI 3 "WSA Settings Center" with 4 NavigationView tabs:
Addons, Apps & GMS Policy, Performance & Memory, Desktop & System; multi-entry access including
Start Menu "WSA Settings.lnk" & wsa-ctl settings; dark-theme high-DPI RenderTargetBitmap visual
capture of all 4 tabs; atomic settings validation & live apply; full VM restart persistence of
CPU/RAM/idle-reclaim/GMS policies; WASAPI rebind & sanitized diagnostics .zip export) under
Medium Integrity (0 ADB, pure Windows).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ReleaseImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1-release"),
    [string]$GmsSource = (Join-Path $env:LOCALAPPDATA "WsaWhp\downloads\x86_64-37.2_r08.zip"),
    [string]$TestApkDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1\apks"),
    [string]$CertDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\certs"),
    [string]$MsixDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\msix"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\h4"),
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_h4_runner.py"
$NewCertScript = Join-Path $PSScriptRoot "msix\new-wsa-dev-cert.ps1"

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Ensuring local dev MSIX certificate is generated and trusted in LocalMachine\TrustedPeople..."
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $NewCertScript -CertDir $CertDir -TrustLocalMachine | Out-Host
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

        Write-Host "Re-launching probe-whp-h4.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ReleaseImageDir", $ReleaseImageDir,
            "-GmsSource", $GmsSource,
            "-TestApkDir", $TestApkDir,
            "-CertDir", $CertDir,
            "-MsixDir", $MsixDir,
            "-LogDir", $LogDir,
            "-AlreadyMedium"
        )
        & python $RunAsMedium --timeout 960 @psArgs
        exit $LASTEXITCODE
    }
}

& python $Runner `
    --repo-root $RepoRoot `
    --runtime-dir $RuntimeDir `
    --release-image-dir $ReleaseImageDir `
    --gms-source $GmsSource `
    --test-apk-dir $TestApkDir `
    --cert-dir $CertDir `
    --msix-dir $MsixDir `
    --log-dir $LogDir
exit $LASTEXITCODE

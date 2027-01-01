<#
.SYNOPSIS
Runs WHP H3 acceptance (Pure-Windows optional minimal Pico/Core Google Play + GMS addon gms-addon.img
from official Google Android 17 SDK google_apis_playstore image, Protocol v1.11 per-app auto-detection,
non-GMS apps keeping GMS disabled at 0 RAM, Google Play Store zero-copy launch, active GMS window
refcount, two-stage progressive memory governance [Stage 1 cgroup v2 freezer + MADV_PAGEOUT swap to
zram0 + <100 ms warm resume; Stage 2 pm disable 0 processes / 0 RAM], per-app 3-state override
auto|force_on|force_off, arm64+gms multi-addon merge, and clean uninstall) under Medium Integrity (0 ADB).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ReleaseImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1-release"),
    [string]$GmsSource = (Join-Path $env:LOCALAPPDATA "WsaWhp\downloads\x86_64-37.2_r08.zip"),
    [string]$Arm64Source = (Join-Path $env:LOCALAPPDATA "WsaWhp\downloads\api37_2_system.img"),
    [string]$TestApkDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1\apks"),
    [string]$CertDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\certs"),
    [string]$MsixDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\msix"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\h3"),
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_h3_runner.py"
$NewCertScript = Join-Path $PSScriptRoot "msix\new-wsa-dev-cert.ps1"

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Ensuring local dev MSIX certificate is generated and trusted in LocalMachine\TrustedPeople..."
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $NewCertScript -CertDir $CertDir -TrustLocalMachine | Out-Host
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

        Write-Host "Re-launching probe-whp-h3.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ReleaseImageDir", $ReleaseImageDir,
            "-GmsSource", $GmsSource,
            "-Arm64Source", $Arm64Source,
            "-TestApkDir", $TestApkDir,
            "-CertDir", $CertDir,
            "-MsixDir", $MsixDir,
            "-LogDir", $LogDir,
            "-AlreadyMedium"
        )
        & python $RunAsMedium --timeout 1080 @psArgs
        exit $LASTEXITCODE
    }
}

& python $Runner `
    --repo-root $RepoRoot `
    --runtime-dir $RuntimeDir `
    --release-image-dir $ReleaseImageDir `
    --gms-source $GmsSource `
    --arm64-source $Arm64Source `
    --test-apk-dir $TestApkDir `
    --cert-dir $CertDir `
    --msix-dir $MsixDir `
    --log-dir $LogDir
exit $LASTEXITCODE

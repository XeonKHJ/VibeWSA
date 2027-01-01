<#
.SYNOPSIS
Runs WHP H2 acceptance (Pure-Windows optional read-only addon disk architecture LocalState\addons\ +
first-stage EROFS /oem + read-only overlayfs + /oem/addon.prop, live official Google SDK catalog query,
explicit license consent gate, pure-Windows ext4->EROFS arm64-addon.img build with 0 WSL runtime dependency,
pure x86_64 MSIX rejecting ARM64 APK -> installing arm64 addon -> running pure arm64-v8a apps ->
MSIX in-place upgrade preserving LocalState\addons\ -> clean addon uninstall reverting to pure x86_64)
under Medium Integrity (0 ADB).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ReleaseImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1-release"),
    [string]$Arm64Source = (Join-Path $env:LOCALAPPDATA "WsaWhp\downloads\api37_2_system.img"),
    [string]$Arm64ApkDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\g4\apks"),
    [string]$CertDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\certs"),
    [string]$MsixDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\msix"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\h2"),
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_h2_runner.py"
$NewCertScript = Join-Path $PSScriptRoot "msix\new-wsa-dev-cert.ps1"

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Ensuring local dev MSIX certificate is generated and trusted in LocalMachine\TrustedPeople..."
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $NewCertScript -CertDir $CertDir -TrustLocalMachine | Out-Host
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

        Write-Host "Re-launching probe-whp-h2.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ReleaseImageDir", $ReleaseImageDir,
            "-Arm64Source", $Arm64Source,
            "-Arm64ApkDir", $Arm64ApkDir,
            "-CertDir", $CertDir,
            "-MsixDir", $MsixDir,
            "-LogDir", $LogDir,
            "-AlreadyMedium"
        )
        & python $RunAsMedium --timeout 900 @psArgs
        exit $LASTEXITCODE
    }
}

& python $Runner `
    --repo-root $RepoRoot `
    --runtime-dir $RuntimeDir `
    --release-image-dir $ReleaseImageDir `
    --arm64-source $Arm64Source `
    --arm64-apk-dir $Arm64ApkDir `
    --cert-dir $CertDir `
    --msix-dir $MsixDir `
    --log-dir $LogDir
exit $LASTEXITCODE

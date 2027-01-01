<#
.SYNOPSIS
Runs WHP H1 acceptance (Release r8Brain.dll with 0 Debug CRT DLLs in runtime & MSIX,
gzip-compressed userdata.img.gz template shrinking installed WindowsApps footprint from ~6.9 GiB to ~2.7 GiB,
streaming sparse NTFS decompression on first cold boot, corrupt-gzip rollback guard,
in-place MSIX upgrade preserving userdata, and clean uninstall) under Medium Integrity (0 ADB).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ReleaseImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1-release"),
    [string]$TestApkDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1\apks"),
    [string]$CertDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\certs"),
    [string]$MsixDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\msix"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\h1"),
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_h1_runner.py"
$NewCertScript = Join-Path $PSScriptRoot "msix\new-wsa-dev-cert.ps1"

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Ensuring local dev MSIX certificate is generated and trusted in LocalMachine\TrustedPeople..."
        & powershell.exe -NoProfile -ExecutionPolicy Bypass -File $NewCertScript -CertDir $CertDir -TrustLocalMachine | Out-Host
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

        Write-Host "Re-launching probe-whp-h1.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ReleaseImageDir", $ReleaseImageDir,
            "-TestApkDir", $TestApkDir,
            "-CertDir", $CertDir,
            "-MsixDir", $MsixDir,
            "-LogDir", $LogDir,
            "-AlreadyMedium"
        )
        & python $RunAsMedium --timeout 600 @psArgs
        exit $LASTEXITCODE
    }
}

& python $Runner `
    --repo-root $RepoRoot `
    --runtime-dir $RuntimeDir `
    --release-image-dir $ReleaseImageDir `
    --test-apk-dir $TestApkDir `
    --cert-dir $CertDir `
    --msix-dir $MsixDir `
    --log-dir $LogDir
exit $LASTEXITCODE

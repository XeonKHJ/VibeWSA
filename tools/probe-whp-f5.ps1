<#
.SYNOPSIS
Builds wsa-daemon, wsa-ctl, and wsa-window-host (Release x64) and runs WHP F5 acceptance:
1) Active-route DNS self-healing & hot-switch via crosvm slirp DNS interceptor (WSA_SLIRP_CTRL_PIPE)
2) VirtIO-Net carrier link down/up/pulse notifications (VIRTIO_NET_F_STATUS + WSA_NET_CTRL_PIPE)
3) Scoped Windows system proxy sync over AF_VSOCK 22357 + Protocol v1.8 SetNetworkConfig (zero host loopback exposure)
All verified on real Windows 11 x64 WHP hardware under Medium Integrity with 0 ADB and SELinux Enforcing.
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\c2"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\f5"),
    [string]$DaemonExe = "",
    [string]$CtlExe = "",
    [string]$WindowExe = "",
    [switch]$SkipBuild,
    [switch]$SkipShaVerify,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_f5_runner.py"

if (-not $DaemonExe) {
    $DaemonExe = Join-Path $RepoRoot "host\daemon\bin\Release\x64\wsa-daemon.exe"
}
if (-not $CtlExe) {
    $CtlExe = Join-Path $RepoRoot "host\ctl\bin\Release\x64\wsa-ctl.exe"
}
if (-not $WindowExe) {
    $WindowExe = Join-Path $RepoRoot "host\window-host\bin\Release\x64\wsa-window-host.exe"
}

if (-not $AlreadyMedium) {
    if (-not $SkipBuild) {
        $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
        $msbuild = & $vswhere -latest -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
        if (-not $msbuild) { throw "MSBuild.exe not found via vswhere" }
        foreach ($proj in @(
            "host\daemon\wsa-daemon.vcxproj",
            "host\ctl\wsa-ctl.vcxproj",
            "host\window-host\wsa-window-host.vcxproj"
        )) {
            & $msbuild (Join-Path $RepoRoot $proj) /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
            if ($LASTEXITCODE -ne 0) { throw "MSBuild failed on $proj with exit code $LASTEXITCODE" }
        }
    }
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-f5.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-DaemonExe", $DaemonExe,
            "-CtlExe", $CtlExe,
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
    "--daemon-exe", $DaemonExe,
    "--ctl-exe", $CtlExe,
    "--window-exe", $WindowExe
)
if ($SkipShaVerify) { $pyArgs += "--skip-sha-verify" }

& python @pyArgs
exit $LASTEXITCODE

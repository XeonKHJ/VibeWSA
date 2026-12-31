<#
.SYNOPSIS
Runs WHP G4 acceptance (ARM64 arm64-v8a NativeBridge + libndk_translation + binfmt_misc verification, pure-ARM64 interactive app verification, and Same-Source 3-Way Performance Benchmark: Host Windows x64 vs WSA x86_64 vs WSA + arm64-v8a) under Medium Integrity (0 ADB).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\g4"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\g4"),
    [string]$DaemonExe = "",
    [string]$CtlExe = "",
    [string]$WindowHostExe = "",
    [string]$BenchHostExe = "",
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_g4_runner.py"

if (-not $DaemonExe) {
    $DaemonExe = Join-Path $RepoRoot "host\daemon\bin\Release\x64\wsa-daemon.exe"
}
if (-not $CtlExe) {
    $CtlExe = Join-Path $RepoRoot "host\ctl\bin\Release\x64\wsa-ctl.exe"
}
if (-not $WindowHostExe) {
    $WindowHostExe = Join-Path $RepoRoot "host\window-host\bin\Release\x64\wsa-window-host.exe"
}
if (-not $BenchHostExe) {
    $BenchHostExe = Join-Path $RepoRoot "host\bench\bin\Release\x64\wsa-bench-host.exe"
}

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-g4.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psExe = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\powershell.exe"
        $psArgs = @(
            $psExe, "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $PSCommandPath,
            "-RuntimeDir", $RuntimeDir,
            "-ImageDir", $ImageDir,
            "-LogDir", $LogDir,
            "-DaemonExe", $DaemonExe,
            "-CtlExe", $CtlExe,
            "-WindowHostExe", $WindowHostExe,
            "-BenchHostExe", $BenchHostExe,
            "-AlreadyMedium"
        )
        & python $RunAsMedium --timeout 540 @psArgs
        exit $LASTEXITCODE
    }
}

& python $Runner `
    --runtime-dir $RuntimeDir `
    --image-dir $ImageDir `
    --log-dir $LogDir `
    --daemon-exe $DaemonExe `
    --ctl-exe $CtlExe `
    --window-host-exe $WindowHostExe `
    --bench-host-exe $BenchHostExe
exit $LASTEXITCODE

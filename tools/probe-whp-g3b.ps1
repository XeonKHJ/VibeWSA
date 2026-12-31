<#
.SYNOPSIS
Runs WHP G3b acceptance (Native Tablet Two-Pane ActivityEmbedding on secondary hardware displays, PRODUCT_CHARACTERISTICS=tablet,nosdcard, androidx.window.extensions/sidecar, responsive drag-resize fold/unfold, and Tablet <-> Phone window mode switching) under Medium Integrity (0 ADB).
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\c2"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\g3b"),
    [string]$DaemonExe = "",
    [string]$CtlExe = "",
    [string]$WindowHostExe = "",
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"
$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$RunAsMedium = Join-Path $PSScriptRoot "whp\run-as-medium.py"
$Runner = Join-Path $PSScriptRoot "whp\whp_g3b_runner.py"

if (-not $DaemonExe) {
    $DaemonExe = Join-Path $RepoRoot "host\daemon\bin\Release\x64\wsa-daemon.exe"
}
if (-not $CtlExe) {
    $CtlExe = Join-Path $RepoRoot "host\ctl\bin\Release\x64\wsa-ctl.exe"
}
if (-not $WindowHostExe) {
    $WindowHostExe = Join-Path $RepoRoot "host\window-host\bin\Release\x64\wsa-window-host.exe"
}

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    $isMedium = ($LASTEXITCODE -eq 0)
    if (-not $isMedium) {
        Write-Host "Re-launching probe-whp-g3b.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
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
            "-AlreadyMedium"
        )
        & python $RunAsMedium --timeout 360 @psArgs
        exit $LASTEXITCODE
    }
}

& python $Runner `
    --runtime-dir $RuntimeDir `
    --image-dir $ImageDir `
    --log-dir $LogDir `
    --daemon-exe $DaemonExe `
    --ctl-exe $CtlExe `
    --window-host-exe $WindowHostExe
exit $LASTEXITCODE

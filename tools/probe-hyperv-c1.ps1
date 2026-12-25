[CmdletBinding()]
param(
    [string]$VmName = 'WsaHyperVC1',
    [string]$WorkRoot = "$env:ProgramData\WsaHyperV\C1",
    [int]$BootTimeoutSeconds = 420,
    [int]$BridgeTimeoutSeconds = 240,
    [string]$ApkName = 'WsaDexProbe.apk',
    [string]$PackageName = 'org.wsa.probe.dex',
    [string]$HostCtlPath = '',
    [switch]$ObserveWithAdb,
    [switch]$Cleanup
)

# C1 acceptance: every guest operation goes through the Hyper-V socket bridge.
# No ADB client runs during the socket phase; -ObserveWithAdb only adds a
# read-only cross-check afterwards on development images.

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'WsaHyperV.psm1') -Force
$repoRoot = Split-Path -Parent $PSScriptRoot
$resolvedWorkRoot = [IO.Path]::GetFullPath($WorkRoot)
$systemVhdPath = Join-Path $resolvedWorkRoot 'wsa-b2-system.vhdx'
$dataVhdPath = Join-Path $resolvedWorkRoot 'wsa-b2-data.vhdx'
$apkPath = Join-Path $resolvedWorkRoot "apks\$ApkName"
$adbPath = Join-Path $resolvedWorkRoot 'host-tools\adb.exe'
$serialLogPath = Join-Path $resolvedWorkRoot 'serial.log'
$serialErrorPath = Join-Path $resolvedWorkRoot 'serial-reader.stderr.log'
$acceptanceLogPath = Join-Path $resolvedWorkRoot 'c1-acceptance.log'
$observationLogPath = Join-Path $resolvedWorkRoot 'c1-adb-observation.log'
$summaryPath = Join-Path $resolvedWorkRoot 'c1-summary.txt'
$pipePath = "\\.\pipe\${VmName}Com1"
$readerProcess = $null
$vmCreated = $false
$adbStarted = $false

function Get-AdbProcessCount {
    @(Get-Process -Name adb -ErrorAction SilentlyContinue).Count
}

function Invoke-ObservationAdb {
    param([Parameter(Mandatory)][string[]]$ArgumentList)

    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & $adbPath @ArgumentList 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
    Add-Content -LiteralPath $observationLogPath `
        -Value ("adb {0}`n{1}`nexit={2}" -f ($ArgumentList -join ' '), ($output -join "`n"), $exitCode)
    return ($output -join "`n")
}

function Find-GuestIp {
    param([Parameter(Mandatory)][int]$TimeoutSeconds)

    $adapter = Get-VMNetworkAdapter -VMName $VmName | Select-Object -First 1
    $mac = ($adapter.MacAddress -replace '[-:]', '').ToUpperInvariant()
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    while ([DateTime]::UtcNow -lt $deadline) {
        $ip = (Get-NetNeighbor -AddressFamily IPv4 -ErrorAction SilentlyContinue |
            Where-Object {
                ($_.LinkLayerAddress -replace '[-:]', '').ToUpperInvariant() -eq $mac -and
                $_.State -ne 'Unreachable'
            } |
            Select-Object -First 1).IPAddress
        if ($ip) {
            return $ip
        }
        Start-Sleep -Seconds 2
    }
    throw 'Guest IPv4 address was not discovered'
}

if (-not (Get-Command New-VM -ErrorAction SilentlyContinue)) {
    throw 'The Hyper-V PowerShell module is unavailable'
}
foreach ($required in @($systemVhdPath, $dataVhdPath, $apkPath, (Join-Path $resolvedWorkRoot 'SHA256SUMS'))) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "C1 artifact is missing: $required (run tools/package-hyperv-aosp.sh with this OUTPUT_DIRECTORY)"
    }
}
if (Get-VM -Name $VmName -ErrorAction SilentlyContinue) {
    throw "VM '$VmName' already exists; refusing to replace it"
}

if (-not $HostCtlPath) {
    $project = Join-Path $repoRoot 'host\src\wsa-hostctl\wsa-hostctl.csproj'
    $env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
    $env:DOTNET_NOLOGO = '1'
    & dotnet build $project -c Release -v q --nologo | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw 'dotnet build of wsa-hostctl failed'
    }
    $HostCtlPath = Join-Path $repoRoot 'host\src\wsa-hostctl\bin\Release\net10.0-windows\wsa-hostctl.exe'
}
if (-not (Test-Path -LiteralPath $HostCtlPath -PathType Leaf)) {
    throw "wsa-hostctl is missing: $HostCtlPath"
}

Assert-WsaPackageHashes -WorkRoot $resolvedWorkRoot
Assert-WsaFreeMemory -MinimumMiB 6144
$adbServerWasListening = [bool](
    Get-NetTCPConnection -LocalPort 5037 -State Listen -ErrorAction SilentlyContinue
)
foreach ($path in @($acceptanceLogPath, $observationLogPath, $summaryPath)) {
    Remove-Item -LiteralPath $path -ErrorAction SilentlyContinue
}

try {
    New-WsaHyperVVm `
        -VmName $VmName `
        -SystemVhdPath $systemVhdPath `
        -DataVhdPath $dataVhdPath `
        -PipePath $pipePath
    $vmCreated = $true
    $vmId = (Get-VM -Name $VmName).Id

    $readerProcess = Start-WsaSerialReader `
        -PipePath $pipePath `
        -OutputPath $serialLogPath `
        -ErrorPath $serialErrorPath `
        -TimeoutSeconds $BootTimeoutSeconds
    Start-VM -Name $VmName
    $null = Wait-WsaAndroidBoot `
        -VmName $VmName `
        -SerialLogPath $serialLogPath `
        -TimeoutSeconds $BootTimeoutSeconds

    $adbBefore = Get-AdbProcessCount
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $HostCtlPath c1-acceptance `
            --vm-id "$vmId" `
            --apk $apkPath `
            --package $PackageName `
            --wait-seconds "$BridgeTimeoutSeconds" 2>&1 |
            Tee-Object -FilePath $acceptanceLogPath | Out-Host
        $acceptanceExit = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
    $adbAfter = Get-AdbProcessCount
    $acceptance = @{}
    foreach ($line in Get-Content -LiteralPath $acceptanceLogPath) {
        if ($line -match '^([a-z_]+)=(.*)$') {
            $acceptance[$Matches[1]] = $Matches[2]
        }
    }
    $socketResult = if ($acceptanceExit -eq 0 -and $acceptance['result'] -eq 'PASS' -and
        $adbBefore -eq 0 -and $adbAfter -eq 0) { 'PASS' } else { 'FAIL' }

    $observation = @()
    if ($ObserveWithAdb) {
        $adbStarted = $true
        $guestIp = Find-GuestIp 60
        $serial = "${guestIp}:5555"
        $null = Invoke-ObservationAdb @('connect', $serial)
        $observation += "adb_observer=$serial"
        $observation += "observer_installer=" + ((Invoke-ObservationAdb @('-s', $serial, 'shell',
            "dumpsys package $PackageName | grep -m1 installerPackageName")).Trim())
        $observation += "observer_bridge_domain=" + ((Invoke-ObservationAdb @('-s', $serial, 'shell',
            'ps -A -Z | grep org.wsa.bridge')).Trim() -replace '\s+', ' ')
        $observation += "observer_selinux=" + (Invoke-ObservationAdb @('-s', $serial, 'shell', 'getenforce')).Trim()
        # Bracketed first letters keep grep from matching adbd's log of this command.
        # Windows PowerShell 5.1 does not escape embedded double quotes for native commands; keep remote quoting single-quoted.
        $avc = Invoke-ObservationAdb @('-s', $serial, 'shell',
            "logcat -d -b all | grep '[a]vc: *denied' | grep -c '[s]context=u:r:wsa_bridge_app'")
        $observation += "observer_bridge_avc_denials=$($avc.Trim())"
        $null = Invoke-ObservationAdb @('-s', $serial, 'shell', 'logcat -d -s WsaBridge')
    }

    @(
        "timestamp_utc=$([DateTime]::UtcNow.ToString('o'))"
        "vm=$VmName"
        "vm_id=$vmId"
        "generation=$((Get-VM -Name $VmName).Generation)"
        "secure_boot=$((Get-VMFirmware -VMName $VmName).SecureBoot)"
        "apk=$ApkName"
        "package=$PackageName"
        "adb_processes_during_socket_phase=$adbBefore/$adbAfter"
        $acceptance.GetEnumerator() | Sort-Object Name | ForEach-Object { "bridge_$($_.Name)=$($_.Value)" }
        $observation
        "result=$socketResult"
    ) | Set-Content -LiteralPath $summaryPath -Encoding utf8
    Get-Content -LiteralPath $summaryPath
    if ($socketResult -ne 'PASS') {
        throw "C1 acceptance failed; see $acceptanceLogPath"
    }
} finally {
    if ($null -ne $readerProcess -and -not $readerProcess.HasExited) {
        Stop-Process -Id $readerProcess.Id -Force
    }
    if ($adbStarted -and -not $adbServerWasListening -and (Test-Path -LiteralPath $adbPath)) {
        $previous = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        & $adbPath kill-server 2>&1 | Out-Null
        $ErrorActionPreference = $previous
    }
    $existing = Get-VM -Name $VmName -ErrorAction SilentlyContinue
    if ($null -ne $existing -and $existing.State -ne 'Off') {
        Stop-VM -Name $VmName -TurnOff -Force
    }
    if ($Cleanup -and $vmCreated) {
        Remove-VM -Name $VmName -Force
    }
}

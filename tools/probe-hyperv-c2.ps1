[CmdletBinding()]
param(
    [string]$VmName = 'WsaHyperVC2',
    [string]$WorkRoot = "$env:ProgramData\WsaHyperV\C2",
    [int]$BootTimeoutSeconds = 900,
    [int]$BridgeTimeoutSeconds = 240,
    [int]$DurationSeconds = 10,
    [int]$ProcessorCount = 4,
    [int]$Width = 720,
    [int]$Height = 1280,
    [int]$DensityDpi = 320,
    [int]$Fps = 30,
    [string]$ApkName = 'WsaDexProbe.apk',
    [string]$PackageName = 'org.wsa.probe.dex',
    [string]$HostWindowPath = '',
    [switch]$ObserveWithAdb,
    [switch]$Cleanup
)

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
$hostLogPath = Join-Path $resolvedWorkRoot 'c2-host.log'
$observationLogPath = Join-Path $resolvedWorkRoot 'c2-adb-observation.log'
$summaryPath = Join-Path $resolvedWorkRoot 'c2-summary.txt'
$screenshotPath = Join-Path $resolvedWorkRoot 'c2-frame.png'
$pipePath = "\\.\pipe\${VmName}Com1"
$readerProcess = $null
$vmCreated = $false
$adbStarted = $false
$script:ObservationSerial = $null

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
    if ($exitCode -ne 0 -and $script:ObservationSerial -and
        ($output -join "`n") -match 'error: (closed|no devices|device offline|device .*not found)') {
        $reconnectOutput = & $adbPath connect $script:ObservationSerial 2>&1
        Add-Content -LiteralPath $observationLogPath `
            -Value ("adb reconnect {0}`n{1}`nexit={2}" -f
                $script:ObservationSerial, ($reconnectOutput -join "`n"), $LASTEXITCODE)
        $previous = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try {
            $output = & $adbPath @ArgumentList 2>&1
            $exitCode = $LASTEXITCODE
        } finally {
            $ErrorActionPreference = $previous
        }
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

function Build-C2Host {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
        throw "vswhere is unavailable: $vswhere"
    }
    $msbuild = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -find 'MSBuild\**\Bin\MSBuild.exe' |
        Select-Object -First 1
    if (-not $msbuild) {
        throw 'Visual Studio MSBuild with the x64 C++ toolchain is unavailable'
    }
    $project = Join-Path $repoRoot 'host\src\wsa-c2-window\wsa-c2-window.vcxproj'
    & $msbuild $project /restore /m /nologo `
        /p:Configuration=Release /p:Platform=x64 /v:minimal | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw 'MSBuild of the C2 WinUI 3 host failed'
    }
    return (Join-Path $repoRoot 'host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe')
}

if (-not (Get-Command New-VM -ErrorAction SilentlyContinue)) {
    throw 'The Hyper-V PowerShell module is unavailable'
}
foreach ($required in @(
    $systemVhdPath,
    $dataVhdPath,
    $apkPath,
    (Join-Path $resolvedWorkRoot 'SHA256SUMS')
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "C2 artifact is missing: $required (run package-hyperv-aosp.sh with this OUTPUT_DIRECTORY)"
    }
}
if (Get-VM -Name $VmName -ErrorAction SilentlyContinue) {
    throw "VM '$VmName' already exists; refusing to replace it"
}
if ($DurationSeconds -lt 10) {
    throw 'C2 performance acceptance requires DurationSeconds >= 10'
}
if ($Width -lt 64 -or $Height -lt 64 -or $Width * $Height -gt 4 * 1024 * 1024) {
    throw 'C2 display geometry is outside the protocol limit'
}

if (-not $HostWindowPath) {
    $HostWindowPath = Build-C2Host
}
$HostWindowPath = [IO.Path]::GetFullPath($HostWindowPath)
if (-not (Test-Path -LiteralPath $HostWindowPath -PathType Leaf)) {
    throw "C2 host executable is missing: $HostWindowPath"
}

Assert-WsaPackageHashes -WorkRoot $resolvedWorkRoot
Assert-WsaFreeMemory -MinimumMiB 6144
$adbServerWasListening = [bool](
    Get-NetTCPConnection -LocalPort 5037 -State Listen -ErrorAction SilentlyContinue
)
foreach ($path in @($hostLogPath, $observationLogPath, $summaryPath, $screenshotPath)) {
    Remove-Item -LiteralPath $path -ErrorAction SilentlyContinue
}

try {
    New-WsaHyperVVm `
        -VmName $VmName `
        -SystemVhdPath $systemVhdPath `
        -DataVhdPath $dataVhdPath `
        -PipePath $pipePath `
        -ProcessorCount $ProcessorCount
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
    Set-Content -LiteralPath $hostLogPath -Value '' -Encoding utf8
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        Push-Location (Split-Path -Parent $HostWindowPath)
        try {
            & $HostWindowPath `
                --vm-id "$vmId" `
                --apk $apkPath `
                --package $PackageName `
                --width "$Width" `
                --height "$Height" `
                --density "$DensityDpi" `
                --fps "$Fps" `
                --acceptance `
                --duration-seconds "$DurationSeconds" `
                --connect-wait-seconds "$BridgeTimeoutSeconds" `
                --screenshot $screenshotPath 2>&1 |
                Tee-Object -FilePath $hostLogPath | Out-Host
            $hostExit = $LASTEXITCODE
        } finally {
            Pop-Location
        }
    } finally {
        $ErrorActionPreference = $previous
    }
    $adbAfter = Get-AdbProcessCount

    $hostText = Get-Content -LiteralPath $hostLogPath -Raw
    $hostPass = $hostExit -eq 0 -and $hostText.Contains('[acceptance] PASS')
    $adbIsolationPass = $adbBefore -eq 0 -and $adbAfter -eq 0
    $screenshotPass = (Test-Path -LiteralPath $screenshotPath -PathType Leaf) -and
        (Get-Item -LiteralPath $screenshotPath).Length -gt 0
    $hostSummary = [regex]::Match(
        $hostText,
        'acceptance_summary (?<body>[^\r\n]+)'
    ).Groups['body'].Value
    $hostValues = @{}
    foreach ($pair in ($hostSummary -split '\s+')) {
        if ($pair -match '^(?<name>[a-z0-9_]+)=(?<value>.+)$') {
            $hostValues[$Matches.name] = $Matches.value
        }
    }

    $observation = @()
    $observerPointer = $false
    $observerText = $false
    $observerCleanup = $false
    $observerSecurity = $false
    $observerAvc = $null
    if ($ObserveWithAdb) {
        $adbStarted = $true
        $guestIp = Find-GuestIp 60
        $serial = "${guestIp}:5555"
        $script:ObservationSerial = $serial
        $null = Invoke-ObservationAdb @('connect', $serial)
        $installer = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            "dumpsys package $PackageName | grep -m1 installerPackageName")).Trim()
        $domain = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            'ps -A -Z | grep org.wsa.bridge')).Trim() -replace '\s+', ' '
        $selinux = (Invoke-ObservationAdb @('-s', $serial, 'shell', 'getenforce')).Trim()
        $logcat = Invoke-ObservationAdb @('-s', $serial, 'shell',
            'logcat -d -s WsaBridge:* WsaDexProbe:*')
        $displayCount = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            "dumpsys display | grep -c '[w]sa-window-1'")).Trim()
        $taskCount = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            "dumpsys activity tasks | grep -c '[o]rg.wsa.probe.dex'")).Trim()
        $observerAvc = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            "logcat -d -b all | grep '[a]vc: *denied' | grep -c '[s]context=u:r:wsa_bridge_app'")).Trim()
        $observerPointer = $logcat.Contains('C2_POINTER_OK')
        $observerText = $logcat.Contains('C2_TEXT=C2_OK')
        $observerCleanup = $displayCount -match '^\s*0\s*$' -and $taskCount -match '^\s*0\s*$'
        $observerSecurity = $installer.Contains('installerPackageName=org.wsa.bridge') -and
            $domain.Contains('u:r:wsa_bridge_app:') -and $selinux -eq 'Enforcing'
        $observation += @(
            "adb_observer=$serial"
            "observer_installer=$installer"
            "observer_bridge_domain=$domain"
            "observer_selinux=$selinux"
            "observer_pointer=$observerPointer"
            "observer_text=$observerText"
            "observer_virtual_displays_after_close=$displayCount"
            "observer_probe_tasks_after_close=$taskCount"
            "observer_bridge_avc_denials=$observerAvc"
        )
    }

    $hardwarePass = $hostValues.hardware_decode -eq 'true'
    $displayPass = [int]$hostValues.display_id -ne 0
    $guestPass = -not $ObserveWithAdb -or (
        $observerPointer -and $observerText -and $observerCleanup -and $observerSecurity -and
        $observerAvc -match '^\s*0\s*$'
    )
    $result = if (
        $hostPass -and $adbIsolationPass -and $screenshotPass -and
        $hardwarePass -and $displayPass -and $guestPass
    ) { 'PASS' } else { 'FAIL' }
    @(
        "timestamp_utc=$([DateTime]::UtcNow.ToString('o'))"
        "vm=$VmName"
        "vm_id=$vmId"
        "generation=$((Get-VM -Name $VmName).Generation)"
        "vcpus=$((Get-VMProcessor -VMName $VmName).Count)"
        "secure_boot=$((Get-VMFirmware -VMName $VmName).SecureBoot)"
        "apk=$ApkName"
        "package=$PackageName"
        "host_exit=$hostExit"
        "adb_processes_during_socket_phase=$adbBefore/$adbAfter"
        "host_pass=$hostPass"
        "screenshot_bytes=$((Get-Item -LiteralPath $screenshotPath -ErrorAction SilentlyContinue).Length)"
        "display_id=$($hostValues.display_id)"
        "hwnd=$($hostValues.hwnd)"
        "hardware_decode=$($hostValues.hardware_decode)"
        "presented_fps=$($hostValues.presented_fps)"
        "drop_rate=$($hostValues.drop_rate)"
        "end_to_end_p95_ms=$($hostValues.end_to_end_p95_ms)"
        $observation
        "result=$result"
    ) | Set-Content -LiteralPath $summaryPath -Encoding utf8
    Get-Content -LiteralPath $summaryPath
    if ($result -ne 'PASS') {
        throw "C2 acceptance failed; see $hostLogPath and $summaryPath"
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

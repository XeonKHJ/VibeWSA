[CmdletBinding()]
param(
    [string]$VmName = 'WsaHyperVC3',
    [string]$WorkRoot = "$env:ProgramData\WsaHyperV\C3",
    [int]$BootTimeoutSeconds = 900,
    [int]$BridgeTimeoutSeconds = 240,
    [int]$DurationSeconds = 10,
    [int]$ProcessorCount = 6,
    [int]$Width = 720,
    [int]$Height = 1280,
    [int]$DensityDpi = 320,
    [int]$SecondWidth = 640,
    [int]$SecondHeight = 960,
    [int]$SecondDensityDpi = 320,
    [int]$Fps = 30,
    [string]$ApkName = 'WsaDexProbe.apk',
    [string]$PackageName = 'org.wsa.probe.dex',
    [string]$FirstActivity = '.MainActivity',
    [string]$SecondActivity = '.LockedActivity',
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
$hostLogPath = Join-Path $resolvedWorkRoot 'c3-host.log'
$observationLogPath = Join-Path $resolvedWorkRoot 'c3-adb-observation.log'
$summaryPath = Join-Path $resolvedWorkRoot 'c3-summary.txt'
$firstScreenshotPath = Join-Path $resolvedWorkRoot 'c3-window1.png'
$secondScreenshotPath = Join-Path $resolvedWorkRoot 'c3-window2.png'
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
        -Value ("adb {0}`n{1}`nexit={2}" -f
            ($ArgumentList -join ' '), ($output -join "`n"), $exitCode)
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

function Build-C3Host {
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
        throw 'MSBuild of the C3 WinUI 3 host failed'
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
        throw "C3 artifact is missing: $required (run package-hyperv-aosp.sh with this OUTPUT_DIRECTORY)"
    }
}
if (Get-VM -Name $VmName -ErrorAction SilentlyContinue) {
    throw "VM '$VmName' already exists; refusing to replace it"
}
if ($DurationSeconds -lt 10) {
    throw 'C3 performance acceptance requires DurationSeconds >= 10'
}
foreach ($geometry in @(
    @{ Width = $Width; Height = $Height; Name = 'first' },
    @{ Width = $SecondWidth; Height = $SecondHeight; Name = 'second' }
)) {
    if ($geometry.Width -lt 64 -or $geometry.Height -lt 64 -or
        $geometry.Width * $geometry.Height -gt 4 * 1024 * 1024) {
        throw "C3 $($geometry.Name) display geometry is outside the protocol limit"
    }
}

if (-not $HostWindowPath) {
    $HostWindowPath = Build-C3Host
}
$HostWindowPath = [IO.Path]::GetFullPath($HostWindowPath)
if (-not (Test-Path -LiteralPath $HostWindowPath -PathType Leaf)) {
    throw "C3 host executable is missing: $HostWindowPath"
}

Assert-WsaPackageHashes -WorkRoot $resolvedWorkRoot
Assert-WsaFreeMemory -MinimumMiB 6144
$adbServerWasListening = [bool](
    Get-NetTCPConnection -LocalPort 5037 -State Listen -ErrorAction SilentlyContinue
)
foreach ($path in @(
    $hostLogPath,
    $observationLogPath,
    $summaryPath,
    $firstScreenshotPath,
    $secondScreenshotPath
)) {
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
                --activity $FirstActivity `
                --width "$Width" `
                --height "$Height" `
                --density "$DensityDpi" `
                --fps "$Fps" `
                --second-activity $SecondActivity `
                --second-width "$SecondWidth" `
                --second-height "$SecondHeight" `
                --second-density "$SecondDensityDpi" `
                --second-fps "$Fps" `
                --c3-acceptance `
                --duration-seconds "$DurationSeconds" `
                --connect-wait-seconds "$BridgeTimeoutSeconds" `
                --screenshot $firstScreenshotPath `
                --second-screenshot $secondScreenshotPath *> $hostLogPath
            $hostExit = $LASTEXITCODE
            Get-Content -LiteralPath $hostLogPath | Out-Host
        } finally {
            Pop-Location
        }
    } finally {
        $ErrorActionPreference = $previous
    }
    $adbAfter = Get-AdbProcessCount

    $hostText = Get-Content -LiteralPath $hostLogPath -Raw
    $reportedExit = [regex]::Match($hostText, 'exit_code=(?<code>\d+)')
    if ($reportedExit.Success) {
        $hostExit = [int]$reportedExit.Groups['code'].Value
    }
    $hostPass = $hostExit -eq 0 -and $hostText.Contains('[c3-acceptance] PASS')
    $adbIsolationPass = $adbBefore -eq 0 -and $adbAfter -eq 0
    $screenshotPass =
        (Test-Path -LiteralPath $firstScreenshotPath -PathType Leaf) -and
        (Get-Item -LiteralPath $firstScreenshotPath).Length -gt 0 -and
        (Test-Path -LiteralPath $secondScreenshotPath -PathType Leaf) -and
        (Get-Item -LiteralPath $secondScreenshotPath).Length -gt 0
    $hostSummary = [regex]::Match(
        $hostText,
        'c3_acceptance_summary (?<body>[^\r\n]+)'
    ).Groups['body'].Value
    $hostValues = @{}
    foreach ($pair in ($hostSummary -split '\s+')) {
        if ($pair -match '^(?<name>[a-z0-9_]+)=(?<value>.+)$') {
            $hostValues[$Matches.name] = $Matches.value
        }
    }

    $observation = @()
    $observerGeometry = $false
    $observerInput = $false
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
        $displayOneAfter = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            "dumpsys display | grep -c '[w]sa-window-1'")).Trim()
        $displayTwoAfter = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            "dumpsys display | grep -c '[w]sa-window-2'")).Trim()
        $taskCount = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            "dumpsys activity tasks | grep -c '[o]rg.wsa.probe.dex'")).Trim()
        $observerAvc = (Invoke-ObservationAdb @('-s', $serial, 'shell',
            "logcat -d -b all | grep '[a]vc: *denied' | grep -c '[s]context=u:r:wsa_bridge_app'")).Trim()

        $display1 = $hostValues.display1
        $display2 = $hostValues.display2
        $pointerDisplays = @(
            [regex]::Matches($logcat, 'C3_POINTER_OK displayId=(?<id>\d+)') |
                ForEach-Object { $_.Groups['id'].Value } |
                Sort-Object -Unique
        )
        $observerInput =
            $pointerDisplays.Count -ge 2 -and
            $logcat -match
                "C3_TEXT=[^\r\n]*C3_ONE displayId=$display1 activity=MainActivity" -and
            $logcat -match
                "C3_TEXT=[^\r\n]*C3_TWO displayId=$display2 activity=LockedActivity" -and
            $logcat -match
                "C3_TEXT=[^\r\n]*C3_RESIZED displayId=$display1 activity=MainActivity" -and
            $logcat -match
                "C3_TEXT=[^\r\n]*C3_LOCKED displayId=$display2 activity=LockedActivity" -and
            $logcat -match
                "C3_TEXT=[^\r\n]*C3_SURVIVOR displayId=$display2 activity=LockedActivity"
        $observerLandscapeGeometry =
            $logcat -match
                "C3_GEOMETRY displayId=$display1 activity=MainActivity width=896 height=704 displayWidth=896 displayHeight=704"
        $observerFinalGeometry =
            $logcat -match
            "C3_GEOMETRY displayId=$display1 activity=MainActivity width=592 height=(880|896) displayWidth=592 displayHeight=(880|896)"
        $observerLockedGeometry =
            $logcat -match
            "C3_GEOMETRY displayId=$display2 activity=LockedActivity width=\d+ height=592 displayWidth=896 displayHeight=592 densityDpi=320 orientation=portrait"
        $observerGeometry =
            $observerLandscapeGeometry -and
            $observerFinalGeometry -and
            $observerLockedGeometry
        $observerCleanup =
            $displayOneAfter -match '^\s*0\s*$' -and
            $displayTwoAfter -match '^\s*0\s*$' -and
            $taskCount -match '^\s*0\s*$'
        $observerSecurity =
            $installer.Contains('installerPackageName=org.wsa.bridge') -and
            $domain.Contains('u:r:wsa_bridge_app:') -and
            $selinux -eq 'Enforcing'
        $observation += @(
            "adb_observer=$serial"
            "observer_installer=$installer"
            "observer_bridge_domain=$domain"
            "observer_selinux=$selinux"
            "observer_distinct_pointer_displays=$($pointerDisplays -join ',')"
            "observer_input=$observerInput"
            "observer_geometry=$observerGeometry"
            "observer_virtual_displays_after_close=$displayOneAfter/$displayTwoAfter"
            "observer_probe_tasks_after_close=$taskCount"
            "observer_bridge_avc_denials=$observerAvc"
        )
    }

    $hardwarePass = $hostText.Contains('c3_acceptance_check hardware_decode=PASS')
    $displayPass =
        $hostValues.display1 -and
        $hostValues.display2 -and
        [int]$hostValues.display1 -ne [int]$hostValues.display2
    $guestPass = -not $ObserveWithAdb -or (
        $observerInput -and $observerGeometry -and $observerCleanup -and $observerSecurity -and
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
        "screenshot1_bytes=$((Get-Item -LiteralPath $firstScreenshotPath -ErrorAction SilentlyContinue).Length)"
        "screenshot2_bytes=$((Get-Item -LiteralPath $secondScreenshotPath -ErrorAction SilentlyContinue).Length)"
        "display1=$($hostValues.display1)"
        "display2=$($hostValues.display2)"
        "geometry1=$($hostValues.geometry1)"
        "geometry2=$($hostValues.geometry2)"
        "version1=$($hostValues.version1)"
        "version2=$($hostValues.version2)"
        "fps1=$($hostValues.fps1)"
        "fps2=$($hostValues.fps2)"
        "drop1=$($hostValues.drop1)"
        "drop2=$($hostValues.drop2)"
        "p95_1_ms=$($hostValues.p95_1_ms)"
        "p95_2_ms=$($hostValues.p95_2_ms)"
        $observation
        "result=$result"
    ) | Set-Content -LiteralPath $summaryPath -Encoding utf8
    Get-Content -LiteralPath $summaryPath
    if ($result -ne 'PASS') {
        throw "C3 acceptance failed; see $hostLogPath and $summaryPath"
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

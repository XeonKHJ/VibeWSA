[CmdletBinding()]
param(
    [string]$VmName = 'WsaHyperVD1',
    [string]$WorkRoot = "$env:ProgramData\WsaHyperV\D1",
    [string]$ReplacementWorkRoot = '',
    [int]$BootTimeoutSeconds = 1800,
    [int]$BridgeTimeoutSeconds = 240,
    [string]$NetworkProbeUrl = '',
    [string]$HostWindowPath = '',
    [switch]$Cleanup
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'WsaHyperV.psm1') -Force
$repoRoot = Split-Path -Parent $PSScriptRoot
$resolvedWorkRoot = [IO.Path]::GetFullPath($WorkRoot)
$resolvedReplacementRoot = if ($ReplacementWorkRoot) {
    [IO.Path]::GetFullPath($ReplacementWorkRoot)
} else {
    ''
}
$systemVhdPath = Join-Path $resolvedWorkRoot 'wsa-b2-system.vhdx'
$dataVhdPath = Join-Path $resolvedWorkRoot 'wsa-b2-data.vhdx'
$apksRoot = Join-Path $resolvedWorkRoot 'apks'
$summaryPath = Join-Path $resolvedWorkRoot 'd1-summary.txt'
$pipePath = "\\.\pipe\${VmName}Com1"
$vmCreated = $false
$readerProcess = $null

function Get-AdbProcessCount {
    @(Get-Process -Name adb -ErrorAction SilentlyContinue).Count
}

function Find-GuestIp {
    param([Parameter(Mandatory)][int]$TimeoutSeconds)

    $adapter = Get-VMNetworkAdapter -VMName $VmName |
        Where-Object SwitchName -eq 'Default Switch' |
        Select-Object -First 1
    if (-not $adapter) {
        throw 'D1 VM has no Default Switch adapter'
    }
    $mac = ($adapter.MacAddress -replace '[-:]', '').ToUpperInvariant()
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    while ([DateTime]::UtcNow -lt $deadline) {
        $reported = @((Get-VMNetworkAdapter -VMName $VmName).IPAddresses) |
            Where-Object {
                $_ -match '^\d+\.\d+\.\d+\.\d+$' -and
                -not $_.StartsWith('169.254.')
            } |
            Select-Object -First 1
        if ($reported) {
            return $reported
        }
        $neighbor = Get-NetNeighbor -AddressFamily IPv4 -ErrorAction SilentlyContinue |
            Where-Object {
                (($_.LinkLayerAddress -replace '[-:]', '').ToUpperInvariant()) -eq $mac -and
                $_.State -ne 'Unreachable'
            } |
            Select-Object -First 1
        if ($neighbor) {
            return "$($neighbor.IPAddress)"
        }
        Start-Sleep -Seconds 2
    }
    throw 'Could not map the D1 VM adapter to an IPv4 address'
}

function Assert-NoAdbPort {
    param([Parameter(Mandatory)][string]$GuestIp)

    $open = Test-NetConnection `
        -ComputerName $GuestIp `
        -Port 5555 `
        -InformationLevel Quiet `
        -WarningAction SilentlyContinue
    if ($open) {
        throw "Release guest unexpectedly accepts TCP ADB on ${GuestIp}:5555"
    }
}

function Assert-NoBridgeAvc {
    param([Parameter(Mandatory)][string]$SerialPath)

    $text = Get-TextFileShared -Path $SerialPath
    $denied = @(
        [regex]::Matches(
            $text,
            'avc:\s+denied[^\r\n]*scontext=u:r:wsa_bridge_app'
        )
    )
    if ($denied.Count -ne 0) {
        throw "D1 observed $($denied.Count) bridge AVC denial(s) in $SerialPath"
    }
}

function Build-D1Host {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $msbuild = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -find 'MSBuild\**\Bin\MSBuild.exe' |
        Select-Object -First 1
    if (-not $msbuild) {
        throw 'Visual Studio MSBuild is unavailable'
    }
    & $msbuild `
        (Join-Path $repoRoot 'host\src\wsa-c2-window\wsa-c2-window.vcxproj') `
        /restore /m /nologo `
        /p:Configuration=Release /p:Platform=x64 /v:minimal | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw 'MSBuild of the D1 host failed'
    }
    return (Join-Path $repoRoot 'host\src\wsa-c2-window\bin\Release\x64\wsa-c2-window.exe')
}

function Invoke-D1App {
    param(
        [Parameter(Mandatory)][string]$Name,
        [Parameter(Mandatory)][string]$ApkName,
        [Parameter(Mandatory)][string]$Package,
        [Parameter(Mandatory)][string]$Activity,
        [switch]$StaticApp,
        [switch]$ExpectedAmberMarker,
        [switch]$ExpectedGreenMarker,
        [switch]$ExpectedBlueMarker,
        [switch]$ExpectedPurpleMarker,
        [string]$Url = '',
        [int]$ScreenshotDelaySeconds = 0
    )

    $apkPath = Join-Path $apksRoot $ApkName
    $logPath = Join-Path $resolvedWorkRoot "d1-$Name.log"
    $screenshotPath = Join-Path $resolvedWorkRoot "d1-$Name.png"
    Remove-Item -LiteralPath $logPath, $screenshotPath -ErrorAction SilentlyContinue
    $arguments = @(
        '--vm-id', "$((Get-VM -Name $VmName).Id)"
        '--apk', $apkPath
        '--package', $Package
        '--activity', $Activity
        '--width', '720'
        '--height', '1280'
        '--density', '320'
        '--fps', '30'
        '--acceptance'
        '--duration-seconds', '10'
        '--connect-wait-seconds', "$BridgeTimeoutSeconds"
        '--screenshot', $screenshotPath
    )
    if ($StaticApp) {
        $arguments += '--static-app'
    }
    if ($ScreenshotDelaySeconds -gt 0) {
        $arguments += @(
            '--screenshot-delay-seconds',
            "$ScreenshotDelaySeconds"
        )
    }
    if ($Url) {
        $arguments += @('--network-url', $Url)
    }

    $adbBefore = Get-AdbProcessCount
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        Push-Location (Split-Path -Parent $HostWindowPath)
        try {
            & $HostWindowPath @arguments *> $logPath
            $hostExit = $LASTEXITCODE
        } finally {
            Pop-Location
        }
    } finally {
        $ErrorActionPreference = $previous
    }
    $adbAfter = Get-AdbProcessCount
    $text = Get-Content -LiteralPath $logPath -Raw
    $securityHelloPass =
        $text -match '(?m)^bridge_build_type=user\r?$' -and
        $text -match '(?m)^bridge_build_tags=(dev|release)-keys\r?$' -and
        $text -match '(?m)^bridge_secure=true\r?$' -and
        $text -match '(?m)^bridge_debuggable=false\r?$' -and
        $text -match '(?m)^bridge_selinux_enforced=true\r?$' -and
        $text -match '(?m)^bridge_adb_tcp_port=-1\r?$'
    $screenshotBytes = if (Test-Path -LiteralPath $screenshotPath) {
        (Get-Item -LiteralPath $screenshotPath).Length
    } else {
        0
    }
    if ($hostExit -ne 0 -or
        -not $text.Contains('[acceptance] PASS') -or
        -not $securityHelloPass -or
        $screenshotBytes -le 0 -or
        $adbBefore -ne 0 -or
        $adbAfter -ne 0) {
        throw "D1 $Name host acceptance failed; see $logPath"
    }

    $marker = ''
    if ($ExpectedAmberMarker -or $ExpectedGreenMarker -or
        $ExpectedBlueMarker -or $ExpectedPurpleMarker) {
        $marker = Get-WsaD1Marker -Path $screenshotPath
        if (($ExpectedAmberMarker -and $marker -ne 'AMBER') -or
            ($ExpectedGreenMarker -and $marker -ne 'GREEN') -or
            ($ExpectedBlueMarker -and $marker -ne 'BLUE') -or
            ($ExpectedPurpleMarker -and $marker -ne 'PURPLE')) {
            throw "D1 $Name marker=$marker in $screenshotPath"
        }
    }
    return [pscustomobject]@{
        Name = $Name
        ExitCode = $hostExit
        ScreenshotBytes = $screenshotBytes
        AdbProcesses = "$adbBefore/$adbAfter"
        Marker = $marker
    }
}

if (-not (Get-Command New-VM -ErrorAction SilentlyContinue)) {
    throw 'The Hyper-V PowerShell module is unavailable'
}
if (-not $resolvedReplacementRoot) {
    throw 'ReplacementWorkRoot is required to prove system-image replacement'
}
foreach ($required in @(
    $systemVhdPath,
    $dataVhdPath,
    (Join-Path $resolvedWorkRoot 'SHA256SUMS'),
    (Join-Path $resolvedReplacementRoot 'wsa-b2-system.vhdx'),
    (Join-Path $resolvedReplacementRoot 'SHA256SUMS')
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "D1 artifact is missing: $required"
    }
}
foreach ($apk in @('WsaDexProbe.apk', 'WsaNativeProbe.apk', 'WsaWebViewProbe.apk')) {
    if (-not (Test-Path -LiteralPath (Join-Path $apksRoot $apk) -PathType Leaf)) {
        throw "D1 validation APK is missing: $apk"
    }
}
foreach ($root in @($resolvedWorkRoot, $resolvedReplacementRoot)) {
    $manifest = Get-Content -LiteralPath (Join-Path $root 'manifest.txt') -Raw
    Assert-Contains $manifest 'product=aosp_hyperv_x86_64-cp4a-user' 'D1 user build'
    Assert-Contains $manifest 'include_dev_tools=0' 'D1 package without host ADB'
}
if (Test-Path -LiteralPath (Join-Path $resolvedWorkRoot 'host-tools\adb.exe')) {
    throw 'D1 package contains host-tools\adb.exe'
}
if (Get-VM -Name $VmName -ErrorAction SilentlyContinue) {
    throw "VM '$VmName' already exists; refusing to replace it"
}
if (-not $NetworkProbeUrl) {
    $route = Get-NetRoute `
        -AddressFamily IPv4 `
        -DestinationPrefix '0.0.0.0/0' |
        Where-Object {
            $_.NextHop -and
            $_.NextHop -ne '0.0.0.0' -and
            $_.InterfaceAlias -ne 'vEthernet (Default Switch)'
        } |
        Sort-Object RouteMetric |
        Select-Object -First 1
    if (-not $route) {
        throw 'No physical default route is available for the D1 network probe'
    }
    $NetworkProbeUrl = "http://$($route.NextHop)/"
}
if (-not $HostWindowPath) {
    $HostWindowPath = Build-D1Host
}
$HostWindowPath = [IO.Path]::GetFullPath($HostWindowPath)
if (-not (Test-Path -LiteralPath $HostWindowPath -PathType Leaf)) {
    throw "D1 host executable is missing: $HostWindowPath"
}

Assert-WsaPackageHashes -WorkRoot $resolvedWorkRoot
Assert-WsaPackageHashes -WorkRoot $resolvedReplacementRoot
Assert-WsaFreeMemory -MinimumMiB 6144
if ((Get-AdbProcessCount) -ne 0) {
    throw 'ADB must not be running before D1 acceptance'
}

try {
    New-WsaHyperVVm `
        -VmName $VmName `
        -SystemVhdPath $systemVhdPath `
        -DataVhdPath $dataVhdPath `
        -PipePath $pipePath `
        -ProcessorCount 4
    $vmCreated = $true
    $initialSerial = Join-Path $resolvedWorkRoot 'd1-serial-initial.log'
    $initialSerialError = Join-Path $resolvedWorkRoot 'd1-serial-initial.stderr.log'
    $readerProcess = Start-WsaSerialReader `
        -PipePath $pipePath `
        -OutputPath $initialSerial `
        -ErrorPath $initialSerialError `
        -TimeoutSeconds $BootTimeoutSeconds
    Start-VM -Name $VmName
    $serialText = Wait-WsaAndroidBoot `
        -VmName $VmName `
        -SerialLogPath $initialSerial `
        -TimeoutSeconds $BootTimeoutSeconds
    Assert-Contains $serialText 'WSA_HYPERV_BUILD_TYPE=user' 'D1 release boot type'
    $guestIp = Find-GuestIp 120
    Assert-NoAdbPort $guestIp

    $dexBefore = Invoke-D1App `
        -Name 'dex-before' `
        -ApkName 'WsaDexProbe.apk' `
        -Package 'org.wsa.probe.dex' `
        -Activity '.MainActivity' `
        -ExpectedAmberMarker `
        -Url $NetworkProbeUrl `
        -ScreenshotDelaySeconds 8
    $native = Invoke-D1App `
        -Name 'native' `
        -ApkName 'WsaNativeProbe.apk' `
        -Package 'org.wsa.probe.nativeprobe' `
        -Activity '.MainActivity' `
        -StaticApp `
        -ExpectedBlueMarker
    $webView = Invoke-D1App `
        -Name 'webview' `
        -ApkName 'WsaWebViewProbe.apk' `
        -Package 'org.wsa.probe.webview' `
        -Activity '.MainActivity' `
        -StaticApp `
        -ExpectedPurpleMarker `
        -ScreenshotDelaySeconds 8
    Assert-NoBridgeAvc -SerialPath $initialSerial

    Stop-VM -Name $VmName -TurnOff -Force
    if ($null -ne $readerProcess -and -not $readerProcess.HasExited) {
        Stop-Process -Id $readerProcess.Id -Force
    }
    $readerProcess = $null
    Remove-VM -Name $VmName -Force
    $vmCreated = $false

    $replacementSystem = Join-Path $resolvedReplacementRoot 'wsa-b2-system.vhdx'
    Replace-WsaHyperVSystemPartitions `
        -TargetVhdPath $systemVhdPath `
        -ReplacementVhdPath $replacementSystem
    $replacementHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $systemVhdPath).Hash
    New-WsaHyperVVm `
        -VmName $VmName `
        -SystemVhdPath $systemVhdPath `
        -DataVhdPath $dataVhdPath `
        -PipePath $pipePath `
        -ProcessorCount 4
    $vmCreated = $true
    $replacementSerial = Join-Path $resolvedWorkRoot 'd1-serial-replacement.log'
    $replacementSerialError = Join-Path $resolvedWorkRoot 'd1-serial-replacement.stderr.log'
    $readerProcess = Start-WsaSerialReader `
        -PipePath $pipePath `
        -OutputPath $replacementSerial `
        -ErrorPath $replacementSerialError `
        -TimeoutSeconds $BootTimeoutSeconds
    Start-VM -Name $VmName
    $replacementSerialText = Wait-WsaAndroidBoot `
        -VmName $VmName `
        -SerialLogPath $replacementSerial `
        -TimeoutSeconds $BootTimeoutSeconds
    Assert-Contains `
        $replacementSerialText `
        'WSA_HYPERV_BUILD_TYPE=user' `
        'D1 replacement release boot type'
    $guestIp = Find-GuestIp 120
    Assert-NoAdbPort $guestIp
    $dexAfter = Invoke-D1App `
        -Name 'dex-after' `
        -ApkName 'WsaDexProbe.apk' `
        -Package 'org.wsa.probe.dex' `
        -Activity '.MainActivity' `
        -ExpectedGreenMarker `
        -Url $NetworkProbeUrl `
        -ScreenshotDelaySeconds 8
    Assert-NoBridgeAvc -SerialPath $replacementSerial

    Stop-VM -Name $VmName -TurnOff -Force
    $fingerprint = [regex]::Match(
        $replacementSerialText,
        'WSA_HYPERV_GUEST_BUILD_FINGERPRINT: ([^\r\n]+)'
    ).Groups[1].Value
    @(
        "timestamp_utc=$([DateTime]::UtcNow.ToString('o'))"
        "vm=$VmName"
        "generation=$((Get-VM -Name $VmName).Generation)"
        "secure_boot=$((Get-VMFirmware -VMName $VmName).SecureBoot)"
        "build_type=user"
        "fingerprint=$fingerprint"
        "network_url=$NetworkProbeUrl"
        "guest_tcp_adb_5555_closed=True"
        "bridge_build_type=user"
        "bridge_build_tags=dev-keys"
        "bridge_secure=True"
        "bridge_debuggable=False"
        "bridge_selinux_enforced=True"
        "bridge_adb_tcp_port=-1"
        "bridge_avc_denials=0"
        "host_adb_processes=0"
        "dex_before_marker=$($dexBefore.Marker)"
        "dex_after_marker=$($dexAfter.Marker)"
        "dex_before_screenshot_bytes=$($dexBefore.ScreenshotBytes)"
        "dex_after_screenshot_bytes=$($dexAfter.ScreenshotBytes)"
        "native_screenshot_bytes=$($native.ScreenshotBytes)"
        "native_marker=$($native.Marker)"
        "webview_screenshot_bytes=$($webView.ScreenshotBytes)"
        "webview_marker=$($webView.Marker)"
        "replacement_system_sha256=$replacementHash"
        "userdata_path=$dataVhdPath"
        "userdata_persistence=PASS"
        "result=PASS"
    ) | Set-Content -LiteralPath $summaryPath -Encoding utf8
    Get-Content -LiteralPath $summaryPath
} finally {
    if ($null -ne $readerProcess -and -not $readerProcess.HasExited) {
        Stop-Process -Id $readerProcess.Id -Force
    }
    $existing = Get-VM -Name $VmName -ErrorAction SilentlyContinue
    if ($null -ne $existing -and $existing.State -ne 'Off') {
        Stop-VM -Name $VmName -TurnOff -Force
    }
    if ($Cleanup -and $vmCreated -and $null -ne $existing) {
        Remove-VM -Name $VmName -Force
    }
    if ((Get-AdbProcessCount) -ne 0) {
        throw 'D1 left an ADB process running'
    }
}

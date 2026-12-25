[CmdletBinding()]
param(
    [string]$VmName = 'WsaHyperVB2',
    [string]$WorkRoot = "$env:ProgramData\WsaHyperV\B2",
    [int]$BootTimeoutSeconds = 420,
    [int]$AdbTimeoutSeconds = 240,
    [string]$NetworkProbeUrl = '',
    [switch]$Cleanup
)

$ErrorActionPreference = 'Stop'
Import-Module (Join-Path $PSScriptRoot 'WsaHyperV.psm1') -Force
$resolvedWorkRoot = [IO.Path]::GetFullPath($WorkRoot)
$systemVhdPath = Join-Path $resolvedWorkRoot 'wsa-b2-system.vhdx'
$dataVhdPath = Join-Path $resolvedWorkRoot 'wsa-b2-data.vhdx'
$adbPath = Join-Path $resolvedWorkRoot 'host-tools\adb.exe'
$apksRoot = Join-Path $resolvedWorkRoot 'apks'
$serialLogPath = Join-Path $resolvedWorkRoot 'serial.log'
$serialErrorPath = Join-Path $resolvedWorkRoot 'serial-reader.stderr.log'
$summaryPath = Join-Path $resolvedWorkRoot 'b2-summary.txt'
$adbLogPath = Join-Path $resolvedWorkRoot 'adb-validation.log'
$networkLogPath = Join-Path $resolvedWorkRoot 'network-validation.log'
$pipePath = "\\.\pipe\${VmName}Com1"
$readerScript = Join-Path $PSScriptRoot 'read-hyperv-com1.ps1'
$readerProcess = $null
$vmCreated = $false
$adbSerial = $null

function Invoke-Adb {
    param(
        [Parameter(Mandatory)]
        [string[]]$ArgumentList
    )

    $previousErrorActionPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & $adbPath @ArgumentList 2>&1
        $exitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousErrorActionPreference
    }
    Add-Content -LiteralPath $adbLogPath `
        -Value ("adb {0}`n{1}`nexit={2}" -f ($ArgumentList -join ' '), $output, $exitCode)
    if ($exitCode -ne 0) {
        throw "adb failed ($exitCode): $($ArgumentList -join ' ')`n$output"
    }
    return ($output -join "`n")
}

function Save-AdbBinary {
    param(
        [Parameter(Mandatory)]
        [string]$OutputPath,

        [Parameter(Mandatory)]
        [string[]]$ArgumentList
    )

    $startInfo = [Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = $adbPath
    $startInfo.Arguments = $ArgumentList -join ' '
    $startInfo.UseShellExecute = $false
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = $startInfo
    if (-not $process.Start()) {
        throw "Failed to start adb for binary output: $($ArgumentList -join ' ')"
    }

    $stream = [IO.File]::Open(
        $OutputPath,
        [IO.FileMode]::Create,
        [IO.FileAccess]::Write,
        [IO.FileShare]::Read
    )
    try {
        $process.StandardOutput.BaseStream.CopyTo($stream)
        $stderr = $process.StandardError.ReadToEnd()
        $process.WaitForExit()
        if ($process.ExitCode -ne 0) {
            throw "adb binary capture failed: $stderr"
        }
    } finally {
        $stream.Dispose()
        $process.Dispose()
    }
}

function Invoke-AdbProbe {
    param(
        [Parameter(Mandatory)]
        [string[]]$ArgumentList
    )

    $previousErrorActionPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $output = & $adbPath @ArgumentList 2>&1
        return [pscustomobject]@{
            Output = ($output -join "`n")
            ExitCode = $LASTEXITCODE
        }
    } finally {
        $ErrorActionPreference = $previousErrorActionPreference
    }
}

function Wait-ForBootCompleted {
    param([Parameter(Mandatory)][int]$TimeoutSeconds)

    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    do {
        try {
            $value = Invoke-Adb '-s', $adbSerial, 'shell', 'getprop',
                'sys.boot_completed'
            if ($value.Trim() -eq '1') {
                return
            }
        } catch {
            Start-Sleep -Seconds 2
        }
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "Guest never reached sys.boot_completed=1"
}

function Get-GuestMacWithoutSeparators {
    $mac = (Get-VMNetworkAdapter -VMName $VmName |
        Where-Object SwitchName -eq 'Default Switch' |
        Select-Object -First 1).MacAddress
    if (-not $mac) {
        throw 'Hyper-V guest network adapter has no MAC address'
    }
    return ($mac -replace '[-:]', '').ToUpperInvariant()
}

function ConvertTo-ComparisonMac {
    param([Parameter(Mandatory)][string]$MacAddress)

    return (($MacAddress -replace '[-:]', '').ToUpperInvariant())
}

function Get-DefaultSwitchIPv4 {
    $alias = 'vEthernet (Default Switch)'
    $addresses = Get-NetIPAddress `
        -InterfaceAlias $alias `
        -AddressFamily IPv4 `
        -AddressState Preferred
    $address = $addresses | Select-Object -First 1
    if ($null -eq $address) {
        throw "No IPv4 address found on '$alias'"
    }
    return $address.IPAddress
}

function Get-NetworkProbeUrl {
    param([string]$OverrideUrl)

    if (-not [string]::IsNullOrWhiteSpace($OverrideUrl)) {
        return $OverrideUrl
    }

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
    if ($null -eq $route) {
        throw 'No physical default route is available for the network probe'
    }
    return "http://$($route.NextHop)/"
}

function Discover-GuestIp {
    param([Parameter(Mandatory)][int]$TimeoutSeconds)

    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    $guestMac = Get-GuestMacWithoutSeparators
    $hostAddress = Get-DefaultSwitchIPv4
    $prefix = ($hostAddress -split '\.')[0..2] -join '.'

    while ([DateTime]::UtcNow -lt $deadline) {
        $adapter = Get-VMNetworkAdapter -VMName $VmName |
            Where-Object SwitchName -eq 'Default Switch' |
            Select-Object -First 1
        $reported = @($adapter.IPAddresses) |
            Where-Object {
                $_ -match '^\d+\.\d+\.\d+\.\d+$' -and
                -not $_.StartsWith('169.254.')
            } |
            Select-Object -First 1
        if ($reported) {
            return "$reported"
        }

        $neighbor = Get-NetNeighbor `
            -InterfaceAlias 'vEthernet (Default Switch)' `
            -AddressFamily IPv4 `
            -ErrorAction SilentlyContinue |
            Where-Object {
                (ConvertTo-ComparisonMac "$($_.LinkLayerAddress)") -eq $guestMac
            } |
            Select-Object -First 1
        if ($null -ne $neighbor) {
            return "$($neighbor.IPAddress)"
        }

        $pings = foreach ($octet in 2..254) {
            $ping = [Net.NetworkInformation.Ping]::new()
            [pscustomobject]@{
                Ping = $ping
                Task = $ping.SendPingAsync("$prefix.$octet", 180)
            }
        }
        try {
            [Threading.Tasks.Task]::WaitAll(
                @($pings | ForEach-Object { $_.Task }),
                3000
            )
        } catch {
        } finally {
            foreach ($item in $pings) {
                $item.Ping.Dispose()
            }
        }
        Start-Sleep -Milliseconds 500
    }

    throw 'Could not map the Hyper-V guest adapter MAC to an IPv4 address'
}

function Wait-ForAdb {
    param(
        [Parameter(Mandatory)][string]$GuestIp,
        [Parameter(Mandatory)][int]$TimeoutSeconds
    )

    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    $candidate = "${GuestIp}:5555"
    $server = Invoke-AdbProbe -ArgumentList @('start-server')
    if ($server.ExitCode -ne 0) {
        throw "ADB server failed to start: $($server.Output)"
    }
    while ([DateTime]::UtcNow -lt $deadline) {
        $connect = Invoke-AdbProbe -ArgumentList @('connect', $candidate)
        if ($connect.ExitCode -eq 0 -and
            $connect.Output -match '(already )?connected to ') {
            $state = Invoke-AdbProbe `
                -ArgumentList @('-s', $candidate, 'get-state')
            if ($state.ExitCode -eq 0 -and $state.Output.Trim() -eq 'device') {
                Add-Content -LiteralPath $adbLogPath `
                    -Value "adb connected $candidate`n$($connect.Output)"
                return $candidate
            }
        }
        Start-Sleep -Seconds 2
    }
    throw "ADB did not become available at $candidate"
}

function Start-HttpWindow {
    param(
        [Parameter(Mandatory)][string]$Package,
        [Parameter(Mandatory)][string]$Activity,
        [string]$Url = ''
    )

    Invoke-Adb '-s', $adbSerial, 'shell', 'wm', 'dismiss-keyguard'
    Invoke-Adb '-s', $adbSerial, 'shell', 'am', 'force-stop', $Package
    $arguments = @(
        '-s', $adbSerial, 'shell', 'am', 'start',
        '--display', '0', '-W',
        '-n', "$Package/$Activity"
    )
    if ($Url) {
        $arguments += @('--es', 'network_url', $Url)
    }
    Invoke-Adb -ArgumentList $arguments
}

function Wait-ForUiText {
    param(
        [Parameter(Mandatory)][string]$DevicePath,
        [Parameter(Mandatory)][string]$Marker,
        [Parameter(Mandatory)][string]$Description,
        [Parameter(Mandatory)][int]$TimeoutSeconds
    )

    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    do {
        Invoke-Adb '-s', $adbSerial, 'shell', 'uiautomator', 'dump',
            $DevicePath | Out-Null
        $ui = Invoke-Adb '-s', $adbSerial, 'exec-out', 'cat', $DevicePath
        if ($ui.Contains($Marker)) {
            return $ui
        }
        Start-Sleep -Seconds 2
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "$Description missing expected marker '$Marker'"
}

if (-not (Get-Command New-VM -ErrorAction SilentlyContinue)) {
    throw 'The Hyper-V PowerShell module is unavailable'
}
if (-not (Test-Path -LiteralPath $readerScript)) {
    throw "COM1 reader is missing: $readerScript"
}
foreach ($required in @(
    $systemVhdPath,
    $dataVhdPath,
    $adbPath,
    (Join-Path $resolvedWorkRoot 'SHA256SUMS')
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "B2 artifact is missing: $required"
    }
}
foreach ($apk in @('WsaDexProbe.apk', 'WsaNativeProbe.apk', 'WsaWebViewProbe.apk')) {
    if (-not (Test-Path -LiteralPath (Join-Path $apksRoot $apk) -PathType Leaf)) {
        throw "B2 test APK is missing: $apk"
    }
}
if (Get-VM -Name $VmName -ErrorAction SilentlyContinue) {
    throw "VM '$VmName' already exists; refusing to replace it"
}

# adb start-server leaves a daemon that inherits this process's output handles;
# stop it at the end unless it was already running before the probe.
$adbServerWasListening = [bool](
    Get-NetTCPConnection -LocalPort 5037 -State Listen -ErrorAction SilentlyContinue
)

New-Item -ItemType Directory -Path $resolvedWorkRoot -Force | Out-Null
Set-Content -LiteralPath $adbLogPath -Value '' -Encoding utf8
Set-Content -LiteralPath $networkLogPath -Value '' -Encoding utf8

Assert-WsaPackageHashes -WorkRoot $resolvedWorkRoot
Assert-WsaFreeMemory -MinimumMiB 6144

try {
    New-WsaHyperVVm `
        -VmName $VmName `
        -SystemVhdPath $systemVhdPath `
        -DataVhdPath $dataVhdPath `
        -PipePath $pipePath
    $vmCreated = $true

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

    $guestIp = Discover-GuestIp 120
    $adbSerial = Wait-ForAdb $guestIp $AdbTimeoutSeconds
    Wait-ForBootCompleted 300

    $bootCompleted = Invoke-Adb '-s', $adbSerial, 'shell', 'getprop',
        'sys.boot_completed'
    $selinux = Invoke-Adb '-s', $adbSerial, 'shell', 'getenforce'
    $fingerprint = Invoke-Adb '-s', $adbSerial, 'shell', 'getprop',
        'ro.build.fingerprint'
    if ($bootCompleted.Trim() -ne '1') {
        throw "sys.boot_completed=$bootCompleted"
    }
    if ($selinux.Trim() -ne 'Enforcing') {
        throw "getenforce=$selinux"
    }

    foreach ($apk in @('WsaDexProbe.apk', 'WsaNativeProbe.apk', 'WsaWebViewProbe.apk')) {
        $installed = $false
        for ($attempt = 1; $attempt -le 3; $attempt++) {
            try {
                Invoke-Adb '-s', $adbSerial, 'install', '-r',
                    (Join-Path $apksRoot $apk)
                $installed = $true
                break
            } catch {
                if ($attempt -eq 3) {
                    throw
                }
                Add-Content -LiteralPath $adbLogPath `
                    -Value "install retry apk=$apk attempt=$($attempt + 1)"
                Start-Sleep -Seconds 3
            }
        }
        if (-not $installed) {
            throw "APK install failed after retries: $apk"
        }
    }

    Invoke-Adb '-s', $adbSerial, 'logcat', '-c'
    $networkUrl = Get-NetworkProbeUrl $NetworkProbeUrl
    Add-Content -LiteralPath $networkLogPath -Value "url=$networkUrl"
    Start-HttpWindow `
        -Package 'org.wsa.probe.dex' `
        -Activity '.MainActivity' `
        -Url $networkUrl
    Start-Sleep -Seconds 10
    $dexLog = Invoke-Adb '-s', $adbSerial, 'logcat', '-d', '-s', 'WsaDexProbe:I'
    $networkMatch = [regex]::Match(
        $dexLog,
        'network-ok code=(?<code>\d+) body=(?<body>.*)'
    )
    if (-not $networkMatch.Success -or
        $networkMatch.Groups['code'].Value -ne '200') {
        throw "APK network request failed: $dexLog"
    }
    Add-Content -LiteralPath $networkLogPath `
        -Value "response=200 body=$($networkMatch.Groups['body'].Value)"
    $runMatch = [regex]::Match($dexLog, 'run=(\d+)')
    if (-not $runMatch.Success) {
        throw 'DEX persistence counter was not emitted'
    }
    $firstRun = [int]$runMatch.Groups[1].Value

    Invoke-Adb '-s', $adbSerial, 'shell', 'uiautomator', 'dump',
        '/data/local/tmp/wsa-b2-dex.xml'
    Save-AdbBinary `
        -OutputPath (Join-Path $resolvedWorkRoot 'b2-dex-network.png') `
        -ArgumentList @('-s', $adbSerial, 'exec-out', 'screencap', '-p')

    Start-HttpWindow `
        -Package 'org.wsa.probe.nativeprobe' `
        -Activity '.MainActivity'
    Start-Sleep -Seconds 2
    Invoke-Adb '-s', $adbSerial, 'shell', 'uiautomator', 'dump',
        '/data/local/tmp/wsa-b2-native.xml'
    $nativeUi = Invoke-Adb '-s', $adbSerial, 'exec-out', 'cat',
        '/data/local/tmp/wsa-b2-native.xml'
    Assert-Contains $nativeUi 'native-ok abi=x86_64' 'JNI'
    $nativeAbi = Invoke-Adb '-s', $adbSerial, 'shell', 'dumpsys',
        'package', 'org.wsa.probe.nativeprobe'
    Assert-Contains $nativeAbi 'primaryCpuAbi=x86_64' 'native ABI'
    Save-AdbBinary `
        -OutputPath (Join-Path $resolvedWorkRoot 'b2-native.png') `
        -ArgumentList @('-s', $adbSerial, 'exec-out', 'screencap', '-p')

    Start-HttpWindow `
        -Package 'org.wsa.probe.webview' `
        -Activity '.MainActivity'
    $webViewUi = Wait-ForUiText `
        -DevicePath '/data/local/tmp/wsa-b2-webview.xml' `
        -Marker 'webview-ok' `
        -Description 'WebView JavaScript' `
        -TimeoutSeconds 60
    Assert-Contains $webViewUi 'WSA WebView Probe' 'WebView heading'
    Save-AdbBinary `
        -OutputPath (Join-Path $resolvedWorkRoot 'b2-webview.png') `
        -ArgumentList @('-s', $adbSerial, 'exec-out', 'screencap', '-p')

    $reboot = Invoke-AdbProbe `
        -ArgumentList @('-s', $adbSerial, 'shell', 'reboot')
    if ($reboot.ExitCode -notin @(0, 255)) {
        throw "adb reboot failed ($($reboot.ExitCode)): $($reboot.Output)"
    }
    Add-Content -LiteralPath $adbLogPath `
        -Value "adb reboot exit=$($reboot.ExitCode) output=$($reboot.Output)"
    Start-Sleep -Seconds 4
    $adbSerial = Wait-ForAdb $guestIp 420
    Wait-ForBootCompleted 300
    $secondSelinux = Invoke-Adb '-s', $adbSerial, 'shell', 'getenforce'
    if ($secondSelinux.Trim() -ne 'Enforcing') {
        throw "SELinux changed after reboot: $secondSelinux"
    }

    Invoke-Adb '-s', $adbSerial, 'logcat', '-c'
    Start-HttpWindow `
        -Package 'org.wsa.probe.dex' `
        -Activity '.MainActivity'
    Start-Sleep -Seconds 2
    $persistLog = Invoke-Adb '-s', $adbSerial, 'logcat', '-d', '-s',
        'WsaDexProbe:I'
    $persistMatch = [regex]::Match($persistLog, 'run=(\d+)')
    if (-not $persistMatch.Success -or
        [int]$persistMatch.Groups[1].Value -le $firstRun) {
        throw "DEX data did not persist across reboot: before=$firstRun"
    }
    $secondRun = [int]$persistMatch.Groups[1].Value

    Stop-VM -Name $VmName -TurnOff -Force

    @(
        "timestamp_utc=$([DateTime]::UtcNow.ToString('o'))"
        "vm=$VmName"
        "guest_ip=$guestIp"
        "adb_serial=$adbSerial"
        "generation=$((Get-VM -Name $VmName).Generation)"
        "secure_boot=$((Get-VMFirmware -VMName $VmName).SecureBoot)"
        "fingerprint=$fingerprint"
        "boot_completed=$($bootCompleted.Trim())"
        "selinux=$($selinux.Trim())"
        "network_url=$networkUrl"
        "network_request=PASS"
        "dex=PASS"
        "jni=PASS abi=x86_64"
        "webview=PASS"
        "dex_run_before_reboot=$firstRun"
        "dex_run_after_reboot=$secondRun"
        'userdata_persistence=PASS'
        'result=PASS'
    ) | Set-Content -LiteralPath $summaryPath -Encoding utf8

    Get-Content -LiteralPath $summaryPath
} finally {
    if ($null -ne $readerProcess -and -not $readerProcess.HasExited) {
        Stop-Process -Id $readerProcess.Id -Force
    }
    if (-not $adbServerWasListening) {
        Invoke-AdbProbe -ArgumentList @('kill-server') | Out-Null
    }
    $existing = Get-VM -Name $VmName -ErrorAction SilentlyContinue
    if ($null -ne $existing -and $existing.State -ne 'Off') {
        Stop-VM -Name $VmName -TurnOff -Force
    }
    if ($Cleanup -and $vmCreated) {
        Remove-VM -Name $VmName -Force
    }
}

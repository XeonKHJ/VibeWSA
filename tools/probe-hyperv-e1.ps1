[CmdletBinding()]
param(
    [string]$VmName = 'WsaHyperVE1',
    [string]$WorkRoot = "$env:ProgramData\WsaHyperV\E1",
    [string]$GpuInstancePath = '',
    [int]$BootTimeoutSeconds = 600,
    [int]$AdbTimeoutSeconds = 240,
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
$adbLogPath = Join-Path $resolvedWorkRoot 'adb-validation.log'
$summaryPath = Join-Path $resolvedWorkRoot 'e1-summary.txt'
$pipePath = "\\.\pipe\${VmName}Com1"
$readerProcess = $null
$vmCreated = $false
$adbSerial = $null

function Invoke-Adb {
    param([Parameter(Mandatory)][string[]]$ArgumentList)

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

function Invoke-AdbProbe {
    param([Parameter(Mandatory)][string[]]$ArgumentList)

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

function Save-AdbBinary {
    param(
        [Parameter(Mandatory)][string]$OutputPath,
        [Parameter(Mandatory)][string[]]$ArgumentList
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
    throw 'Guest never reached sys.boot_completed=1'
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

function Discover-GuestIp {
    param([Parameter(Mandatory)][int]$TimeoutSeconds)

    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    $guestMac = Get-GuestMacWithoutSeparators
    $hostAddress = (
        Get-NetIPAddress `
            -InterfaceAlias 'vEthernet (Default Switch)' `
            -AddressFamily IPv4 `
            -AddressState Preferred |
            Select-Object -First 1
    ).IPAddress
    if (-not $hostAddress) {
        throw "No IPv4 address found on 'vEthernet (Default Switch)'"
    }
    $prefix = ($hostAddress -split '\.')[0..2] -join '.'

    while ([DateTime]::UtcNow -lt $deadline) {
        $reported = @(
            Get-VMNetworkAdapter -VMName $VmName |
                Where-Object SwitchName -eq 'Default Switch' |
                ForEach-Object { $_.IPAddresses } |
                Where-Object {
                    $_ -match '^\d+\.\d+\.\d+\.\d+$' -and
                    -not $_.StartsWith('169.254.')
                }
        )
        if ($reported.Count -gt 0) {
            return "$($reported[0])"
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

function Wait-ForUiText {
    param(
        [Parameter(Mandatory)][string]$Marker,
        [Parameter(Mandatory)][string]$Description,
        [Parameter(Mandatory)][int]$TimeoutSeconds
    )

    $devicePath = '/data/local/tmp/wsa-e1-native.xml'
    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    do {
        Invoke-Adb '-s', $adbSerial, 'shell', 'uiautomator', 'dump',
            $devicePath | Out-Null
        $ui = Invoke-Adb '-s', $adbSerial, 'exec-out', 'cat', $devicePath
        if ($ui.Contains($Marker)) {
            Set-Content -LiteralPath (
                Join-Path $resolvedWorkRoot 'e1-native-ui.xml'
            ) -Value $ui -Encoding utf8
            return $ui
        }
        Start-Sleep -Seconds 2
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "$Description missing expected marker '$Marker'"
}

foreach ($required in @(
    $systemVhdPath,
    $dataVhdPath,
    $adbPath,
    (Join-Path $resolvedWorkRoot 'SHA256SUMS'),
    (Join-Path $apksRoot 'WsaNativeProbe.apk')
)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "E1 artifact is missing: $required"
    }
}
if (-not (Get-Command New-VM -ErrorAction SilentlyContinue)) {
    throw 'The Hyper-V PowerShell module is unavailable'
}
if (-not (Get-Command Add-VMGpuPartitionAdapter -ErrorAction SilentlyContinue)) {
    throw 'The Hyper-V GPU partition cmdlets are unavailable'
}
if (Get-VM -Name $VmName -ErrorAction SilentlyContinue) {
    throw "VM '$VmName' already exists; refusing to replace it"
}

$partitionableGpus = @(Get-VMHostPartitionableGpu)
if ($partitionableGpus.Count -eq 0) {
    throw 'No partitionable Hyper-V GPU is available'
}
if ($GpuInstancePath) {
    $selectedGpu = $partitionableGpus |
        Where-Object Name -eq $GpuInstancePath |
        Select-Object -First 1
} else {
    $selectedGpu = $partitionableGpus |
        Where-Object Name -match 'VEN_8086&DEV_64A0' |
        Select-Object -First 1
    if ($null -eq $selectedGpu) {
        $selectedGpu = $partitionableGpus | Select-Object -First 1
    }
}
if ($null -eq $selectedGpu) {
    throw "Requested partitionable GPU is unavailable: $GpuInstancePath"
}
if ($selectedGpu.AvailableVRAM -le $selectedGpu.MinPartitionVRAM) {
    throw "Selected GPU has no available VRAM: $($selectedGpu.Name)"
}

$adbServerWasListening = [bool](
    Get-NetTCPConnection -LocalPort 5037 -State Listen -ErrorAction SilentlyContinue
)
New-Item -ItemType Directory -Path $resolvedWorkRoot -Force | Out-Null
Set-Content -LiteralPath $adbLogPath -Value '' -Encoding utf8
Assert-WsaPackageHashes -WorkRoot $resolvedWorkRoot
Assert-WsaFreeMemory -MinimumMiB 6144

try {
    New-WsaHyperVVm `
        -VmName $VmName `
        -SystemVhdPath $systemVhdPath `
        -DataVhdPath $dataVhdPath `
        -PipePath $pipePath `
        -ProcessorCount 4
    $vmCreated = $true
    Set-VM `
        -Name $VmName `
        -GuestControlledCacheTypes $true `
        -LowMemoryMappedIoSpace 3GB `
        -HighMemoryMappedIoSpace 32GB
    $gpuParameters = @{
        VMName = $VmName
        InstancePath = $selectedGpu.Name
        MinPartitionVRAM = $selectedGpu.MinPartitionVRAM
        MaxPartitionVRAM = $selectedGpu.MaxPartitionVRAM
        OptimalPartitionVRAM = $selectedGpu.OptimalPartitionVRAM
        MinPartitionEncode = $selectedGpu.MinPartitionEncode
        MaxPartitionEncode = $selectedGpu.MaxPartitionEncode
        OptimalPartitionEncode = $selectedGpu.OptimalPartitionEncode
        MinPartitionDecode = $selectedGpu.MinPartitionDecode
        MaxPartitionDecode = $selectedGpu.MaxPartitionDecode
        OptimalPartitionDecode = $selectedGpu.OptimalPartitionDecode
        MinPartitionCompute = $selectedGpu.MinPartitionCompute
        MaxPartitionCompute = $selectedGpu.MaxPartitionCompute
        OptimalPartitionCompute = $selectedGpu.OptimalPartitionCompute
    }
    Add-VMGpuPartitionAdapter @gpuParameters | Out-Null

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

    $gpuAdapter = Get-VMGpuPartitionAdapter -VMName $VmName |
        Select-Object -First 1
    if ($null -eq $gpuAdapter) {
        throw 'The VM GPU partition adapter disappeared after boot'
    }
    if ([uint64]$gpuAdapter.OptimalPartitionVRAM -ne
        [uint64]$selectedGpu.OptimalPartitionVRAM) {
        throw "The VM GPU VRAM budget was not applied"
    }
    $gpuAdapter | Format-List * | Out-String -Width 240 |
        Set-Content -LiteralPath (
            Join-Path $resolvedWorkRoot 'gpu-adapter.txt'
        ) -Encoding utf8

    $guestIp = Discover-GuestIp 120
    $adbSerial = Wait-ForAdb $guestIp $AdbTimeoutSeconds
    Wait-ForBootCompleted 300
    $root = Invoke-AdbProbe -ArgumentList @('-s', $adbSerial, 'root')
    Add-Content -LiteralPath $adbLogPath `
        -Value "adb root output=$($root.Output) exit=$($root.ExitCode)"
    Start-Sleep -Seconds 3

    Invoke-Adb '-s', $adbSerial, 'shell', 'test', '-c', '/dev/dxg'
    $dxgNode = Invoke-Adb '-s', $adbSerial, 'shell', 'ls', '-l', '/dev/dxg'
    Invoke-Adb '-s', $adbSerial, 'shell', 'test', '-d',
        '/sys/bus/vmbus/drivers/dxgkrnl'
    $dxgDriver = Invoke-Adb '-s', $adbSerial, 'shell', 'ls', '-l',
        '/sys/bus/vmbus/drivers/dxgkrnl'
    $gpuProperty = Invoke-Adb '-s', $adbSerial, 'shell', 'getprop',
        'ro.hardware.vulkan'
    $gpuFeature = Invoke-Adb '-s', $adbSerial, 'shell', 'getprop',
        'ro.vendor.wsa.gpu_p'
    $eglProperty = Invoke-Adb '-s', $adbSerial, 'shell', 'getprop',
        'ro.hardware.egl'
    Assert-Contains $gpuProperty 'nexus' 'Vulkan ICD property'
    Assert-Contains $gpuFeature '1' 'GPU-P product property'
    Assert-Contains $eglProperty 'angle' 'EGL property'

    $vendorLibraries = Invoke-Adb '-s', $adbSerial, 'shell', 'ls', '-l',
        '/vendor/lib64/hw/vulkan.nexus.so',
        '/vendor/lib64/libdxg.so',
        '/vendor/lib64/libigc.so',
        '/vendor/lib64/libigdgmm64.so'
    $dmesg = Invoke-Adb '-s', $adbSerial, 'shell', 'dmesg'
    Set-Content -LiteralPath (Join-Path $resolvedWorkRoot 'guest-dmesg.log') `
        -Value $dmesg -Encoding utf8

    $installed = $false
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        try {
            Invoke-Adb '-s', $adbSerial, 'install', '-r',
                (Join-Path $apksRoot 'WsaNativeProbe.apk')
            $installed = $true
            break
        } catch {
            if ($attempt -eq 3) {
                throw
            }
            Add-Content -LiteralPath $adbLogPath `
                -Value "install retry apk=WsaNativeProbe.apk attempt=$($attempt + 1)"
            Start-Sleep -Seconds 3
        }
    }
    if (-not $installed) {
        throw 'WsaNativeProbe install failed after retries'
    }
    Invoke-Adb '-s', $adbSerial, 'logcat', '-c'
    Invoke-Adb '-s', $adbSerial, 'shell', 'wm', 'dismiss-keyguard'
    Invoke-Adb '-s', $adbSerial, 'shell', 'am', 'force-stop',
        'org.wsa.probe.nativeprobe'
    Invoke-Adb '-s', $adbSerial, 'shell', 'am', 'start', '--display', '0',
        '-W', '-n', 'org.wsa.probe.nativeprobe/.MainActivity'
    $nativeUi = Wait-ForUiText `
        -Marker 'egl-ok' `
        -Description 'GPU-P Vulkan and GLES probe' `
        -TimeoutSeconds 120
    Assert-Contains $nativeUi 'vulkan-ok' 'hardware Vulkan device'
    Assert-Contains $nativeUi 'vendor=0x8086' 'Intel Vulkan vendor'
    Assert-Contains $nativeUi 'ahardwarebuffer=allocated' `
        'AHardwareBuffer Vulkan allocation'
    Assert-Contains $nativeUi 'gpu-submit=success' 'GPU queue completion'
    if ($nativeUi -match '(?i)SwiftShader|llvmpipe|lavapipe') {
        throw "Software renderer appeared in the E1 probe: $nativeUi"
    }

    $applicationMaps = Invoke-Adb '-s', $adbSerial, 'shell', 'sh', '-c',
        'cat /proc/$(pidof org.wsa.probe.nativeprobe)/maps'
    $surfaceFlingerMaps = Invoke-Adb '-s', $adbSerial, 'shell', 'sh', '-c',
        'cat /proc/$(pidof surfaceflinger)/maps'
    Set-Content -LiteralPath (Join-Path $resolvedWorkRoot 'probe-maps.txt') `
        -Value $applicationMaps -Encoding utf8
    Set-Content -LiteralPath (
        Join-Path $resolvedWorkRoot 'surfaceflinger-maps.txt'
    ) -Value $surfaceFlingerMaps -Encoding utf8
    foreach ($maps in @($applicationMaps, $surfaceFlingerMaps)) {
        Assert-Contains $maps '/vendor/lib64/hw/vulkan.nexus.so' `
            'Nexus ICD loaded by graphics process'
        Assert-Contains $maps '/vendor/lib64/libdxg.so' `
            'libdxg loaded by graphics process'
    }
    $avcLog = Invoke-Adb '-s', $adbSerial, 'logcat', '-d'
    Set-Content -LiteralPath (Join-Path $resolvedWorkRoot 'guest-logcat.log') `
        -Value $avcLog -Encoding utf8
    if ($avcLog -match '(?i)avc:.*denied') {
        throw 'SELinux denied a graphics access during the E1 probe'
    }

    $surfaceFlinger = Invoke-Adb '-s', $adbSerial, 'shell', 'dumpsys',
        'SurfaceFlinger'
    Set-Content -LiteralPath (
        Join-Path $resolvedWorkRoot 'surfaceflinger-dump.txt'
    ) -Value $surfaceFlinger -Encoding utf8
    Save-AdbBinary `
        -OutputPath (Join-Path $resolvedWorkRoot 'e1-native.png') `
        -ArgumentList @('-s', $adbSerial, 'exec-out', 'screencap', '-p')

    Stop-VM -Name $VmName -TurnOff -Force
    @(
        "timestamp_utc=$([DateTime]::UtcNow.ToString('o'))"
        "vm=$VmName"
        "guest_ip=$guestIp"
        "host_gpu=$($selectedGpu.Name)"
        "gpu_partition_adapter=$($gpuAdapter.Id)"
        "vulkan_property=$($gpuProperty.Trim())"
        "egl_property=$($eglProperty.Trim())"
        "dxg_node=$($dxgNode.Trim())"
        "dxg_vmbus_driver=$($dxgDriver.Trim() -replace '\r?\n', '; ')"
        "vendor_libraries=$($vendorLibraries.Trim() -replace '\r?\n', '; ')"
        "native_ui=$($nativeUi.Trim() -replace '\r?\n', ' ')"
        'ahardwarebuffer_vulkan_import=PASS'
        'surfaceflinger_nexus=PASS'
        'selinux_graphics_avc=0'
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

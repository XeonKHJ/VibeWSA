[CmdletBinding()]
param(
    [string]$VmName = 'WsaHyperVB1',
    [string]$WorkRoot = "$env:ProgramData\WsaHyperV\B1",
    [int]$BootTimeoutSeconds = 180,
    [switch]$SkipArtifactBuild,
    [switch]$Cleanup
)

$ErrorActionPreference = 'Stop'
$resolvedWorkRoot = [IO.Path]::GetFullPath($WorkRoot)
$artifactsRoot = Join-Path $resolvedWorkRoot 'artifacts'
$systemVhdPath = Join-Path $resolvedWorkRoot 'wsa-b1-system.vhdx'
$dataVhdPath = Join-Path $resolvedWorkRoot 'wsa-b1-data.vhdx'
$serialLogPath = Join-Path $resolvedWorkRoot 'serial.log'
$serialErrorPath = Join-Path $resolvedWorkRoot 'serial-reader.stderr.log'
$summaryPath = Join-Path $resolvedWorkRoot 'b1-summary.txt'
$pipePath = '\\.\pipe\WsaHyperVB1Com1'
$buildScript = Join-Path $PSScriptRoot 'build-hyperv-b1-artifacts.sh'
$readerScript = Join-Path $PSScriptRoot 'read-hyperv-com1.ps1'
$vmCreated = $false
$readerProcess = $null

function ConvertTo-WslPath {
    param([Parameter(Mandatory)][string]$Path)

    $match = [regex]::Match($Path, '^([A-Za-z]):\\(.*)$')
    if (-not $match.Success) {
        throw "B1 currently requires an absolute Windows drive path: $Path"
    }
    $drive = $match.Groups[1].Value.ToLowerInvariant()
    $relative = $match.Groups[2].Value.Replace('\', '/')
    return "/mnt/$drive/$relative"
}

function Get-TextFile {
    param([Parameter(Mandatory)][string]$Path)

    if (-not (Test-Path -LiteralPath $Path)) {
        return ''
    }
    $stream = [IO.File]::Open(
        $Path,
        [IO.FileMode]::Open,
        [IO.FileAccess]::Read,
        [IO.FileShare]::ReadWrite
    )
    try {
        $reader = [IO.StreamReader]::new($stream, [Text.Encoding]::UTF8, $true)
        try {
            return $reader.ReadToEnd()
        } finally {
            $reader.Dispose()
        }
    } finally {
        $stream.Dispose()
    }
}

function Assert-SerialMarkers {
    param([Parameter(Mandatory)][string]$Text)

    $markers = @(
        'WSA_B1_PHASE=UEFI_GRUB_OK',
        'Linux version 6.18.33.2-microsoft-standard-WSL2',
        'WSA_B1_PHASE=EARLY_USERSPACE',
        'WSA_B1_UEFI=PASS',
        'WSA_B1_VMBUS=PASS',
        'WSA_B1_DISKS=PASS system=sda data=sdb',
        'WSA_B1_RESULT=PASS'
    )
    foreach ($marker in $markers) {
        if (-not $Text.Contains($marker)) {
            return $false
        }
    }
    return $true
}

function Remove-ProjectVm {
    $existing = Get-VM -Name $VmName -ErrorAction SilentlyContinue
    if ($null -eq $existing) {
        return
    }
    if ($existing.State -ne 'Off') {
        Stop-VM -Name $VmName -TurnOff -Force
    }
    Remove-VM -Name $VmName -Force
}

if (-not (Get-Command New-VM -ErrorAction SilentlyContinue)) {
    throw 'The Hyper-V PowerShell module is unavailable'
}
if (-not (Test-Path -LiteralPath $buildScript)) {
    throw "B1 artifact builder is missing: $buildScript"
}
if (-not (Test-Path -LiteralPath $readerScript)) {
    throw "B1 COM1 reader is missing: $readerScript"
}
if (Get-VM -Name $VmName -ErrorAction SilentlyContinue) {
    throw "VM '$VmName' already exists; refusing to replace it"
}
if ((Test-Path -LiteralPath $systemVhdPath) -or
    (Test-Path -LiteralPath $dataVhdPath)) {
    throw "B1 VHDX already exists below '$resolvedWorkRoot'; refusing to replace it"
}

New-Item -ItemType Directory -Path $resolvedWorkRoot -Force | Out-Null

try {
    if (-not $SkipArtifactBuild) {
        $buildScriptWsl = ConvertTo-WslPath $buildScript
        $artifactsRootWsl = ConvertTo-WslPath $artifactsRoot
        & wsl.exe -d Ubuntu -- /bin/bash $buildScriptWsl $artifactsRootWsl
        if ($LASTEXITCODE -ne 0) {
            throw 'WSL B1 artifact build failed'
        }
    }

    $efiPath = Join-Path $artifactsRoot 'BOOTX64.EFI'
    $kernelPath = Join-Path $artifactsRoot 'vmlinuz'
    $initramfsPath = Join-Path $artifactsRoot 'initramfs.gz'
    foreach ($artifact in @($efiPath, $kernelPath, $initramfsPath)) {
        if (-not (Test-Path -LiteralPath $artifact -PathType Leaf)) {
            throw "B1 artifact is missing: $artifact"
        }
    }

    $freeMemoryMiB = [math]::Round(
        (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1KB
    )
    if ($freeMemoryMiB -lt 1536) {
        throw (
            "B1 needs at least 1536 MiB of free Windows memory; " +
            "only $freeMemoryMiB MiB is available. Stop Cuttlefish, run " +
            "wsl --shutdown, then rerun with -SkipArtifactBuild."
        )
    }

    $null = New-VHD -Path $systemVhdPath -SizeBytes 512MB -Dynamic
    $null = New-VHD -Path $dataVhdPath -SizeBytes 256MB -Dynamic

    Mount-VHD -Path $systemVhdPath
    try {
        $mounted = Get-VHD -Path $systemVhdPath
        $disk = Get-Disk -Number $mounted.DiskNumber
        Initialize-Disk -Number $disk.Number -PartitionStyle GPT -Confirm:$false
        $partition = New-Partition `
            -DiskNumber $disk.Number `
            -UseMaximumSize `
            -GptType '{c12a7328-f81f-11d2-ba4b-00a0c93ec93b}' `
            -AssignDriveLetter
        $volume = Format-Volume `
            -Partition $partition `
            -FileSystem FAT32 `
            -NewFileSystemLabel 'WSA-B1-EFI' `
            -Force `
            -Confirm:$false

        $volumePath = "$($volume.DriveLetter):\"
        New-Item -ItemType Directory `
            -Path (Join-Path $volumePath 'EFI\BOOT') `
            -Force | Out-Null
        Copy-Item -LiteralPath $efiPath `
            -Destination (Join-Path $volumePath 'EFI\BOOT\BOOTX64.EFI')
        Copy-Item -LiteralPath $kernelPath -Destination $volumePath
        Copy-Item -LiteralPath $initramfsPath -Destination $volumePath
        Copy-Item -LiteralPath (Join-Path $artifactsRoot 'grub.cfg') `
            -Destination $volumePath
    } finally {
        Dismount-VHD -Path $systemVhdPath
    }

    New-Item -ItemType Directory `
        -Path (Join-Path $resolvedWorkRoot 'vm') `
        -Force | Out-Null
    New-VM `
        -Name $VmName `
        -Path (Join-Path $resolvedWorkRoot 'vm') `
        -Generation 2 `
        -MemoryStartupBytes 1GB `
        -NoVHD | Out-Null
    $vmCreated = $true

    Set-VMMemory -VMName $VmName -DynamicMemoryEnabled $false -StartupBytes 1GB
    Set-VMProcessor -VMName $VmName -Count 2
    Set-VM `
        -Name $VmName `
        -AutomaticStartAction Nothing `
        -AutomaticStopAction TurnOff `
        -AutomaticCheckpointsEnabled $false
    Add-VMHardDiskDrive `
        -VMName $VmName `
        -ControllerType SCSI `
        -ControllerNumber 0 `
        -ControllerLocation 0 `
        -Path $systemVhdPath
    Add-VMHardDiskDrive `
        -VMName $VmName `
        -ControllerType SCSI `
        -ControllerNumber 0 `
        -ControllerLocation 1 `
        -Path $dataVhdPath
    Set-VMComPort -VMName $VmName -Number 1 -Path $pipePath
    Set-VMFirmware -VMName $VmName -EnableSecureBoot Off
    $bootDisk = Get-VMHardDiskDrive `
        -VMName $VmName `
        -ControllerType SCSI `
        -ControllerNumber 0 `
        -ControllerLocation 0
    Set-VMFirmware -VMName $VmName -FirstBootDevice $bootDisk

    $readerArguments = @(
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', $readerScript,
        '-PipeName', $pipePath,
        '-OutputPath', $serialLogPath,
        '-TimeoutSeconds', "$BootTimeoutSeconds"
    )
    $readerProcess = Start-Process `
        -FilePath powershell.exe `
        -ArgumentList $readerArguments `
        -PassThru `
        -NoNewWindow `
        -RedirectStandardError $serialErrorPath

    Start-Sleep -Milliseconds 500
    Start-VM -Name $VmName
    $deadline = [DateTime]::UtcNow.AddSeconds($BootTimeoutSeconds)
    $serialText = ''

    while ([DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Seconds 1
        $serialText = Get-TextFile $serialLogPath
        if (Assert-SerialMarkers $serialText) {
            break
        }

        $vm = Get-VM -Name $VmName
        if ($vm.State -eq 'Off') {
            throw "B1 VM stopped before all serial markers were received"
        }
    }

    if (-not (Assert-SerialMarkers $serialText)) {
        $tail = if ($serialText.Length -gt 12000) {
            $serialText.Substring($serialText.Length - 12000)
        } else {
            $serialText
        }
        throw "B1 serial acceptance timed out. Serial tail:`n$tail"
    }

    $vm = Get-VM -Name $VmName
    $firmware = Get-VMFirmware -VMName $VmName
    $drives = @(Get-VMHardDiskDrive -VMName $VmName)
    if ($vm.Generation -ne 2) {
        throw "Expected Generation 2, found Generation $($vm.Generation)"
    }
    if ($firmware.SecureBoot -ne 'Off') {
        throw "Expected VM-local Secure Boot Off, found $($firmware.SecureBoot)"
    }
    if ($drives.Count -ne 2) {
        throw "Expected two VHDX drives, found $($drives.Count)"
    }

    Stop-VM -Name $VmName -TurnOff -Force

    @(
        "timestamp_utc=$([DateTime]::UtcNow.ToString('o'))"
        "vm=$VmName"
        "generation=$($vm.Generation)"
        "secure_boot=$($firmware.SecureBoot)"
        "virtual_disks=$($drives.Count)"
        "system_vhd=$systemVhdPath"
        "data_vhd=$dataVhdPath"
        "serial_log=$serialLogPath"
        'uefi=PASS'
        'kernel=PASS'
        'early_userspace=PASS'
        'vmbus=PASS'
        'virtual_disks_recognized=PASS'
        'result=PASS'
    ) | Set-Content -LiteralPath $summaryPath -Encoding utf8

    Get-Content -LiteralPath $summaryPath
    Get-Content -LiteralPath $serialLogPath |
        Select-String -Pattern 'WSA_B1_|Linux version' |
        Select-Object -Last 40
} finally {
    if ($null -ne $readerProcess -and -not $readerProcess.HasExited) {
        Stop-Process -Id $readerProcess.Id -Force
    }

    $existingVm = Get-VM -Name $VmName -ErrorAction SilentlyContinue
    if ($null -ne $existingVm -and $existingVm.State -ne 'Off') {
        Stop-VM -Name $VmName -TurnOff -Force
    }

    if ($Cleanup) {
        Remove-ProjectVm
        foreach ($vhd in @($systemVhdPath, $dataVhdPath)) {
            if (Test-Path -LiteralPath $vhd) {
                Dismount-VHD -Path $vhd -ErrorAction SilentlyContinue
                Remove-Item -LiteralPath $vhd -Force
            }
        }
    }
}

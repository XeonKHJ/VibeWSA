# Shared Hyper-V helpers for the WSA acceptance scripts (B2, C1, ...).
# Only touches the VM and files named by the caller.

function Get-TextFileShared {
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

function Assert-Contains {
    param(
        [Parameter(Mandatory)][string]$Text,
        [Parameter(Mandatory)][string]$Needle,
        [Parameter(Mandatory)][string]$Description
    )

    if (-not $Text.Contains($Needle)) {
        throw "$Description missing expected marker '$Needle'"
    }
}

# Verifies every entry of the package's SHA256SUMS; a booted package no longer matches.
function Assert-WsaPackageHashes {
    param([Parameter(Mandatory)][string]$WorkRoot)

    foreach ($line in Get-Content -LiteralPath (Join-Path $WorkRoot 'SHA256SUMS')) {
        $parts = $line -split '  ', 2
        $path = Join-Path $WorkRoot $parts[1]
        if ((Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash -ne $parts[0]) {
            throw "Packaged artifact hash mismatch: $path (repackage before a cold-boot acceptance)"
        }
    }
}

function Assert-WsaFreeMemory {
    param([int]$MinimumMiB = 6144)

    $freeMemoryMiB = [math]::Round(
        (Get-CimInstance Win32_OperatingSystem).FreePhysicalMemory / 1KB
    )
    if ($freeMemoryMiB -lt $MinimumMiB) {
        throw (
            "The guest needs at least $MinimumMiB MiB of free Windows memory; " +
            "only $freeMemoryMiB MiB is available. Stop Cuttlefish and run wsl --shutdown."
        )
    }
}

# Creates the Gen 2 development VM used by B2 and later tasks: 4 GiB static memory,
# caller-selected vCPUs (B2/C1 use 2, C2 uses 4), system + data VHDX on SCSI,
# Default Switch, COM1 on a named pipe and
# Secure Boot off for this VM only (unsigned GRUB/kernel).
function New-WsaHyperVVm {
    param(
        [Parameter(Mandatory)][string]$VmName,
        [Parameter(Mandatory)][string]$SystemVhdPath,
        [Parameter(Mandatory)][string]$DataVhdPath,
        [Parameter(Mandatory)][string]$PipePath,
        [ValidateRange(1, 64)][int]$ProcessorCount = 2
    )

    if (-not (Get-VMSwitch -Name 'Default Switch' -ErrorAction SilentlyContinue)) {
        throw 'Hyper-V Default Switch is unavailable'
    }
    New-VM `
        -Name $VmName `
        -Generation 2 `
        -MemoryStartupBytes 4GB `
        -VHDPath $SystemVhdPath | Out-Null
    try {
        Set-VMMemory `
            -VMName $VmName `
            -DynamicMemoryEnabled $false `
            -StartupBytes 4GB
        Set-VMProcessor -VMName $VmName -Count $ProcessorCount
        Set-VM `
            -Name $VmName `
            -AutomaticStartAction Nothing `
            -AutomaticStopAction TurnOff `
            -AutomaticCheckpointsEnabled $false
        Add-VMHardDiskDrive `
            -VMName $VmName `
            -ControllerType SCSI `
            -ControllerNumber 0 `
            -ControllerLocation 1 `
            -Path $DataVhdPath
        Get-VMNetworkAdapter -VMName $VmName |
            Where-Object SwitchName -ne 'Default Switch' |
            Remove-VMNetworkAdapter
        Add-VMNetworkAdapter -VMName $VmName -SwitchName 'Default Switch' -Name 'HyperVNet'
        Set-VMComPort -VMName $VmName -Number 1 -Path $PipePath
        Set-VMFirmware -VMName $VmName -EnableSecureBoot Off
        $bootDisk = Get-VMHardDiskDrive `
            -VMName $VmName `
            -ControllerType SCSI `
            -ControllerNumber 0 `
            -ControllerLocation 0
        Set-VMFirmware -VMName $VmName -FirstBootDevice $bootDisk
    } catch {
        Remove-VM -Name $VmName -Force -ErrorAction SilentlyContinue
        throw
    }
}

function Start-WsaSerialReader {
    param(
        [Parameter(Mandatory)][string]$PipePath,
        [Parameter(Mandatory)][string]$OutputPath,
        [Parameter(Mandatory)][string]$ErrorPath,
        [Parameter(Mandatory)][int]$TimeoutSeconds
    )

    $readerScript = Join-Path $PSScriptRoot 'read-hyperv-com1.ps1'
    $readerArguments = @(
        '-NoProfile',
        '-ExecutionPolicy', 'Bypass',
        '-File', $readerScript,
        '-PipeName', $PipePath,
        '-OutputPath', $OutputPath,
        '-TimeoutSeconds', "$TimeoutSeconds"
    )
    $process = Start-Process `
        -FilePath powershell.exe `
        -ArgumentList $readerArguments `
        -PassThru `
        -NoNewWindow `
        -RedirectStandardError $ErrorPath
    Start-Sleep -Milliseconds 500
    return $process
}

# Waits for the init marker that the Hyper-V product prints when boot completes.
function Wait-WsaAndroidBoot {
    param(
        [Parameter(Mandatory)][string]$VmName,
        [Parameter(Mandatory)][string]$SerialLogPath,
        [Parameter(Mandatory)][int]$TimeoutSeconds
    )

    $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
    $serialText = ''
    while ([DateTime]::UtcNow -lt $deadline) {
        Start-Sleep -Seconds 1
        $serialText = Get-TextFileShared $SerialLogPath
        if ($serialText.Contains('WSA_HYPERV_ANDROID_BOOT_COMPLETED')) {
            break
        }
        if ($serialText.Contains('Kernel panic - not syncing')) {
            throw 'Guest kernel panicked before Android boot completed'
        }
        if ((Get-VM -Name $VmName).State -eq 'Off') {
            throw 'VM stopped before Android boot completed'
        }
    }
    Assert-Contains $serialText 'WSA_B2_PHASE=UEFI_GRUB_OK' 'UEFI'
    Assert-Contains $serialText 'Linux version 6.18.32-android17' 'kernel'
    Assert-Contains $serialText 'WSA_HYPERV_ANDROID_BOOT_COMPLETED' 'Android boot'
    return $serialText
}

Export-ModuleMember -Function Get-TextFileShared, Assert-Contains, Assert-WsaPackageHashes,
    Assert-WsaFreeMemory, New-WsaHyperVVm, Start-WsaSerialReader, Wait-WsaAndroidBoot

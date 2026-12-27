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

function Replace-WsaHyperVSystemPartitions {
    param(
        [Parameter(Mandatory)][string]$TargetVhdPath,
        [Parameter(Mandatory)][string]$ReplacementVhdPath,
        [int[]]$PreservedPartitionNumbers = @(10, 11, 12)
    )

    $targetPath = [IO.Path]::GetFullPath($TargetVhdPath)
    $replacementPath = [IO.Path]::GetFullPath($ReplacementVhdPath)
    if ($targetPath -eq $replacementPath) {
        throw 'Replacement VHDX must be different from the target VHDX'
    }
    foreach ($path in @($targetPath, $replacementPath)) {
        $image = Get-DiskImage -ImagePath $path -ErrorAction SilentlyContinue
        if ($null -ne $image -and $image.Attached) {
            throw "VHDX is already attached: $path"
        }
    }

    $replacementMounted = $false
    $targetMounted = $false
    $targetDiskNumber = $null
    $targetTakenOffline = $false
    try {
        Mount-VHD -Path $replacementPath -ReadOnly -NoDriveLetter
        $replacementMounted = $true
        Mount-VHD -Path $targetPath -NoDriveLetter
        $targetMounted = $true

        $replacementDisk = Get-DiskImage -ImagePath $replacementPath | Get-Disk
        $targetDisk = Get-DiskImage -ImagePath $targetPath | Get-Disk
        $targetDiskNumber = $targetDisk.Number
        $replacementPartitions = @(
            Get-Partition -DiskNumber $replacementDisk.Number |
                Sort-Object PartitionNumber
        )
        $targetPartitions = @(
            Get-Partition -DiskNumber $targetDisk.Number |
                Sort-Object PartitionNumber
        )
        if ($replacementPartitions.Count -ne $targetPartitions.Count -or
            $replacementPartitions.Count -eq 0) {
            throw 'Replacement and target VHDX partition counts differ'
        }
        for ($index = 0; $index -lt $replacementPartitions.Count; $index++) {
            $replacementPartition = $replacementPartitions[$index]
            $targetPartition = $targetPartitions[$index]
            if ($replacementPartition.PartitionNumber -ne $targetPartition.PartitionNumber -or
                $replacementPartition.Offset -ne $targetPartition.Offset -or
                $replacementPartition.Size -ne $targetPartition.Size) {
                throw "VHDX partition layout differs at index $index"
            }
        }
        foreach ($partitionNumber in $PreservedPartitionNumbers) {
            if (-not ($targetPartitions.PartitionNumber -contains $partitionNumber)) {
                throw "Preserved partition $partitionNumber is missing"
            }
        }

        $updatePartitions = @(
            $replacementPartitions |
                Where-Object {
                    $PreservedPartitionNumbers -notcontains $_.PartitionNumber
                }
        )
        Set-Disk -Number $targetDiskNumber -IsOffline $true
        $targetTakenOffline = $true
        $replacementStream = [IO.File]::Open(
            "\\.\PhysicalDrive$($replacementDisk.Number)",
            [IO.FileMode]::Open,
            [IO.FileAccess]::Read,
            [IO.FileShare]::ReadWrite
        )
        try {
            $targetStream = [IO.File]::Open(
                "\\.\PhysicalDrive$($targetDisk.Number)",
                [IO.FileMode]::Open,
                [IO.FileAccess]::ReadWrite,
                [IO.FileShare]::ReadWrite
            )
            try {
                $buffer = [byte[]]::new(8MB)
                foreach ($partition in $updatePartitions) {
                    $remaining = [long]$partition.Size
                    $replacementStream.Position = [long]$partition.Offset
                    $targetStream.Position = [long]$partition.Offset
                    while ($remaining -gt 0) {
                        $readLength = [math]::Min($buffer.Length, $remaining)
                        $read = $replacementStream.Read($buffer, 0, $readLength)
                        if ($read -le 0) {
                            throw "Replacement partition $($partition.PartitionNumber) ended early"
                        }
                        $targetStream.Write($buffer, 0, $read)
                        $remaining -= $read
                    }
                }
                $targetStream.Flush($true)
            } finally {
                $targetStream.Dispose()
            }
        } finally {
            $replacementStream.Dispose()
        }
        $updated = ($updatePartitions.PartitionNumber -join ',')
        $preserved = ($PreservedPartitionNumbers -join ',')
        Write-Host "Updated VHDX partitions $updated; preserved $preserved"
    } finally {
        if ($targetMounted) {
            if ($targetTakenOffline) {
                Set-Disk -Number $targetDiskNumber -IsOffline $false -ErrorAction SilentlyContinue
            }
            Dismount-VHD -Path $targetPath -ErrorAction Stop
        }
        if ($replacementMounted) {
            Dismount-VHD -Path $replacementPath -ErrorAction Stop
        }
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

function Get-WsaD1Marker {
    param([Parameter(Mandatory)][string]$Path)

    Add-Type -AssemblyName System.Drawing
    $bitmap = [Drawing.Bitmap]::FromFile($Path)
    try {
        $amber = 0
        $green = 0
        $blue = 0
        $purple = 0
        $maxY = [Math]::Min([int]($bitmap.Height / 3), 420)
        for ($y = 0; $y -lt $maxY; $y += 2) {
            for ($x = 16; $x -lt $bitmap.Width - 16; $x += 3) {
                $pixel = $bitmap.GetPixel($x, $y)
                $r = [int]$pixel.R
                $g = [int]$pixel.G
                $b = [int]$pixel.B
                if ($r -gt 130 -and $g -gt 70 -and $r -gt ($g * 1.25) -and $b -lt 110) {
                    $amber++
                }
                if ($g -gt 100 -and $g -gt ($r * 1.35) -and $g -gt ($b * 1.25)) {
                    $green++
                }
                if ($b -gt 120 -and $b -gt ($g * 1.35) -and $b -gt ($r * 1.4)) {
                    $blue++
                }
                if ($r -gt 60 -and $b -gt 90 -and $b -gt ($g * 1.4) -and
                    $r -gt ($g * 1.4)) {
                    $purple++
                }
            }
        }
        if ($amber -gt 500 -and
            $amber -gt ($green * 1.5) -and
            $amber -gt ($blue * 1.5) -and
            $amber -gt ($purple * 1.5)) {
            return 'AMBER'
        }
        if ($green -gt 500 -and
            $green -gt ($amber * 1.5) -and
            $green -gt ($blue * 1.5) -and
            $green -gt ($purple * 1.5)) {
            return 'GREEN'
        }
        if ($blue -gt 1000 -and
            $blue -gt ($amber * 1.5) -and
            $blue -gt ($green * 1.5) -and
            $blue -gt ($purple * 1.5)) {
            return 'BLUE'
        }
        if ($purple -gt 250 -and
            $purple -gt ($amber * 1.5) -and
            $purple -gt ($green * 1.5) -and
            $purple -gt ($blue * 1.5)) {
            return 'PURPLE'
        }
        throw "No D1 marker found in $Path " +
            "(amber=$amber green=$green blue=$blue purple=$purple)"
    } finally {
        $bitmap.Dispose()
    }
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
    Assert-WsaFreeMemory, Replace-WsaHyperVSystemPartitions, New-WsaHyperVVm,
    Start-WsaSerialReader, Get-WsaD1Marker,
    Wait-WsaAndroidBoot

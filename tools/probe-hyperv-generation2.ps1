[CmdletBinding()]
param(
    [string]$VmName = 'WsaHyperVEnvironmentProbe',
    [string]$WorkRoot = "$env:ProgramData\WsaEnvironmentProbe",
    [switch]$Keep
)

$ErrorActionPreference = 'Stop'
$resolvedWorkRoot = [IO.Path]::GetFullPath($WorkRoot)
$vhdPath = Join-Path $resolvedWorkRoot 'environment-probe.vhdx'

if (-not (Get-Command New-VM -ErrorAction SilentlyContinue)) {
    throw 'The Hyper-V PowerShell module is unavailable'
}

if (Get-VM -Name $VmName -ErrorAction SilentlyContinue) {
    throw "VM '$VmName' already exists; refusing to replace it"
}

if (Test-Path -LiteralPath $vhdPath) {
    throw "VHDX '$vhdPath' already exists; refusing to replace it"
}

New-Item -ItemType Directory -Path $resolvedWorkRoot -Force | Out-Null

try {
    New-VM `
        -Name $VmName `
        -Generation 2 `
        -MemoryStartupBytes 512MB `
        -NewVHDPath $vhdPath `
        -NewVHDSizeBytes 1GB | Out-Null

    Start-VM -Name $VmName
    $vm = Get-VM -Name $VmName

    if ($vm.Generation -ne 2) {
        throw "Expected Generation 2, found Generation $($vm.Generation)"
    }

    if ($vm.State -ne 'Running') {
        throw "Expected VM state Running, found $($vm.State)"
    }

    $vm | Select-Object Name, Generation, State, MemoryStartup
    Write-Host 'A1 Hyper-V Gen 2 probe passed.'
} finally {
    if (-not $Keep) {
        $existing = Get-VM -Name $VmName -ErrorAction SilentlyContinue
        if ($null -ne $existing) {
            if ($existing.State -ne 'Off') {
                Stop-VM -Name $VmName -TurnOff -Force
            }
            Remove-VM -Name $VmName -Force
        }

        if (Test-Path -LiteralPath $vhdPath) {
            Remove-Item -LiteralPath $vhdPath -Force
        }

        if ((Test-Path -LiteralPath $resolvedWorkRoot) -and
            -not (Get-ChildItem -LiteralPath $resolvedWorkRoot -Force)) {
            Remove-Item -LiteralPath $resolvedWorkRoot -Force
        }
    }
}

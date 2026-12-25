[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$failures = 0

function Test-Requirement {
    param(
        [Parameter(Mandatory)]
        [scriptblock]$Condition,

        [Parameter(Mandatory)]
        [string]$Name
    )

    try {
        if (& $Condition) {
            Write-Host "PASS  $Name"
            return
        }
    } catch {
        Write-Host "FAIL  $Name ($($_.Exception.Message))" -ForegroundColor Red
        $script:failures++
        return
    }

    Write-Host "FAIL  $Name" -ForegroundColor Red
    $script:failures++
}

Test-Requirement { [Environment]::Is64BitOperatingSystem } 'Windows x64'
Test-Requirement {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = [Security.Principal.WindowsPrincipal]::new($identity)
    $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
} 'elevated Hyper-V administration session'
Test-Requirement { (Get-Service -Name vmms).Status -eq 'Running' } 'Hyper-V management service is running'
Test-Requirement { $null -ne (Get-Command New-VM -ErrorAction SilentlyContinue) } 'Hyper-V PowerShell module is available'
Test-Requirement {
    $hostInfo = Get-VMHost
    $null -ne $hostInfo.VirtualMachinePath
} 'Hyper-V host is queryable'

$os = Get-CimInstance Win32_OperatingSystem
$cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
$ramGiB = [math]::Round($os.TotalVisibleMemorySize / 1MB, 1)
$freeOnWindowsDrive = [math]::Round(
    (Get-PSDrive -Name $env:SystemDrive.TrimEnd(':')).Free / 1GB, 1
)

Write-Host ""
Write-Host ("Windows: {0} {1}" -f $os.Caption, $os.Version)
Write-Host ("Processor: {0}" -f $cpu.Name)
Write-Host ("RAM: {0:N1} GiB; system drive free: {1:N1} GiB" -f $ramGiB, $freeOnWindowsDrive)

if ($failures -ne 0) {
    throw "$failures prerequisite check(s) failed"
}

Write-Host ""
Write-Host 'A1 Windows prerequisites passed.'

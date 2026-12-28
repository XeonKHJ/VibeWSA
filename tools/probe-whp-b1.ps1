<#
.SYNOPSIS
Run WHP B1 direct-boot early-userspace and dual VirtIO disk acceptance probe under Medium Integrity.
#>
[CmdletBinding()]
param(
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ArtifactsDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\b1-artifacts"),
    [string]$LogDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\logs\b1"),
    [int]$TimeoutSeconds = 45,
    [switch]$AlreadyMedium
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$RunAsMedium = Join-Path $RepoRoot "tools\whp\run-as-medium.py"

if (-not $AlreadyMedium) {
    $checkOut = & python $RunAsMedium --check 2>&1
    if ($LASTEXITCODE -ne 0) {
        Write-Host "Re-launching probe-whp-b1.ps1 under Medium Integrity (non-admin) token ($checkOut)..."
        $psArgs = @(
            "powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
            "-File", $MyInvocation.MyCommand.Path,
            "-RuntimeDir", $RuntimeDir,
            "-ArtifactsDir", $ArtifactsDir,
            "-LogDir", $LogDir,
            "-TimeoutSeconds", "$TimeoutSeconds",
            "-AlreadyMedium"
        )
        & python $RunAsMedium @psArgs
        exit $LASTEXITCODE
    }
}

$integrityLine = (& python $RunAsMedium --check) -join " "
if ($LASTEXITCODE -ne 0) {
    throw "B1 probe MUST run at Medium Integrity, got: $integrityLine"
}
$whoamiGroups = (& whoami /groups) -join "`n"
$hasMedium = $whoamiGroups -match "S-1-16-8192"
$adminDeny = ($whoamiGroups -notmatch "S-1-5-32-544") -or ($whoamiGroups -match "S-1-5-32-544.*deny only")
if (-not $hasMedium -or -not $adminDeny) {
    throw "Token is not non-admin Medium Integrity!`n$whoamiGroups"
}

$crosvm = Join-Path $RuntimeDir "crosvm.exe"
$kernel = Join-Path $ArtifactsDir "kernel"
$initrd = Join-Path $ArtifactsDir "initramfs.gz"
foreach ($f in @($crosvm, $kernel, $initrd)) {
    if (-not (Test-Path $f)) { throw "Missing required B1 input: $f" }
}

New-Item -ItemType Directory -Force -Path $LogDir | Out-Null
$serialLog = Join-Path $LogDir "b1-serial.log"
$hvcLog = Join-Path $LogDir "b1-hvc0.log"
$stdoutLog = Join-Path $LogDir "b1-crosvm-stdout.log"
$stderrLog = Join-Path $LogDir "b1-crosvm-stderr.log"
$summaryPath = Join-Path $LogDir "b1-summary.txt"
$sysDisk = Join-Path $LogDir "b1-system.img"
$dataDisk = Join-Path $LogDir "b1-userdata.img"

foreach ($p in @($serialLog, $hvcLog, $stdoutLog, $stderrLog, $sysDisk, $dataDisk)) {
    if (Test-Path $p) { Remove-Item -Force $p }
}

function New-SparseRawDisk([string]$Path, [int64]$SizeBytes) {
    $fs = [System.IO.File]::Create($Path)
    try { $fs.SetLength($SizeBytes) } finally { $fs.Dispose() }
}

try {
    New-SparseRawDisk $sysDisk (16MB)
    New-SparseRawDisk $dataDisk (16MB)

    $vmArgs = @(
        "run-mp",
        "--hypervisor", "whpx",
        "--cpus", "2",
        "--mem", "1024",
        "--initrd", $initrd,
        "--params", "8250.nr_uarts=1",
        "--params", "printk.devkmsg=on",
        "--params", "console=hvc0",
        "--params", "earlycon=uart8250,io,0x3f8,115200",
        "--params", "rdinit=/init",
        "--params", "panic=-1",
        "--serial", "hardware=serial,num=1,type=file,path=$serialLog,earlycon=true",
        "--serial", "hardware=virtio-console,num=1,type=file,path=$hvcLog,console=true",
        "--block", "path=$sysDisk",
        "--block", "path=$dataDisk",
        "--logs-directory", $LogDir,
        $kernel
    )

    Write-Host "Starting WHP B1 probe under Medium Integrity ($integrityLine)..."
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $crosvm
    $psi.Arguments = ($vmArgs | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }) -join ' '
    $psi.WorkingDirectory = $RuntimeDir
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $proc = [System.Diagnostics.Process]::Start($psi)
    $stdoutTask = $proc.StandardOutput.ReadToEndAsync()
    $stderrTask = $proc.StandardError.ReadToEndAsync()
    $exited = $proc.WaitForExit($TimeoutSeconds * 1000)
    $sw.Stop()
    if (-not $exited) {
        try { $proc.Kill() } catch {}
        throw "WHP B1 probe timed out after ${TimeoutSeconds}s (see $serialLog)"
    }
    $exitCode = $proc.ExitCode
    [System.IO.File]::WriteAllText($stdoutLog, $stdoutTask.Result)
    [System.IO.File]::WriteAllText($stderrLog, $stderrTask.Result)
    $serialText = if (Test-Path $serialLog) { [System.IO.File]::ReadAllText($serialLog) } else { "" }
    $hvcText = if (Test-Path $hvcLog) { [System.IO.File]::ReadAllText($hvcLog) } else { "" }

    $kernelStarted = ($serialText -match "Linux version ") -and ($serialText -match "Run /init as init process")
    $userspaceOk = $hvcText -match "WSA_B1_PHASE=EARLY_USERSPACE pid=1"
    $virtioOk = $hvcText -match "WSA_B1_VIRTIO=PASS"
    $consoleOk = $hvcText -match "WSA_B1_CONSOLE=PASS device=/dev/hvc0"
    $disksOk = $hvcText -match "WSA_B1_DISKS=PASS system=vda data=vdb"
    $resultOk = $hvcText -match "WSA_B1_RESULT=PASS"
    $allPass = $kernelStarted -and $userspaceOk -and $virtioOk -and $consoleOk -and $disksOk -and $resultOk -and ($exitCode -eq 0)

    $summary = @"
timestamp_utc=$([DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ"))
integrity=$integrityLine
admin_deny_only=$adminDeny
crosvm_exit_code=$exitCode
elapsed_sec=$([math]::Round($sw.Elapsed.TotalSeconds, 2))
kernel_started=$kernelStarted
early_userspace=$userspaceOk
virtio_bus=$virtioOk
virtio_console_hvc0=$consoleOk
dual_virtio_disks_vda_vdb=$disksOk
guest_result_pass=$resultOk
result=$(if ($allPass) { "PASS" } else { "FAIL" })
serial_log=$serialLog
hvc0_log=$hvcLog
"@
    [System.IO.File]::WriteAllText($summaryPath, $summary, (New-Object System.Text.UTF8Encoding($false)))
    Write-Host $summary

    if (-not $allPass) {
        Write-Host "--- serial tail ---"
        Write-Host ($serialText.Substring([Math]::Max(0, $serialText.Length - 2000)))
        throw "WHP B1 acceptance probe FAILED (see $summaryPath)"
    }
    Write-Host "PASS  WHP B1 acceptance probe succeeded!"
} finally {
    foreach ($tmp in @($sysDisk, $dataDisk)) {
        if (Test-Path $tmp) { Remove-Item -Force $tmp -ErrorAction SilentlyContinue }
    }
}

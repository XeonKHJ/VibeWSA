<#
.SYNOPSIS
Installs or upgrades a signed WSA WHP MSIX package under normal user (Medium Integrity) permissions,
gracefully stopping any active wsa-daemon before upgrade while preserving %LOCALAPPDATA%\Packages\<PFN>\LocalState.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$MsixPath,
    [string]$PackageName = "Org.Wsa.Whp.Subsystem"
)

$ErrorActionPreference = "Stop"
if ($PSVersionTable.PSEdition -eq "Desktop") {
    $winPsMod = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\Modules"
    $filtered = ($env:PSModulePath -split ';') | Where-Object { $_ -and ($_ -notmatch 'Microsoft\.PowerShell_|\\PowerShell\\Modules') }
    $env:PSModulePath = (($winPsMod) + $filtered | Select-Object -Unique) -join ';'
}
$FullMsix = [System.IO.Path]::GetFullPath($MsixPath)
if (-not (Test-Path -LiteralPath $FullMsix)) {
    throw "MSIX file not found: $FullMsix"
}

$sig = Get-AuthenticodeSignature -LiteralPath $FullMsix
if ($sig.Status -ne [System.Management.Automation.SignatureStatus]::Valid) {
    throw "MSIX signature is not trusted on this machine (status=$($sig.Status)). Trust the public .cer in Cert:\LocalMachine\TrustedPeople first via tools\msix\new-wsa-dev-cert.ps1 -TrustLocalMachine."
}

# Gracefully stop any running default-pipe wsa-daemon so open handles inside WindowsApps release cleanly
if (Get-Process -Name "wsa-daemon","crosvm","wsa-window-host","wsa-media-bridge" -ErrorAction SilentlyContinue) {
    if (Get-Process -Name "wsa-daemon" -ErrorAction SilentlyContinue) {
        $aliasCtl = Join-Path $env:LOCALAPPDATA "Microsoft\WindowsApps\wsa-ctl.exe"
        $repoCtl = Join-Path ([System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\.."))) "host\ctl\bin\Release\x64\wsa-ctl.exe"
        foreach ($ctl in @($aliasCtl, $repoCtl)) {
            if (Test-Path -LiteralPath $ctl) {
                try {
                    & $ctl shutdown 2>$null | Out-Null
                    $global:LASTEXITCODE = 0
                    break
                } catch {
                }
            }
        }
    }
    $waitDeadline = [DateTime]::UtcNow.AddSeconds(45)
    while ([DateTime]::UtcNow -lt $waitDeadline) {
        $alive = @(Get-Process -Name "wsa-daemon","crosvm","wsa-window-host","wsa-media-bridge" -ErrorAction SilentlyContinue)
        if ($alive.Count -eq 0) { break }
        Start-Sleep -Milliseconds 300
    }
}

$prevPkg = Get-AppxPackage -Name $PackageName -ErrorAction SilentlyContinue | Select-Object -First 1
$prevVer = if ($prevPkg) { $prevPkg.Version } else { "" }

Add-AppxPackage -Path $FullMsix -ForceApplicationShutdown

$installed = Get-AppxPackage -Name $PackageName -ErrorAction Stop | Select-Object -First 1
if (-not $installed) {
    throw "Package $PackageName not found after Add-AppxPackage!"
}

$localState = Join-Path $env:LOCALAPPDATA ("Packages\" + $installed.PackageFamilyName + "\LocalState")
$userdataDisk = Join-Path $localState "disks\userdata.img"

$outObj = [ordered]@{
    ok = $true
    upgraded = [bool]($prevVer -ne "")
    previousVersion = $prevVer
    version = $installed.Version
    packageFullName = $installed.PackageFullName
    packageFamilyName = $installed.PackageFamilyName
    installLocation = $installed.InstallLocation
    localStateDir = $localState
    userdataPreservedOnDisk = (Test-Path -LiteralPath $userdataDisk)
}
$outObj | ConvertTo-Json -Compress

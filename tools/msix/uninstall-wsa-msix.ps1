<#
.SYNOPSIS
Gracefully shuts down WSA WHP, uninstalls the sideloaded MSIX package under normal user permissions,
and removes synced Start Menu shortcuts under %APPDATA%\Microsoft\Windows\Start Menu\Programs\WSA.
#>
[CmdletBinding()]
param(
    [string]$PackageName = "Org.Wsa.Whp.Subsystem",
    [switch]$KeepStartMenuShortcuts
)

$ErrorActionPreference = "Stop"
if ($PSVersionTable.PSEdition -eq "Desktop") {
    $winPsMod = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\Modules"
    $filtered = ($env:PSModulePath -split ';') | Where-Object { $_ -and ($_ -notmatch 'Microsoft\.PowerShell_|\\PowerShell\\Modules') }
    $env:PSModulePath = (($winPsMod) + $filtered | Select-Object -Unique) -join ';'
}

# 1. Gracefully shut down wsa-daemon if running and wait for processes & disk handles to exit cleanly
if (Get-Process -Name "wsa-daemon","crosvm","wsa-window-host" -ErrorAction SilentlyContinue) {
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
        $alive = @(Get-Process -Name "wsa-daemon","crosvm","wsa-window-host" -ErrorAction SilentlyContinue)
        if ($alive.Count -eq 0) { break }
        Start-Sleep -Milliseconds 300
    }
}

$pkgs = @(Get-AppxPackage -Name $PackageName -ErrorAction SilentlyContinue)
$removedFullNames = @()
$familyName = ""
foreach ($p in $pkgs) {
    $familyName = $p.PackageFamilyName
    $removedFullNames += $p.PackageFullName
    Remove-AppxPackage -Package $p.PackageFullName
}

$removedShortcutsDir = $false
if (-not $KeepStartMenuShortcuts) {
    $smDir = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs\WSA"
    if (Test-Path -LiteralPath $smDir) {
        Remove-Item -LiteralPath $smDir -Recurse -Force -ErrorAction SilentlyContinue
        $removedShortcutsDir = (-not (Test-Path -LiteralPath $smDir))
    } else {
        $removedShortcutsDir = $true
    }
}

$remaining = @(Get-AppxPackage -Name $PackageName -ErrorAction SilentlyContinue)
$localStateExists = $false
if ($familyName) {
    $localState = Join-Path $env:LOCALAPPDATA ("Packages\" + $familyName + "\LocalState")
    $localStateExists = (Test-Path -LiteralPath $localState)
}

$outObj = [ordered]@{
    ok = ($remaining.Count -eq 0)
    removedPackages = $removedFullNames
    remainingCount = $remaining.Count
    localStateCleaned = (-not $localStateExists)
    startMenuShortcutsCleaned = $removedShortcutsDir
}
$outObj | ConvertTo-Json -Compress

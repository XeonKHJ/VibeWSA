<#
.SYNOPSIS
Generates (or reuses) a local self-signed MSIX code-signing certificate outside the Git repository
(%LOCALAPPDATA%\WsaWhp\certs) and optionally trusts its public .cer in Cert:\LocalMachine\TrustedPeople.
#>
[CmdletBinding()]
param(
    [string]$CertDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\certs"),
    [string]$Subject = "CN=WSA Local Dev",
    [string]$CertName = "wsa-msix-dev",
    [switch]$TrustLocalMachine,
    [switch]$ForceRegenerate
)

$ErrorActionPreference = "Stop"
if ($PSVersionTable.PSEdition -eq "Desktop") {
    $winPsMod = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\Modules"
    $filtered = ($env:PSModulePath -split ';') | Where-Object { $_ -and ($_ -notmatch 'Microsoft\.PowerShell_|\\PowerShell\\Modules') }
    $env:PSModulePath = (($winPsMod) + $filtered | Select-Object -Unique) -join ';'
}
$RepoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\.."))
$FullCertDir = [System.IO.Path]::GetFullPath($CertDir)

if ($FullCertDir.StartsWith($RepoRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to store signing certificate or private key inside Git repository: $FullCertDir"
}

New-Item -ItemType Directory -Force -Path $FullCertDir | Out-Null
$PfxPath = Join-Path $FullCertDir "$CertName.pfx"
$CerPath = Join-Path $FullCertDir "$CertName.cer"
$ThumbFile = Join-Path $FullCertDir "$CertName.thumbprint.txt"

# Note: Local dev PFX uses a well-known local dev passphrase ONLY on local machine AppData;
# private keys are strictly excluded from Git.
$DevPfxPasswordPlain = "WsaLocalMsixDev!"
$SecurePwd = ConvertTo-SecureString -String $DevPfxPasswordPlain -Force -AsPlainText

$needCreate = $ForceRegenerate -or (-not (Test-Path $PfxPath)) -or (-not (Test-Path $CerPath))
$thumbprint = ""

if (-not $needCreate) {
    try {
        $existingCer = New-Object System.Security.Cryptography.X509Certificates.X509Certificate2($CerPath)
        if ($existingCer.Subject -eq $Subject -and $existingCer.NotAfter -gt (Get-Date).AddDays(7)) {
            $thumbprint = $existingCer.Thumbprint
        } else {
            $needCreate = $true
        }
    } catch {
        $needCreate = $true
    }
}

if ($needCreate) {
    $cert = New-SelfSignedCertificate `
        -Type Custom `
        -Subject $Subject `
        -KeyUsage DigitalSignature `
        -FriendlyName "WSA WHP Local MSIX Sideload Certificate" `
        -CertStoreLocation "Cert:\CurrentUser\My" `
        -TextExtension @("2.5.29.37={text}1.3.6.1.5.5.7.3.3", "2.5.29.19={text}") `
        -NotAfter (Get-Date).AddYears(3)

    $thumbprint = $cert.Thumbprint
    Export-PfxCertificate -Cert "Cert:\CurrentUser\My\$thumbprint" -FilePath $PfxPath -Password $SecurePwd | Out-Null
    Export-Certificate -Cert "Cert:\CurrentUser\My\$thumbprint" -FilePath $CerPath -Type CERT | Out-Null
    Set-Content -Path $ThumbFile -Value $thumbprint -NoNewline -Encoding ASCII
}

$trustedInMachine = $false
if (Test-Path "Cert:\LocalMachine\TrustedPeople\$thumbprint") {
    $trustedInMachine = $true
} elseif ($TrustLocalMachine) {
    Import-Certificate -FilePath $CerPath -CertStoreLocation "Cert:\LocalMachine\TrustedPeople" | Out-Null
    $trustedInMachine = (Test-Path "Cert:\LocalMachine\TrustedPeople\$thumbprint")
}

$result = [ordered]@{
    ok = $true
    subject = $Subject
    thumbprint = $thumbprint
    pfxPath = $PfxPath
    cerPath = $CerPath
    trustedInLocalMachineTrustedPeople = $trustedInMachine
}
$result | ConvertTo-Json -Compress

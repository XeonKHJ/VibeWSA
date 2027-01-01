<#
.SYNOPSIS
Reproducibly verifies and compiles MIT-licensed r8brain-free-src (version-6.5, commit 3c930bf6825c)
into a Release (/O2 /MT) x64 r8Brain.dll + r8Brain.lib with ZERO Debug CRT dependencies.
#>
[CmdletBinding()]
param(
    [string]$SourceDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\tools\r8brain-free-src-6.5"),
    [string]$OutputDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\build\r8brain"),
    [string]$VsDevCmd = ""
)

$ErrorActionPreference = "Stop"

$PinnedCommit = "3c930bf6825c0cfea4a813210c83b1a650c820b5"
$PinnedFiles = [ordered]@{
    "LICENSE"                 = "47d63efab697a1b90e643ba6dfb53ab51529fb4a9aea6fa053c59409b043972e"
    "r8bbase.cpp"             = "4a488d6ee0f2cf2e6cd46c3b0da991db378fba7e1b51887fd100985be5c98dbf"
    "r8bbase.h"               = "01973c00db4b85ee86736d37560bb8f7e838711092ee1c6d0ab8f06c95fa39cb"
    "r8bconf.h"               = "669874c959d48b2aa6a04d85f723cb0371fed39bef8db4d415917ca9be700a95"
    "r8butil.h"               = "3fa73b9ef4818b4200a6479ec25df5d3e24e9c7b50e7da4650b8a38e7f25c524"
    "fft4g.h"                 = "8cb196933905d45fe232bc7167c79718399395b33e7a805cdc2ee0e63c19f3c3"
    "CDSPBlockConvolver.h"    = "0c1441bdfb4db3996f2dc3651dbc52cb7d3eb134105f917b1571886d9134306f"
    "CDSPFIRFilter.h"         = "33faf59037f98df086af366a0035919246dfa13fcdb66d494cce99428534bfdc"
    "CDSPFracInterpolator.h"  = "063e3d641548cf9a0074b59e8b731e4f10b7d3cfdcf6d3701c45c2e9c62063a5"
    "CDSPHBDownsampler.h"     = "1e0a94a936b7a988aa6e797f1ea05e9ac8825f2d19a0ab8cc0d9eeb4f8c23d99"
    "CDSPHBDownsampler.inc"   = "c9983c315b5ad45c448f941e4c6d39c498a935e12234e3388c22cd1db501798d"
    "CDSPHBUpsampler.h"       = "ef6fc3b376ee7d7781c2b61ea2970256a9253cf11bc9179ab06d55a8c6597553"
    "CDSPHBUpsampler.inc"     = "c0bf41fe273a58ee9826cbd6a278a3a5717d332efdcbf437c6713fa176513dcd"
    "CDSPProcessor.h"         = "1ebaaa7c9e31128a1035095f31ef7ebf651bad9b18b209fd4ee14edd064199a2"
    "CDSPRealFFT.h"           = "b1d875a07fb36a2156abb0a5781f166df624a2e745a6992f1dc6b61f0be79a1d"
    "CDSPResampler.h"         = "6bb3869804285a93bd11c51f5cd256e8f17b0f572b14b803c522d43d62b57bca"
    "CDSPSincFilterGen.h"     = "c1b508e4b1a299d05b7913ff6b9bb7b2e460a06aae4d52628b26a636ffe399b1"
    "DLL/r8bsrc.h"            = "535611c49e53acf7f483ed3b97cbb2fc9101b98f78b5d7a9fb834bd8e1e66c61"
    "DLL/r8bsrc.cpp"          = "22bfc90dd6e84dbfbbd88f046b5870325cb31d8adf49488e71a92994cb5da964"
}

function Get-Sha256Hex([string]$Path) {
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return ([BitConverter]::ToString($sha.ComputeHash($bytes)).Replace("-", "").ToLowerInvariant())
    } finally {
        $sha.Dispose()
    }
}

function Find-VsDevCmd([string]$Hint) {
    if ($Hint -and (Test-Path $Hint)) { return (Resolve-Path $Hint).Path }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $inst = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($inst) {
            $vcvars = Join-Path $inst "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $vcvars) { return $vcvars }
        }
    }
    foreach ($candidate in @(
        "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
        "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
    )) {
        if (Test-Path $candidate) { return $candidate }
    }
    throw "Could not find Visual Studio vcvars64.bat."
}

$SourceDir = [System.IO.Path]::GetFullPath($SourceDir)
$OutputDir = [System.IO.Path]::GetFullPath($OutputDir)
New-Item -ItemType Directory -Force -Path $SourceDir | Out-Null
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

# 1. Verify (and if missing, download via ambient proxy / system network) all 19 pinned r8brain source files.
$webClient = New-Object System.Net.WebClient
$proxyUrl = if ($env:HTTPS_PROXY) { $env:HTTPS_PROXY } elseif ($env:HTTP_PROXY) { $env:HTTP_PROXY } else { $null }
if ($proxyUrl) {
    $webClient.Proxy = New-Object System.Net.WebProxy($proxyUrl)
}
try {
    foreach ($rel in $PinnedFiles.Keys) {
        $expectedSha = $PinnedFiles[$rel]
        $localPath = Join-Path $SourceDir ($rel -replace '/', '\')
        $localParent = Split-Path -Parent $localPath
        if (-not (Test-Path $localParent)) {
            New-Item -ItemType Directory -Force -Path $localParent | Out-Null
        }
        $needsDownload = $true
        if (Test-Path $localPath) {
            $curSha = Get-Sha256Hex $localPath
            if ($curSha -eq $expectedSha) {
                $needsDownload = $false
            }
        }
        if ($needsDownload) {
            $url = "https://raw.githubusercontent.com/avaneev/r8brain-free-src/$PinnedCommit/$rel"
            Write-Host "FETCH r8brain-free-src/$rel"
            $webClient.DownloadFile($url, $localPath)
            $actualSha = Get-Sha256Hex $localPath
            if ($actualSha -ne $expectedSha) {
                Remove-Item -LiteralPath $localPath -Force -ErrorAction SilentlyContinue
                throw "SHA-256 mismatch for r8brain-free-src/$rel : expected=$expectedSha actual=$actualSha"
            }
        }
    }
} finally {
    $webClient.Dispose()
}
Write-Host "OK    r8brain-free-src version-6.5 verified (19/19 files, commit $PinnedCommit)"

# 2. Build Release (/O2 /MT) x64 r8Brain.dll + r8Brain.lib using MSVC cl.exe (ZERO Debug CRT imports).
$vcvars = Find-VsDevCmd $VsDevCmd
$dllOut = Join-Path $OutputDir "r8Brain.dll"
$libOut = Join-Path $OutputDir "r8Brain.lib"
$cmdPath = Join-Path $OutputDir "run-build-r8brain.cmd"

$buildScript = @"
@echo off
call "$vcvars"
if errorlevel 1 exit /b %errorlevel%
cd /d "$OutputDir"
cl.exe /nologo /O2 /Ob2 /Oi /Ot /GL /MT /EHsc /LD /DR8BSRC_DECL=__declspec(dllexport) /I"$SourceDir" "$SourceDir\r8bbase.cpp" "$SourceDir\DLL\r8bsrc.cpp" /Fe:"$dllOut" /link /LTCG /OPT:REF /OPT:ICF /IMPLIB:"$libOut"
if errorlevel 1 exit /b %errorlevel%
dumpbin.exe /nologo /exports "$dllOut" > "$OutputDir\exports.txt"
if errorlevel 1 exit /b %errorlevel%
dumpbin.exe /nologo /dependents "$dllOut" > "$OutputDir\dependents.txt"
exit /b %errorlevel%
"@
[System.IO.File]::WriteAllText($cmdPath, $buildScript, (New-Object System.Text.ASCIIEncoding))
& cmd.exe /c $cmdPath
if ($LASTEXITCODE -ne 0) {
    throw "Release r8Brain.dll build failed (rc=$LASTEXITCODE)"
}

# 3. Verify required C ABI exports and ZERO Debug CRT imports.
$exportsTxt = Get-Content -LiteralPath (Join-Path $OutputDir "exports.txt") -Raw
foreach ($sym in @("r8b_create", "r8b_delete", "r8b_clear", "r8b_process")) {
    if ($exportsTxt -notmatch "\b$sym\b") {
        throw "Built r8Brain.dll missing required export: $sym"
    }
}
$depsTxt = Get-Content -LiteralPath (Join-Path $OutputDir "dependents.txt") -Raw
if ($depsTxt -match "(?i)(ucrtbased|vcruntime140d|msvcp140d|concrt140d|vccorlib140d)\.dll") {
    throw "Built r8Brain.dll unexpectedly imports Debug CRT DLL! Check dependents:`n$depsTxt"
}

$dllSha = Get-Sha256Hex $dllOut
$dllSize = (Get-Item -LiteralPath $dllOut).Length
Write-Host ("BUILT r8Brain.dll (Release /MT) {0:N0} bytes  sha256={1}" -f $dllSize, $dllSha)

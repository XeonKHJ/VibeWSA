<#
.SYNOPSIS
Reproducible Windows build of the WHP host runtime (gfxstream_backend.dll + crosvm.exe + libslirp-0.dll).
#>
[CmdletBinding()]
param(
    [string]$SrcRoot = (Join-Path $env:LOCALAPPDATA "WsaWhp\src"),
    [string]$BuildRoot = (Join-Path $env:LOCALAPPDATA "WsaWhp\build"),
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ProtocPath = "",
    [string]$VulkanSdk = "",
    [switch]$SkipPatch,
    [switch]$SkipGfxstream,
    [switch]$SkipR8Brain,
    [switch]$SkipCrosvm
)

$ErrorActionPreference = "Stop"

function Get-Sha256Hex([string]$Path) {
    $bytes = [System.IO.File]::ReadAllBytes($Path)
    $sha = [System.Security.Cryptography.SHA256]::Create()
    try {
        return ([BitConverter]::ToString($sha.ComputeHash($bytes)).Replace("-", "").ToLowerInvariant())
    } finally {
        $sha.Dispose()
    }
}

function Find-VsDevCmd {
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
    throw "Could not find Visual Studio vcvars64.bat (VS Build Tools / Community with C++ x64)."
}

function Find-Protoc([string]$Hint) {
    if ($Hint -and (Test-Path $Hint)) { return (Resolve-Path $Hint).Path }
    if ($env:PROTOC -and (Test-Path $env:PROTOC)) { return (Resolve-Path $env:PROTOC).Path }
    foreach ($c in @(
        (Join-Path $env:LOCALAPPDATA "WsaWhp\tools\protoc\bin\protoc.exe"),
        "C:\wsa-whp-poc\tools\protoc\bin\protoc.exe"
    )) {
        if (Test-Path $c) { return $c }
    }
    $cmd = Get-Command protoc.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw "protoc.exe not found. Provide -ProtocPath or install protoc 21.12 (v3.21.12)."
}

function Find-VulkanSdk([string]$Hint) {
    if ($Hint -and (Test-Path $Hint)) { return (Resolve-Path $Hint).Path }
    if ($env:VULKAN_SDK -and (Test-Path $env:VULKAN_SDK)) { return (Resolve-Path $env:VULKAN_SDK).Path }
    $dirs = Get-ChildItem "C:\VulkanSDK" -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending
    if ($dirs) { return $dirs[0].FullName }
    throw "Vulkan SDK not found. Provide -VulkanSdk or set VULKAN_SDK."
}

$RepoWhpDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$SrcRoot = [System.IO.Path]::GetFullPath($SrcRoot)
$BuildRoot = [System.IO.Path]::GetFullPath($BuildRoot)
$RuntimeDir = [System.IO.Path]::GetFullPath($RuntimeDir)

if (-not (Test-Path (Join-Path $SrcRoot "crosvm\Cargo.toml")) -or
    -not (Test-Path (Join-Path $SrcRoot "gfxstream\CMakeLists.txt"))) {
    throw "Exported sources missing in $SrcRoot. Run WSL tools/whp/export-whp-host-sources.sh first."
}

function Find-LlvmBin([string]$VsRoot) {
    $candidates = [System.Collections.Generic.List[string]]::new()
    if ($env:LIBCLANG_PATH -and (Test-Path $env:LIBCLANG_PATH)) { $candidates.Add($env:LIBCLANG_PATH) }
    if ($VsRoot) {
        $candidates.Add((Join-Path $VsRoot "VC\Tools\Llvm\x64\bin"))
    }
    $candidates.Add("C:\Program Files\LLVM\bin")
    $clangCmd = Get-Command clang-cl.exe -ErrorAction SilentlyContinue
    if ($clangCmd) { $candidates.Add((Split-Path -Parent $clangCmd.Source)) }
    foreach ($dir in ($candidates | Select-Object -Unique)) {
        if ((Test-Path (Join-Path $dir "clang-cl.exe")) -and (Test-Path (Join-Path $dir "libclang.dll"))) {
            return (Resolve-Path $dir).Path
        }
    }
    throw "Could not find LLVM bin containing both clang-cl.exe and libclang.dll (checked VS VC\Tools\Llvm\x64\bin, C:\Program Files\LLVM\bin, and LIBCLANG_PATH)."
}

$vcvars = Find-VsDevCmd
$vsRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $vcvars))
$cmakeBin = Join-Path $vsRoot "Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin"
$ninjaBin = Join-Path $vsRoot "Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"
$llvmBin = Find-LlvmBin $vsRoot
$protocExe = Find-Protoc $ProtocPath
$protocSha = Get-Sha256Hex $protocExe
$expectedProtocSha = "6edb2a02f51f65b3e2e8086a643aac5254b11d71d7d9f55387b475af696c76e5"
if ($protocSha -ne $expectedProtocSha) {
    Write-Warning "protoc.exe SHA-256 differs from pinned 21.12 ($expectedProtocSha): got $protocSha ($protocExe)"
} else {
    Write-Host "OK    protoc.exe verified ($protocSha)"
}
$vulkanDir = Find-VulkanSdk $VulkanSdk

Write-Host "Build inputs:"
Write-Host "  SrcRoot    : $SrcRoot"
Write-Host "  BuildRoot  : $BuildRoot"
Write-Host "  RuntimeDir : $RuntimeDir"
Write-Host "  VS vcvars  : $vcvars"
Write-Host "  Vulkan SDK : $vulkanDir"
Write-Host "  protoc     : $protocExe"

if (-not $SkipPatch) {
    Write-Host "`n[1/3] Applying WHP host patches..."
    & python (Join-Path $RepoWhpDir "apply-whp-host-patches.py") --src-root $SrcRoot
    if ($LASTEXITCODE -ne 0) { throw "apply-whp-host-patches.py failed (rc=$LASTEXITCODE)" }
}

New-Item -ItemType Directory -Force -Path $BuildRoot | Out-Null
New-Item -ItemType Directory -Force -Path $RuntimeDir | Out-Null

$gfxSrc = Join-Path $SrcRoot "gfxstream"
$gfxBuild = Join-Path $BuildRoot "gfxstream"
$r8brainBuild = Join-Path $BuildRoot "r8brain"
$crosvmSrc = Join-Path $SrcRoot "crosvm"
$crosvmTarget = Join-Path $BuildRoot "crosvm-target"

if (-not $SkipR8Brain) {
    Write-Host "`n[2/4] Building Release r8Brain.dll (MIT r8brain-free-src v6.5, /O2 /MT, 0 Debug CRT)..."
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $RepoWhpDir "build-r8brain-release.ps1") `
        -OutputDir $r8brainBuild -VsDevCmd $vcvars
    if ($LASTEXITCODE -ne 0) { throw "build-r8brain-release.ps1 failed (rc=$LASTEXITCODE)" }
}
if (-not (Test-Path (Join-Path $r8brainBuild "r8Brain.dll")) -or
    -not (Test-Path (Join-Path $r8brainBuild "r8Brain.lib"))) {
    throw "Missing built Release r8Brain.dll/lib under $r8brainBuild"
}

if (-not $SkipGfxstream) {
    Write-Host "`n[3/4] Building gfxstream_backend.dll (clang-cl + Ninja Release)..."
    $gfxCmd = Join-Path $BuildRoot "run-build-gfxstream.cmd"
    $gfxScript = @"
@echo off
call "$vcvars"
if errorlevel 1 exit /b %errorlevel%
set "PATH=$llvmBin;$cmakeBin;$ninjaBin;%PATH%"
cmake -S "$gfxSrc" -B "$gfxBuild" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl "-DCMAKE_C_FLAGS=-DWIN32_LEAN_AND_MEAN" "-DCMAKE_CXX_FLAGS=-DWIN32_LEAN_AND_MEAN" -DENABLE_VKCEREAL_TESTS=OFF -DBUILD_GRAPHICS_DETECTOR=OFF -DWITH_BENCHMARK=OFF -DGFXSTREAM_ENABLE_HOST_TRACING=OFF -DDEPENDENCY_RESOLUTION=AOSP
if errorlevel 1 exit /b %errorlevel%
cmake --build "$gfxBuild" --target gfxstream_backend -j 8
"@
    [System.IO.File]::WriteAllText($gfxCmd, $gfxScript, (New-Object System.Text.ASCIIEncoding))
    & cmd.exe /c $gfxCmd
    if ($LASTEXITCODE -ne 0) { throw "gfxstream_backend build failed (rc=$LASTEXITCODE)" }
}

$gfxDll = Join-Path $gfxBuild "gfxstream_backend.dll"
$gfxLib = Join-Path $gfxBuild "host\gfxstream_backend.lib"
if (-not (Test-Path $gfxDll)) {
    $gfxDllAlt = Join-Path $gfxBuild "host\gfxstream_backend.dll"
    if (Test-Path $gfxDllAlt) { $gfxDll = $gfxDllAlt }
}
if (-not (Test-Path $gfxDll)) { throw "Missing built gfxstream_backend.dll under $gfxBuild" }
if (-not (Test-Path $gfxLib)) {
    $gfxLibAlt = Join-Path $gfxBuild "gfxstream_backend.lib"
    if (Test-Path $gfxLibAlt) { $gfxLib = $gfxLibAlt }
}
if (-not (Test-Path $gfxLib)) { throw "Missing built gfxstream_backend.lib under $gfxBuild" }
$gfxLinkDir = Split-Path -Parent $gfxLib

if (-not $SkipCrosvm) {
    Write-Host "`n[4/4] Building crosvm.exe (WHPX + gfxstream + libslirp + Release r8Brain)..."
    $protocBinDir = Split-Path -Parent $protocExe
    $crosvmCmd = Join-Path $BuildRoot "run-build-crosvm.cmd"
    $crosvmScript = @"
@echo off
call "$vcvars"
if errorlevel 1 exit /b %errorlevel%
set "PATH=%USERPROFILE%\.cargo\bin;$llvmBin;$protocBinDir;$vulkanDir\Bin;%PATH%"
set "LIBCLANG_PATH=$llvmBin"
set "PROTOC=$protocExe"
set "VULKAN_SDK=$vulkanDir"
set "GFXSTREAM_PATH=$gfxLinkDir"
set "GFXSTREAM_PATH_RELEASE=$gfxLinkDir"
set "WSA_R8BRAIN_DIR=$r8brainBuild"
set "CARGO_TARGET_DIR=$crosvmTarget"
cd /d "$crosvmSrc"
cargo build --release --locked --no-default-features --features "all-msvc64,whpx,gfxstream,gfxstream_display"
"@
    [System.IO.File]::WriteAllText($crosvmCmd, $crosvmScript, (New-Object System.Text.ASCIIEncoding))
    & cmd.exe /c $crosvmCmd
    if ($LASTEXITCODE -ne 0) { throw "crosvm build failed (rc=$LASTEXITCODE)" }
}

$crosvmExe = Join-Path $crosvmTarget "release\crosvm.exe"
$slirpDll = Join-Path $crosvmTarget "release\libslirp-0.dll"
if (-not (Test-Path $crosvmExe)) { throw "Missing built crosvm.exe at $crosvmExe" }
if (-not (Test-Path $slirpDll)) { throw "Missing libslirp-0.dll at $slirpDll" }

# Clean any stale Debug CRT DLLs from target and RuntimeDir so MSIX stays 100% Release-clean.
$forbiddenDebugDlls = @(
    "ucrtbased.dll",
    "vcruntime140d.dll",
    "vcruntime140_1d.dll",
    "msvcp140d.dll",
    "msvcp140_1d.dll",
    "concrt140d.dll",
    "vccorlib140d.dll"
)
foreach ($stale in $forbiddenDebugDlls) {
    Remove-Item -LiteralPath (Join-Path $RuntimeDir $stale) -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path $crosvmTarget "release\$stale") -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path $crosvmTarget "release\deps\$stale") -Force -ErrorAction SilentlyContinue
}

Copy-Item -Force $crosvmExe (Join-Path $RuntimeDir "crosvm.exe")
Copy-Item -Force $gfxDll (Join-Path $RuntimeDir "gfxstream_backend.dll")
Copy-Item -Force (Join-Path $r8brainBuild "r8Brain.dll") (Join-Path $RuntimeDir "r8Brain.dll")

$stagedNames = [System.Collections.Generic.List[string]]::new()
$stagedNames.Add("crosvm.exe")
$stagedNames.Add("gfxstream_backend.dll")
foreach ($dll in (Get-ChildItem (Join-Path $crosvmTarget "release\*.dll") | Sort-Object Name)) {
    if ($forbiddenDebugDlls -contains $dll.Name.ToLowerInvariant()) {
        throw "Refusing to stage Debug CRT DLL from crosvm target: $($dll.FullName)"
    }
    Copy-Item -Force $dll.FullName (Join-Path $RuntimeDir $dll.Name)
    if (-not $stagedNames.Contains($dll.Name)) {
        $stagedNames.Add($dll.Name)
    }
}
if (-not $stagedNames.Contains("r8Brain.dll")) {
    $stagedNames.Add("r8Brain.dll")
}

# Verify ZERO Debug CRT DLL imports across every staged runtime PE binary.
$dumpbin = Get-ChildItem (Join-Path $vsRoot "VC\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe") -ErrorAction SilentlyContinue |
    Select-Object -First 1 -ExpandProperty FullName
if (-not $dumpbin) {
    $dumpbin = Get-ChildItem (Join-Path (Split-Path -Parent (Split-Path -Parent $vcvars)) "..\Tools\MSVC\*\bin\Hostx64\x64\dumpbin.exe") -ErrorAction SilentlyContinue |
        Select-Object -First 1 -ExpandProperty FullName
}
if (-not $dumpbin) {
    throw "Could not locate dumpbin.exe to verify staged runtime binaries for 0 Debug CRT imports"
}
foreach ($name in $stagedNames) {
    $p = Join-Path $RuntimeDir $name
    $deps = (& $dumpbin /nologo /dependents $p) -join "`n"
    if ($deps -match "(?i)(ucrtbased|vcruntime140d|vcruntime140_1d|msvcp140d|concrt140d|vccorlib140d)\.dll") {
        throw "Staged runtime binary $name imports Debug CRT DLL! Dependents:`n$deps"
    }
}
Write-Host "OK    All staged runtime PE binaries verified ($($stagedNames.Count) binaries): 0 Debug CRT DLL imports"

$sumLines = @()
foreach ($name in $stagedNames) {
    $p = Join-Path $RuntimeDir $name
    $h = Get-Sha256Hex $p
    $sz = (Get-Item $p).Length
    $sumLines += "$h  $name"
    Write-Host ("STAGED {0,-24} {1,12:N0} bytes  sha256={2}" -f $name, $sz, $h)
}
$sumPath = Join-Path $RuntimeDir "SHA256SUMS.txt"
[System.IO.File]::WriteAllText($sumPath, ($sumLines -join "`n") + "`n", (New-Object System.Text.UTF8Encoding($false)))

$srcManifest = Join-Path $SrcRoot "SOURCE_MANIFEST.txt"
$manifestContent = if (Test-Path $srcManifest) { Get-Content -Raw $srcManifest } else { "" }
$rustcExe = Join-Path $env:USERPROFILE ".cargo\bin\rustc.exe"
$rustcVer = if (Test-Path $rustcExe) { (& $rustcExe --version) -join ' ' } else { (& rustc --version) -join ' ' }
$buildInfo = @"
built_utc=$([DateTime]::UtcNow.ToString("yyyy-MM-ddTHH:mm:ssZ"))
rustc=$rustcVer
clang_cl=$((& (Join-Path $llvmBin "clang-cl.exe") --version | Select-Object -First 1) -join ' ')
protoc_sha256=$protocSha
vulkan_sdk=$vulkanDir
$manifestContent
"@
[System.IO.File]::WriteAllText((Join-Path $RuntimeDir "BUILD_INFO.txt"), $buildInfo, (New-Object System.Text.UTF8Encoding($false)))

Write-Host "`nDONE  WHP runtime staged cleanly at $RuntimeDir"
Write-Host "      Checksums written to $sumPath"

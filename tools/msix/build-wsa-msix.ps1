<#
.SYNOPSIS
Packages and Authenticode-signs a self-contained Windows 11 x64 MSIX installer for WSA WHP
with a 100% read-only os.img (release `user` build, 0 ADB).
#>
[CmdletBinding()]
param(
    [string]$Version = "1.10.0.0",
    [string]$PackageName = "Org.Wsa.Whp.Subsystem",
    [string]$DisplayName = "WSA Android Subsystem",
    [string]$Publisher = "CN=WSA Local Dev",
    [string]$PublisherDisplayName = "WSA WHP Local Distribution",
    [string]$RuntimeDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\runtime"),
    [string]$ImageDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\images\d1-release"),
    [string]$OutputDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\msix"),
    [string]$CertDir = (Join-Path $env:LOCALAPPDATA "WsaWhp\certs"),
    [string]$CertName = "wsa-msix-dev",
    [string]$Arm64AddonSource = "",
    [string]$GmsAddonSource = "",
    [switch]$NoBundleArm64,
    [switch]$NoBundleGms,
    [switch]$AllowNonReleaseImage
)

$ErrorActionPreference = "Stop"
if ($PSVersionTable.PSEdition -eq "Desktop") {
    $winPsMod = Join-Path $env:SystemRoot "System32\WindowsPowerShell\v1.0\Modules"
    $filtered = ($env:PSModulePath -split ';') | Where-Object { $_ -and ($_ -notmatch 'Microsoft\.PowerShell_|\\PowerShell\\Modules') }
    $env:PSModulePath = (($winPsMod) + $filtered | Select-Object -Unique) -join ';'
}
$RepoRoot = [System.IO.Path]::GetFullPath((Join-Path $PSScriptRoot "..\.."))
$FullOutDir = [System.IO.Path]::GetFullPath($OutputDir)

if ($FullOutDir.StartsWith($RepoRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to write multi-GB MSIX output inside Git repository: $FullOutDir"
}

function Find-WinSdkTool([string]$ToolExe) {
    $cmd = Get-Command $ToolExe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $kitsRoot = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin"
    $cands = Get-ChildItem $kitsRoot -Recurse -Filter $ToolExe -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -match "\\x64\\" } |
        Sort-Object FullName -Descending
    if ($cands) { return $cands[0].FullName }
    throw "Cannot locate Windows SDK tool: $ToolExe"
}

$MakeAppx = Find-WinSdkTool "makeappx.exe"
$SignTool = Find-WinSdkTool "signtool.exe"

# 1. Verify host binaries & image security/readonly invariants
$WinHostBinDir = Join-Path $RepoRoot "host\window-host\bin\Release\x64"
$WinHostObjManifest = Join-Path $RepoRoot "host\window-host\obj\Release\x64\Manifests\WindowsAppSDK.manifest"
$DaemonExe = Join-Path $RepoRoot "host\daemon\bin\Release\x64\wsa-daemon.exe"
$CtlExe = Join-Path $RepoRoot "host\ctl\bin\Release\x64\wsa-ctl.exe"
$ManifestTemplate = Join-Path $RepoRoot "host\msix\AppxManifest.xml.in"

foreach ($req in @($WinHostBinDir, (Join-Path $WinHostBinDir "wsa-window-host.exe"), $WinHostObjManifest, $DaemonExe, $CtlExe, $ManifestTemplate)) {
    if (-not (Test-Path $req)) {
        throw "Required host build artifact missing: $req"
    }
}

$ImgManifestPath = Join-Path $ImageDir "manifest.txt"
if (-not (Test-Path $ImgManifestPath)) {
    throw "Missing image manifest.txt in $ImageDir"
}
$imgKv = @{}
foreach ($ln in (Get-Content $ImgManifestPath)) {
    if ($ln -match "^([^=]+)=(.*)$") {
        $imgKv[$Matches[1].Trim()] = $Matches[2].Trim()
    }
}
if ($imgKv["os_readonly"] -ne "1") {
    throw "MSIX packaging requires os_readonly=1 separated OS image in $ImageDir (got os_readonly=$($imgKv['os_readonly']))"
}
if (-not $AllowNonReleaseImage -and $imgKv["build_type"] -ne "user") {
    throw "MSIX release packaging requires build_type=user in $ImageDir (got build_type=$($imgKv['build_type']))"
}
if (Test-Path (Join-Path $ImageDir "host-tools\adb.exe")) {
    throw "Forbidden adb.exe found in $ImageDir\host-tools!"
}

# 2. Ensure signing certificate exists
$CertJson = & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "new-wsa-dev-cert.ps1") `
    -CertDir $CertDir -Subject $Publisher -CertName $CertName
$CertInfo = $CertJson | ConvertFrom-Json
$PfxPath = $CertInfo.pfxPath

# 3. Assemble staging layout (using hardlinks for multi-GB os.img/userdata.img when on same NTFS volume to save disk & I/O!)
New-Item -ItemType Directory -Force -Path $FullOutDir | Out-Null
$StageDir = Join-Path $FullOutDir ("stage_" + ($Version -replace '[^0-9A-Za-z._-]', '_') + "_" + [guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory -Force -Path $StageDir | Out-Null

function Copy-OrHardlink([string]$Src, [string]$Dst) {
    $dstParent = Split-Path -Parent $Dst
    if (-not (Test-Path $dstParent)) {
        New-Item -ItemType Directory -Force -Path $dstParent | Out-Null
    }
    $srcRoot = [System.IO.Path]::GetPathRoot($Src)
    $dstRoot = [System.IO.Path]::GetPathRoot($Dst)
    if ($srcRoot -ieq $dstRoot) {
        try {
            New-Item -ItemType HardLink -Path $Dst -Target $Src -ErrorAction Stop | Out-Null
            return
        } catch {
        }
    }
    Copy-Item -LiteralPath $Src -Destination $Dst -Force
}

try {
    # 3a. Self-contained WinUI 3 + Windows App SDK runtime files (excluding debug/link intermediates)
    $excludeExts = @(".pdb", ".ipdb", ".iobj", ".lib", ".exp", ".ilk", ".lastcodeanalysisstate")
    Get-ChildItem -LiteralPath $WinHostBinDir -Recurse | ForEach-Object {
        $rel = $_.FullName.Substring($WinHostBinDir.Length).TrimStart('\', '/')
        if ($_.PSIsContainer) {
            New-Item -ItemType Directory -Force -Path (Join-Path $StageDir $rel) | Out-Null
        } else {
            if ($excludeExts -notcontains $_.Extension.ToLowerInvariant()) {
                Copy-OrHardlink $_.FullName (Join-Path $StageDir $rel)
            }
        }
    }

    # Packaged WinUI 3 looks up resources.pri at package root
    $srcPri = Join-Path $WinHostBinDir "wsa-window-host.pri"
    if (Test-Path $srcPri) {
        Copy-Item -LiteralPath $srcPri -Destination (Join-Path $StageDir "resources.pri") -Force
    }

    # 3b. wsa-daemon.exe, wsa-ctl.exe & wsa-media-bridge.exe at package root
    Copy-Item -LiteralPath $DaemonExe -Destination (Join-Path $StageDir "wsa-daemon.exe") -Force
    Copy-Item -LiteralPath $CtlExe -Destination (Join-Path $StageDir "wsa-ctl.exe") -Force
    $MediaBridgeExe = Join-Path $RepoRoot "host\media-bridge\bin\Release\x64\wsa-media-bridge.exe"
    if (Test-Path -LiteralPath $MediaBridgeExe) {
        Copy-Item -LiteralPath $MediaBridgeExe -Destination (Join-Path $StageDir "wsa-media-bridge.exe") -Force
    }

    # 3c. WHP runtime (crosvm.exe + Release runtime DLLs; strictly forbid Debug CRT DLLs!)
    $StageRuntime = Join-Path $StageDir "runtime"
    New-Item -ItemType Directory -Force -Path $StageRuntime | Out-Null
    foreach ($reqRt in @("crosvm.exe", "gfxstream_backend.dll", "libslirp-0.dll", "r8Brain.dll")) {
        $srcReq = Join-Path $RuntimeDir $reqRt
        if (-not (Test-Path $srcReq)) {
            throw "Missing WHP runtime binary: $srcReq"
        }
    }
    $forbiddenDebugDlls = @(
        "ucrtbased.dll",
        "vcruntime140d.dll",
        "vcruntime140_1d.dll",
        "msvcp140d.dll",
        "msvcp140_1d.dll",
        "concrt140d.dll",
        "vccorlib140d.dll"
    )
    $foundDebugDlls = @()
    Get-ChildItem -LiteralPath $RuntimeDir -Filter "*.dll" -File | ForEach-Object {
        if ($forbiddenDebugDlls -contains $_.Name.ToLowerInvariant()) {
            $foundDebugDlls += $_.Name
        }
    }
    if ($foundDebugDlls.Count -gt 0) {
        throw "Forbidden Debug CRT DLL(s) present in runtime dir ($RuntimeDir): $($foundDebugDlls -join ', '). Rebuild WHP runtime with Release r8Brain.dll first."
    }
    Copy-OrHardlink (Join-Path $RuntimeDir "crosvm.exe") (Join-Path $StageRuntime "crosvm.exe")
    Get-ChildItem -LiteralPath $RuntimeDir -Filter "*.dll" -File | ForEach-Object {
        Copy-OrHardlink $_.FullName (Join-Path $StageRuntime $_.Name)
    }
    foreach ($metaRt in @("BUILD_INFO.txt", "SHA256SUMS.txt")) {
        $srcMeta = Join-Path $RuntimeDir $metaRt
        if (Test-Path $srcMeta) {
            Copy-Item -LiteralPath $srcMeta -Destination (Join-Path $StageRuntime $metaRt) -Force
        }
    }

    # 3d. Read-only Android 17 OS image & gzip-compressed userdata.img.gz template (strictly excluding adb.exe / apks)
    # Compressing blank sparse userdata.img (4.28 GiB -> ~few MiB .gz) keeps installed WindowsApps footprint ~2.7 GiB
    # instead of ~6.9 GiB because AppxDeployment expands uncompressed files without NTFS sparse flags.
    $StageImages = Join-Path $StageDir "images"
    New-Item -ItemType Directory -Force -Path $StageImages | Out-Null
    foreach ($imgFile in @("kernel", "initrd.img", "kernel-cmdline.txt", "os.img")) {
        $srcImg = Join-Path $ImageDir $imgFile
        if (-not (Test-Path $srcImg)) {
            throw "Missing required WHP image file: $srcImg"
        }
        Copy-OrHardlink $srcImg (Join-Path $StageImages $imgFile)
    }

    $srcUserdata = Join-Path $ImageDir "userdata.img"
    if (-not (Test-Path $srcUserdata)) {
        throw "Missing required WHP userdata template: $srcUserdata"
    }
    $userdataRawBytes = (Get-Item -LiteralPath $srcUserdata).Length
    $stagedUserdataGz = Join-Path $StageImages "userdata.img.gz"

    # Always hash userdata.img on disk first so stale/modified source images can NEVER hit a stale cache
    # or bypass manifest.txt integrity verification.
    $computedUserdataSha = (Get-FileHash -LiteralPath $srcUserdata -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($imgKv.ContainsKey("userdata_img_sha256") -and $imgKv["userdata_img_sha256"] -ne $computedUserdataSha) {
        throw "userdata.img SHA-256 mismatch against manifest.txt: manifest=$($imgKv['userdata_img_sha256']), actual=$computedUserdataSha"
    }

    $cacheDir = Join-Path $FullOutDir ".cache"
    $cacheGz = Join-Path $cacheDir ("userdata_" + $computedUserdataSha + ".img.gz")
    $cachedGzUsed = $false
    if ((Test-Path -LiteralPath $cacheGz) -and ((Get-Item -LiteralPath $cacheGz).Length -gt 0)) {
        Copy-Item -LiteralPath $cacheGz -Destination $stagedUserdataGz -Force
        $cachedGzUsed = $true
    }

    if (-not $cachedGzUsed) {
        $inFs = [System.IO.File]::OpenRead($srcUserdata)
        $outFs = [System.IO.File]::Create($stagedUserdataGz)
        $gzStream = New-Object System.IO.Compression.GZipStream($outFs, [System.IO.Compression.CompressionLevel]::Optimal, $true)
        try {
            $buf = New-Object byte[] (4 * 1024 * 1024)
            while ($true) {
                $n = $inFs.Read($buf, 0, $buf.Length)
                if ($n -le 0) { break }
                $gzStream.Write($buf, 0, $n)
            }
        } finally {
            $gzStream.Dispose()
            $outFs.Dispose()
            $inFs.Dispose()
        }
        New-Item -ItemType Directory -Force -Path $cacheDir | Out-Null
        $cacheTmp = "$cacheGz.tmp.$PID"
        try {
            Copy-Item -LiteralPath $stagedUserdataGz -Destination $cacheTmp -Force
            Move-Item -LiteralPath $cacheTmp -Destination $cacheGz -Force
        } finally {
            if (Test-Path -LiteralPath $cacheTmp) {
                Remove-Item -LiteralPath $cacheTmp -Force -ErrorAction SilentlyContinue
            }
        }
    }
    $userdataGzBytes = (Get-Item -LiteralPath $stagedUserdataGz).Length
    $userdataGzSha = (Get-FileHash -LiteralPath $stagedUserdataGz -Algorithm SHA256).Hash.ToLowerInvariant()

    # Write staged manifest.txt & SHA256SUMS reflecting compressed userdata.img.gz without modifying source ImageDir.
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    $manifestLines = [System.Collections.Generic.List[string]]::new()
    foreach ($ln in (Get-Content -LiteralPath $ImgManifestPath)) {
        if ($ln -notmatch "^(userdata_template_compressed|userdata_img_bytes|userdata_img_gz_sha256)=") {
            $manifestLines.Add($ln)
        }
    }
    if (-not $imgKv.ContainsKey("userdata_img_sha256")) {
        $manifestLines.Add("userdata_img_sha256=$computedUserdataSha")
    }
    $manifestLines.Add("userdata_template_compressed=gzip")
    $manifestLines.Add("userdata_img_bytes=$userdataRawBytes")
    $manifestLines.Add("userdata_img_gz_sha256=$userdataGzSha")
    [System.IO.File]::WriteAllText((Join-Path $StageImages "manifest.txt"), (($manifestLines -join "`n") + "`n"), $utf8NoBom)

    $srcShaPath = Join-Path $ImageDir "SHA256SUMS"
    if (Test-Path $srcShaPath) {
        $shaLines = [System.Collections.Generic.List[string]]::new()
        foreach ($ln in (Get-Content -LiteralPath $srcShaPath)) {
            if ($ln -notmatch "\s+userdata\.img(\.gz)?$") {
                $shaLines.Add($ln)
            }
        }
        $shaLines.Add("$userdataGzSha  userdata.img.gz")
        [System.IO.File]::WriteAllText((Join-Path $StageImages "SHA256SUMS"), (($shaLines -join "`n") + "`n"), $utf8NoBom)
    }

    $stagedImagesBytes = (Get-ChildItem -LiteralPath $StageImages -Recurse -File | Measure-Object -Property Length -Sum).Sum

    # 3d-2. Optionally pre-bundle built-in read-only addons (ARM64 ~34.6 MiB + Google Play/GMS ~361 MiB,
    # zero proprietary blobs in Git!). Auto-discovers local official Android 17 archive in
    # %LOCALAPPDATA%\WsaWhp\downloads unless -NoBundleArm64 / -NoBundleGms is passed.
    $bundledArm64 = $false
    $bundledArm64Bytes = 0
    $bundledGms = $false
    $bundledGmsBytes = 0
    $bundledAddonEntries = [System.Collections.Generic.List[object]]::new()
    $StageAddons = Join-Path $StageDir "addons"

    function Stage-BundledAddon([string]$AddonId, [string]$ExplicitSource, [string[]]$AutoCandidates) {
        $resolvedSrc = $ExplicitSource
        if ([string]::IsNullOrWhiteSpace($resolvedSrc)) {
            $dlDir = Join-Path $env:LOCALAPPDATA "WsaWhp\downloads"
            foreach ($cand in $AutoCandidates) {
                $p = Join-Path $dlDir $cand
                if (Test-Path -LiteralPath $p) {
                    $resolvedSrc = $p
                    break
                }
            }
        }
        if ([string]::IsNullOrWhiteSpace($resolvedSrc)) {
            return $null
        }
        if (-not (Test-Path -LiteralPath $resolvedSrc)) {
            throw "${AddonId} addon source not found: $resolvedSrc"
        }
        $srcInfo = Get-Item -LiteralPath $resolvedSrc
        $cacheTag = ($AddonId + "_" + $srcInfo.Name + "_" + $srcInfo.Length + "_" + $srcInfo.LastWriteTimeUtc.Ticks)
        $tagHashBytes = [System.Security.Cryptography.SHA256]::Create().ComputeHash([System.Text.Encoding]::UTF8.GetBytes($cacheTag))
        $tagHex = ([System.BitConverter]::ToString($tagHashBytes) -replace '-', '').ToLowerInvariant().Substring(0, 12)
        $addonCacheDir = Join-Path $cacheDir ("bundled_" + $AddonId + "_" + $tagHex)
        $cachedImg = Join-Path $addonCacheDir "${AddonId}-addon.img"
        $cachedProp = Join-Path $addonCacheDir "${AddonId}.addon.prop"
        $cachedReg = Join-Path $addonCacheDir "addons.json"

        if (-not ((Test-Path -LiteralPath $cachedImg) -and (Test-Path -LiteralPath $cachedReg))) {
            $tmpBuildDir = $addonCacheDir + "_tmp_" + $PID
            if (Test-Path -LiteralPath $tmpBuildDir) { Remove-Item -LiteralPath $tmpBuildDir -Recurse -Force }
            New-Item -ItemType Directory -Force -Path $tmpBuildDir | Out-Null
            try {
                $ctlOut = & $CtlExe addon install $AddonId --accept-license --source $resolvedSrc --addons-dir $tmpBuildDir
                if ($LASTEXITCODE -ne 0) {
                    throw "wsa-ctl addon install $AddonId failed while pre-bundling MSIX addon (rc=$LASTEXITCODE): $ctlOut"
                }
                if (Test-Path -LiteralPath $addonCacheDir) { Remove-Item -LiteralPath $addonCacheDir -Recurse -Force }
                Move-Item -LiteralPath $tmpBuildDir -Destination $addonCacheDir -Force
            } finally {
                if (Test-Path -LiteralPath $tmpBuildDir) { Remove-Item -LiteralPath $tmpBuildDir -Recurse -Force -ErrorAction SilentlyContinue }
            }
        }

        New-Item -ItemType Directory -Force -Path $StageAddons | Out-Null
        Copy-OrHardlink $cachedImg (Join-Path $StageAddons "${AddonId}-addon.img")
        if (Test-Path -LiteralPath $cachedProp) {
            Copy-Item -LiteralPath $cachedProp -Destination (Join-Path $StageAddons "${AddonId}.addon.prop") -Force
        }
        $regObj = (Get-Content -LiteralPath $cachedReg -Raw -Encoding UTF8) | ConvertFrom-Json
        foreach ($entry in $regObj.addons) {
            if ($entry.id -eq $AddonId) {
                $bundledAddonEntries.Add($entry)
            }
        }
        return (Get-Item -LiteralPath $cachedImg).Length
    }

    if (-not $NoBundleArm64) {
        $szArm = Stage-BundledAddon "arm64" $Arm64AddonSource @("api37_2_system.img", "x86_64-37.2_r08.zip")
        if ($null -ne $szArm) {
            $bundledArm64 = $true
            $bundledArm64Bytes = [int64]$szArm
        }
    }
    if (-not $NoBundleGms) {
        $szGms = Stage-BundledAddon "gms" $GmsAddonSource @("x86_64-37.2_r08.zip")
        if ($null -ne $szGms) {
            $bundledGms = $true
            $bundledGmsBytes = [int64]$szGms
        }
    }
    if ($bundledAddonEntries.Count -gt 0) {
        $combinedReg = [ordered]@{
            schema = "wsa.addons.v1"
            addons = $bundledAddonEntries
        }
        $combinedJson = ($combinedReg | ConvertTo-Json -Depth 6 -Compress) + "`n"
        [System.IO.File]::WriteAllText((Join-Path $StageAddons "addons.json"), $combinedJson, $utf8NoBom)
    }

    $stagedPayloadBytes = (Get-ChildItem -LiteralPath $StageDir -Recurse -File | Measure-Object -Property Length -Sum).Sum

    # 3e. Generate clean visual tile PNG assets (44x44, 50x50, 150x150, 310x150)
    Add-Type -AssemblyName System.Drawing
    $AssetsDir = Join-Path $StageDir "Assets"
    New-Item -ItemType Directory -Force -Path $AssetsDir | Out-Null
    function New-TilePng([string]$OutPng, [int]$W, [int]$H) {
        $bmp = New-Object System.Drawing.Bitmap($W, $H, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        $g = [System.Drawing.Graphics]::FromImage($bmp)
        try {
            $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
            $g.Clear([System.Drawing.Color]::FromArgb(255, 17, 24, 39))
            $accentBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 16, 185, 129))
            $pad = [Math]::Max(4, [int]([Math]::Min($W, $H) * 0.16))
            $diam = [Math]::Min($W, $H) - ($pad * 2)
            $cx = [int](($W - $diam) / 2)
            $cy = [int](($H - $diam) / 2)
            $g.FillEllipse($accentBrush, $cx, $cy, $diam, $diam)
            $fontSize = [Math]::Max(8, [int]($diam * 0.34))
            $font = New-Object System.Drawing.Font("Segoe UI", $fontSize, [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
            $whiteBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::FromArgb(255, 17, 24, 39))
            $sf = New-Object System.Drawing.StringFormat
            $sf.Alignment = [System.Drawing.StringAlignment]::Center
            $sf.LineAlignment = [System.Drawing.StringAlignment]::Center
            $rect = New-Object System.Drawing.RectangleF(0, 0, $W, $H)
            $g.DrawString("WSA", $font, $whiteBrush, $rect, $sf)
            $bmp.Save($OutPng, [System.Drawing.Imaging.ImageFormat]::Png)
            $sf.Dispose(); $whiteBrush.Dispose(); $font.Dispose(); $accentBrush.Dispose()
        } finally {
            $g.Dispose()
            $bmp.Dispose()
        }
    }
    New-TilePng (Join-Path $AssetsDir "Square44x44Logo.png") 44 44
    New-TilePng (Join-Path $AssetsDir "StoreLogo.png") 50 50
    New-TilePng (Join-Path $AssetsDir "Square150x150Logo.png") 150 150
    New-TilePng (Join-Path $AssetsDir "Wide310x150Logo.png") 310 150

    # 3f. Generate <Extensions><Extension Category="windows.activatableClass.inProcessServer"> from WindowsAppSDK.manifest
    [xml]$sxsXml = Get-Content -LiteralPath $WinHostObjManifest -Raw
    $nsMgr = New-Object System.Xml.XmlNamespaceManager($sxsXml.NameTable)
    $nsMgr.AddNamespace("asmv3", "urn:schemas-microsoft-com:asm.v3")
    $nsMgr.AddNamespace("winrtv1", "urn:schemas-microsoft-com:winrt.v1")
    $sb = New-Object System.Text.StringBuilder
    [void]$sb.AppendLine("  <Extensions>")
    foreach ($fileNode in $sxsXml.SelectNodes("//asmv3:file", $nsMgr)) {
        $dllName = $fileNode.GetAttribute("name")
        if (-not $dllName) { continue }
        $classes = $fileNode.SelectNodes("winrtv1:activatableClass", $nsMgr)
        if (-not $classes -or $classes.Count -eq 0) { continue }
        if (-not (Test-Path (Join-Path $StageDir $dllName))) { continue }
        [void]$sb.AppendLine("    <Extension Category=`"windows.activatableClass.inProcessServer`">")
        [void]$sb.AppendLine("      <InProcessServer>")
        [void]$sb.AppendLine("        <Path>$dllName</Path>")
        foreach ($cls in $classes) {
            $clsName = $cls.GetAttribute("name")
            $tm = $cls.GetAttribute("threadingModel")
            if (-not $tm) { $tm = "both" }
            [void]$sb.AppendLine("        <ActivatableClass ActivatableClassId=`"$clsName`" ThreadingModel=`"$tm`" />")
        }
        [void]$sb.AppendLine("      </InProcessServer>")
        [void]$sb.AppendLine("    </Extension>")
    }
    [void]$sb.AppendLine("  </Extensions>")

    $manifestContent = Get-Content -LiteralPath $ManifestTemplate -Raw -Encoding UTF8
    $manifestContent = $manifestContent.Replace("@PACKAGE_NAME@", $PackageName)
    $manifestContent = $manifestContent.Replace("@PUBLISHER@", $Publisher)
    $manifestContent = $manifestContent.Replace("@VERSION@", $Version)
    $manifestContent = $manifestContent.Replace("@DISPLAY_NAME@", $DisplayName)
    $manifestContent = $manifestContent.Replace("@PUBLISHER_DISPLAY_NAME@", $PublisherDisplayName)
    $manifestContent = $manifestContent.Replace("@INPROCESS_SERVERS@", $sb.ToString().TrimEnd())
    $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
    [System.IO.File]::WriteAllText((Join-Path $StageDir "AppxManifest.xml"), $manifestContent, $utf8NoBom)

    # 4. Pack MSIX with strict Windows SDK AppxManifest schema validation (no /nv!) and sign with SHA-256
    $MsixPath = Join-Path $FullOutDir "WsaWhp_${Version}_x64.msix"
    if (Test-Path $MsixPath) {
        Remove-Item -LiteralPath $MsixPath -Force
    }
    & $MakeAppx pack /d $StageDir /p $MsixPath /o | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "MakeAppx.exe pack failed with exit code $LASTEXITCODE"
    }

    & $SignTool sign /fd SHA256 /f $PfxPath /p "WsaLocalMsixDev!" $MsixPath | Out-Host
    if ($LASTEXITCODE -ne 0) {
        throw "SignTool.exe sign failed with exit code $LASTEXITCODE"
    }

    $sig = Get-AuthenticodeSignature -LiteralPath $MsixPath
    $msixBytes = (Get-Item -LiteralPath $MsixPath).Length
    $msixSha = (Get-FileHash -LiteralPath $MsixPath -Algorithm SHA256).Hash.ToLowerInvariant()

    $outObj = [ordered]@{
        ok = $true
        msixPath = $MsixPath
        version = $Version
        packageName = $PackageName
        publisher = $Publisher
        sizeBytes = $msixBytes
        sha256 = $msixSha
        signatureStatus = $sig.Status.ToString()
        signerThumbprint = $sig.SignerCertificate.Thumbprint
        imageBuildType = $imgKv["build_type"]
        osReadOnly = ($imgKv["os_readonly"] -eq "1")
        userdataTemplateCompressed = "gzip"
        userdataRawBytes = $userdataRawBytes
        userdataGzBytes = $userdataGzBytes
        stagedImagesBytes = $stagedImagesBytes
        stagedPayloadBytes = $stagedPayloadBytes
        bundledArm64 = $bundledArm64
        bundledArm64Bytes = $bundledArm64Bytes
        bundledGms = $bundledGms
        bundledGmsBytes = $bundledGmsBytes
        debugCrtDllCount = 0
    }
    $outObj | ConvertTo-Json -Compress
} finally {
    if (Test-Path $StageDir) {
        Remove-Item -LiteralPath $StageDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

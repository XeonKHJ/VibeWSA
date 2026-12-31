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

    # 3b. wsa-daemon.exe & wsa-ctl.exe at package root
    Copy-Item -LiteralPath $DaemonExe -Destination (Join-Path $StageDir "wsa-daemon.exe") -Force
    Copy-Item -LiteralPath $CtlExe -Destination (Join-Path $StageDir "wsa-ctl.exe") -Force

    # 3c. WHP runtime (crosvm.exe + all staged runtime DLLs including gfxstream_backend.dll, libslirp-0.dll, r8Brain.dll & its CRT DLLs)
    $StageRuntime = Join-Path $StageDir "runtime"
    New-Item -ItemType Directory -Force -Path $StageRuntime | Out-Null
    foreach ($reqRt in @("crosvm.exe", "gfxstream_backend.dll", "libslirp-0.dll", "r8Brain.dll")) {
        $srcReq = Join-Path $RuntimeDir $reqRt
        if (-not (Test-Path $srcReq)) {
            throw "Missing WHP runtime binary: $srcReq"
        }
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

    # 3d. Read-only Android 17 OS image & template userdata.img (strictly excluding adb.exe / apks)
    $StageImages = Join-Path $StageDir "images"
    New-Item -ItemType Directory -Force -Path $StageImages | Out-Null
    foreach ($imgFile in @("kernel", "initrd.img", "kernel-cmdline.txt", "os.img", "userdata.img", "manifest.txt", "SHA256SUMS")) {
        $srcImg = Join-Path $ImageDir $imgFile
        if (-not (Test-Path $srcImg)) {
            throw "Missing required WHP image file: $srcImg"
        }
        Copy-OrHardlink $srcImg (Join-Path $StageImages $imgFile)
    }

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
    }
    $outObj | ConvertTo-Json -Compress
} finally {
    if (Test-Path $StageDir) {
        Remove-Item -LiteralPath $StageDir -Recurse -Force -ErrorAction SilentlyContinue
    }
}

# setup-toolchain.ps1 — native Windows toolchain bootstrap for the AltAWR
# MSI build on altawr-win-dev (Windows Server 2019).
#
# NO MSYS2/pacman/bash anywhere in this chain: this VM's virtual CPUID is
# broken for the msys2 runtime (XSAVE advertised without OSXSAVE, so every
# fork() crashes the 3.6.x runtime) — see msi-evidence CPUID notes and the
# documented fallback fix-msys2-runtime-osxsave.ps1. The native kit
# bypasses the issue entirely: standalone zips + aqtinstall only.
#
# Two delivery paths per component (per-component, idempotent):
#   1. OFFLINE BUNDLE (preferred if present):
#      C:\Work\AltAwr\offline-bundle\  — prepared on the notebook and
#      scp'd over the tunnel (mirror-independent, reusable for future VM
#      reinstalls; layout documented in README.md §7):
#        Qt\6.9.3\mingw_64\...        prebuilt Qt kit (aqt-extracted)
#        Qt\Tools\mingw1310\...       paired MinGW-w64 13.1.0 compiler
#        7zr.exe                      7-Zip standalone console
#        cmake\cmake-4.5.1-windows-x86_64.zip
#        ninja\ninja-win.zip
#        dotnet\dotnet-sdk-8.0.428-win-x64.zip
#        ccache\ccache-4.14.4-windows-x86_64.zip
#        nuget\wix.4.0.6.nupkg, nuget\wixtoolset.ui.wixext.4.0.6.nupkg
#        ngspice-46_64.7z             consumed by build-msi.ps1
#   2. DOWNLOAD (fallback): standalone aqt_x64.exe against a mirror LIST
#      (tuna -> bfsu -> download.qt.io; mirror health changes —
#      download.qt.io is last, not only) + pinned GitHub/dotnet URLs.
#
# Usage (elevated PowerShell; *> redirect captures everything):
#   powershell -ExecutionPolicy Bypass -File setup-toolchain.ps1 *> msi-evidence\setup-toolchain.log
#
# Full-functionality kit (the DEFAULT since 17.12.2026 — user directive
# "дефолтная сборка — полная"): steps 6b-6e always add what build-msi.ps1's
# -DALTAWR_ENABLE_NLOPT=ON / -DALTAWR_ENABLE_PAGMO=ON /
# -DALTAWR_WITH_SOLVER_OPENBLAS=ON configure needs (see build-msi.ps1).
# -MinimalFunctionality (or the machine env ALTAWR_MSI_MINIMAL=1) opts out
# and provisions exactly the kit of the previous windows; the legacy
# -FullFunctionality switch / ALTAWR_MSI_FULL=1 are accepted and now just
# mean the default.
#   C:\tools\boost     Boost 1.86.0 headers + static Boost.Serialization (b2)
#   C:\tools\tbb        oneTBB 2021.13.0, static (CMake)
#   C:\tools\openblas   OpenBLAS 0.3.28, static single-thread C LAPACK (CMake)
#   <Tmp>\full-src      the pinned NLopt 2.10.0 / pagmo 2.20.0 clones the
#                       fork's FetchContent consumes through
#                       FETCHCONTENT_SOURCE_DIR_<NAME> (the certified docker
#                       gate's recipe)
# No prebuilt binaries exist for THIS kit's ABI (Qt's paired MinGW-w64 13.1.0
# is msvcrt + posix threads; today's MSYS2 packages are UCRT / GCC 15), so
# the kit's own compiler builds everything. Every step is idempotent.
param(
    # FULL is the DEFAULT since 17.12.2026 (user directive: "дефолтная сборка —
    # полная"); -MinimalFunctionality / ALTAWR_MSI_MINIMAL=1 opts out. The
    # legacy -FullFunctionality switch / ALTAWR_MSI_FULL=1 are accepted and
    # now just mean the default.
    [switch]$MinimalFunctionality = ($env:ALTAWR_MSI_MINIMAL -eq '1'),
    [switch]$FullFunctionality
)
$FullFunctionality = -not $MinimalFunctionality
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$ToolsDir = "C:\tools"
$QtDir = "C:\Qt"
$DotnetDir = "C:\dotnet"
$Tmp = "C:\Work\AltAwr\toolchain-dl"
$Offline = "C:\Work\AltAwr\offline-bundle"
$QT_VERSION = "6.9.3"
$QT_ARCH = "win64_mingw"
$MINGW_TOOL_VER = "13.1.0-202407240918"
$MINGW_TOOL_PKG = "tools_mingw1310"
$CMAKE_VER = "4.5.1"
$NINJA_VER = "1.13.2"
$DOTNET_VER = "8.0.428"
$WIX_VER = "4.0.6"
# 4.14.4 = the latest official ccache release (toolchain law: identical build-tool
# versions on Linux and Windows, newest common version). The former 3.7.12 pin was a
# workaround for the cloud VM, where the 4.x binaries crash with STATUS_ILLEGAL_INSTRUCTION
# when hashing (blake3 SIMD dispatch against a broken virtual CPUID - the msys2 XSAVE class
# of problem); on the physical build host (Xeon) 4.14.4 passes the probe: cold miss, then a
# direct cache hit. Newer releases name the asset ccache-<ver>-windows-x86_64.zip (older:
# -windows-64.zip).
$CCACHE_VER = "4.14.4"
# The SuiteSparse KLU set is NOT downloaded: it is vendored into the fork
# (third-party\suitesparse next to this script — VENDOR-NOTE.md has the
# pin/provenance). This variable is only the install prefix.
$SSPrefix = "C:\tools\suitesparse"
# Persistent compile cache for the fast MSI rebuild (build-msi.ps1 points
# CMAKE_{C,CXX}_COMPILER_LAUNCHER at ccache; the dir survives VM reboots
# and is reused across builds — only the first post-wave build is cold).
$CcacheDir = "C:\Work\AltAwr\.ccache"
$QtBases = @(
    "https://mirrors.tuna.tsinghua.edu.cn/qt/",
    "https://mirrors.bfsu.edu.cn/qt/",
    "https://download.qt.io/"
)
$MingwToolUrls = $QtBases | ForEach-Object {
    ($_ -replace "/$", "") +
    "/online/qtsdkrepository/windows_x86/desktop/tools_mingw1310/qt.tools.win64_mingw1310/$MINGW_TOOL_VER" +
    "mingw1310.7z"
}

New-Item -ItemType Directory -Force -Path $ToolsDir, $Tmp | Out-Null

function Step($msg) { Write-Host "[setup-toolchain] $msg" }
# aqt mirror walk: ONE base per attempt (aqt's flag is lowercase -b/--base;
# repeated -b in one invocation is unverified), first mirror that succeeds
# wins.
function Invoke-Aqt([string[]]$AqtArgs) {
    foreach ($b in $QtBases) {
        Step "aqt -b $b : $($AqtArgs -join ' ')"
        & $AqtExe @AqtArgs -b $b
        if ($LASTEXITCODE -eq 0) { return $true }
        Step "aqt failed with base $b (exit $LASTEXITCODE) — next mirror"
    }
    return $false
}
function Get-File($url, $out) {
    Step "GET $url"
    curl.exe -sSL --retry 3 --retry-delay 5 -o $out $url
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $out)) { throw "download failed: $url" }
}
# prefer the offline bundle, fall back to the URL
function Get-FileOrBundle($bundleRel, $url, $out) {
    $b = Join-Path $Offline $bundleRel
    if (Test-Path $b) {
        Step "offline bundle: $bundleRel"
        Copy-Item $b $out -Force
        return
    }
    Get-File $url $out
}
function Copy-Tree($from, $to) {
    Step "copy tree $from -> $to"
    # robocopy exit codes 0-7 are success; >= 8 is an error
    robocopy $from $to /E /NFL /NDL /NJH /NJS /NP | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed ($LASTEXITCODE): $from -> $to" }
}

# ---- 1. 7zr.exe ------------------------------------------------------------
$7zr = Join-Path $ToolsDir "7zr.exe"
if (-not (Test-Path $7zr)) {
    Get-FileOrBundle "7zr.exe" "https://www.7-zip.org/a/7zr.exe" $7zr
} else { Step "7zr.exe already present" }

# ---- 2a. CMake zip ----------------------------------------------------------
$CmakeRoot = Join-Path $ToolsDir "cmake"
if (-not (Test-Path "$CmakeRoot\bin\cmake.exe")) {
    $zip = Join-Path $Tmp "cmake-$CMAKE_VER-windows-x86_64.zip"
    Get-FileOrBundle "cmake\cmake-$CMAKE_VER-windows-x86_64.zip" `
        "https://github.com/Kitware/CMake/releases/download/v$CMAKE_VER/cmake-$CMAKE_VER-windows-x86_64.zip" $zip
    Step "expanding CMake"
    Remove-Item "$ToolsDir\cmake-tmp" -Recurse -Force -ErrorAction SilentlyContinue
    Expand-Archive $zip "$ToolsDir\cmake-tmp" -Force
    Move-Item "$ToolsDir\cmake-tmp\cmake-$CMAKE_VER-windows-x86_64" $CmakeRoot
    Remove-Item "$ToolsDir\cmake-tmp" -Recurse -Force -ErrorAction SilentlyContinue
} else { Step "CMake already present" }

# ---- 2b. Ninja zip ----------------------------------------------------------
$NinjaDir = Join-Path $ToolsDir "ninja"
if (-not (Test-Path "$NinjaDir\ninja.exe")) {
    Get-FileOrBundle "ninja\ninja-win.zip" `
        "https://github.com/ninja-build/ninja/releases/download/v$NINJA_VER/ninja-win.zip" (Join-Path $Tmp "ninja-win.zip")
    New-Item -ItemType Directory -Force -Path $NinjaDir | Out-Null
    Expand-Archive (Join-Path $Tmp "ninja-win.zip") $NinjaDir -Force
} else { Step "Ninja already present" }

# ---- 2c. ccache zip (the fast-rebuild compile cache) ------------------------
# Native Windows binary — no msys2 runtime, nothing forks; the PIN (3.7.12,
# the last pre-Rust build) exists because the 4.x Rust binaries crash on this
# VM — see the note at $CCACHE_VER.
$CcacheDirTools = Join-Path $ToolsDir "ccache"
$ccacheOk = $false
if (Test-Path "$CcacheDirTools\ccache.exe") {
    $have = (& "$CcacheDirTools\ccache.exe" --version | Select-Object -First 1)
    if ($have -eq "ccache version $CCACHE_VER") { $ccacheOk = $true }
    else { Step "ccache present as \"$have\" but the pin is $CCACHE_VER - replacing" }
}
if (-not $ccacheOk) {
    Get-FileOrBundle "ccache\ccache-$CCACHE_VER-windows-x86_64.zip" `
        "https://github.com/ccache/ccache/releases/download/v$CCACHE_VER/ccache-$CCACHE_VER-windows-x86_64.zip" `
        (Join-Path $Tmp "ccache-$CCACHE_VER-windows-x86_64.zip")
    New-Item -ItemType Directory -Force -Path $CcacheDirTools | Out-Null
    Step "expanding ccache $CCACHE_VER"
    # the release zip nests everything under a versioned top-level dir
    Remove-Item "$ToolsDir\ccache-tmp" -Recurse -Force -ErrorAction SilentlyContinue
    Expand-Archive (Join-Path $Tmp "ccache-$CCACHE_VER-windows-x86_64.zip") "$ToolsDir\ccache-tmp" -Force
    Copy-Item "$ToolsDir\ccache-tmp\ccache-$CCACHE_VER-windows-x86_64\ccache.exe" $CcacheDirTools -Force
    Remove-Item "$ToolsDir\ccache-tmp" -Recurse -Force -ErrorAction SilentlyContinue
} else { Step "ccache already present" }
New-Item -ItemType Directory -Force -Path $CcacheDir | Out-Null
[Environment]::SetEnvironmentVariable("CCACHE_DIR", $CcacheDir, "Machine")

# ---- 3a. aqt standalone (needed only for the download path) ------------------
$AqtExe = Join-Path $ToolsDir "aqt_x64.exe"
if (-not (Test-Path $AqtExe)) {
    Get-File "https://github.com/miurahr/aqtinstall/releases/download/v3.3.0/aqt_x64.exe" $AqtExe
} else { Step "aqt already present" }

# ---- 3b. Qt $QT_VERSION win64_mingw ------------------------------------------
$QtFound = Get-ChildItem "$QtDir\$QT_VERSION" -Directory -ErrorAction SilentlyContinue |
    Where-Object { Test-Path (Join-Path $_.FullName "bin\qmake.exe") }
if (-not $QtFound) {
    $bundleQt = Join-Path $Offline "Qt\$QT_VERSION"
    if (Test-Path "$bundleQt\mingw_64\bin\qmake.exe") {
        Step "offline bundle: Qt $QT_VERSION tree"
        New-Item -ItemType Directory -Force -Path "$QtDir\$QT_VERSION" | Out-Null
        Copy-Tree "$bundleQt" "$QtDir\$QT_VERSION"
    } else {
        Step "aqt: install Qt $QT_VERSION $QT_ARCH + qtcharts (mirror list: tuna -> bfsu -> download.qt.io)"
        # -m qtcharts: the AltAWR plot platform module (the W-F slice; the
        # addon archive qt.qt6.<ver>.addons.qtcharts.win64_mingw exists for
        # the supported Qt kits — verified for 6.9.3 in the online SDK
        # repository). The offline-bundle path above stays valid either
        # way: a bundle Qt tree prepared with this line carries the
        # module, and a pre-qtcharts bundle keeps working — the fork's
        # plot factories fall back to the native RectDiagram panels when
        # the module is absent at build time (the ALTAWR_QTCHARTS option
        # auto-disables). Coordinate with build-msi.ps1's windeployqt
        # pass: it picks Qt6Charts.dll up from the kit automatically.
        if (-not (Invoke-Aqt @("install-qt", "windows", "desktop", $QT_VERSION,
                               $QT_ARCH, "--modules", "qtcharts",
                               "--outputdir", $QtDir))) {
            throw "aqt install-qt failed on every configured mirror"
        }
    }
} else { Step "Qt $QT_VERSION already present" }
$QtBin = (Get-ChildItem "$QtDir\$QT_VERSION" -Directory |
    Where-Object { Test-Path (Join-Path $_.FullName "bin\qmake.exe") } |
    Select-Object -First 1).FullName
if (-not $QtBin) { throw "Qt kit not found under $QtDir after install" }

# ---- 3c. paired MinGW-w64 13.1.0 (the compiler Qt's mingw kits target) -------
$gcc = Get-ChildItem "$QtDir\Tools" -Recurse -Filter gcc.exe -ErrorAction SilentlyContinue |
    Where-Object { $_.DirectoryName -like "*\bin" } | Select-Object -First 1
if (-not $gcc) {
    $bundleMingw = Get-ChildItem (Join-Path $Offline "Qt\Tools") -Directory -ErrorAction SilentlyContinue |
        Where-Object { Test-Path (Join-Path $_.FullName "bin\gcc.exe") } |
        Select-Object -First 1
    if ($bundleMingw) {
        Step "offline bundle: MinGW tool ($($bundleMingw.Name))"
        New-Item -ItemType Directory -Force -Path "$QtDir\Tools" | Out-Null
        Copy-Tree $bundleMingw.FullName "$QtDir\Tools\$($bundleMingw.Name)"
    } else {
        Step "aqt: install MinGW tool (mirror list)"
        # aqt v3 CLI: install-tool <host> <target> <tool_name> <tool_variant>
        Invoke-Aqt @("install-tool", "windows", "desktop",
                     $MINGW_TOOL_PKG, "qt.tools.win64_mingw1310",
                     "--outputdir", $QtDir) | Out-Null
        if (-not (Get-ChildItem "$QtDir\Tools" -Recurse -Filter gcc.exe -ErrorAction SilentlyContinue |
                Where-Object { $_.DirectoryName -like "*\bin" })) {
            Step "aqt tool failed on every mirror — direct archive fallback (mirror list)"
            $ok = $false
            foreach ($u in $MingwToolUrls) {
                try { Get-File $u (Join-Path $Tmp "mingw1310.7z"); $ok = $true; break } catch { Step "mirror failed: $u" }
            }
            if (-not $ok) { throw "all MinGW tool sources failed" }
            & $7zr x -y -o"$QtDir\Tools" (Join-Path $Tmp "mingw1310.7z") | Out-Null
        }
    }
    $gcc = Get-ChildItem "$QtDir\Tools" -Recurse -Filter gcc.exe -ErrorAction SilentlyContinue |
        Where-Object { $_.DirectoryName -like "*\bin" } | Select-Object -First 1
}
if (-not $gcc) { throw "MinGW gcc.exe not found under $QtDir\Tools" }
$MingwBin = $gcc.DirectoryName

# ---- 4. .NET SDK + WiX v4 (pinned) --------------------------------------------
if (-not (Test-Path "$DotnetDir\dotnet.exe")) {
    $zip = Join-Path $Tmp "dotnet-sdk-$DOTNET_VER-win-x64.zip"
    Get-FileOrBundle "dotnet\dotnet-sdk-$DOTNET_VER-win-x64.zip" `
        "https://builds.dotnet.microsoft.com/dotnet/Sdk/$DOTNET_VER/dotnet-sdk-$DOTNET_VER-win-x64.zip" $zip
    New-Item -ItemType Directory -Force -Path $DotnetDir | Out-Null
    Step "expanding .NET SDK"
    Expand-Archive $zip $DotnetDir -Force
} else { Step ".NET SDK already present" }
$env:DOTNET_ROOT = $DotnetDir
$env:PATH = "$DotnetDir;$env:PATH"
[Environment]::SetEnvironmentVariable("DOTNET_ROOT", $DotnetDir, "Machine")

$wix = Join-Path $env:USERPROFILE ".dotnet\tools\wix.exe"
$NugetSource = Join-Path $Offline "nuget"
if (-not (Test-Path $wix)) {
    Step "dotnet tool install wix@$WIX_VER (pinned; offline nuget source if bundled)"
    $installArgs = @("tool", "install", "--global", "wix", "--version", $WIX_VER)
    if (Test-Path (Join-Path $NugetSource "wix.$WIX_VER.nupkg")) {
        $installArgs += @("--add-source", $NugetSource)
    }
    & "$DotnetDir\dotnet.exe" @installArgs
    if ($LASTEXITCODE -ne 0) { throw "wix tool install failed" }
} else { Step "wix tool already installed" }
& $wix extension list --global 2>&1 | Out-String -Stream | Select-String -SimpleMatch "WixToolset.UI.wixext/$WIX_VER"
if (-not $?) {
    Step "wix extension add WixToolset.UI.wixext@$WIX_VER (pinned)"
    # wix reads the standard NuGet configuration: for the offline path a
    # nuget.config pointing at the bundle is installed first
    if (Test-Path (Join-Path $NugetSource "wixtoolset.ui.wixext.$WIX_VER.nupkg")) {
        Step "offline nuget config -> $NugetSource"
        New-Item -ItemType Directory -Force -Path "$env:APPDATA\NuGet" | Out-Null
        @"
<?xml version="1.0" encoding="utf-8"?>
<configuration>
  <packageSources>
    <clear />
    <add key="offline-bundle" value="$NugetSource" />
    <add key="nuget.org" value="https://api.nuget.org/v3/index.json" />
  </packageSources>
</configuration>
"@ | Out-File "$env:APPDATA\NuGet\NuGet.Config" -Encoding utf8
    }
    & $wix extension add --global WixToolset.UI.wixext --version $WIX_VER 2>&1 | Select-Object -Last 2
    # "already installed" is fine; a hard failure surfaces at wix build time
}

# ---- 5. host tools for qucsator_rf (flex/bison/gperf/dos2unix) --------------
# qucsator_rf: find_package(FLEX 2.5.9 REQUIRED), find_package(BISON 2.4
# REQUIRED), find_program(GPERF_TOOL gperf) and a dos2unix call on the
# WIN32 branch — upstream CI installs them via the msys2 package list; the
# native kit carries them explicitly (versions/digests recorded in
# msi-evidence/hosttools-provenance.txt on the VM).
$WfbDir = "C:\tools\winflexbison"
if (-not (Test-Path "$WfbDir\win_flex.exe")) {
    Get-FileOrBundle "winflexbison\win_flex_bison-2.5.26.zip" `
        "https://github.com/lexxmark/winflexbison/releases/download/v2.5.26/win_flex_bison-2.5.26.zip" `
        (Join-Path $Tmp "win_flex_bison-2.5.26.zip")
    New-Item -ItemType Directory -Force -Path $WfbDir | Out-Null
    Expand-Archive (Join-Path $Tmp "win_flex_bison-2.5.26.zip") $WfbDir -Force
} else { Step "winflexbison already present" }

$GperfDir = "C:\tools\gperf"
if (-not (Test-Path "$GperfDir\gperf.exe")) {
    # GNU gperf 3.3 as the MSYS2 ucrt64 package (native build, GPG-verified
    # by MSYS2 on first use; sha256 d502483b… in the provenance record).
    $pkg = Join-Path $Tmp "mingw-w64-ucrt-x86_64-gperf-3.3-1-any.pkg.tar.zst"
    Get-FileOrBundle "gperf\mingw-w64-ucrt-x86_64-gperf-3.3-1-any.pkg.tar.zst" `
        "https://repo.msys2.org/mingw/ucrt64/mingw-w64-ucrt-x86_64-gperf-3.3-1-any.pkg.tar.zst" $pkg
    New-Item -ItemType Directory -Force -Path $GperfDir | Out-Null
    # bsdtar (Windows tar) reads zstd; extract into a scratch and take bin/
    tar --zstd -xf $pkg -C "$GperfDir-tmp"
    if ($LASTEXITCODE -ne 0) { throw "gperf package extraction failed (tar --zstd)" }
    Copy-Item "$GperfDir-tmp\ucrt64\bin\gperf.exe" $GperfDir -Force
    # app-local runtime DLLs: the kit's own runtime (the gperf build's ABI)
    foreach ($d in @("libstdc++-6.dll", "libgcc_s_seh-1.dll", "libwinpthread-1.dll")) {
        Copy-Item (Join-Path $MingwBin $d) $GperfDir -Force -ErrorAction SilentlyContinue
    }
    Remove-Item "$GperfDir-tmp" -Recurse -Force -ErrorAction SilentlyContinue
} else { Step "gperf already present" }

$D2uDir = "C:\tools\dos2unix"
if (-not (Test-Path "$D2uDir\dos2unix.exe")) {
    Get-FileOrBundle "dos2unix\dos2unix-7.5.8-win64.zip" `
        "https://downloads.sourceforge.net/project/dos2unix/dos2unix/7.5.8/dos2unix-7.5.8-win64.zip" `
        (Join-Path $Tmp "dos2unix-7.5.8-win64.zip")
    New-Item -ItemType Directory -Force -Path $D2uDir | Out-Null
    Expand-Archive (Join-Path $Tmp "dos2unix-7.5.8-win64.zip") $D2uDir -Force
    # the zip carries dos2unix.exe at its root (checked 7.5.8); if nested,
    # take the first dos2unix.exe found
    if (-not (Test-Path "$D2uDir\dos2unix.exe")) {
        $d2u = Get-ChildItem $D2uDir -Recurse -Filter dos2unix.exe | Select-Object -First 1
        if ($d2u) { Copy-Item $d2u.FullName $D2uDir -Force }
    }
} else { Step "dos2unix already present" }

# ---- 6. SuiteSparse KLU from the vendored fork tree (solver backend klu) ----
# The `klu` MNA solver backend of the altawr core (S9/S sparse-default REV 2)
# needs libklu + libbtf/libamd/libcolamd/libsuitesparseconfig. The sources
# are VENDORED in the fork (third-party\suitesparse — unmodified SuiteSparse
# 7.6.1 minimal set, VENDOR-NOTE.md) so nothing is fetched here: CMake builds
# five static libs into C:\tools\suitesparse and build-msi.ps1 points
# CMAKE_PREFIX_PATH at that prefix (the fork's and the core's find blocks
# look for klu.h + libklu.a + the companions; static libs -> no extra DLLs
# in the MSI payload). Idempotent: rebuilt only when libklu.a is missing.
$SSSrc = Join-Path $PSScriptRoot "third-party\suitesparse"
if (-not (Test-Path "$SSSrc\CMakeLists.txt")) {
    throw "vendored SuiteSparse tree not found at $SSSrc (run from the fork's contrib\AltAWR-MSI)"
}
if (-not (Test-Path "$SSPrefix\lib\libklu.a")) {
    Step "building vendored SuiteSparse KLU set -> $SSPrefix"
    $SSBuild = "C:\Work\AltAwr\toolchain-dl\suitesparse-build"
    Remove-Item $SSBuild -Recurse -Force -ErrorAction SilentlyContinue
    & "$CmakeRoot\bin\cmake.exe" -S $SSSrc -B $SSBuild -G Ninja `
        -DCMAKE_MAKE_PROGRAM="$NinjaDir\ninja.exe" `
        -DCMAKE_BUILD_TYPE=Release `
        -DCMAKE_INSTALL_PREFIX="$SSPrefix"
    if ($LASTEXITCODE -ne 0) { throw "suitesparse configure failed" }
    & "$CmakeRoot\bin\cmake.exe" --build $SSBuild
    if ($LASTEXITCODE -ne 0) { throw "suitesparse build failed" }
    & "$CmakeRoot\bin\cmake.exe" --install $SSBuild
    if ($LASTEXITCODE -ne 0) { throw "suitesparse install failed" }
    Remove-Item $SSBuild -Recurse -Force -ErrorAction SilentlyContinue
} else { Step "SuiteSparse KLU prefix already present ($SSPrefix)" }

# ---- 6b-6e. Full-functionality prefixes (default ON; -MinimalFunctionality opts out) --------
# See the header. Each step is skipped when its installed artifact exists.
if ($FullFunctionality) {
    $env:PATH = "$MingwBin;$CmakeRoot\bin;$NinjaDir;$env:PATH"
    $Cmake = "$CmakeRoot\bin\cmake.exe"
    $Ninja = "$NinjaDir\ninja.exe"
    $Jobs = [Environment]::ProcessorCount
    $FullSrc = Join-Path $Tmp "full-src"
    New-Item -ItemType Directory -Force -Path $FullSrc | Out-Null
    # PS 5.1: a `2>&1`/`*>` redirection of a native command turns its first
    # stderr line into a terminating NativeCommandError under Stop - every
    # redirected native call below runs under Continue, the exit code is the
    # verdict and the full output goes to a per-step log next to the archive.
    function Invoke-NativeLogged([string]$log, [scriptblock]$run, [string]$what) {
        $prev = $ErrorActionPreference
        $ErrorActionPreference = 'Continue'
        try { & $run *> $log } finally { $ErrorActionPreference = $prev }
        if ($LASTEXITCODE -ne 0) { throw "$what failed (exit $LASTEXITCODE), see $log" }
    }

    # ---- 6b. Boost 1.86.0: headers + the static Boost.Serialization ------
    # find_package(Boost COMPONENTS serialization) of the pagmo configure.
    # b2 (the official build) with the kit's gcc; link=static (no Boost DLL
    # in the payload), runtime-link=shared (the suite links libstdc++-6.dll
    # dynamically, like every Qt exe in the bundle). The archive hash is the
    # official one (archives.boost.io/release/1.86.0/source/boost_1_86_0.7z.json).
    $BoostPrefix = "$ToolsDir\boost"
    $BOOST_VER = "1.86.0"
    $BOOST_SHA256 = "413ee9d5754d0ac5994a3bf70c3b5606b10f33824fdd56cf04d425f2fc6bb8ce"
    $BoostArc = Join-Path $Tmp "boost_1_86_0.7z"
    $BoostSrc = Join-Path $Tmp "boost_1_86_0"
    $BoostStamp = Join-Path $BoostPrefix "altawr-boost.stamp"
    if ((Test-Path $BoostStamp) -and
        @(Get-ChildItem "$BoostPrefix\lib" -Filter "libboost_serialization*.a" -ErrorAction SilentlyContinue).Count -gt 0) {
        Step "Boost $BOOST_VER prefix already present ($BoostPrefix)"
    } else {
        if (-not (Test-Path $BoostArc)) {
            Get-File "https://archives.boost.io/release/$BOOST_VER/source/boost_1_86_0.7z" $BoostArc
        }
        $h = (Get-FileHash $BoostArc -Algorithm SHA256).Hash.ToLower()
        if ($h -ne $BOOST_SHA256) {
            Remove-Item $BoostArc -Force
            throw "boost archive sha256 mismatch ($h != $BOOST_SHA256) - deleted, rerun"
        }
        Step "boost_1_86_0.7z sha256 ok ($BOOST_SHA256)"
        if (-not (Test-Path "$BoostSrc\bootstrap.bat")) {
            Remove-Item $BoostSrc -Recurse -Force -ErrorAction SilentlyContinue
            Step "extracting Boost -> $BoostSrc"
            & $7zr x -y -o"$Tmp" $BoostArc | Out-Null
            if ($LASTEXITCODE -ne 0) { throw "boost extraction failed" }
        }
        $b2Log = Join-Path $Tmp "boost-build.log"
        if (-not (Test-Path "$BoostSrc\b2.exe")) {
            Step "boost bootstrap (toolset gcc = the kit's compiler)"
            Push-Location $BoostSrc
            try { Invoke-NativeLogged $b2Log { cmd.exe /c "bootstrap.bat gcc" } "boost bootstrap" }
            finally { Pop-Location }
        }
        Step "b2: --with-serialization link=static runtime-link=shared -j$Jobs -> $BoostPrefix (log: $b2Log)"
        Push-Location $BoostSrc
        try {
            Invoke-NativeLogged $b2Log {
                & "$BoostSrc\b2.exe" "--prefix=$BoostPrefix" "--with-serialization" "toolset=gcc" `
                    "variant=release" "link=static" "runtime-link=shared" "threading=multi" `
                    "architecture=x86" "address-model=64" "-j$Jobs" "install"
            } "boost build"
        } finally { Pop-Location }
        $bser = @(Get-ChildItem "$BoostPrefix\lib" -Filter "libboost_serialization*.a")
        if ($bser.Count -eq 0) { throw "libboost_serialization not installed under $BoostPrefix\lib" }
        "boost $BOOST_VER archive sha256 $BOOST_SHA256 lib $($bser[0].Name)" | Set-Content $BoostStamp -Encoding ascii
        Step "Boost installed: $($bser[0].FullName)"
    }

    # ---- 6c. oneTBB 2021.13.0, static --------------------------------------
    # find_package(TBB REQUIRED) of the pagmo configure (config mode: the
    # oneTBB CMake package). Static so the payload carries no tbb12.dll.
    $TbbPrefix = "$ToolsDir\tbb"
    $TBB_VER = "2021.13.0"
    $TBB_SHA256 = "3ad5dd08954b39d113dc5b3f8a8dc6dc1fd5250032b7c491eb07aed5c94133e1"
    $TbbArc = Join-Path $Tmp "oneTBB-$TBB_VER.tar.gz"
    $TbbSrc = Join-Path $FullSrc "oneTBB-$TBB_VER"
    if (-not (Test-Path "$TbbPrefix\lib\cmake\TBB\TBBConfig.cmake")) {
        if (-not (Test-Path $TbbArc)) {
            Get-File "https://github.com/oneapi-src/oneTBB/archive/refs/tags/v$TBB_VER.tar.gz" $TbbArc
        }
        $h = (Get-FileHash $TbbArc -Algorithm SHA256).Hash.ToLower()
        if ($h -ne $TBB_SHA256) {
            Remove-Item $TbbArc -Force
            throw "oneTBB archive sha256 mismatch ($h != $TBB_SHA256) - deleted, rerun"
        }
        Step "oneTBB-$TBB_VER.tar.gz sha256 ok ($TBB_SHA256)"
        if (-not (Test-Path "$TbbSrc\CMakeLists.txt")) {
            Remove-Item $TbbSrc -Recurse -Force -ErrorAction SilentlyContinue
            tar -xzf $TbbArc -C $FullSrc
            if ($LASTEXITCODE -ne 0) { throw "oneTBB extraction failed" }
        }
        $TbbBuild = Join-Path $Tmp "tbb-build"
        $tbbLog = Join-Path $Tmp "tbb-build.log"
        Remove-Item $TbbBuild -Recurse -Force -ErrorAction SilentlyContinue
        Step "building oneTBB $TBB_VER (static) -> $TbbPrefix (log: $tbbLog)"
        Invoke-NativeLogged $tbbLog {
            & $Cmake -S $TbbSrc -B $TbbBuild -G Ninja "-DCMAKE_MAKE_PROGRAM=$Ninja" `
                "-DCMAKE_BUILD_TYPE=Release" "-DCMAKE_INSTALL_PREFIX=$TbbPrefix" `
                -DBUILD_SHARED_LIBS=OFF -DTBB_TEST=OFF -DTBB_EXAMPLES=OFF `
                -DTBB_STRICT=OFF -DTBB_ENABLE_IPO=OFF
        } "oneTBB configure"
        Invoke-NativeLogged $tbbLog { & $Cmake --build $TbbBuild --parallel $Jobs } "oneTBB build"
        Invoke-NativeLogged $tbbLog { & $Cmake --install $TbbBuild } "oneTBB install"
        Remove-Item $TbbBuild -Recurse -Force -ErrorAction SilentlyContinue
        if (-not (Test-Path "$TbbPrefix\lib\cmake\TBB\TBBConfig.cmake")) { throw "oneTBB CMake package not installed" }
    } else { Step "oneTBB prefix already present ($TbbPrefix)" }

    # ---- 6d. the pinned NLopt 2.10.0 / pagmo 2.20.0 source clones ---------
    # Consumed by build-msi.ps1 through FETCHCONTENT_SOURCE_DIR_<NAME> (the
    # fork's CMake still asserts the commit), like the certified docker gate.
    function Ensure-PinnedClone([string]$url, [string]$dir, [string]$commit) {
        if (-not (Test-Path "$dir\.git")) {
            Step "git clone $url -> $dir"
            & git clone --quiet $url $dir
            if ($LASTEXITCODE -ne 0) { throw "clone failed: $url" }
        }
        $head = (& git -C $dir rev-parse HEAD).Trim()
        if ($head -ne $commit) {
            Step "git checkout --detach $commit (in $dir)"
            & git -C $dir checkout --detach $commit
            if ($LASTEXITCODE -ne 0) { throw "checkout $commit failed in $dir" }
            $head = (& git -C $dir rev-parse HEAD).Trim()
        }
        if ($head -ne $commit) { throw "HEAD $head != pin $commit in $dir" }
        Step "$(Split-Path $dir -Leaf) @ $head"
    }
    Ensure-PinnedClone "https://github.com/stevengj/nlopt.git" (Join-Path $FullSrc "nlopt-src") `
        "7d04da19236148f9ae9d8dfa470a2264f5d2aa33"
    Ensure-PinnedClone "https://github.com/esa/pagmo2.git" (Join-Path $FullSrc "pagmo-src") `
        "f3f3932ea2bd4fce0aa7a07bb1626561ef8b84b9"

    # ---- 6e. OpenBLAS 0.3.28, static, single-threaded, C LAPACK ----------
    # The dense solver backend (-DALTAWR_WITH_SOLVER_OPENBLAS=ON): cblas.h +
    # f77blas.h + libopenblas. Built by the kit's compiler (the official
    # prebuilt x64 binaries are MSYS2 UCRT builds - a different CRT). No
    # Fortran: LAPACK from the f2c'd C sources (C_LAPACK), NUM_THREADS=1 ->
    # USE_THREAD=0 (no pthread link; the backend pins one thread anyway),
    # TARGET=NEHALEM (SSE4.2, any x86-64 CPU; no runtime kernel dispatch -
    # this VM's CPUID is known to be broken). OpenBLAS declares
    # cmake_minimum_required(VERSION 2.8.5), which CMake 4 refuses: the
    # documented CMAKE_POLICY_VERSION_MINIMUM=3.5 override is scoped to this
    # configure only. ctest/CMakeLists.txt (always added with CBLAS) reads
    # ${CMAKE_Fortran_COMPILER_ID} in an if(): with NOFORTRAN it is empty and
    # current CMake rejects the argument list - a dummy value (GNU, inside
    # the OpenBLAS build tree only) keeps that legacy test well-formed.
    # Optional: a failure here only
    # leaves the backend OFF (build-msi.ps1 auto-detects the prefix).
    $OpenblasPrefix = "$ToolsDir\openblas"
    $OPENBLAS_VER = "0.3.28"
    $OPENBLAS_SHA256 = "f1003466ad074e9b0c8d421a204121100b0751c96fc6fcf3d1456bd12f8a00a1"
    $ObArc = Join-Path $Tmp "OpenBLAS-$OPENBLAS_VER.tar.gz"
    $ObSrc = Join-Path $FullSrc "OpenBLAS-$OPENBLAS_VER"
    if (-not (Test-Path "$OpenblasPrefix\lib\libopenblas.a")) {
        try {
            if (-not (Test-Path $ObArc)) {
                Get-File "https://github.com/OpenMathLib/OpenBLAS/releases/download/v$OPENBLAS_VER/OpenBLAS-$OPENBLAS_VER.tar.gz" $ObArc
            }
            $h = (Get-FileHash $ObArc -Algorithm SHA256).Hash.ToLower()
            if ($h -ne $OPENBLAS_SHA256) {
                Remove-Item $ObArc -Force
                throw "OpenBLAS archive sha256 mismatch ($h != $OPENBLAS_SHA256)"
            }
            Step "OpenBLAS-$OPENBLAS_VER.tar.gz sha256 ok ($OPENBLAS_SHA256)"
            if (-not (Test-Path "$ObSrc\CMakeLists.txt")) {
                Remove-Item $ObSrc -Recurse -Force -ErrorAction SilentlyContinue
                tar -xzf $ObArc -C $FullSrc
                if ($LASTEXITCODE -ne 0) { throw "OpenBLAS extraction failed" }
            }
            $ObBuild = Join-Path $Tmp "openblas-build"
            $obLog = Join-Path $Tmp "openblas-build.log"
            Remove-Item $ObBuild -Recurse -Force -ErrorAction SilentlyContinue
            Step "building OpenBLAS $OPENBLAS_VER (static, 1 thread, C LAPACK, NEHALEM) -> $OpenblasPrefix (log: $obLog)"
            Invoke-NativeLogged $obLog {
                & $Cmake -S $ObSrc -B $ObBuild -G Ninja "-DCMAKE_MAKE_PROGRAM=$Ninja" `
                    "-DCMAKE_BUILD_TYPE=Release" "-DCMAKE_INSTALL_PREFIX=$OpenblasPrefix" `
                    -DBUILD_STATIC_LIBS=ON -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF `
                    -DBUILD_BENCHMARKS=OFF -DNOFORTRAN=ON -DC_LAPACK=ON -DNUM_THREADS=1 `
                    "-DTARGET=NEHALEM" "-DUSE_LOCKING=ON" `
                    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" `
                    "-DCMAKE_Fortran_COMPILER_ID=GNU"
            } "OpenBLAS configure"
            Invoke-NativeLogged $obLog { & $Cmake --build $ObBuild --parallel $Jobs } "OpenBLAS build"
            Invoke-NativeLogged $obLog { & $Cmake --install $ObBuild } "OpenBLAS install"
            Remove-Item $ObBuild -Recurse -Force -ErrorAction SilentlyContinue
            if (-not (Test-Path "$OpenblasPrefix\lib\libopenblas.a")) { throw "libopenblas.a not installed" }
        } catch {
            Step "WARN: OpenBLAS provisioning failed: $($_.Exception.Message) - the openblas solver backend stays OFF"
        }
    } else { Step "OpenBLAS prefix already present ($OpenblasPrefix)" }
    # f77blas.h: OpenBLAS generates it only for NOT NOFORTRAN builds (CMake and
    # Makefile.install alike) and installs it next to openblas_config.h. The
    # altawr openblas backend (src/engine/detail/solver_openblas.cpp) includes
    # it: the stock content (guard + openblas_config.h + common_interface.h)
    # already carries the BLAS and LAPACK Fortran-interface prototypes the
    # backend calls (zgetrf_/zgetrs_), so the kit regenerates exactly the
    # project's recipe. Idempotent: written only when missing.
    $F77Header = Join-Path $OpenblasPrefix "include\openblas\f77blas.h"
    if ((Test-Path "$OpenblasPrefix\lib\libopenblas.a") -and -not (Test-Path $F77Header)) {
        Step "generating f77blas.h -> $F77Header (OpenBLAS Makefile.install recipe)"
        $ci = [IO.File]::ReadAllText((Join-Path $ObSrc "common_interface.h"))
        $text = "#ifndef OPENBLAS_F77BLAS_H`n#define OPENBLAS_F77BLAS_H`n#include `"openblas_config.h`"`n" + $ci + "`n#endif`n"
        [IO.File]::WriteAllText($F77Header, $text, (New-Object Text.ASCIIEncoding))
    }
}

# ---- PATH (Machine, persisted for build-msi.ps1 and future shells) ------------
$entries = @("$CmakeRoot\bin", $NinjaDir, $CcacheDirTools, "$QtBin\bin", $MingwBin,
             $DotnetDir, "$env:USERPROFILE\.dotnet\tools",
             $WfbDir, $GperfDir, $D2uDir)
$machinePath = [Environment]::GetEnvironmentVariable("Path", "Machine")
$added = @()
foreach ($e in $entries) {
    if ($machinePath -notlike "*$e*") { $added += $e }
}
if ($added.Count -gt 0) {
    [Environment]::SetEnvironmentVariable("Path", ($added -join ";") + ";" + $machinePath, "Machine")
    Step "persisted to machine PATH: $($added -join ';')"
}
$env:PATH = ($entries -join ";") + ";" + $env:PATH
$env:CMAKE_PREFIX_PATH = $QtBin

# ---- versions (evidence) -------------------------------------------------------
Write-Host "`n===== toolchain versions ====="
& "$MingwBin\gcc.exe" --version | Select-Object -First 1
if ($FullFunctionality) {
    Write-Host "full-functionality kit: ON by default (-MinimalFunctionality opts out)"
    foreach ($p in @("boost", "tbb", "openblas")) {
        $d = "$ToolsDir\$p"
        Write-Host ("  {0,-9} {1}" -f $p, $(if (Test-Path $d) { "present ($d)" } else { "NOT present" }))
    }
    if (Test-Path "$ToolsDir\boost\altawr-boost.stamp") { Get-Content "$ToolsDir\boost\altawr-boost.stamp" | ForEach-Object { "  $_" } }
    if (Test-Path "$ToolsDir\tbb\include\oneapi\tbb\version.h") {
        Select-String -Path "$ToolsDir\tbb\include\oneapi\tbb\version.h" -Pattern 'define TBB_VERSION_(MAJOR|MINOR) ' | ForEach-Object { "  $($_.Line.Trim())" }
    }
    Get-ChildItem "$ToolsDir\tbb\lib" -ErrorAction SilentlyContinue | ForEach-Object { "  tbb lib: $($_.Name) ($($_.Length) B)" }
    Get-ChildItem "$ToolsDir\openblas\lib" -ErrorAction SilentlyContinue | ForEach-Object { "  openblas lib: $($_.Name) ($($_.Length) B)" }
    Get-ChildItem (Join-Path $Tmp "full-src") -Directory -ErrorAction SilentlyContinue | ForEach-Object { "  pinned source: $($_.Name)" }
} else { Write-Host "default kit (full-functionality prefixes not requested)" }
& "$CmakeRoot\bin\cmake.exe" --version | Select-Object -First 1
& "$NinjaDir\ninja.exe" --version
& "$CcacheDirTools\ccache.exe" --version | Select-Object -First 1
Write-Host "ccache dir: $CcacheDir"
Write-Host "SuiteSparse KLU prefix: $SSPrefix"
& "$QtBin\bin\windeployqt.exe" --version
& "$DotnetDir\dotnet.exe" --version
& $wix --version
& "$WfbDir\win_flex.exe" --version
& "$WfbDir\win_bison.exe" --version
& "$GperfDir\gperf.exe" --version | Select-Object -First 1
& "$D2uDir\dos2unix.exe" -V | Select-Object -First 1
Write-Host "Qt kit: $QtBin"
Write-Host "MinGW:  $MingwBin"
Write-Host "===== done ====="

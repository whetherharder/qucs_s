# build-msi.ps1 — build the Qucs-S AltAWR MSI on Windows (altawr-win-dev)
# with the NATIVE toolchain installed by setup-toolchain.ps1: Qt's paired
# MinGW-w64 13.1.0 compiler + Qt 6.9.3 win64_mingw (aqt kit), CMake/Ninja
# zips, WiX v4 dotnet tool. No MSYS2/pacman/bash anywhere — the VM's
# broken CPUID (XSAVE w/o OSXSAVE crashes the msys2 runtime on fork) is
# bypassed entirely.
#
# Pipeline = a port of upstream ra3xdh/qucs_s deploy.yml (build-windows
# job): build suite -> install to a bundle prefix -> windeployqt -> copy
# the MinGW runtime DLLs the exes import (objdump replaces the CI's ldd)
# -> ngspice 46 64-bit -> InnoSetup misc -> PLUS the slave role:
# statically linked altawr-worker.exe (import-table asserted
# system-DLL-only) -> gen-wxs.py -> wix build (MSI, both roles).
#
# Both compiles go through ccache (setup-toolchain.ps1 installs it;
# CCACHE_DIR=C:\Work\AltAwr\.ccache is persistent VM disk), so a rebuild
# after source churn is the cached-incremental case, not a full cold build.
# The suite is configured with -DALTAWR_WITH_SOLVER_KLU=ON against the
# vendored SuiteSparse prefix (C:\tools\suitesparse, built by
# setup-toolchain.ps1 from the fork's third-party\suitesparse tree): the
# runtime default solver chain then resolves klu on Windows automatically
# (sparse-default REV 2 — no other change needed), and the configure output
# is gated on klu actually being compiled in.
#
# Usage (PowerShell; run AFTER setup-toolchain.ps1 in the same shell or a
# fresh one — the machine PATH has everything):
#   powershell -ExecutionPolicy Bypass -File contrib\AltAWR-MSI\build-msi.ps1 *> msi-evidence\build-msi.log
#
# Full-functionality build (the DEFAULT since 17.12.2026 — user directive
# "дефолтная сборка — полная"): the optional AltAWR backends are compiled in —
# NLopt + pagmo (the whole certified algorithm registry of the Run dialog:
# 14 entries instead of Grid/Random) and the OpenBLAS solver backend — from
# the prefixes setup-toolchain.ps1 provisions by default (Boost.Serialization,
# oneTBB, OpenBLAS) and the pinned NLopt/pagmo clones (FetchContent
# source-dir overrides, the certified docker gate's recipe).
# -MinimalFunctionality (or ALTAWR_MSI_MINIMAL=1) opts out and restores the
# old minimal MSI; the legacy -FullFunctionality switch / ALTAWR_MSI_FULL=1
# are accepted and now just mean the default.
param(
    [string]$Src = "C:\Work\AltAwr\qucs_s",
    # The altawr core rides IN the fork as the altawr-core submodule (user
    # directive 17.12.2026); empty default = $Src\altawr-core below. An
    # explicit -AltawrCore still wins (the certified path-based builds).
    [string]$AltawrCore = "",
    [string]$Work = "C:\Work\AltAwr\msi-build",
    [switch]$MinimalFunctionality = ($env:ALTAWR_MSI_MINIMAL -eq '1'),
    [switch]$FullFunctionality,  # legacy: accepted, the default is already full
    # ngspice 46 is gone from sourceforge (moved to old-releases); 47 is the
    # current release with the same Spice64 layout — the bundle carries it
    [string]$NgspiceUrl = "https://downloads.sourceforge.net/project/ngspice/ng-spice-rework/47/ngspice-47_64.7z"
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
# FULL is the default (user directive 17.12.2026); -MinimalFunctionality opts out.
$FullFunctionality = -not $MinimalFunctionality

$Out = Join-Path $Work "out"
$Bundle = Join-Path $Work "qucs-suite"

# The submodule default (see the param comment): the pinned altawr core is
# the altawr-core submodule of the fork checkout, so a plain
# `git clone --recurse-submodules` + this script is the whole setup.
if (-not $AltawrCore) { $AltawrCore = Join-Path $Src "altawr-core" }

function Say($m) { Write-Host "[build-msi] $m" }
function Die($m) { Write-Host "[build-msi] FAIL: $m" -ForegroundColor Red; exit 1 }
function Get-Tool($name) {
    $c = Get-Command $name -ErrorAction SilentlyContinue
    if (-not $c) { Die "$name not on PATH (run setup-toolchain.ps1 first)" }
    $c.Source
}

if (-not (Test-Path "$Src\qucs") -or -not (Test-Path "$Src\VERSION")) { Die "fork checkout not found at $Src" }
if (-not (Test-Path "$AltawrCore\src\core\qucs_s_importer.hpp")) { Die "altawr core not found at $AltawrCore (src\core\qucs_s_importer.hpp missing)" }

$gccExe = Get-Tool "gcc.exe"
$CmakeExe = Get-Tool "cmake.exe"
$WdqExe = Get-Tool "windeployqt.exe"
$StripExe = Join-Path (Split-Path $gccExe) "strip.exe"
$ObjdumpExe = Join-Path (Split-Path $gccExe) "objdump.exe"
$SevenZr = "C:\tools\7zr.exe"
if (-not (Test-Path $SevenZr)) { Die "7zr.exe missing at C:\tools (run setup-toolchain.ps1)" }
$CcacheExe = Get-Tool "ccache.exe"
# persistent cache dir (setup-toolchain.ps1 persists it as machine env; the
# fallback here keeps a standalone build-msi.ps1 run working too)
if (-not $env:CCACHE_DIR) { $env:CCACHE_DIR = "C:\Work\AltAwr\.ccache" }
# ---- ccache recipe: mirror of the Linux gate (tools/verify_local.sh) ---------------
# The Windows kit pins ccache 4.x (setup-toolchain.ps1 $CCACHE_VER) - the toolchain law:
# the same build-tool versions on Linux and Windows (newest common version). This recipe
# REQUIRES ccache 4.x: 3.7.12 does not know the hash_dir sloppiness key and falls back to
# the REAL compiler for backslash source paths as soon as CCACHE_BASEDIR is set
# ("Unsupported source extension: ." - nothing is cached; measured on the winlan PC).
# The cache keys are pinned to the checkout root exactly like the Linux recipe:
#   - CCACHE_BASEDIR = the source root: paths under it hash RELATIVE, so the keys do not
#     depend on the checkout location (sibling worktrees / a clone at another path share
#     entries instead of missing on "another absolute path");
#   - the compiler's working directory is not hashed. The Linux recipe writes
#     sloppiness = hash_dir; ccache 4.14 does not recognise that key (it parses to an
#     empty list), so the same intent is expressed with the recognised option
#     hash_dir = false (written to ccache.conf; the env form is CCACHE_NOHASHDIR=true -
#     ccache 4 rejects CCACHE_HASHDIR=false). Only configurations with debug info
#     are affected; Release (-O3, no -g) is unchanged.
# Both are exported for the build process tree and persisted in <CCACHE_DIR>\ccache.conf
# (added when absent, like the Linux recipe). NOTE (first use): enabling CCACHE_BASEDIR
# changes the keys of entries primed without it (absolute paths), i.e. the first build
# after the switch re-primes the TUs it compiles - a one-time cost per cache directory.
# No PCH in the project's CMake (nothing to handle).
$CcacheVersion = (& $CcacheExe --version | Select-Object -First 1)
$CcacheMajor = 0
try { $CcacheMajor = [int]((($CcacheVersion -replace '^[^0-9]*', '') -split '[.\s]')[0]) } catch { $CcacheMajor = 0 }
if ($CcacheMajor -lt 4) { Die "ccache 4.x is required by this recipe, found '$CcacheVersion' - run setup-toolchain.ps1 (the Windows kit pins ccache 4.x)" }
$env:CCACHE_BASEDIR = $Src
$env:CCACHE_NOHASHDIR = 'true'   # ccache 4 boolean env form (CCACHE_HASHDIR=false is rejected); the conf line below persists it
$CcacheConf = Join-Path $env:CCACHE_DIR 'ccache.conf'
if (-not (Test-Path $CcacheConf)) {
    New-Item -ItemType Directory -Path $env:CCACHE_DIR -Force | Out-Null
    Set-Content -Path $CcacheConf -Value 'max_size = 5G' -Encoding ASCII
}
if (-not (Select-String -Path $CcacheConf -Pattern '^\s*hash_dir\s*=' -Quiet)) {
    Add-Content -Path $CcacheConf -Value 'hash_dir = false' -Encoding ASCII
}
Say "ccache: $CcacheExe ($CcacheVersion); CCACHE_DIR=$env:CCACHE_DIR; keys: CCACHE_BASEDIR=$env:CCACHE_BASEDIR, hash_dir=false (Linux-gate mirror)"
# per-build evidence: zero the counters now, so the statistics printed after the build
# (step 6b) are THIS build's hit/miss, not the cache directory's lifetime totals
$eapCcache = $ErrorActionPreference
$ErrorActionPreference = 'Continue'
& $CcacheExe --zero-stats 2>$null | Out-Null
$ErrorActionPreference = $eapCcache
$LauncherArgs = @("-DCMAKE_C_COMPILER_LAUNCHER=$CcacheExe",
                  "-DCMAKE_CXX_COMPILER_LAUNCHER=$CcacheExe")
# the vendored SuiteSparse KLU prefix (setup-toolchain.ps1 step 6); prepended
# to the Qt prefix the machine env already carries so find_path/find_library
# resolve klu.h/libklu.a (+ btf/amd/colamd/suitesparseconfig) in both
# configures below
$SSPrefix = "C:\tools\suitesparse"
if (-not (Test-Path "$SSPrefix\lib\libklu.a")) { Die "SuiteSparse KLU prefix missing at $SSPrefix (run setup-toolchain.ps1)" }
$env:CMAKE_PREFIX_PATH = "$SSPrefix;$env:CMAKE_PREFIX_PATH"

# ---- full-functionality dependencies (opt-in) ------------------------------
# -DALTAWR_ENABLE_NLOPT=ON / -DALTAWR_ENABLE_PAGMO=ON make the fork's CMake
# FetchContent the pinned NLopt / pagmo sources and require Boost
# (serialization) + TBB; the sources are handed over as source-dir overrides
# (the fork's CMake still asserts the pinned commits) so the configure never
# depends on the network. OpenBLAS is auto-detected: its prefix, when present,
# turns the dense solver backend on for BOTH roles (the core's and the fork's
# find_path/find_library both scan CMAKE_PREFIX_PATH).
$FullArgs = @()
$FullSrcDir = "C:\Work\AltAwr\toolchain-dl\full-src"
$BoostPrefix = "C:\tools\boost"
$TbbPrefix = "C:\tools\tbb"
$OpenblasPrefix = "C:\tools\openblas"
if ($FullFunctionality) {
    if (-not (Test-Path "$BoostPrefix\lib")) { Die "Boost prefix missing at $BoostPrefix (run setup-toolchain.ps1 — the full kit is the default)" }
    $bser = @(Get-ChildItem "$BoostPrefix\lib" -Filter "libboost_serialization*.a")
    if ($bser.Count -eq 0) { Die "libboost_serialization*.a missing under $BoostPrefix\lib" }
    if (-not (Test-Path "$TbbPrefix\lib\cmake\TBB\TBBConfig.cmake")) { Die "oneTBB CMake package missing at $TbbPrefix (run setup-toolchain.ps1 — the full kit is the default)" }
    foreach ($pair in @(@("nlopt-src", "7d04da19236148f9ae9d8dfa470a2264f5d2aa33"),
                       @("pagmo-src", "f3f3932ea2bd4fce0aa7a07bb1626561ef8b84b9"))) {
        $d = Join-Path $FullSrcDir $pair[0]
        if (-not (Test-Path "$d\CMakeLists.txt")) { Die "pinned source $d missing (run setup-toolchain.ps1 — the full kit is the default)" }
        $h = (& git -C $d rev-parse HEAD).Trim()
        if ($h -ne $pair[1]) { Die "pinned source $d is at $h, expected $($pair[1])" }
    }
    $env:CMAKE_PREFIX_PATH = "$OpenblasPrefix;$TbbPrefix;$BoostPrefix;$env:CMAKE_PREFIX_PATH"
    $FullArgs = @("-DALTAWR_ENABLE_NLOPT=ON",
                  "-DALTAWR_ENABLE_PAGMO=ON",
                  # pagmo's own default is a SHARED library; the fork's CMake
                  # leaves that default alone, so without this the GUI exe would
                  # import libpagmo.dll (observed on the first full build). The
                  # altawr core's own cmake/OptimizationDependencies.cmake pins
                  # the static build - same here: no extra DLL in the payload.
                  "-DPAGMO_BUILD_STATIC_LIBRARY=ON",
                  "-DBOOST_ROOT=$BoostPrefix",
                  "-DBoost_NO_SYSTEM_PATHS=ON",
                  "-DTBB_DIR=$TbbPrefix\lib\cmake\TBB",
                  "-DFETCHCONTENT_SOURCE_DIR_NLOPT=$FullSrcDir\nlopt-src",
                  "-DFETCHCONTENT_SOURCE_DIR_PAGMO_SOURCE=$FullSrcDir\pagmo-src")
    $ob = if (Test-Path "$OpenblasPrefix\lib\libopenblas.a") { "ON ($OpenblasPrefix)" } else { "OFF (prefix not provisioned)" }
    Say "mode: full functionality - ALTAWR_ENABLE_NLOPT=ON, ALTAWR_ENABLE_PAGMO=ON (Boost $BoostPrefix, oneTBB $TbbPrefix, pinned NLopt/pagmo sources in $FullSrcDir); ALTAWR_WITH_SOLVER_OPENBLAS auto -> $ob"
} else {
    Say "mode: default - ALTAWR_ENABLE_NLOPT/PAGMO OFF (Grid/Random only in the Run dialog), solver backends as configured below"
}

$VerFile = (Get-Content "$Src\VERSION" -Raw).Trim()
$MajorMinor = ($VerFile -split "\.")[0..1] -join "."
$Version = "$MajorMinor.99"
$ShortHash = (& git -C $Src log -1 --format=%h).Trim()
$CiVersion = "$Version-altawr-$ShortHash"
$MsiName = "Qucs-S-AltAWR-$CiVersion-win64.msi"
Say "fork=$Src @ $ShortHash, altawr core=$AltawrCore, version=$CiVersion"

# ---- 1. build the suite (Release, Ninja), install into the bundle prefix
Say "cmake configure"
# The fork's own CMakeLists does find_package(ZLIB REQUIRED) as soon as the
# AltAWR bridge is enabled (qucs_altawr_bridge links ZLIB::ZLIB), so the
# suite configure needs the same zlib hints as the worker configure in
# step 6. stderr is kept as text: with ErrorActionPreference=Stop a `2>&1`
# on a native command turns cmake's first warning into a terminating
# NativeCommandError and hides the real diagnostics.
$zlibBundle = "C:\Work\AltAwr\offline-bundle\zlib-mingw"
$suiteArgs = @("-S", $Src, "-B", "$Work\build", "-G", "Ninja",
               "-DCMAKE_BUILD_TYPE=Release",
               "-DCMAKE_INSTALL_PREFIX=$Bundle",
               "-DCI_VERSION=$CiVersion",
               "-DALTAWR_CORE_DIR=$AltawrCore",
               # sparse-default REV 2 on Windows: klu in, the runtime default
               # chain resolves it automatically (klu > openblas > eigen > own)
               "-DALTAWR_WITH_SOLVER_KLU=ON") + $LauncherArgs + $FullArgs
if (Test-Path "$zlibBundle\include\zlib.h") {
    Say "zlib hints from offline bundle: $zlibBundle"
    $suiteArgs += @("-DZLIB_INCLUDE_DIR=$zlibBundle\include",
                    "-DZLIB_LIBRARY=$zlibBundle\lib\libz.a")
}
$ErrorActionPreference = 'Continue'
$cfg = & $CmakeExe @suiteArgs 2>&1 | ForEach-Object { "$_" }
$cfgExit = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
$cfg | Out-File "$Work\configure.log" -Encoding utf8
if ($cfgExit -ne 0) { Die "cmake configure failed (exit $cfgExit), see $Work\configure.log" }
$cfg | Select-Object -Last 5
# gate: the AltAWR bridge must be configured in (qucs/qucs-altawr-bridge.cpp
# compiled into the qucs-s target) — evidence for the master role.
if (-not ($cfg | Select-String -SimpleMatch "AltAWR canonical JSON bridge: enabled")) {
    Die "AltAWR bridge NOT enabled in configure output (ALTAWR_CORE_DIR mismatch?)"
}
# gate: the klu solver backend must be compiled in (ALTAWR_WITH_SOLVER_KLU=ON
# is fail-fast, but assert the reported runtime default chain too — the MSI
# that claims «все изменения» must not silently fall back to own-only).
$SolverLine = $cfg | Select-String "AltAWR bridge solver backends"
if (-not $SolverLine -or
    -not ($SolverLine.Line -match "AltAWR bridge solver backends: own \(always\) \+ [^,]+,[^,]+,(TRUE|True|ON|On|1)\b")) {
    Die "klu solver backend NOT compiled in ($($SolverLine.Line)) — check the vendored SuiteSparse prefix at $SSPrefix"
}
Say "solver backends: $($SolverLine.Line)"
# gate (full functionality): the suite configure must have found the Boost
# serialization component the pagmo adapter links (fail-fast instead of a
# silently reduced algorithm registry)
if ($FullFunctionality) {
    $boostLine = $cfg | Select-String "Found Boost:"
    if (-not $boostLine) { Die "Boost (serialization) NOT found by the suite configure - check $BoostPrefix (setup-toolchain.ps1 — the full kit is the default)" }
    Say "boost: $($boostLine.Line)"
    $nloptSrcLine = $cfg | Select-String "nlopt" | Select-Object -First 3
    $nloptSrcLine | ForEach-Object { Say "configure: $($_.Line)" }
}

Say "cmake build"
& $CmakeExe --build "$Work\build" --parallel
if ($LASTEXITCODE -ne 0) { Die "cmake build exit $LASTEXITCODE" }
# gate (full functionality): the GUI binary of the build tree (unstripped)
# must actually carry the optimizer libraries - the registry table of the
# Run dialog lists all 14 entries regardless, only the linked code makes the
# nlopt/pagmo entries `available`; nm on the symbol table is the proof.
if ($FullFunctionality) {
    $nmExe = Join-Path (Split-Path $gccExe) "nm.exe"
    $prevEap = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    $sym = (& $nmExe "$Work\build\qucs\qucs-s.exe" | Out-String)
    $ErrorActionPreference = $prevEap
    $nloptSym = @([regex]::Matches($sym, '\s[0-9a-f]+\s+[Tt]\s+(nlopt_create|nlopt_set_min_objective|nlopt_optimize|nlopt_set_xtol_rel)\b') |
        ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $pagmoSym = ([regex]::Matches($sym, '\s[0-9a-f]+\s+[Tt]\s+_ZN5pagmo')).Count
    $tbbSym = ([regex]::Matches($sym, '\s[0-9a-f]+\s+[Tt]\s+_ZN3tbb')).Count
    $bserSym = ([regex]::Matches($sym, '\s[0-9a-f]+\s+[Tt]\s+_ZN5boost13serialization')).Count
    $obSym = @([regex]::Matches($sym, '\s[0-9a-f]+\s+[Tt]\s+(zgetrf_|zgetrs_|openblas_set_num_threads|openblas_get_config)\b') |
        ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique)
    $obWant = if (Test-Path "$OpenblasPrefix\lib\libopenblas.a") { 4 } else { 0 }
    if ($obSym.Count -ne $obWant) { Die "openblas solver backend mismatch: nm found $($obSym.Count)/$obWant symbols ($($obSym -join ', '))" }
    if ($nloptSym.Count -lt 4) { Die "nlopt code NOT linked into qucs-s.exe (nm found: $($nloptSym -join ', '))" }
    if ($pagmoSym -lt 10) { Die "pagmo code NOT linked into qucs-s.exe (nm pagmo:: symbols: $pagmoSym)" }
    if ($tbbSym -lt 10) { Die "tbb code NOT linked into qucs-s.exe (nm tbb:: symbols: $tbbSym)" }
    if ($bserSym -lt 10) { Die "boost::serialization code NOT linked into qucs-s.exe (nm symbols: $bserSym)" }
    Say "AltAWR optimization backends: nlopt + pagmo linked into qucs-s.exe (nm: nlopt_* $($nloptSym.Count)/4, pagmo:: $pagmoSym, tbb:: $tbbSym, boost::serialization $bserSym symbols); openblas solver backend: $($obSym.Count)/4 symbols ($($obSym -join ', '))"
    $deps = @(Get-ChildItem "$Work\build\_deps" -Recurse -Include "libnlopt*.a", "libpagmo*.a" -ErrorAction SilentlyContinue | ForEach-Object { "$($_.Name) ($($_.Length) B)" })
    Say "fetched-dependency libraries: $($deps -join ', ')"
}
Say "cmake install"
& $CmakeExe --build "$Work\build" --target install
if ($LASTEXITCODE -ne 0) { Die "cmake install exit $LASTEXITCODE" }
# Full functionality: the FetchContent subprojects (NLopt, pagmo) carry their
# own install() rules, and `--target install` on the superproject executes
# them into the bundle prefix as well - development files (headers, the
# static archives, CMake packages) that must not ship in the product payload
# (observed: libpagmo.a alone is 72 MB). The default build never had them.
if ($FullFunctionality) {
    $devPaths = @("$Bundle\include\pagmo", "$Bundle\lib\cmake\nlopt", "$Bundle\lib\cmake\pagmo",
                  "$Bundle\lib\pkgconfig\nlopt.pc", "$Bundle\lib\libnlopt.a", "$Bundle\lib\libpagmo.a")
    $removed = @()
    foreach ($p in $devPaths) {
        if (Test-Path $p) { Remove-Item $p -Recurse -Force; $removed += $p }
    }
    foreach ($h in @(Get-ChildItem "$Bundle\include" -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -like "nlopt*" })) {
        Remove-Item $h.FullName -Force; $removed += $h.FullName
    }
    Say "payload sweep: removed $($removed.Count) FetchContent development path(s): $((($removed | ForEach-Object { $_.Substring($Bundle.Length + 1) }) -join ', '))"
    # ...and the directories they lived in, when the sweep left them empty
    # (the default payload has no include\, lib\cmake\ or lib\pkgconfig\)
    foreach ($d in @("$Bundle\include", "$Bundle\lib\cmake", "$Bundle\lib\pkgconfig")) {
        if ((Test-Path $d) -and @(Get-ChildItem $d -Force).Count -eq 0) {
            Remove-Item $d -Force; Say "payload sweep: removed the empty directory $($d.Substring($Bundle.Length + 1))"
        }
    }
    $stray = @(Get-ChildItem "$Bundle\lib" -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -eq ".a" }) +
        @(Get-ChildItem "$Bundle\include\pagmo", "$Bundle\lib\cmake\nlopt", "$Bundle\lib\cmake\pagmo" -ErrorAction SilentlyContinue) +
        @(Get-ChildItem "$Bundle\include" -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -like "nlopt*" })
    if ($stray.Count -gt 0) { Die "development files still in the payload: $((($stray | ForEach-Object { $_.FullName.Substring($Bundle.Length + 1) }) -join ', '))" }
    if (Test-Path "$Bundle\bin\libpagmo.dll") { Die "libpagmo.dll in the payload - pagmo was not built static (PAGMO_BUILD_STATIC_LIBRARY)" }
}
Get-ChildItem "$Bundle\bin\*.exe" | ForEach-Object { & $StripExe $_.FullName }

# ---- 2. deploy Qt6 runtime DLLs next to the exes (upstream's exe set/flags)
Say "windeployqt"
foreach ($exe in @("qucs-s.exe", "qucs-sactivefilter.exe", "qucs-sattenuator.exe",
                   "qucs-sfilter.exe", "qucs-spowercombining.exe", "qucs-strans.exe",
                   "qucs-sspar-viewer.exe")) {
    $p = Join-Path "$Bundle\bin" $exe
    if (Test-Path $p) {
        & $WdqExe $p --svg --no-translations --no-system-d3d-compiler --no-network
        if ($LASTEXITCODE -ne 0) { Die "windeployqt failed on $exe" }
    }
}

# ---- 3. copy the non-Qt MinGW runtime DLLs the exes import
#     (upstream CI does ldd on qucs-s.exe; objdump reads the import table)
Say "mingw runtime DLLs"
$mingwBin = Split-Path $gccExe
$dllNames = (& $ObjdumpExe -p "$Bundle\bin\qucs-s.exe") |
    Select-String "DLL Name:" |
    ForEach-Object { ($_.Line -split ":")[-1].Trim() } |
    Sort-Object -Unique
foreach ($dll in $dllNames) {
    if ($dll -like "Qt6*") { continue }
    # NOTE: PowerShell variables are case-insensitive — do NOT name this
    # $src (it would clobber the $Src fork-path param for every later step)
    $dllSrc = Join-Path $mingwBin $dll
    if (Test-Path $dllSrc) {
        Copy-Item $dllSrc "$Bundle\bin\" -Force
        Say "  copied $dll"
    }
}

# ---- 4. ngspice 46 (the default simulator on Windows) — upstream's step
Say "ngspice"
New-Item -ItemType Directory -Force -Path "$Work\ngspice-dl" | Out-Null
$ngArc = "$Work\ngspice-dl\ngspice.7z"
if (-not (Test-Path $ngArc)) {
    # offline bundle first (sourceforge is flaky from some networks)
    $ngBundle = "C:\Work\AltAwr\offline-bundle\ngspice-47_64.7z"
    if (Test-Path $ngBundle) {
        Say "offline bundle: ngspice-47_64.7z"
        Copy-Item $ngBundle $ngArc -Force
    } else {
        curl.exe -sSL --retry 3 --retry-delay 5 -o $ngArc $NgspiceUrl
        if ($LASTEXITCODE -ne 0) { Die "ngspice download failed" }
    }
}
& $SevenZr x -y -o"$Work\ngspice-dl\x" $ngArc | Out-Null
if ($LASTEXITCODE -ne 0) { Die "ngspice extraction failed" }
New-Item -ItemType Directory -Force -Path "$Bundle\lib\ngspice" | Out-Null
foreach ($d in @("bin", "lib", "share")) {
    Copy-Item "$Work\ngspice-dl\x\Spice64\$d" $Bundle -Recurse -Force
}

# ---- 5. misc payload (icons, links, license) — upstream's step
Say "misc"
# guarded so that a re-run does not copy misc\ INTO the existing misc\
# (misc\misc\ nesting on pipeline restarts)
if (-not (Test-Path "$Bundle\misc")) {
    Copy-Item "$Src\contrib\InnoSetup\misc" "$Bundle\misc" -Recurse -Force
}

# ---- 6. the slave role: statically linked altawr-worker.exe
Say "altawr worker"
# The altawr CMakeLists has find_package(ZLIB REQUIRED) at configure (only
# emp_patcher targets link it, not the worker). The native kit has no zlib
# dev files, so the offline bundle carries a static MinGW zlib; hint it.
$workerArgs = @("-S", $AltawrCore, "-B", "$Work\build-worker",
                # Same generator as the suite: without -G, CMake on a machine
                # without Visual Studio falls back to "NMake Makefiles" and
                # dies with "CMAKE_CXX_COMPILER not set, after EnableLanguage"
                # (the MSYS2 default generator is Ninja, which hid this
                # upstream).
                "-G", "Ninja",
                "-DCMAKE_BUILD_TYPE=Release",
                # CMake does NOT seed CMAKE_EXE_LINKER_FLAGS from the
                # environment (verified live: the cache entry stayed empty
                # and the worker imported libstdc++-6.dll); pass it as the
                # -D argument like the bash version did — a single array
                # element survives PowerShell native-arg quoting intact.
                "-DCMAKE_EXE_LINKER_FLAGS=-static -static-libgcc -static-libstdc++",
                # same solver set as the master GUI: klu statically linked
                # (libklu.a et al. from the vendored prefix) — both roles of
                # one MSI present the identical solver backends. The optimizer
                # adapters (NLopt/pagmo) are a master-role concern only: the
                # worker evaluates, it never optimizes.
                # MinGW kit, until the pinned core carries its own fix
                # (altawr vm/mingw-muparserx-cstdint): the core's
                # altawr_muparserx target needs <cstdint> force-included - the
                # vendored mpTypes.h uses int64_t without including it and
                # this kit's libstdc++ does not provide it transitively
                # (suite side: CMakeLists.txt, altawr_fork_muparserx).
                "-DALTAWR_WITH_SOLVER_KLU=ON",
                "-DCMAKE_CXX_FLAGS=-include cstdint") + $LauncherArgs
$zlibBundle = "C:\Work\AltAwr\offline-bundle\zlib-mingw"
if (Test-Path "$zlibBundle\include\zlib.h") {
    Say "zlib hints from offline bundle: $zlibBundle"
    $workerArgs += @("-DZLIB_INCLUDE_DIR=$zlibBundle\include",
                     "-DZLIB_LIBRARY=$zlibBundle\lib\libz.a")
}
$ErrorActionPreference = 'Continue'
$workerCfg = & $CmakeExe @workerArgs 2>&1 | ForEach-Object { "$_" }
$workerCfgExit = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
$workerCfg | Select-Object -Last 3
if ($workerCfgExit -ne 0) { Die "worker configure failed (exit $workerCfgExit)" }
# gate: the worker (slave role) must carry the same solver set as the GUI
$WorkerSolverLine = $workerCfg | Select-String "AltAWR solver backends"
if (-not $WorkerSolverLine -or
    -not ($WorkerSolverLine.Line -match "AltAWR solver backends: own \(always\) \+ [^,]+,[^,]+,(TRUE|True|ON|On|1)\b.*runtime default: (klu|own|eigen|openblas)")) {
    Die "klu solver backend NOT compiled into the worker ($($WorkerSolverLine.Line))"
}
Say "worker solver backends: $($WorkerSolverLine.Line)"
& $CmakeExe --build "$Work\build-worker" --target altawr_worker --parallel
if ($LASTEXITCODE -ne 0) { Die "worker build exit $LASTEXITCODE" }
$workerExe = Get-ChildItem "$Work\build-worker" -Recurse -Filter "altawr-worker.exe" |
    Select-Object -First 1
if (-not $workerExe) { Die "altawr-worker.exe not produced" }
Copy-Item $workerExe.FullName "$Bundle\bin\altawr-worker.exe" -Force
# import-table gate: only system DLLs may be imported (no runtime deps)
$allowed = @("kernel32.dll", "msvcrt.dll", "ws2_32.dll", "advapi32.dll",
             "ucrtbase.dll", "ntdll.dll", "user32.dll")
$imports = (& $ObjdumpExe -p "$Bundle\bin\altawr-worker.exe") |
    Select-String "DLL Name:" |
    ForEach-Object { ($_.Line -split ":")[-1].Trim().ToLower() } |
    Sort-Object -Unique
Say "worker import table: $($imports -join ', ')"
$bad = $imports | Where-Object { $allowed -notcontains $_ }
if ($bad) { Die "worker imports non-system DLLs: $($bad -join ', ')" }

# ---- 6b. ccache stats (evidence for the fast-rebuild property)
Say "ccache stats (dir: $env:CCACHE_DIR)"
& $CcacheExe --show-stats | Select-Object -First 15

# ---- 7. generate the WiX v4 source and build the MSI
Say "gen-wxs + wix build"
$wixExe = Get-Tool "wix.exe"
$py = Get-Tool "python.exe"
New-Item -ItemType Directory -Force -Path $Out | Out-Null
& $py "$Src\contrib\AltAWR-MSI\gen-wxs.py" --root $Bundle --out $Bundle `
    --flavor msi --version $Version
if ($LASTEXITCODE -ne 0) { Die "gen-wxs.py failed" }
Push-Location $Bundle
try {
    & $wixExe build -arch x64 -ext WixToolset.UI.wixext -o "$Out\$MsiName" msi.wxs
    if ($LASTEXITCODE -ne 0) { Die "wix build exit $LASTEXITCODE" }
} finally {
    Pop-Location
}

Say "built: $Out\$MsiName"
Get-Item "$Out\$MsiName" | Select-Object Name, Length
(Get-FileHash "$Out\$MsiName" -Algorithm SHA256).Hash

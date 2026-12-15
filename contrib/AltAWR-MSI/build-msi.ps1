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
# Usage (PowerShell; run AFTER setup-toolchain.ps1 in the same shell or a
# fresh one — the machine PATH has everything):
#   powershell -ExecutionPolicy Bypass -File contrib\AltAWR-MSI\build-msi.ps1 *> msi-evidence\build-msi.log
param(
    [string]$Src = "C:\Work\AltAwr\qucs_s",
    [string]$AltawrCore = "C:\Work\AltAwr\altawr-core",
    [string]$Work = "C:\Work\AltAwr\msi-build",
    # ngspice 46 is gone from sourceforge (moved to old-releases); 47 is the
    # current release with the same Spice64 layout — the bundle carries it
    [string]$NgspiceUrl = "https://downloads.sourceforge.net/project/ngspice/ng-spice-rework/47/ngspice-47_64.7z"
)
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$Out = Join-Path $Work "out"
$Bundle = Join-Path $Work "qucs-suite"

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
               "-DALTAWR_CORE_DIR=$AltawrCore")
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

Say "cmake build"
& $CmakeExe --build "$Work\build" --parallel
if ($LASTEXITCODE -ne 0) { Die "cmake build exit $LASTEXITCODE" }
Say "cmake install"
& $CmakeExe --build "$Work\build" --target install
if ($LASTEXITCODE -ne 0) { Die "cmake install exit $LASTEXITCODE" }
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
                "-DCMAKE_EXE_LINKER_FLAGS=-static -static-libgcc -static-libstdc++")
$zlibBundle = "C:\Work\AltAwr\offline-bundle\zlib-mingw"
if (Test-Path "$zlibBundle\include\zlib.h") {
    Say "zlib hints from offline bundle: $zlibBundle"
    $workerArgs += @("-DZLIB_INCLUDE_DIR=$zlibBundle\include",
                     "-DZLIB_LIBRARY=$zlibBundle\lib\libz.a")
}
$ErrorActionPreference = 'Continue'
& $CmakeExe @workerArgs 2>&1 | ForEach-Object { "$_" } | Select-Object -Last 3
$workerCfgExit = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
if ($workerCfgExit -ne 0) { Die "worker configure failed (exit $workerCfgExit)" }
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

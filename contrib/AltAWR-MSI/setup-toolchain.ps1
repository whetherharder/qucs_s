# setup-toolchain.ps1 — native Windows toolchain bootstrap for the AltAWR
# MSI build on altawr-win-dev (Windows Server 2019).
#
# NO MSYS2/pacman/bash anywhere in this chain: this VM's virtual CPUID is
# broken for the msys2 runtime (XSAVE advertised without OSXSAVE, so every
# fork() crashes the 3.6.x runtime) — see msi-evidence/CPUID notes and the
# documented fallback fix-msys2-runtime-osxsave.ps1. The native kit
# bypasses the issue entirely: standalone zips + aqtinstall only.
#
# Installs (idempotent — re-run skips completed steps):
#   1. 7zr.exe (7-Zip standalone console; needed for the ngspice .7z)
#   2. CMake 4.5.1 zip + Ninja 1.13.2 zip
#   3. Qt 6.9.3 win64_mingw (aqt standalone exe; download.qt.io directly —
#      pypi.org times out from this VM, aqt's standalone build needs it not)
#      + the paired MinGW-w64 13.1.0 compiler kit (tools_mingw1310,
#      extracted via aqt `tool`; fallback = direct archive URL)
#   4. .NET SDK 8.0.428 zip (xcopy deployment) + WiX v4 dotnet tool,
#      PINNED 4.0.6, with the WixToolset.UI.wixext 4.0.6 (the
#      WixUI_InstallDir next-next-finish wizard)
#
# Usage (elevated PowerShell; *> redirect captures everything):
#   powershell -ExecutionPolicy Bypass -File setup-toolchain.ps1 *> msi-evidence\setup-toolchain.log
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$ToolsDir = "C:\tools"
$QtDir = "C:\Qt"
$DotnetDir = "C:\dotnet"
$Tmp = "C:\Work\AltAwr\toolchain-dl"
$QT_VERSION = "6.9.3"
$QT_ARCH = "win64_mingw"
$MINGW_TOOL_VER = "13.1.0-202407240918"
$MINGW_TOOL_PKG = "tools_mingw1310"
$MINGW_TOOL_URL = "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop/tools_mingw1310/qt.tools.win64_mingw1310/13.1.0-202407240918mingw1310.7z"
$CMAKE_VER = "4.5.1"
$NINJA_VER = "1.13.2"
$DOTNET_VER = "8.0.428"
$WIX_VER = "4.0.6"
$QT_MIRROR = "https://download.qt.io/online/qtsdkrepository"

New-Item -ItemType Directory -Force -Path $ToolsDir, $Tmp | Out-Null

function Step($msg) { Write-Host "[setup-toolchain] $msg" }
function Get-File($url, $out) {
    Step "GET $url"
    curl.exe -sSL --retry 3 --retry-delay 5 -o $out $url
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path $out)) { throw "download failed: $url" }
}

# ---- 1. 7zr.exe ------------------------------------------------------------
$7zr = Join-Path $ToolsDir "7zr.exe"
if (-not (Test-Path $7zr)) {
    try {
        Get-File "https://www.7-zip.org/a/7zr.exe" $7zr
    } catch {
        Get-File "https://github.com/ip7z/7zip/releases/download/24.09/7zr.exe" $7zr
    }
} else { Step "7zr.exe already present" }

# ---- 2a. CMake zip ----------------------------------------------------------
$CmakeRoot = Join-Path $ToolsDir "cmake"
if (-not (Test-Path "$CmakeRoot\bin\cmake.exe")) {
    $zip = Join-Path $Tmp "cmake-$CMAKE_VER-windows-x86_64.zip"
    Get-File "https://github.com/Kitware/CMake/releases/download/v$CMAKE_VER/cmake-$CMAKE_VER-windows-x86_64.zip" $zip
    Step "expanding CMake"
    Remove-Item "$ToolsDir\cmake-tmp" -Recurse -Force -ErrorAction SilentlyContinue
    Expand-Archive $zip "$ToolsDir\cmake-tmp" -Force
    Move-Item "$ToolsDir\cmake-tmp\cmake-$CMAKE_VER-windows-x86_64" $CmakeRoot
    Remove-Item "$ToolsDir\cmake-tmp" -Recurse -Force -ErrorAction SilentlyContinue
} else { Step "CMake already present" }

# ---- 2b. Ninja zip ----------------------------------------------------------
$NinjaDir = Join-Path $ToolsDir "ninja"
if (-not (Test-Path "$NinjaDir\ninja.exe")) {
    Get-File "https://github.com/ninja-build/ninja/releases/download/v$NINJA_VER/ninja-win.zip" (Join-Path $Tmp "ninja-win.zip")
    New-Item -ItemType Directory -Force -Path $NinjaDir | Out-Null
    Expand-Archive (Join-Path $Tmp "ninja-win.zip") $NinjaDir -Force
} else { Step "Ninja already present" }

# ---- 3a. aqt standalone -----------------------------------------------------
$AqtExe = Join-Path $ToolsDir "aqt_x64.exe"
if (-not (Test-Path $AqtExe)) {
    Get-File "https://github.com/miurahr/aqtinstall/releases/download/v3.3.0/aqt_x64.exe" $AqtExe
} else { Step "aqt already present" }

# ---- 3b. Qt $QT_VERSION win64_mingw ------------------------------------------
$QtFound = Get-ChildItem "$QtDir\$QT_VERSION" -Directory -ErrorAction SilentlyContinue |
    Where-Object { Test-Path (Join-Path $_.FullName "bin\qmake.exe") }
if (-not $QtFound) {
    Step "aqt: install Qt $QT_VERSION $QT_ARCH (downloads from download.qt.io)"
    & $AqtExe install-qt windows desktop $QT_VERSION $QT_ARCH --outputdir $QtDir
    if ($LASTEXITCODE -ne 0) { throw "aqt install-qt failed (exit $LASTEXITCODE)" }
} else { Step "Qt $QT_VERSION already present" }
$QtBin = (Get-ChildItem "$QtDir\$QT_VERSION" -Directory |
    Where-Object { Test-Path (Join-Path $_.FullName "bin\qmake.exe") } |
    Select-Object -First 1).FullName
if (-not $QtBin) { throw "Qt kit not found under $QtDir after install" }

# ---- 3c. paired MinGW-w64 13.1.0 (the compiler Qt's mingw kits target) -------
$gcc = Get-ChildItem "$QtDir\Tools" -Recurse -Filter gcc.exe -ErrorAction SilentlyContinue |
    Where-Object { $_.DirectoryName -like "*\bin" } | Select-Object -First 1
if (-not $gcc) {
    Step "aqt: install MinGW tool $MINGW_TOOL_VER"
    & $AqtExe tool windows $MINGW_TOOL_PKG $MINGW_TOOL_VER win64 --outputdir $QtDir
    if ($LASTEXITCODE -ne 0) {
        Step "aqt tool failed (exit $LASTEXITCODE) — falling back to the direct archive URL"
        $m7z = Join-Path $Tmp "mingw1310.7z"
        Get-File $MINGW_TOOL_URL $m7z
        & $7zr x -y -o"$QtDir\Tools" $m7z | Out-Null
    }
    $gcc = Get-ChildItem "$QtDir\Tools" -Recurse -Filter gcc.exe -ErrorAction SilentlyContinue |
        Where-Object { $_.DirectoryName -like "*\bin" } | Select-Object -First 1
}
if (-not $gcc) { throw "MinGW gcc.exe not found under $QtDir\Tools" }
$MingwBin = $gcc.DirectoryName

# ---- 4. .NET SDK + WiX v4 (pinned) --------------------------------------------
if (-not (Test-Path "$DotnetDir\dotnet.exe")) {
    $zip = Join-Path $Tmp "dotnet-sdk-$DOTNET_VER-win-x64.zip"
    Get-File "https://builds.dotnet.microsoft.com/dotnet/Sdk/$DOTNET_VER/dotnet-sdk-$DOTNET_VER-win-x64.zip" $zip
    New-Item -ItemType Directory -Force -Path $DotnetDir | Out-Null
    Step "expanding .NET SDK"
    Expand-Archive $zip $DotnetDir -Force
} else { Step ".NET SDK already present" }
$env:DOTNET_ROOT = $DotnetDir
$env:PATH = "$DotnetDir;$env:PATH"
[Environment]::SetEnvironmentVariable("DOTNET_ROOT", $DotnetDir, "Machine")

$wix = Join-Path $env:USERPROFILE ".dotnet\tools\wix.exe"
if (-not (Test-Path $wix)) {
    Step "dotnet tool install wix@$WIX_VER (pinned)"
    & "$DotnetDir\dotnet.exe" tool install --global wix --version $WIX_VER
    if ($LASTEXITCODE -ne 0) { throw "wix tool install failed" }
} else { Step "wix tool already installed" }
& $wix extension list --global 2>&1 | Out-String -Stream | Select-String -SimpleMatch "WixToolset.UI.wixext/$WIX_VER"
if (-not $?) {
    Step "wix extension add WixToolset.UI.wixext@$WIX_VER (pinned)"
    & $wix extension add --global WixToolset.UI.wixext --version $WIX_VER 2>&1 | Select-Object -Last 2
    # "already installed" is fine; a hard failure surfaces at wix build time
}

# ---- PATH (Machine, persisted for build-msi.ps1 and future shells) ------------
$entries = @("$CmakeRoot\bin", $NinjaDir, $QtBin, $MingwBin, $DotnetDir,
             "$env:USERPROFILE\.dotnet\tools")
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
& "$CmakeRoot\bin\cmake.exe" --version | Select-Object -First 1
& "$NinjaDir\ninja.exe" --version
& "$QtBin\windeployqt.exe" --version
& "$DotnetDir\dotnet.exe" --version
& $wix --version
Write-Host "Qt kit: $QtBin"
Write-Host "MinGW:  $MingwBin"
Write-Host "===== done ====="

# setup-toolchain.ps1 — one-time idempotent toolchain bootstrap for the
# AltAWR MSI build on altawr-win-dev (Windows Server 2019).
#
# Installs, checking before each step (safe to re-run):
#   1. MSYS2 at C:\msys64 (self-extracting base, no winget needed) and the
#      ucrt64 toolchain packages — the same set upstream ra3xdh/qucs_s
#      deploys.yml uses for its Windows installers (gcc, cmake, ninja,
#      qt6-base/tools/svg/multimedia, python, gperf, bison, flex, p7zip,
#      zlib for the altawr core).
#   2. .NET SDK 8 at C:\dotnet (xcopy-deployable zip) and the WiX v4 dotnet
#      tool + WixToolset.UI.wixext (the next-next-finish wizard).
#
# Usage (elevated PowerShell):
#   powershell -ExecutionPolicy Bypass -File setup-toolchain.ps1
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"

$Msys2Dir = "C:\msys64"
$DotnetDir = "C:\dotnet"
$DotnetZipVersion = "8.0.412"
$Tmp = "C:\Work\AltAwr\toolchain-dl"
New-Item -ItemType Directory -Force -Path $Tmp | Out-Null

function Step($msg) { Write-Host "[setup-toolchain] $msg" }

# ---- 1. MSYS2 -------------------------------------------------------------
if (-not (Test-Path "$Msys2Dir\usr\bin\bash.exe")) {
    Step "downloading MSYS2 base"
    $sfx = Join-Path $Tmp "msys2-base-x86_64-latest.sfx.exe"
    Invoke-WebRequest -MaximumRedirection 10 `
        -Uri "https://github.com/msys2/msys2-installer/releases/latest/download/msys2-base-x86_64-latest.sfx.exe" `
        -OutFile $sfx
    Step "extracting to C:\ (creates $Msys2Dir)"
    & $sfx -y -oC:\ | Out-Null
    if (-not (Test-Path "$Msys2Dir\usr\bin\bash.exe")) { throw "MSYS2 extraction failed" }
    # first run initializes the runtime; second makes it settle
    & "$Msys2Dir\usr\bin\bash.exe" -lc "true" | Out-Null
    & "$Msys2Dir\usr\bin\bash.exe" -lc "true" | Out-Null
} else {
    Step "MSYS2 already present at $Msys2Dir"
}

Step "pacman: refresh + core self-update (run twice, standard MSYS2 recipe)"
& "$Msys2Dir\usr\bin\bash.exe" -lc "pacman -Syuu --noconfirm --needed" 2>&1 | Select-Object -Last 2
& "$Msys2Dir\usr\bin\bash.exe" -lc "pacman -Syuu --noconfirm --needed" 2>&1 | Select-Object -Last 2

$pkgs = @(
    "mingw-w64-ucrt-x86_64-cmake", "mingw-w64-ucrt-x86_64-gcc",
    "mingw-w64-ucrt-x86_64-ninja", "mingw-w64-ucrt-x86_64-make",
    "mingw-w64-ucrt-x86_64-python", "mingw-w64-ucrt-x86_64-gperf",
    "mingw-w64-ucrt-x86_64-bison", "mingw-w64-ucrt-x86_64-flex",
    "mingw-w64-ucrt-x86_64-qt6-base", "mingw-w64-ucrt-x86_64-qt6-tools",
    "mingw-w64-ucrt-x86_64-qt6-svg", "mingw-w64-ucrt-x86_64-qt6-multimedia",
    "mingw-w64-ucrt-x86_64-zlib",
    "dos2unix", "curl", "zip", "p7zip"
)
Step "pacman: install toolchain packages (this is the big download)"
& "$Msys2Dir\usr\bin\bash.exe" -lc ("pacman -S --noconfirm --needed " + ($pkgs -join " ")) 2>&1 | Select-Object -Last 3

# ---- 2. .NET SDK + WiX v4 -------------------------------------------------
if (-not (Test-Path "$DotnetDir\dotnet.exe")) {
    Step "downloading .NET SDK $DotnetZipVersion (zip, xcopy deployment)"
    $zip = Join-Path $Tmp "dotnet-sdk-$DotnetZipVersion-win-x64.zip"
    Invoke-WebRequest -MaximumRedirection 10 `
        -Uri "https://builds.dotnet.microsoft.com/dotnet/Sdk/$DotnetZipVersion/dotnet-sdk-$DotnetZipVersion-win-x64.zip" `
        -OutFile $zip
    New-Item -ItemType Directory -Force -Path $DotnetDir | Out-Null
    Expand-Archive -Path $zip -DestinationPath $DotnetDir -Force
} else {
    Step ".NET SDK already present at $DotnetDir"
}
$env:DOTNET_ROOT = $DotnetDir
$env:PATH = "$DotnetDir;$env:PATH"
# persist for future shells (bash inherits the Windows environment)
[Environment]::SetEnvironmentVariable("DOTNET_ROOT", $DotnetDir, "Machine")
$machinePath = [Environment]::GetEnvironmentVariable("Path", "Machine")
if ($machinePath -notlike "*$DotnetDir*") {
    [Environment]::SetEnvironmentVariable("Path", "$DotnetDir;$machinePath", "Machine")
}

$wix = Join-Path $env:USERPROFILE ".dotnet\tools\wix.exe"
if (-not (Test-Path $wix)) {
    Step "dotnet tool install wix"
    & "$DotnetDir\dotnet.exe" tool install --global wix
} else { Step "wix tool already installed" }
$env:PATH = "$env:USERPROFILE\.dotnet\tools;$env:PATH"
Step "wix extension: WixToolset.UI.wixext (WixUI_InstallDir wizard)"
& $wix extension add --global WixToolset.UI.wixext 2>&1 | Select-Object -Last 1

# ---- 3. versions (evidence) -----------------------------------------------
Write-Host "`n===== toolchain versions ====="
& "$Msys2Dir\usr\bin\bash.exe" -lc 'export MSYSTEM=UCRT64; source /etc/profile; gcc --version | head -1; cmake --version | head -1; windeployqt --version; python --version'
& $wix --version
if (Get-Command git -ErrorAction SilentlyContinue) { git --version } else {
    Write-Host "git NOT FOUND — install Git for Windows (winget install Git.Git) before cloning" }
Write-Host "===== done ====="

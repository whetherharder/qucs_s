#!/usr/bin/env bash
# Build the Qucs-S AltAWR MSI on Windows (altawr-win-dev VM) inside the
# MSYS2 ucrt64 environment — the same toolchain upstream ra3xdh/qucs_s
# uses for its shipped win64 installers (.github/workflows/deploy.yml,
# job build-windows, msystem ucrt64).
#
# This is a 1:1 port of the upstream deploy.yml Windows pipeline (build
# suite -> windeployqt -> copy MinGW runtime DLLs -> ngspice 46 -> misc)
# with two additions:
#   * the altawr-worker.exe (slave role) is built from the altawr core
#     checkout and dropped into bin/ (statically linked, like the phase-B
#     cross build: -static -static-libgcc -static-libstdc++), and its
#     import table is asserted free of non-system DLLs;
#   * instead of Inno Setup (ISCC -> setup.exe), the bundle is packaged
#     as an MSI: gen-wxs.py generates msi.wxs from the assembled tree and
#     the WiX v4 dotnet tool builds it (next-next-finish wizard via
#     WixUI_InstallDir, both roles as Level-1 features).
#
# Run (from PowerShell or cmd):
#   C:\msys64\usr\bin\bash.exe -lc
#     'export MSYSTEM=UCRT64; cd /c/Work/AltAwr; \
#      ./qucs_s/contrib/AltAWR-MSI/build-msi.sh'
# (setup-toolchain.ps1 prepares MSYS2 + toolchain + WiX first.)
#
# Environment (all overridable):
#   SRC         fork checkout           (default /c/Work/AltAwr/qucs_s,
#                                        branch altawr/msi-packaging)
#   ALTAWR_CORE altawr core checkout    (default /c/Work/AltAwr/altawr-core)
#   WORK        build area              (default /c/Work/AltAwr/msi-build)
#   VERSION     MSI ProductVersion      (default read from fork VERSION
#                                        file, x.99 convention for
#                                        non-tag builds: 26.1.99)
# The final MSI lands in $WORK/out/.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
SRC=${SRC:-/c/Work/AltAwr/qucs_s}
ALTAWR_CORE=${ALTAWR_CORE:-/c/Work/AltAwr/altawr-core}
WORK=${WORK:-/c/Work/AltAwr/msi-build}
NGSPICE_URL=${NGSPICE_URL:-https://downloads.sourceforge.net/project/ngspice/ng-spice-rework/46/ngspice-46_64.7z}
OUT=$WORK/out
BUNDLE=$WORK/qucs-suite

say() { printf '[build-msi] %s\n' "$*"; }
die() { printf '[build-msi] FAIL: %s\n' "$*" >&2; exit 1; }

[[ -d $SRC/qucs && -f $SRC/VERSION ]] || die "fork checkout not found at $SRC"
[[ -f $ALTAWR_CORE/src/core/qucs_s_importer.hpp ]] || \
    die "altawr core checkout not found at $ALTAWR_CORE (needs src/core/qucs_s_importer.hpp)"

MAJOR_MINOR=$(cut -d. -f1-2 "$SRC/VERSION")
VERSION=${VERSION:-$MAJOR_MINOR.99}
SHORT_HASH=$(git -C "$SRC" log --pretty=format:%h -n 1)
CI_VERSION="$VERSION-altawr-$SHORT_HASH"
MSI_NAME="Qucs-S-AltAWR-$CI_VERSION-win64.msi"
say "fork=$SRC @ $SHORT_HASH, altawr core=$ALTAWR_CORE, version=$CI_VERSION"

# 1. Build the suite (Release, Ninja), install into the bundle prefix.
say "cmake configure"
cmake -S "$SRC" -B "$WORK/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$BUNDLE" \
    -DCI_VERSION="$CI_VERSION" \
    -DALTAWR_CORE_DIR="$ALTAWR_CORE" 2>&1 | tee "$WORK/configure.log" | tail -5
# gate: the AltAWR bridge must be configured in (qucs/qucs-altawr-bridge.cpp
# compiled into the qucs-s target) — evidence for the master role.
grep -q "AltAWR canonical JSON bridge: enabled" "$WORK/configure.log" \
    || die "AltAWR bridge NOT enabled in configure output (ALTAWR_CORE_DIR mismatch?)"
say "cmake build"
cmake --build "$WORK/build" --parallel
say "cmake install"
cmake --build "$WORK/build" --target install
strip "$BUNDLE"/bin/*.exe

# 2. Deploy Qt6 runtime DLLs next to the exes (windeployqt), exactly the
#    upstream deploy.yml set of executables and flags.
say "windeployqt"
deploy_tool=$(command -v windeployqt) || die "windeployqt not on PATH (MSYSTEM must be UCRT64)"
bin_dir="$BUNDLE/bin"
for exe in qucs-s.exe qucs-sactivefilter.exe qucs-sattenuator.exe \
           qucs-sfilter.exe qucs-spowercombining.exe qucs-strans.exe \
           qucs-sspar-viewer.exe; do
    [[ -f "$bin_dir/$exe" ]] && "$deploy_tool" "$bin_dir/$exe" \
        --svg --no-translations --no-system-d3d-compiler --no-network
done

# 3. Copy non-Qt MinGW runtime DLLs the exes actually need (upstream's
#    ldd approach).
say "mingw runtime DLLs"
shopt -s extglob
while IFS= read -r file; do
    [[ $(basename "$file") != Qt6* ]] && cp -r "$file" "$bin_dir"
done < <(ldd "$bin_dir/qucs-s.exe" | awk '($3 ~ /\/ucrt64\/bin\//) {print $3}')

# 4. ngspice 46 (the default simulator on Windows) — upstream's step.
say "ngspice"
mkdir -p "$WORK/ngspice-dl"
curl -sL --retry 3 --retry-delay 5 -o "$WORK/ngspice-dl/ngspice.7z" "$NGSPICE_URL"
7z x -y -o"$WORK/ngspice-dl/x" "$WORK/ngspice-dl/ngspice.7z" > /dev/null
mkdir -p "$BUNDLE/lib/ngspice"
cp -rf "$WORK/ngspice-dl/x/Spice64/bin/" "$BUNDLE"
cp -rf "$WORK/ngspice-dl/x/Spice64/lib/" "$BUNDLE"
cp -rf "$WORK/ngspice-dl/x/Spice64/share/" "$BUNDLE"

# 5. misc payload (icons, links, license) — upstream's step.
say "misc"
mkdir -p "$BUNDLE/misc"
cp -rf "$SRC/contrib/InnoSetup/misc" "$BUNDLE/"

# 6. The slave role: statically linked altawr-worker.exe from the altawr
#    core, built with the same MSYS2 toolchain, into bin/.
say "altawr worker"
cmake -S "$ALTAWR_CORE" -B "$WORK/build-worker" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_EXE_LINKER_FLAGS="-static -static-libgcc -static-libstdc++" > /dev/null
cmake --build "$WORK/build-worker" --target altawr_worker --parallel
WORKER_EXE=$(find "$WORK/build-worker" -name 'altawr-worker.exe' -type f | head -1)
[[ -n $WORKER_EXE ]] || die "altawr-worker.exe not produced"
cp "$WORKER_EXE" "$bin_dir/altawr-worker.exe"
# import-table gate: only system DLLs may be imported (no runtime deps)
say "worker import table:"
objdump -p "$bin_dir/altawr-worker.exe" | awk '/DLL Name/ {print "  " $NF}'
BAD=$(objdump -p "$bin_dir/altawr-worker.exe" | awk '/DLL Name/ {print $NF}' \
      | tr -d '\r' | tr '[:upper:]' '[:lower:]' \
      | grep -v -E '^(kernel32\.dll|msvcrt\.dll|ws2_32\.dll|advapi32\.dll|ucrtbase\.dll|ntdll\.dll|user32\.dll)$' || true)
[[ -z $BAD ]] || die "worker imports non-system DLLs: $BAD"

# 7. Generate the WiX v4 source from the assembled bundle and build the
#    MSI (WiX4 dotnet tool; the UI extension provides WixUI_InstallDir).
say "gen-wxs + wix build"
export DOTNET_ROOT=${DOTNET_ROOT:-/c/dotnet}
export PATH="$DOTNET_ROOT:$PATH:$HOME/.dotnet/tools"
command -v wix > /dev/null || die "wix not on PATH (run setup-toolchain.ps1)"
PY=$(command -v python3 || command -v python) || die "python not found"
mkdir -p "$OUT"
"$PY" "$SCRIPT_DIR/gen-wxs.py" --root "$BUNDLE" --out "$BUNDLE" \
    --flavor msi --version "$VERSION"
(cd "$BUNDLE" && wix build -arch x64 -ext WixToolset.UI.wixext \
     -o "$OUT/$MSI_NAME" msi.wxs)

say "built: $OUT/$MSI_NAME"
ls -la "$OUT/$MSI_NAME"
sha256sum "$OUT/$MSI_NAME"

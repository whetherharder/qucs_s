#!/usr/bin/env bash
# Linux-side lint gate for the AltAWR MSI packaging (runs on the laptop,
# no Windows needed). It does NOT build the real payload — it builds a
# small synthetic bundle tree with the exact layout the real build
# produces (bin/, lib/, share/, misc/, altawr-worker.exe in bin/) and
# verifies the generated WiX sources against two validators:
#
#   1. xmllint         — well-formedness of every generated flavor
#   2. wixl (msitools) — end-to-end MSI build of the v3-compatible
#                        gate.wxs (a real .msi drops out of this)
#
# Prerequisites (Ubuntu 24.04): sudo apt-get install -y msitools wixl libxml2-utils
#
# Usage: contrib/AltAWR-MSI/lint-linux.sh [--workdir DIR]
# Exit 0 = both gates green.
set -euo pipefail

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
WORK=${WORKDIR:-/tmp/altawr-msi-lint}
VERSION=$(cd "$SCRIPT_DIR/../.." && cat VERSION 2>/dev/null || echo 26.1.99)

rm -rf "$WORK"
mkdir -p "$WORK/tree/bin" "$WORK/tree/lib/ngspice" \
         "$WORK/tree/share/qucs-s/library" "$WORK/tree/share/qucs-s/lang" \
         "$WORK/tree/misc"

# Synthetic payload (a handful of files per real directory class).
: > "$WORK/tree/bin/qucs-s.exe"
: > "$WORK/tree/bin/altawr-worker.exe"
: > "$WORK/tree/bin/Qt6Core.dll"
: > "$WORK/tree/bin/libstdc++-6.dll"
: > "$WORK/tree/bin/qucsator_rf.exe"
: > "$WORK/tree/lib/ngspice/README"
: > "$WORK/tree/share/qucs-s/library/Transistors.lib"
: > "$WORK/tree/share/qucs-s/lang/qucs_cs.qm"
printf 'fake-ico' > "$WORK/tree/misc/qucs.ico"

echo "lint-linux: generating wxs (version $VERSION) from synthetic tree"
python3 "$SCRIPT_DIR/gen-wxs.py" --root "$WORK/tree" --out "$WORK/gen" \
    --version "$VERSION"

for f in "$WORK/gen"/*.wxs; do
    xmllint --noout "$f"
    echo "lint-linux: xmllint OK: $(basename "$f")"
done

# wixl: real MSI build from the gate flavor (x64 package template).
# wixl resolves File/@Source against the current directory, so run it from
# inside the synthetic tree — the same relative layout the VM build uses.
(cd "$WORK/tree" && wixl -a x64 -o "$WORK/synthetic.msi" "$WORK/gen/gate.wxs") \
    > "$WORK/wixl.log" 2>&1 || {
    echo "lint-linux: wixl FAILED:" >&2
    cat "$WORK/wixl.log" >&2
    exit 1
}
grep -q "CRITICAL" "$WORK/wixl.log" && {
    echo "lint-linux: wixl emitted GLib-CRITICAL warnings (unsupported attributes):" >&2
    grep CRITICAL "$WORK/wixl.log" | sort -u >&2
    exit 1
} || true
echo "lint-linux: wixl OK -> $WORK/synthetic.msi"

# Inspect the MSI the way an installer would: both role features, worker
# file, shortcut, upgrade code.
msiinfo export "$WORK/synthetic.msi" FeatureComponents \
    | awk '$1=="Master"||$1=="Slave"{c[$1]++}
           END{printf "Master %d\nSlave %d\n", c["Master"], c["Slave"]}' \
    > "$WORK/features.txt"
cat "$WORK/features.txt"
grep -q '^Master [1-9]' "$WORK/features.txt" || {
    echo "lint-linux: Master feature has no components" >&2; exit 1; }
grep -q '^Slave [1-9]' "$WORK/features.txt" || {
    echo "lint-linux: Slave feature has no components" >&2; exit 1; }

msiinfo export "$WORK/synthetic.msi" File | grep -q "altawr-worker.exe" || {
    echo "lint-linux: worker exe not in the File table" >&2; exit 1; }

msiinfo export "$WORK/synthetic.msi" Shortcut \
    | grep -q "Qucs-S Simulator" || {
    echo "lint-linux: Qucs-S Simulator shortcut missing" >&2; exit 1; }

echo "lint-linux: PASS (xmllint, wixl build, Master+Slave features, worker file, shortcut)"

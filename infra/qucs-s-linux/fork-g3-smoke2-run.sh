#!/usr/bin/env bash
# Host-side driver: sch-only pass 2 with the prewritten dataset.
set -uo pipefail

ART=/home/vic/repos/altawr/results/g3-visual-20261216
WORK=/tmp/qucs_s-g3-smoke/work2
INSTALL=/tmp/qucs_s-g3-out/install
IMAGE=altawr-qucs-s-gui-smoke:26.1.1-xvfb-pagmo
LOG=/tmp/qucs_s-g3-smoke

mkdir -p "$WORK" "$LOG"
rm -rf "$WORK"/*
cp /home/vic/repos/altawr/results/g3-visual-20261216/inputs/lpf_vis.sch "$WORK/"
cp /tmp/qucs_s-g3-smoke/lpf_vis.dat "$WORK/"

docker run --rm \
    --user "$(id -u):$(id -g)" \
    --env TZ=UTC --env LC_ALL=C.UTF-8 \
    --volume "$INSTALL:/out/install:ro" \
    --volume "$WORK:/work" \
    --volume "$ART:/artifacts" \
    --volume /home/vic/repos/qucs_s-g3/fork-g3-smoke2.sh:/g3-smoke2.sh:ro \
    "$IMAGE" bash -euo pipefail -c '
        export OUT=/artifacts/screenshots
        export WORK=/work
        bash /g3-smoke2.sh
        echo SMOKE2_DONE
    ' > "$LOG/smoke2.log" 2>&1
rc=$?
tail -n 15 "$LOG/smoke2.log"
echo "g3 smoke2 exit=$rc"
exit $rc

#!/usr/bin/env bash
# Host-side driver of the G3 GUI smoke: mounts the fresh build + fixtures
# into the gui-smoke image and runs both phases, writing the screenshots
# straight into the evidence dir.
set -uo pipefail

ART=/home/vic/repos/altawr/results/g3-visual-20261216
WORK=/tmp/qucs_s-g3-smoke/work
INSTALL=/tmp/qucs_s-g3-out/install
IMAGE=altawr-qucs-s-gui-smoke:26.1.1-xvfb-pagmo
LOG=/tmp/qucs_s-g3-smoke

mkdir -p "$WORK" "$LOG"
rm -rf "$WORK"/*
cp /home/vic/repos/altawr/results/g3-visual-20261216/inputs/lpf_vis.sch "$WORK/"
cp /home/vic/repos/altawr/results/gui-smoke-20261215-g1/inputs/lpf_runopt.sch "$WORK/"
cp /home/vic/repos/altawr/results/gui-smoke-20261215-g1/inputs/lpf_runopt.sch.altawr.optsetup.json "$WORK/"

docker run --rm \
    --user "$(id -u):$(id -g)" \
    --env TZ=UTC --env LC_ALL=C.UTF-8 \
    --volume "$INSTALL:/out/install:ro" \
    --volume "$WORK:/work" \
    --volume "$ART:/artifacts" \
    --volume /home/vic/repos/qucs_s-g3/fork-g3-smoke.sh:/g3-smoke.sh:ro \
    --tmpfs /tmpsize:rw,size=268435456 \
    --tmpfs /run:rw \
    "$IMAGE" bash -euo pipefail -c '
        export OUT=/artifacts/screenshots
        export WORK=/work
        PHASE=sch bash /g3-smoke.sh
        rm -rf /work/home   # fresh state for the run phase
        PHASE=run bash /g3-smoke.sh
        echo SMOKE_ALL_DONE
    ' > "$LOG/smoke.log" 2>&1
rc=$?
tail -n 20 "$LOG/smoke.log"
echo "g3 smoke exit=$rc"
exit $rc

#!/usr/bin/env bash
# W-J2 GUI truth fork gate: the nb/wj2-gui-termination-truth worktree inside
# the pinned dependency image (pagmo variant), with the altawr core mounted
# at vm/wj2-gui-gate-core = 7d8020f (core PR altawr#103 W-O head — the pin
# the certified W-O fork gate consumed) + cherry-picks: the three altawr#107
# commits (scaled NLopt domain d1327da, gates 641d21c, portability 41150cb)
# and the W-P e2e surface 89c4813 (pagmo_population knob the fork's PR #31
# bridge uses; already in the certified core PR altawr#106 lineage).
# ed6816f itself carries W-N (muParserX evaluator, peglib retired) which
# this fork base cannot configure against (CMake hard-fails on the missing
# awr_expr.peg; the bridge compiles the peglib-era expression.cpp), so the
# task's "core ed6816f" intent — a core WITH the #107 scaled-domain fix —
# is delivered by this composition instead; documented in REPORT.md.
# Same recipe as the certified fork gates before it. Warm ccache:
# ~/.cache/altawr-ccache-docker.
set -uo pipefail

FORK=/tmp/qucs-wj2gui
ALTAWR=/tmp/altawr-core-gate-wj2gui
OUT=/tmp/qucs-wj2gui-gate-build
BASE_IMAGE=altawr-qucs-s-linux-deps:26.1.1-ccache-git
IMAGE=${IMAGE:-$BASE_IMAGE-pagmo}
LOG=${LOG:-/tmp/wj2gui-fork-gate.log}
CCACHE_DIR_HOST=/home/vic/.cache/altawr-ccache-docker
JOBS=${JOBS:-3}

mkdir -p "$OUT" "$CCACHE_DIR_HOST"
docker image inspect "$IMAGE" >/dev/null 2>&1 || IMAGE=$BASE_IMAGE
cd "$FORK"
echo "branch: $(git branch --show-current)  head: $(git rev-parse --short HEAD)"
echo "core:  $(git -C "$ALTAWR" log --oneline -1)"
docker run --rm \
    --user "$(id -u):$(id -g)" \
    --env TZ=UTC --env LC_ALL=C.UTF-8 \
    --volume "$FORK:/src:ro" \
    --volume "$ALTAWR:/altawr:ro" \
    --volume /home/vic/repos/altawr/build-linux-pagmo/_deps/nlopt-src:/deps/nlopt-src:ro \
    --volume /home/vic/repos/altawr/build-linux-pagmo/_deps/pagmo_source-src:/deps/pagmo-src:ro \
    --volume "$OUT:/out" \
    --volume "$CCACHE_DIR_HOST:/ccache" \
    --env CCACHE_DIR=/ccache \
    --tmpfs /work:rw,exec,mode=1777,size=1073741824 \
    "$IMAGE" bash -euo pipefail -c '
        mkdir /work/qucs_s
        tar --exclude=./.git --exclude=./build-* -C /src -cf - . | tar -C /work/qucs_s -xf -
        cp -r /deps/nlopt-src /work/nlopt-src
        cp -r /deps/pagmo-src /work/pagmo-src
        LAUNCHER=""
        if command -v ccache >/dev/null 2>&1; then LAUNCHER="-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache"; fi
        cmake -S /work/qucs_s -B /out/build -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_INSTALL_PREFIX=/out/install \
            -DCI_VERSION=26.1.1 \
            -DALTAWR_CORE_DIR=/altawr \
            -DALTAWR_ENABLE_NLOPT=ON \
            -DALTAWR_ENABLE_PAGMO=ON \
            -DFETCHCONTENT_SOURCE_DIR_NLOPT=/work/nlopt-src \
            -DFETCHCONTENT_SOURCE_DIR_PAGMO_SOURCE=/work/pagmo-src \
            $LAUNCHER
        cmake --build /out/build --parallel '"$JOBS"'
        ctest --test-dir /out/build --output-on-failure
        cmake --build /out/build --target install
        test -x /out/install/bin/qucs-s
        echo FORK_BUILD_OK
    ' > "$LOG" 2>&1
rc=$?
tail -n 40 "$LOG"
echo "fork wj2-gui-truth gate exit=$rc"
exit $rc

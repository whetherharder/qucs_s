#!/usr/bin/env bash
# W-G-2 certified fork gate: the altawr/wg2-goal-ranges worktree inside the
# pinned dependency image (the pagmo-derived variant adds the binary
# boost/TBB packages the ALTAWR_ENABLE_PAGMO FetchContent needs), with the
# altawr core mounted at merged main (PR #95, ff50d9f). Same recipe as the
# certified fork-runmon/fork-build-check gates.
set -uo pipefail

FORK=/tmp/qucs-wg2
ALTAWR=/tmp/altawr-wg2-core
OUT=/tmp/qucs-wg2-gate-build
BASE_IMAGE=altawr-qucs-s-linux-deps:26.1.1-ccache-git
IMAGE=${IMAGE:-$BASE_IMAGE-pagmo}
LOG=${LOG:-/tmp/wg2-fork-gate.log}
CCACHE_DIR_HOST=/home/vic/.cache/qucs-s-ccache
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
tail -n 20 "$LOG"
echo "fork wg2 gate exit=$rc"
exit $rc

#!/usr/bin/env bash
# W-G-2 no-bridge configuration (upstream-like, no ALTAWR_CORE_DIR): the
# bridge sources are not compiled, the fork builds like upstream with the
# two non-bridge tests.
set -uo pipefail
FORK=/tmp/qucs-wg2
OUT=/tmp/qucs-wg2-nobridge-build
BASE_IMAGE=altawr-qucs-s-linux-deps:26.1.1-ccache-git
IMAGE=${IMAGE:-$BASE_IMAGE-pagmo}
LOG=/tmp/wg2-fork-nobridge.log
CCACHE_DIR_HOST=/home/vic/.cache/qucs-s-ccache
JOBS=${JOBS:-3}
mkdir -p "$OUT" "$CCACHE_DIR_HOST"
docker image inspect "$IMAGE" >/dev/null 2>&1 || IMAGE=$BASE_IMAGE
docker run --rm \
    --user "$(id -u):$(id -g)" \
    --env TZ=UTC --env LC_ALL=C.UTF-8 \
    --volume "$FORK:/src:ro" \
    --volume "$OUT:/out" \
    --volume "$CCACHE_DIR_HOST:/ccache" \
    --env CCACHE_DIR=/ccache \
    --tmpfs /work:rw,exec,mode=1777,size=1073741824 \
    "$IMAGE" bash -euo pipefail -c '
        mkdir /work/qucs_s
        tar --exclude=./.git --exclude=./build-* -C /src -cf - . | tar -C /work/qucs_s -xf -
        LAUNCHER=""
        if command -v ccache >/dev/null 2>&1; then LAUNCHER="-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache"; fi
        cmake -S /work/qucs_s -B /out/build -G Ninja \
            -DCMAKE_BUILD_TYPE=Release -DCI_VERSION=26.1.1 $LAUNCHER
        cmake --build /out/build --parallel '"$JOBS"'
        ctest --test-dir /out/build --output-on-failure
        echo NO_ALTAWR_BUILD_OK
    ' > "$LOG" 2>&1
rc=$?
tail -n 8 "$LOG"
echo "fork wg2 no-bridge exit=$rc"
exit $rc

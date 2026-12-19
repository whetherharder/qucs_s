#!/usr/bin/env bash
# ITERATION build (not the gate): the fork worktree + the NEW core worktree,
# built in a persistent container dir with ccache. Usage:
#   ./build-fork-host.sh [targets...]   (default: qucs-s + the altawr tests)
set -uo pipefail
FORK=/home/vic/repos/qucs_s
OUT=/home/vic/repos/qucs_s/build-fork-host
CCACHE_DIR_HOST=/home/vic/.cache/qucs-s-ccache
IMAGE=altawr-qucs-s-linux-deps:26.1.1-ccache-git-pagmo
JOBS=${JOBS:-4}
TARGETS=${*:-"qucs-s altawr_bridge_test altawr_layout_test altawr_engine_test altawr_sync_test"}

mkdir -p "$OUT" "$CCACHE_DIR_HOST"
docker run --rm \
    --user "$(id -u):$(id -g)" \
    --env TZ=UTC --env LC_ALL=C.UTF-8 --env CCACHE_DIR=/ccache \
    --volume "$FORK:/src:ro" \
    --volume "$OUT/core-stage:/core:ro" \
    --volume "$OUT:/out" \
    --volume "$CCACHE_DIR_HOST:/ccache" \
    --volume /home/vic/repos/altawr/build-linux-pagmo/_deps/nlopt-src:/deps/nlopt-src:ro \
    --volume /home/vic/repos/altawr/build-linux-pagmo/_deps/pagmo_source-src:/deps/pagmo-src:ro \
    --tmpfs /work:rw,exec,mode=1777,size=3221225472 \
    "$IMAGE" bash -euo pipefail -c '
        mkdir /work/qucs_s /work/core-stage
        tar --exclude=./.git --exclude=./build-* --exclude=./build-fork-host -C /src -cf - . | tar -C /work/qucs_s -xf -
        cp -r /core/. /work/core-stage/
        cp -r /deps/nlopt-src /work/nlopt-src
        cp -r /deps/pagmo-src /work/pagmo-src
        if [ ! -f /out/build/CMakeCache.txt ]; then
          cmake -S /work/qucs_s -B /out/build -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DCI_VERSION=26.1.1 \
            -DALTAWR_CORE_DIR=/work/core-stage \
            -DALTAWR_QTCHARTS=ON \
            -DALTAWR_ENABLE_NLOPT=ON \
            -DALTAWR_ENABLE_PAGMO=ON \
            -DPAGMO_BUILD_STATIC_LIBRARY=ON \
            -DFETCHCONTENT_SOURCE_DIR_NLOPT=/work/nlopt-src \
            -DFETCHCONTENT_SOURCE_DIR_PAGMO_SOURCE=/work/pagmo-src \
            -DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache
        fi
        cmake --build /out/build --parallel '"$JOBS"' --target '"$TARGETS"'
        echo ITER_BUILD_OK
    '

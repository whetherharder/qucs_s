#!/usr/bin/env bash
# Cycle-B submodule gate: the nb/core-submodule fork branch, the altawr core
# bound as the altawr-core SUBMODULE (pinned at literal origin/main ed6816f),
# built through the CMake DEFAULT binding — no /altawr mount, no
# -DALTAWR_CORE_DIR: the submodule IS the binding now (user directive
# 17.12.2026). This is simultaneously the CYCLE-B SAFE/BLOCKED verdict for
# the real tips pair. Certified fork-gate recipe (deps-pagmo image, JOBS<=3,
# warm ccache ~/.cache/altawr-ccache-docker).
set -uo pipefail

FORK=/tmp/qucs-submodule
OUT=/tmp/qucs-submodule-gate-out
BASE_IMAGE=altawr-qucs-s-linux-deps:26.1.1-ccache-git
IMAGE=${IMAGE:-$BASE_IMAGE-pagmo}
LOG=${LOG:-/tmp/core-submodule-gate.log}
CCACHE_DIR_HOST=/home/vic/.cache/altawr-ccache-docker
JOBS=${JOBS:-3}

mkdir -p "$OUT" "$CCACHE_DIR_HOST"
docker image inspect "$IMAGE" >/dev/null 2>&1 || IMAGE=$BASE_IMAGE
cd "$FORK"
echo "branch: $(git branch --show-current)  head: $(git rev-parse --short HEAD)"
echo "submodule pin: $(git submodule status altawr-core)"
docker run --rm \
    --user "$(id -u):$(id -g)" \
    --env TZ=UTC --env LC_ALL=C.UTF-8 \
    --volume "$FORK:/src:ro" \
    --volume /home/vic/repos/altawr/build-linux-pagmo/_deps/nlopt-src:/deps/nlopt-src:ro \
    --volume /home/vic/repos/altawr/build-linux-pagmo/_deps/pagmo_source-src:/deps/pagmo-src:ro \
    --volume "$OUT:/out" \
    --volume "$CCACHE_DIR_HOST:/ccache" \
    --env CCACHE_DIR=/ccache \
    --tmpfs /work:rw,exec,mode=1777,size=2147483648 \
    "$IMAGE" bash -euo pipefail -c '
        mkdir /work/qucs_s
        # The core results/ directory is evidence history (524M), not a
        # build input — excluded from the build-tree copy; everything the
        # CMake build reads (src/, vendor/, tests/, CMakeLists) is copied.
        tar --exclude=./.git --exclude=./build-* --exclude=./altawr-core/results \
            -C /src -cf - . | tar -C /work/qucs_s -xf -
        test -f /work/qucs_s/altawr-core/src/core/qucs_s_importer.hpp \
            || { echo "SUBMODULE NOT PRESENT IN TREE"; exit 9; }
        echo "submodule core pin inside the build tree: $(git -C /work/qucs_s/altawr-core log --oneline -1 2>/dev/null || cat /work/qucs_s/altawr-core/.git 2>/dev/null || echo gitlink-only)"
        cp -r /deps/nlopt-src /work/nlopt-src
        cp -r /deps/pagmo-src /work/pagmo-src
        LAUNCHER=""
        if command -v ccache >/dev/null 2>&1; then LAUNCHER="-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache"; fi
        # NOTE: no -DALTAWR_CORE_DIR — the CMake default (the altawr-core
        # submodule inside this tree) is exactly what is being certified.
        cmake -S /work/qucs_s -B /out/build -G Ninja \
            -DCMAKE_BUILD_TYPE=Release \
            -DCMAKE_INSTALL_PREFIX=/out/install \
            -DCI_VERSION=26.1.1 \
            -DALTAWR_ENABLE_NLOPT=ON \
            -DALTAWR_ENABLE_PAGMO=ON \
            -DFETCHCONTENT_SOURCE_DIR_NLOPT=/work/nlopt-src \
            -DFETCHCONTENT_SOURCE_DIR_PAGMO_SOURCE=/work/pagmo-src \
            $LAUNCHER 2>&1 | tee /out/configure.log
        grep -q "AltAWR canonical JSON bridge: enabled" /out/configure.log \
            || { echo "BRIDGE NOT ENABLED BY THE SUBMODULE DEFAULT"; exit 8; }
        echo CONFIGURE_OK
        cmake --build /out/build --parallel '"$JOBS"'
        ctest --test-dir /out/build --output-on-failure
        cmake --build /out/build --target install
        test -x /out/install/bin/qucs-s
        echo FORK_BUILD_OK
    ' > "$LOG" 2>&1
rc=$?
tail -n 30 "$LOG"
echo "core-submodule gate exit=$rc"
exit $rc

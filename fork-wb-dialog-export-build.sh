#!/usr/bin/env bash
# Local gate build of the altawr/wb-dialog-remote-export fork worktree
# (W-B wave: Run-dialog remote-worker section + Save-as AltAWR-session
# export) inside the pinned dependency image — the pagmo-derived variant
# adds the binary boost/TBB packages the ALTAWR_ENABLE_PAGMO FetchContent
# needs. Same recipe as fork-solver-combo-build.sh, pointed at this
# worktree with the altawr core mounted at /altawr and both solver
# adapters enabled. JOBS<=3 per the build-slot protocol (docker build).
set -uo pipefail

FORK=/tmp/qucs-wb
# The W-A core branch (nb/wave-composable-algos, E2eConfig::algo_chain +
# OptCheckpoint::algo_chain + pagmo_mbh): the resume-provenance seeding of
# this branch compiles against it. When the W-A core PR merges to main,
# point ALTAWR back at the main checkout.
ALTAWR=${ALTAWR:-/tmp/altawr-wa}
OUT=${OUT:-/tmp/qucs-wb-build}
BASE_IMAGE=altawr-qucs-s-linux-deps:26.1.1-ccache-git
IMAGE=${IMAGE:-$BASE_IMAGE-pagmo}
LOG=${LOG:-/tmp/qucs-wb-build.log}
CCACHE_DIR_HOST=/home/vic/.cache/qucs-s-ccache
JOBS=${JOBS:-3}

mkdir -p "$OUT" "$CCACHE_DIR_HOST"
docker image inspect "$IMAGE" >/dev/null 2>&1 || IMAGE=$BASE_IMAGE
cd "$FORK"
echo "branch: $(git branch --show-current)  head: $(git rev-parse --short HEAD)"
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
        # Writable copies of the pinned solver sources (pagmo configure_file
        # writes into its own source directory).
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
tail -n 15 "$LOG"
exit $rc

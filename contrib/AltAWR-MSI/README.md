# AltAWR MSI packaging (Windows) — ONE installer, both roles

Deliverable of GUI slice G2: a Windows MSI that installs **both roles** of
the AltAWR multinode setup in one pass —

* **master**: the qucs-s GUI (this fork, with the AltAWR bridge: pre-flight,
  "Run AltAWR optimization..." with parallel configuration and live
  monitoring plots, checkpoint/continue, results plots),
* **slave**: `altawr-worker.exe` — the statically linked multinode worker
  daemon (altawr core, plain C++17, no Qt).

User requirements: *"для windows нужна сборка msi все должно легко
ставиться; один и тот же msi и мастер и slave"* — double-click,
next-next-finish, both roles, clean uninstall.

## 1. Upstream packaging research (verdict)

Upstream ra3xdh/qucs_s ships Windows installers for every release, built by
`.github/workflows/deploy.yml` (jobs `build-windows` MSYS2 ucrt64 MinGW and
`build-windows-msvc` MSVC):

1. CMake build of the whole suite, `CMAKE_INSTALL_PREFIX=build/qucs-suite`
   (bin/, lib/, share/);
2. `windeployqt` on each GUI exe (Qt6 runtime DLLs into bin/);
3. `ldd` + copy of the non-Qt MinGW runtime DLLs into bin/;
4. ngspice 46 64-bit downloaded and unpacked into bin/lib/share;
5. `contrib/InnoSetup/misc` (icons, links, license) into misc/;
6. **Inno Setup** (`contrib/InnoSetup/qucs.iss`, ISCC) → `*-setup.exe`.

So the payload assembly is exactly reusable; only the final packaging step
is upstream's Inno Setup, and the user asked for MSI.

## 2. Chosen approach

**Reuse upstream's payload assembly 1:1; replace only the packaging step:
WiX v4 (dotnet tool) builds a hand-authored MSI from the same bundle tree.**

* `build-msi.ps1` ports the upstream `build-windows` job steps and adds the
  worker build + WiX step.
* `gen-wxs.py` walks the assembled tree (`bin/ lib/ share/ misc/`) and
  generates a single-file WiX v4 source. No upstream CMake install rules
  are touched.
* The MSI mirrors upstream's Inno script semantics (all-users install,
  program-files dir, Start menu group, ARPP icon/links) plus the two-role
  feature split.

### Why not the alternatives

* **CPack WIX generator**: rejected. Upstream's install tree has no CMake
  components (no `install(... COMPONENT ...)`), so a Master/Slave feature
  split would mean retrofitting components through every submodule
  CMakeLists; CPack also needs `CPACK_WIX_LICENSE_RTF`, offers no
  first-class control of extra Start-menu shortcuts, and its WiX invocation
  is harder to debug remotely on the VM. The hand-written wxs is ~40 lines
  of product metadata + generated payload and keeps upstream's CMake
  untouched.
* **Inno Setup (upstream as-is)**: rejected — produces setup.exe, not MSI;
  user explicitly wants MSI.
* **Reuse upstream's Windows release binaries + inject altawr pieces**:
  evaluated and rejected honestly — the AltAWR bridge (importer, Run AltAWR
  dialog, plots) is **compiled into** qucs-s.exe (static library linked
  into the qucs-s target), so stock binaries do not contain it and there is
  no injection path.

### Windows toolchain: native kit (chosen) — no MSYS2

**The toolchain is a fully native Windows kit of standalone zips**
(`setup-toolchain.ps1`, idempotent, all steps re-runnable):

* **gcc**: the MinGW-w64 13.1.0 compiler kit Qt's own `win64_mingw` targets
  (`tools_mingw1310`, extracted via aqtinstall; direct archive URL
  fallback). Same compiler family as upstream's shipped installers →
  runtime-DLL parity. A self-contained winlibs UCRT GCC or LLVM-MinGW
  (clang) works the same way and is the documented alternative if this
  kit ever disappears from download.qt.io.
* **Qt 6.9.3 win64_mingw** via the aqtinstall standalone exe (aqt_x64.exe,
  v3.3.0 — no python/pypi needed; downloads straight from download.qt.io;
  pypi.org times out from this VM). Kit covers qtbase/qttools/qtsvg —
  everything the fork's `find_package(Qt6 ...)` list needs.
* **CMake 4.5.1 + Ninja 1.13.2** official zips, .NET SDK 8.0.428 zip
  (xcopy), WiX v4 dotnet tool **pinned 4.0.6** + `WixToolset.UI.wixext`
  4.0.6 (the standard WixUI_InstallDir wizard).
* **ccache 4.14.4** official Windows x86_64 zip (pinned GitHub release;
  offline-bundle preferred) - the compile cache that makes the MSI rebuild
  fast (see 8). PIN NOTE: the toolchain law requires the same ccache version
  on Linux and Windows (newest common version). The former 3.7.12 pin was a
  workaround for the cloud VM, where the 4.x binaries crash with
  STATUS_ILLEGAL_INSTRUCTION when hashing (blake3 SIMD dispatch against a
  broken virtual CPUID - the same class as the msys2 XSAVE issue); on the
  physical build host (Xeon) 4.14.4 passes the probe: cold miss, then a
  direct cache hit.
* **Host tools for qucsator_rf**: winflexbison 2.5.26 (win_flex 2.6.4 /
  win_bison 3.8.2), GNU gperf 3.3 (MSYS2 ucrt64 package + the kit's own
  runtime DLLs app-local), dos2unix 7.5.8 — the same set upstream CI
  installs via msys2; versions + sha256 digests recorded in
  `msi-evidence/hosttools-provenance.txt`.

### SuiteSparse KLU on Windows: vendored minimal set (no downloads)

The `klu` MNA solver backend (sparse-default REV 2: the runtime default
chain is `klu > openblas > eigen > own`, and the Windows deps situation
auto-excludes openblas/klu unless they are provisioned) is provisioned by
**vendoring the minimal SuiteSparse set into the fork** — the same pattern
as Eigen 3.4.0 vendored into the altawr core:

* `third-party/suitesparse/` carries unmodified upstream sources of
  **SuiteSparse 7.6.1** (tag `v7.6.1`, tarball sha256
  `ab1992802723b09aca3cbb0f4dc9b2415a781b9ad984ed934c7d8a0dcc31bc42`),
  pruned to the closure: **KLU 2.3.2** (int32 real + int32 complex — the
  `klu_z_` API the core's `solver_klu.cpp` uses; int64 variants not
  vendored), **AMD 3.3.1**, **COLAMD 3.3.2**, **BTF 2.3.1**,
  **SuiteSparse_config 7.6.1** + the upstream `LICENSE.txt` and
  `VENDOR-NOTE.md` (pin/provenance/license).
* These packages are plain pre-generated C99 with **no BLAS/LAPACK and no
  template preprocessing** (`klu.c` is the int32 real kernel amalgamation;
  `klu_z.c` re-includes it with `-DCOMPLEX`), so the hand-rolled
  ~120-line `third-party/suitesparse/CMakeLists.txt` builds five static
  libs into `C:\tools\suitesparse` (`setup-toolchain.ps1` step 6,
  idempotent). Nothing is fetched at toolchain time.
* `build-msi.ps1` configures BOTH the suite (fork bridge) and the worker
  (altawr core) with `-DALTAWR_WITH_SOLVER_KLU=ON` and the prefix on
  `CMAKE_PREFIX_PATH`; both projects' existing `find_path(klu.h)` /
  `find_library(klu|btf|amd|colamd|suitesparseconfig)` blocks resolve it.
  Static libs → no extra runtime DLLs in the MSI payload, no gen-wxs
  change. Configure output is gated on klu actually being compiled in
  (both roles), so an MSI can never silently fall back to own-only.
* Laptop validation: the vendored set compiles warning-free and solves a
  2x2 complex system identically to the system SuiteSparse 7.6.1
  (`klu_z_factor`/`klu_z_solve`, BTF+AMD defaults) — the same KLU 2.3.2
  the S9 Linux measurements used.

### altawr-core delivery discipline (git submodule, pinned sha)

The VM must ALWAYS build against a PINNED altawr core — today's
S9-vs-bridge link skew (bridge built against pre-S9 core API; core tree
drifted) is the proof. Binding (user directive, 17.12.2026): the altawr
core is a **git submodule of the fork** (`altawr-core`, URL
`git@github.com:whetherharder/altawr.git` — the same ssh remote the VM
already pushes both repos through; a host without that key edits the
checkout's URL or adds a `url.*.insteadOf` rewrite, the pin is unaffected).
The path-based `ALTAWR_CORE_DIR`/`-AltawrCore` overrides still exist and
win when set explicitly, but they are no longer the setup.

The rule that makes pins travel: **a change that needs a different core
commit updates the submodule pointer in the SAME PR** — the pin is part of
the change, reviewed and gated together with it (never a dangling «works
against whatever main is today»). The fork's CMake defaults
`ALTAWR_CORE_DIR` to the submodule checkout, so:

```powershell
git clone --recurse-submodules -b altawr/base git@github.com:whetherharder/qucs_s.git C:\Work\AltAwr\qucs_s
# already covered by --recurse-submodules; for an existing checkout:
git -C C:\Work\AltAwr\qucs_s submodule update --init
```

The resolved submodule sha goes into the evidence (`git submodule status`).
History: the one-off tarball (6c85cbd) was retired by the git-fetch
discipline (16.12.2026); the git-fetch discipline is superseded by the
submodule binding above.

Rationale: this VM's virtual CPUID advertises XSAVE without OSXSAVE, so
every msys2-runtime 3.6.x `fork()` crashes — the MSYS2/pacman path is
unusable here without a DLL byte-patch (`fix-msys2-runtime-osxsave.ps1`,
kept in msi-evidence as the documented fallback). The native kit contains
nothing that forks, so the broken CPUID is bypassed entirely; no system
patch, no msys2. Cross-compilation of the full Qt6 GUI from Linux (MXE)
stays rejected: MXE's Qt6 module coverage (Svg/SvgWidgets/Multimedia/
LinguistTools on Windows) is not release-grade; the worker alone keeps its
trivial Linux cross-compile gate (`infra/worker-win/cross_compile.sh`).

## 3. MSI structure

* Product **Qucs-S AltAWR**, version = fork `VERSION` in the upstream
  non-tag convention (`26.1` + `.99` + `-altawr-<hash>` in the build; MSI
  numeric ProductVersion `26.1.99`), UpgradeCode
  `4fef2607-6474-4461-9137-6d001af38079` (fixed, committed in gen-wxs.py),
  per-machine, single embedded cab.
* UI: standard `WixUI_InstallDir` wizard (welcome → folder → install →
  finish). Major upgrade + `AllowSameVersionUpgrades` → reinstall/upgrade
  over the same version works; downgrade blocked.
* **Feature Master** (Level 1, default): everything in `bin/ lib/ share/
  misc/` except the worker — qucs-s.exe, helper tools, qucsator_rf,
  ngspice, Qt6 + MinGW runtime, libraries/examples/translations.
* **Feature Slave** (Level 1, default): `bin/altawr-worker.exe`.
  Both roles install by default; `msiexec ADDLOCAL=`/`REMOVE=` or the
  wizard's customization can deselect.
* Start menu (per-machine): group **Qucs-S AltAWR** with "Qucs-S Simulator"
  and "AltAWR Worker" entries; folder removed on uninstall.
* Component GUIDs are derived by WiX from the keypath (stable across
  rebuilds), so MajorUpgrade cleans previous files precisely.

## 4. Files

| file | role |
|------|------|
| `gen-wxs.py` | bundle tree → `msi.wxs` (WiX v4) + `gate.wxs` (v3-compatible) |
| `build-msi.ps1` | native-kit VM build pipeline (upstream deploy steps + worker + WiX; ccache launchers, `ALTAWR_WITH_SOLVER_KLU=ON` + solver gates) |
| `setup-toolchain.ps1` | idempotent native toolchain bootstrap (MinGW/Qt/CMake/Ninja/.NET/WiX/ccache zips + the vendored SuiteSparse KLU prefix build) |
| `verify-install.ps1` | quiet install/uninstall matrix + worker bare probe + GUI start |
| `tests-installed.ps1` | install-gated functional suite: worker protocol probe (GREETING decode + bare-probe liveness), qucsator_rf + ngspice smoke, GUI smoke — against the INSTALLED product only |
| `lint-linux.sh` | Linux gate: synthetic tree → xmllint + `wixl` real MSI build |
| `third-party/suitesparse/` | vendored SuiteSparse 7.6.1 minimal set (KLU 2.3.2 + AMD 3.3.1 + COLAMD 3.3.2 + BTF 2.3.1 + SuiteSparse_config 7.6.1, unmodified) + flat static-lib CMakeLists + `VENDOR-NOTE.md` |

## 5. Gates and the install-then-test policy

**The policy (user directive, 16.12.2026): «все тесты новых версий на win
только после установки через пакет» —**

> **Windows testing = build MSI → install → test installed.** Every piece
> of functional validation on Windows runs against the product installed
> from the MSI (`C:\Program Files\Qucs-S AltAWR\`) — never against the
> build tree (`msi-build\build*`) or the bundle prefix
> (`msi-build\qucs-suite`). Loose-binary testing on the VM is not a gate.

Concretely:

* **Linux (laptop, before any VM work)**:
  1. worker cross-compile (`infra/worker-win/cross_compile.sh` in the
     altawr repo) — proves the worker sources still build with MinGW;
  2. `lint-linux.sh` — the generated WiX source builds a **real MSI** on
     Linux via msitools `wixl` from a synthetic tree, and the MSI's tables
     are inspected (Master/Slave features, worker file, shortcuts).
* **Windows (VM)**: `build-msi.ps1` gates the configure output on the
  AltAWR bridge being enabled, on the **klu solver backend being compiled
  in for both the GUI and the worker**, and the worker import table being
  system-DLL-only; `verify-install.ps1` runs the install/uninstall matrix
  and ends with the product **installed**; `tests-installed.ps1` is the
  install-gated functional suite (worker GREETING protocol probe with the
  §5.2 bare-probe liveness contract, qucsator_rf netlist smoke, ngspice
  batch smoke, GUI start) — all steps execute the INSTALLED exes; the VM
  agent captures the interactive wizard, Start menu and GUI screenshots
  against the installed copy; the installed worker is probed from the
  laptop over the tunnel with `probe_worker.py`.
* **Not shippable, not a gate**: the runopt headless suite
  (`altawr_runopt_test` et al.) is a build-tree ctest binary the MSI does
  not install — it stays a Linux/cmake gate; on Windows the Run-dialog
  behavior is covered by the agent's interactive pass against the
  installed qucs-s.exe.

### Gate-flavor differences (gate.wxs vs msi.wxs)

`wixl` (msitools 0.103) has no UI extension, no `MediaTemplate` (a `Media`
element is used), no `RemoveFolder/@Directory`, and no
`Component/@Feature`; the gate flavor omits those (feature wiring is via
`Feature/ComponentRef` in both flavors). The real MSI is only ever built by
WiX v4 on the VM; the gate exists to catch generator/regressions without a
VM window.

## 6. Running it on the VM (the one-window cycle)

```powershell
# 0. sources: fork branch with the altawr-core SUBMODULE pinned in the
#    branch (see §2 discipline; --recurse-submodules covers it; a manual
#    `git submodule update --init` does it for an existing checkout)
git clone --recurse-submodules -b altawr/base git@github.com:whetherharder/qucs_s.git C:\Work\AltAwr\qucs_s
git -C C:\Work\AltAwr\qucs_s submodule status   # the pinned core sha -> evidence

# 1. toolchain (once; persists on the VM disk; no msys2/fork involved;
#    also builds the vendored SuiteSparse KLU prefix C:\tools\suitesparse
#    and installs ccache)
powershell -ExecutionPolicy Bypass -File C:\Work\AltAwr\qucs_s\contrib\AltAWR-MSI\setup-toolchain.ps1 *> C:\Work\AltAwr\msi-evidence\setup-toolchain.log

# 2. build + MSI (ccache-cached; the first post-change build is cold,
#    rebuilds are the fast incremental case)
powershell -ExecutionPolicy Bypass -File C:\Work\AltAwr\qucs_s\contrib\AltAWR-MSI\build-msi.ps1 *> C:\Work\AltAwr\msi-evidence\build-msi.log

# 3. verify (quiet matrix; ends with the product installed), then the
#    functional suite against the INSTALLED product, then the agent does
#    the interactive wizard + screenshots; the installed worker is probed
#    from the laptop
powershell -ExecutionPolicy Bypass -File contrib\AltAWR-MSI\verify-install.ps1 -MsiPath C:\Work\AltAwr\msi-build\out\*.msi -GuiHoldSeconds 180
powershell -ExecutionPolicy Bypass -File contrib\AltAWR-MSI\tests-installed.ps1 *> C:\Work\AltAwr\msi-evidence\tests-installed.log
```

Artifacts (the MSI, logs, screenshots) are NOT committed; they go to
`altawr/results/msi-20261215/` (untracked).

## 7. Offline toolchain bundle (reusable artifact)

Prepared on the notebook (pypi/download.qt.io reachable there) and scp'd
over the tunnel to `C:\Work\AltAwr\offline-bundle\` — makes the VM build
mirror-independent and future VM reinstalls one-run:

```
offline-bundle\
  Qt\6.9.3\mingw_64\...       Qt kit, aqt-extracted (qtbase/qtsvg/qttools/
                              qttranslations archives only — the fork
                              needs no QML; ~270 MB)
  Qt\Tools\mingw1310_64\...   paired MinGW-w64 13.1.0 compiler (~1 GB)
  7zr.exe                     7-Zip standalone console (extracts ngspice)
  cmake\cmake-4.5.1-windows-x86_64.zip
  ninja\ninja-win.zip
  dotnet\dotnet-sdk-8.0.428-win-x64.zip
  ccache\ccache-4.14.4-windows-x86_64.zip  (pinned GitHub release; the
                              offline-bundle-preferred zip of the compile
                              cache — nothing else is fetched for KLU: the
                              SuiteSparse sources are vendored in the fork)
  nuget\wix.4.0.6.nupkg            (dotnet tool install --add-source)
  nuget\wixtoolset.ui.wixext.4.0.6.nupkg  (wix reads NuGet.Config)
  ngspice-47_64.7z            consumed by build-msi.ps1 (46 was removed
                              from sourceforge — moved to old-releases;
                              47 ships the same Spice64 layout)
```

Reproduce on the notebook:

```bash
python3 -m venv /tmp/aqt-venv && /tmp/aqt-venv/bin/pip install aqtinstall
/tmp/aqt-venv/bin/aqt install-qt windows desktop 6.9.3 win64_mingw \
    --archives qtbase qtsvg qttools qttranslations --outputdir <bundle>/Qt
/tmp/aqt-venv/bin/aqt install-tool windows desktop tools_mingw1310 \
    qt.tools.win64_mingw1310 --outputdir <bundle>/Qt
# + curl the zips/nupkgs per the layout above
```

`setup-toolchain.ps1` prefers the bundle per component (idempotent
"already present" checks unchanged; the aqt/mirror path stays as the
fallback for anything missing from the bundle).

## 8. Fast cached rebuild (ccache) — the «сборка пакета должна быть быстрая» requirement

The VM build must include all current changes AND stay fast. The mechanism
is the same one the Linux gates use (altawr PR #91: ccache + shared
FetchContent):

* `setup-toolchain.ps1` installs **ccache 4.14.4** (official Windows
  x86_64 zip, offline-bundle preferred, machine PATH - see the PIN NOTE in
  2) and persists
  `CCACHE_DIR=C:\Work\AltAwr\.ccache` as machine env — the cache lives on
  persistent VM disk and is reused across builds, VM reboots and window
  cycles.
* `build-msi.ps1` passes
  `-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache`
  to **both** configures (the fork suite and the altawr worker) and prints
  `ccache --show-stats` after the build (the evidence line for the
  fast-rebuild property). The cache keys are pinned
  to the checkout root like on Linux (`CCACHE_BASEDIR`, `hash_dir = false`),
  and the printed stats are this build's (counters zeroed at the start).
  The recipe requires ccache 4.x.
* Cost profile: only the FIRST build after toolchain install (or after the
  pinned core/fork sha changes) is cold; every rebuild reuses the cache —
  the embedded `CI_VERSION` (fork hash) hashes into only the small set of
  TUs that consume it, everything else hits.
* ccache.exe is a native Windows binary (no msys2 runtime, nothing forks).
  On hosts with a broken virtual CPUID the 4.x hashing path may fault - the
  cloud-VM case documented in the PIN NOTE in 2; the physical build host is
  not affected.


## 9. Full-functionality build (the default)

Since 17.12.2026 the FULL build is the default (user directive: «дефолтная
сборка — полная»): running either script with no flags builds the MSI
with ALL optional AltAWR backends compiled in:

* `-DALTAWR_ENABLE_NLOPT=ON`, `-DALTAWR_ENABLE_PAGMO=ON` — the whole
  certified algorithm registry of the Run dialog (14 entries instead of
  Grid/Random);
* the OpenBLAS solver backend (auto-detect by prefix; suite and worker).

`-MinimalFunctionality` on either script (or the machine env
`ALTAWR_MSI_MINIMAL=1`) opts out and restores the previous minimal MSI.
The legacy `-FullFunctionality` switch / `ALTAWR_MSI_FULL=1` are accepted
and now just mean the default, so older command lines keep working.

### What `setup-toolchain.ps1` provisions (full kit, the default)

Idempotent, everything is built by the kit's own Qt MinGW-w64 13.1.0
compiler (no prebuilt binaries exist for this ABI/CRT — today's MSYS2
packages are UCRT / GCC 15):

* `C:\tools\boost` — Boost 1.86.0 (archive `boost_1_86_0.7z`, sha256
  `413ee9d5754d0ac5994a3bf70c3b5606b10f33824fdd56cf04d425f2fc6bb8ce`,
  official archives.boost.io manifest), `b2 --with-serialization
  link=static runtime-link=shared` ->
  `libboost_serialization-mgw13-mt-x64-1_86.a`;
* `C:\tools\tbb` — oneTBB 2021.13.0, static (tarball `v2021.13.0`, sha256
  `3ad5dd08954b39d113dc5b3f8a8dc6dc1fd5250032b7c491eb07aed5c94133e1` —
  pin computed on the VM);
* `C:\tools\openblas` — OpenBLAS 0.3.28, static, `NOFORTRAN=ON`,
  `C_LAPACK=ON`, `NUM_THREADS=1`, `TARGET=NEHALEM` (tarball sha256
  `f1003466ad074e9b0c8d421a204121100b0751c96fc6fcf3d1456bd12f8a00a1` —
  pin computed on the VM). Needs `CMAKE_POLICY_VERSION_MINIMUM=3.5`
  (OpenBLAS declares cmake_minimum_required 2.8.5) and a dummy
  `CMAKE_Fortran_COMPILER_ID=GNU` (a legacy `if()` in ctest/); the
  `f77blas.h` header is generated per the Makefile.install recipe
  (guard + openblas_config.h + common_interface.h), since the
  NOFORTRAN install does not install it;
* `<Tmp>\full-src\nlopt-src` and `pagmo-src` — pinned clones
  (NLopt 2.10.0 @ `7d04da19236148f9ae9d8dfa470a2264f5d2aa33`;
  esa/pagmo2 2.20.0 @ `f3f3932ea2bd4fce0aa7a07bb1626561ef8b84b9`),
  passed to configure via `FETCHCONTENT_SOURCE_DIR_NLOPT` /
  `FETCHCONTENT_SOURCE_DIR_PAGMO_SOURCE` (no network FetchContent; the
  fork's CMake verifies the commits anyway).

### What `build-msi.ps1` adds (full kit, the default)

* `-DPAGMO_BUILD_STATIC_LIBRARY=ON` (otherwise the GUI would import
  libpagmo.dll), `BOOST_ROOT`, `TBB_DIR`;
* the worker is built as before (no nlopt/pagmo — the worker only
  computes); OpenBLAS is picked up via `CMAKE_PREFIX_PATH` in both
  roles.

### Gates

* Boost found (configure);
* after the build, `nm qucs-s.exe`: `nlopt_*` symbols (4 checkpoints),
  `pagmo::`, `tbb::`, `boost::serialization` and openblas
  (`zgetrf_`/`zgetrs_`/`openblas_get_config`/`openblas_set_num_threads`);
* the payload sweep removes the FetchContent subprojects' dev files
  (`include\pagmo`, `include\nlopt*.h(pp)`, `lib\cmake\nlopt|pagmo`,
  `lib\libnlopt.a`, `lib\libpagmo.a`, `lib\pkgconfig\nlopt.pc` + empty
  dirs) and requires a clean payload (no `*.a` in lib, no
  libpagmo.dll);
* gen-wxs yields the same 852 components as the default build.

### Result on the VM (17.12.2026)

MSI 35,375,696 B, sha256
`938AB186317B0C80C6CF83FDD3C1CDE238BE2C1D7A42E8AA8401EDCE0D23F97F`;
`verify-install.ps1` PASS 22/0; `tests-installed.ps1` PASS 9/0.

### Known limitation

None left. The former limitation — the fork's CMakeLists.txt built NLopt
with `NLOPT_LUKSAN OFF ... FORCE`, so LD_LBFGS/LD_VAR1/LD_VAR2 appeared in
the combo but did not work — was fixed in fork PR #28 (commit `8f2f1c23`):
the line is now `set(NLOPT_LUKSAN ON CACHE BOOL "" FORCE)`, proven by the
Luksan e2e run in the W-J fork gate (ctest 7/7, 910 checks).

### Stage orchestration

In the VM-local `stage-runner.ps1` the flag was passed as
`$FullFunctionality = $true`; with the default-full inversion that line is
a harmless no-op (the switch is accepted, the default is already full) —
no stage-runner edit is required.
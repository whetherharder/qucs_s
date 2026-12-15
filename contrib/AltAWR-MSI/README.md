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
* **Host tools for qucsator_rf**: winflexbison 2.5.26 (win_flex 2.6.4 /
  win_bison 3.8.2), GNU gperf 3.3 (MSYS2 ucrt64 package + the kit's own
  runtime DLLs app-local), dos2unix 7.5.8 — the same set upstream CI
  installs via msys2; versions + sha256 digests recorded in
  `msi-evidence/hosttools-provenance.txt`.

### altawr-core delivery discipline (git, pinned sha)

The VM must ALWAYS build against a PINNED altawr core — today's
S9-vs-bridge link skew (bridge built against pre-S9 core API; core tree
drifted) is the proof. Transport (user directive, 16.12.2026): **git, not
tarballs** — a shallow fetch of the exact pinned sha from the private
`whetherharder/altawr` (deploy key on the VM), never a default-main clone:

```powershell
git init C:\Work\AltAwr\altawr-core
git -C C:\Work\AltAwr\altawr-core remote add origin https://github.com/whetherharder/altawr.git
git -C C:\Work\AltAwr\altawr-core fetch --depth 1 origin <pinned-sha>
git -C C:\Work\AltAwr\altawr-core checkout FETCH_HEAD
```

The resolved sha goes into the evidence. The one-off tarball used for the
current build (6c85cbd) is retired once this rebuild completes.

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
| `build-msi.ps1` | native-kit VM build pipeline (upstream deploy steps + worker + WiX) |
| `setup-toolchain.ps1` | idempotent native toolchain bootstrap (MinGW/Qt/CMake/Ninja/.NET/WiX zips) |
| `verify-install.ps1` | quiet install/uninstall matrix + worker bare probe + GUI start |
| `lint-linux.sh` | Linux gate: synthetic tree → xmllint + `wixl` real MSI build |

## 5. Gates

* **Linux (laptop, before any VM work)**:
  1. worker cross-compile (`infra/worker-win/cross_compile.sh` in the
     altawr repo) — proves the worker sources still build with MinGW;
  2. `lint-linux.sh` — the generated WiX source builds a **real MSI** on
     Linux via msitools `wixl` from a synthetic tree, and the MSI's tables
     are inspected (Master/Slave features, worker file, shortcuts).
* **Windows (VM)**: `build-msi.ps1` gates the configure output on the
  AltAWR bridge being enabled and the worker import table being
  system-DLL-only; `verify-install.ps1` runs the install/uninstall matrix;
  the VM agent captures the interactive wizard, Start menu and GUI
  screenshots; the installed worker is probed from the laptop over the
  tunnel with `probe_worker.py`.

### Gate-flavor differences (gate.wxs vs msi.wxs)

`wixl` (msitools 0.103) has no UI extension, no `MediaTemplate` (a `Media`
element is used), no `RemoveFolder/@Directory`, and no
`Component/@Feature`; the gate flavor omits those (feature wiring is via
`Feature/ComponentRef` in both flavors). The real MSI is only ever built by
WiX v4 on the VM; the gate exists to catch generator/regressions without a
VM window.

## 6. Running it on the VM (the one-window cycle)

```powershell
# 0. sources: fork branch (public -> git clone) + altawr core (private ->
#    scp a tarball from the laptop to C:\Work\AltAwr\altawr-core.tar.gz and
#    extract with tar -xzf ... -C altawr-core --strip-components=1)
git clone --recurse-submodules -b altawr/msi-packaging https://github.com/whetherharder/qucs_s.git C:\Work\AltAwr\qucs_s

# 1. toolchain (once; persists on the VM disk; no msys2/fork involved)
powershell -ExecutionPolicy Bypass -File C:\Work\AltAwr\qucs_s\contrib\AltAWR-MSI\setup-toolchain.ps1 *> C:\Work\AltAwr\msi-evidence\setup-toolchain.log

# 2. build + MSI
powershell -ExecutionPolicy Bypass -File C:\Work\AltAwr\qucs_s\contrib\AltAWR-MSI\build-msi.ps1 *> C:\Work\AltAwr\msi-evidence\build-msi.log

# 3. verify (quiet matrix), then the agent does the interactive wizard +
#    screenshots; the installed worker is probed from the laptop
powershell -ExecutionPolicy Bypass -File contrib\AltAWR-MSI\verify-install.ps1 -MsiPath C:\Work\AltAwr\msi-build\out\*.msi -GuiHoldSeconds 180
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


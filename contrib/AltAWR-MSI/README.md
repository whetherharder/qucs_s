# AltAWR MSI packaging (Windows) — ONE installer, both roles

Deliverable of GUI slice G2: a Windows MSI that installs **both roles** of
the AltAWR multinode setup in one pass —

* **master**: the qucs-s GUI (this fork, with the AltAWR bridge: pre-flight,
  "Run AltAWR optimization..." with parallel configuration and live
  monitoring plots, checkpoint/continue, results plots),
* **slave**: `altawr-worker.exe` — the statically linked multinode worker
  daemon (altawr core, plain C++17, no Qt).

User requirements: *"для windows нужна сборка msi все должно легко ставиться;
один и тот же msi и мастер и slave"* — double-click, next-next-finish, both
roles, clean uninstall.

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

* `build-msi.sh` (MSYS2 ucrt64 bash) is a port of the upstream
  `build-windows` job plus the worker build + WiX step.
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
  CMakeLists; CPack also needs `CPACK_WIX_LICENSE_RTF`, offers no first-class
  control of extra Start-menu shortcuts, and its WiX invocation is harder to
  debug remotely on the VM. The hand-written wxs is ~40 lines of product
  metadata + generated payload and keeps upstream's CMake untouched.
* **Inno Setup (upstream as-is)**: rejected — produces setup.exe, not MSI;
  user explicitly wants MSI.
* **Reuse upstream's Windows release binaries + inject altawr pieces**:
  evaluated and rejected honestly — the AltAWR bridge (importer, Run AltAWR
  dialog, plots) is **compiled into** qucs-s.exe (static library linked into
  the qucs-s target), so stock binaries do not contain it and there is no
  injection path.

### Windows build path: VM-native MSYS2 (chosen) vs Linux cross-compile

* **Chosen: build on the VM (altawr-win-dev) in MSYS2 ucrt64** — the exact
  toolchain upstream uses for its shipped Windows installers, so runtime
  behavior (which Qt6 DLLs, which MinGW runtime, windeployqt layout) is
  proven by upstream CI. One-time cost: MSYS2 + Qt6 ucrt64 packages
  (~30–60 min, persists on the VM disk for future builds).
  * The **worker** is also built on the VM in the same environment with the
    phase-B static flags (`-static -static-libgcc -static-libstdc++`); its
    import table is asserted system-DLL-only in `build-msi.sh`.
* **Cross-compilation of the full Qt6 GUI from Linux (MXE)**: rejected —
  MXE's Qt6 support is still partial (the fork needs Core, Gui, Widgets,
  Svg, SvgWidgets, Xml, PrintSupport, Multimedia, LinguistTools; MXE qt6
  coverage of svg/multimedia/tools is not release-grade), and windeployqt
  has no Linux-hosted MinGW-Qt6 equivalent of the upstream flow. The worker
  alone does cross-compile trivially (phase B, `infra/worker-win/
  cross_compile.sh` — still the Linux-side build gate), but the GUI decides
  the path.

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
| `build-msi.sh` | VM build pipeline (upstream deploy steps + worker + WiX) |
| `setup-toolchain.ps1` | idempotent VM bootstrap: MSYS2 + ucrt64 Qt6 toolchain + .NET SDK + wix tool |
| `verify-install.ps1` | quiet install/uninstall matrix + worker bare probe + GUI start |
| `lint-linux.sh` | Linux gate: synthetic tree → xmllint + `wixl` real MSI build |

## 5. Gates

* **Linux (laptop, before any VM work)**:
  1. worker cross-compile (`infra/worker-win/cross_compile.sh` in the
     altawr repo) — proves the worker sources still build with MinGW;
  2. `lint-linux.sh` — the generated WiX source builds a **real MSI** on
     Linux via msitools `wixl` from a synthetic tree, and the MSI's tables
     are inspected (Master/Slave features, worker file, shortcuts).
* **Windows (VM)**: `build-msi.sh` asserts the bridge is configured in and
  the worker import table is system-DLL-only; `verify-install.ps1` runs the
  install/uninstall matrix; the VM agent captures the interactive wizard,
  Start menu and GUI screenshots; the installed worker is probed from the
  laptop over the tunnel with `probe_worker.py`.

### Gate-flavor differences (gate.wxs vs msi.wxs)

`wixl` (msitools 0.103) has no UI extension, no `MediaTemplate` (a `Media`
element is used), no `RemoveFolder/@Directory`, and no
`Component/@Feature`; the gate flavor omits those (feature wiring is via
`Feature/ComponentRef` in both flavors). The real MSI is only ever built by
WiX v4 on the VM; the gate exists to catch generator/regressions without a
VM window.

## 6. Running it on the VM (the one-window cycle)

```powershell
# 1. toolchain (once; persists on the VM disk)
powershell -ExecutionPolicy Bypass -File C:\Work\AltAwr\qucs_s\contrib\AltAWR-MSI\setup-toolchain.ps1

# 2. sources: fork branch + altawr core (altawr repo is private -> scp a
#    tarball of CMakeLists.txt + cmake/ + src/ + tests/ from the laptop to
#    C:\Work\AltAwr\altawr-core; the fork is public -> git clone)
cd C:\Work\AltAwr
git clone --recurse-submodules -b altawr/msi-packaging https://github.com/whetherharder/qucs_s.git

# 3. build + MSI
C:\msys64\usr\bin\bash.exe -lc 'export MSYSTEM=UCRT64; /c/Work/AltAwr/qucs_s/contrib/AltAWR-MSI/build-msi.sh'

# 4. verify (quiet matrix), then the agent does the interactive wizard +
#    screenshots; the installed worker is probed from the laptop
powershell -ExecutionPolicy Bypass -File contrib\AltAWR-MSI\verify-install.ps1 -MsiPath C:\Work\AltAwr\msi-build\out\*.msi -GuiHoldSeconds 180
```

Artifacts (the MSI, logs, screenshots) are NOT committed; they go to
`altawr/results/msi-20261215/` (untracked).

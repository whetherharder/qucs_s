# Vendored SuiteSparse 7.6.1 minimal set (Windows MSI `klu` solver backend)

- **Upstream**: SuiteSparse 7.6.1 (github.com/DrTimothyAldenDavis/SuiteSparse,
  tag `v7.6.1`; tarball sha256
  `ab1992802723b09aca3cbb0f4dc9b2415a781b9ad984ed934c7d8a0dcc31bc42`).
- **Pin**: unmodified upstream sources, pruned to the minimal dependency
  closure of SuiteSparse KLU and to the int32 API the altawr core's
  `src/engine/detail/solver_klu.cpp` uses (`klu_z_*` complex + the shared
  int32 `klu_*`); the int64 variants (`klu_l_*` / `klu_zl_*`), demos, docs,
  MATLAB matrices and Tcov are not vendored.
- **Package versions inside 7.6.1**: KLU 2.3.2, AMD 3.3.1, COLAMD 3.3.2,
  BTF 2.3.1, SuiteSparse_config 7.6.1. The headers carry cross-package
  version floor checks (`KLU__VERSION` requires SuiteSparse_config >= 7.6.0,
  AMD >= 3.3.1, COLAMD >= 3.3.2, BTF >= 2.3.1) — the same KLU 2.3.2 the S9
  backend measurements on Linux used (Ubuntu libsuitesparse-dev 1:7.6.1).
- **Licenses** (per-file SPDX in the sources; `LICENSE.txt` is the upstream
  top-level license): KLU + BTF LGPL-2.1+; AMD, COLAMD, SuiteSparse_config
  BSD-3-clause. License constraints are not a selection factor
  (docs/parallel-architecture.md §0); the LGPL static-linking obligation is
  satisfied by the source availability of this vendored tree in this
  repository.
- **Why vendored instead of a build-time fetch**: the MSI chain builds on
  the Windows VM (altawr-win-dev) whose toolchain is deliberately
  mirror-independent (offline bundle first, pinned-URL fallback); the same
  pattern as Eigen 3.4.0 vendored into the altawr core
  (`vendor/source/eigen-3.4.0` + ALTAWR-VENDOR-NOTE.md). No upstream source
  is modified — the only added file is this note plus
  `CMakeLists.txt` (a ~120-line flat static build, not upstream's per-
  package CMake machinery).
- **Used by**: `setup-toolchain.ps1` (builds the five static libs into
  `C:\tools\suitesparse`), `build-msi.ps1` (`-DALTAWR_WITH_SOLVER_KLU=ON`
  + `CMAKE_PREFIX_PATH` for both the fork suite and the worker configure).
  Verified on the laptop: the vendored build compiles warning-free with
  gcc and solves a 2x2 complex system bit-identically to the system
  SuiteSparse 7.6.1 (`klu_z_factor`/`klu_z_solve`, BTF+AMD defaults).
- **Not used in the certified default path**: the certified bit-exact
  golden evidence binds to the `own` backend; an external-backend build
  re-records those numbers by design (core CMakeLists, certified-solver-bits
  flag). The runtime default chain on this Windows build resolves to `klu`
  (sparse first, the user-approved direction; `own` remains compiled in as
  the certified fallback).

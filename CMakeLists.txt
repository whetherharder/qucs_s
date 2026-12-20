# CMP0079 NEW: the optional AltAWR bridge library (set up below, after the
# qucs/ subdirectory) links into the qucs-s target that is created inside
# qucs/. The default must be set before cmake_minimum_required initializes
# the policy defaults.
set(CMAKE_POLICY_DEFAULT_CMP0079 NEW)

cmake_minimum_required(VERSION 3.10)
PROJECT(qucs-suite CXX)

set(QUCS_NAME "qucs-s")

# Prohibit in-source builds
if("${CMAKE_BINARY_DIR}" STREQUAL "${CMAKE_SOURCE_DIR}")
  message(
    FATAL_ERROR
      "QUCS-S: You cannot build in a source directory (or any directory with "
      "CMakeLists.txt file). Please make a build subdirectory. Feel free to "
      "remove CMakeCache.txt and CMakeFiles.")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

file (STRINGS "${qucs-suite_SOURCE_DIR}/VERSION" QUCS_VERSION)

if(DEFINED CI_VERSION)
    set(PROJECT_VERSION "${CI_VERSION}")
else()
    set(PROJECT_VERSION "${QUCS_VERSION}")
endif()

message(STATUS "Configuring Qucs: VERSION ${PROJECT_VERSION}")

set(GIT "")
if(EXISTS ${CMAKE_SOURCE_DIR}/.git )
  find_package(Git)
  # Get the latest abbreviated commit hash of the working branch
  execute_process(
    COMMAND ${GIT_EXECUTABLE} log --pretty=format:%h -n 1
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE GIT_COMMIT_HASH
  )
  set(GIT ${GIT_COMMIT_HASH})
  message(STATUS "Found Git repository, last commit hash: ${GIT}")
endif()

message(STATUS "${PROJECT_NAME} ${CMAKE_INSTALL_PREFIX} ${qucs-suite_BINARY_DIR}" )

find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets LinguistTools)
set(QT_VERSION ${Qt6Core_VERSION})

message(STATUS "Qt Version: " ${QT_VERSION})

add_definitions(${QT_DEFINITIONS})
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_definitions(QT_NO_DEBUG_OUTPUT)
endif()

# The AltAWR plot platform (the W-F slice): Qt Charts is the adopted
# plotting platform for the two AltAWR graph surfaces (the results view and
# the live monitor) — every future graph feature lands on the library's
# tested feature set. ON (the default) compiles the Qt Charts widgets and
# makes them the default plot of both entry points; the native RectDiagram
# widgets stay compiled either way as the built-in fallback, forced
# wholesale at run time by the environment ALTAWR_USE_NATIVE_DIAGRAMS=1
# (a rollback that needs no rebuild). When the Qt6 Charts module is not
# found the option auto-disables: the fork builds exactly like before, on
# the native plots. The find_package runs BEFORE add_subdirectory(qucs) on
# purpose: imported targets are directory-scoped, and the qucs-s target
# (defined in the qucs/ subdirectory) links Qt6::Charts when the AltAWR
# bridge is enabled with the Qt Charts widgets.
option(ALTAWR_QTCHARTS
    "Use the Qt Charts widgets for the AltAWR results/monitor plots" ON)
if(ALTAWR_QTCHARTS)
    find_package(Qt6 COMPONENTS Charts QUIET)
    if(TARGET Qt6::Charts)
        message(STATUS "AltAWR Qt Charts: the Qt6 Charts module is "
            "available (the AltAWR panels default to it when the bridge "
            "is enabled)")
    else()
        message(STATUS "AltAWR Qt Charts: the Qt6 Charts module was not "
            "found — the native RectDiagram plots stay (the built-in "
            "fallback)")
    endif()
endif()

enable_testing()

add_subdirectory( qucs )

# ------------------------------------------------------------------
# Optional AltAWR bridge (canonical JSON export/import of the current
# schematic). Point ALTAWR_CORE_DIR at the altawr repository to enable the
# "File -> Export AltAWR canonical JSON...", "File -> Import AltAWR
# canonical JSON (patched)..." and "File -> Run AltAWR optimization..."
# menu actions and the altawr_bridge_test / altawr_opt_e2e_test /
# altawr_runopt_test ctests. Without it the fork builds exactly like
# upstream: no altawr sources are compiled and the menu items stay absent.
set(ALTAWR_CORE_DIR "" CACHE PATH
    "Path to the altawr repository (provides the canonical schematic importer)")
# The submodule binding (user directive 17.12.2026: the forks in use connect
# the altawr core as a submodule; a change that needs a different core
# commit updates the submodule pointer in the SAME PR — the pin travels
# with the code that needs it). An empty ALTAWR_CORE_DIR defaults to the
# altawr-core submodule checkout, so `git submodule update --init` + cmake
# is the whole setup; an explicit non-empty ALTAWR_CORE_DIR still wins (the
# certified path-based gates keep working unchanged). A fresh clone without
# `git submodule update --init` builds exactly like upstream, with a named
# notice.
if(NOT ALTAWR_CORE_DIR)
  if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/altawr-core/src/core/qucs_s_importer.hpp")
    set(ALTAWR_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/altawr-core")
  elseif(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.gitmodules")
    message(STATUS
        "AltAWR bridge: the altawr-core submodule is not initialized "
        "(run: git submodule update --init); building without the AltAWR "
        "bridge, exactly like upstream")
  endif()
endif()

# The Run AltAWR optimization dialog lists NLopt LN_SBPLX only when the
# altawr e2e core was compiled with its NLopt adapter (ALTAWR_WITH_NLOPT).
# OFF by default so the default fork build stays offline-reproducible.
option(ALTAWR_ENABLE_NLOPT
    "Build the Run AltAWR optimization with the pinned serial NLopt adapter"
    OFF)

# The same gate for the pinned pagmo adapter (run-monitor configuration
# slice): the archipelago/sga/sade/de1220 algorithm entries of the Run
# dialog and the pagmo seed surface are listed/available only when this is
# ON. OFF by default (mirrors ALTAWR_ENABLE_NLOPT).
option(ALTAWR_ENABLE_PAGMO
    "Build the Run AltAWR optimization with the pinned serial pagmo adapter"
    OFF)

if(ALTAWR_CORE_DIR AND EXISTS "${ALTAWR_CORE_DIR}/src/core/qucs_s_importer.hpp")
  find_package(ZLIB REQUIRED)

  # The Qt Charts module gate (see ALTAWR_QTCHARTS above; the find_package
  # itself ran before add_subdirectory(qucs) — directory-scoped imported
  # targets): ALTAWR_WITH_QTCHARTS is the compile-time switch the plot
  # factories of qucs-altawr-plotwidgets read.
  set(ALTAWR_WITH_QTCHARTS OFF)
  if(ALTAWR_QTCHARTS AND TARGET Qt6::Charts)
    set(ALTAWR_WITH_QTCHARTS ON)
  endif()

  # The in-process e2e core (Run AltAWR optimization) links the full altawr
  # import chain, including the AWR netlist importer and its expression
  # evaluator. The evaluator has two committed core eras and the bridge
  # supports both (this glue is fork-side by design — the core source list
  # lives in this file):
  #  - peglib era (the altawr lineage through PR #103 / core 7d8020f): the
  #    declarative grammar src/core/awr_expr.peg is embedded at configure
  #    time — the same embed the altawr repository's cmake/ExprGrammar.cmake
  #    performs — and parsed with the vendored cpp-peglib header
  #    (sha256-verified against the core's pin).
  #  - muParserX era (altawr W-N, commit 09f6917+; merged main ed6816f):
  #    the vendored muParserX computation engine compiles beside the bridge
  #    exactly as the core's own altawr_muparserx target does (the same 39
  #    sources, the same include directory and warning isolation). The
  #    public expression header stays engine-free in both eras, so the only
  #    glue beyond the shared source list is the include directory that
  #    lets the core's src/core/expression.cpp find mpParser.h.
  set(ALTAWR_PEGLIB_DIR "${ALTAWR_CORE_DIR}/vendor/source/cpp-peglib")
  set(ALTAWR_MUPARSERX_DIR "${ALTAWR_CORE_DIR}/vendor/source/muparserx")
  if(EXISTS "${ALTAWR_CORE_DIR}/src/core/awr_expr.peg")
    file(SHA256 "${ALTAWR_PEGLIB_DIR}/peglib.h" ALTAWR_PEGLIB_ACTUAL_SHA256)
    if(NOT ALTAWR_PEGLIB_ACTUAL_SHA256 STREQUAL
        "27f9d4fd75e717422b94bd8c57c6c1ca41694ab604550caa67902724b811d2ec")
      message(FATAL_ERROR
          "Vendored cpp-peglib peglib.h sha256 mismatch: "
          "${ALTAWR_PEGLIB_ACTUAL_SHA256} (pinned Release v1.31.0, "
          "commit 8bf60e6df2659fe8a6c39f338f559a6f30493d46)")
    endif()
    file(READ "${ALTAWR_CORE_DIR}/src/core/awr_expr.peg"
        ALTAWR_EXPR_GRAMMAR_TEXT)
    if(ALTAWR_EXPR_GRAMMAR_TEXT MATCHES "\\)AWRPEG\"")
      message(FATAL_ERROR
          "awr_expr.peg contains the raw-string terminator; rename the delimiter")
    endif()
    set(ALTAWR_EXPR_GRAMMAR_EMBEDDED
        "R\"AWRPEG(${ALTAWR_EXPR_GRAMMAR_TEXT})AWRPEG\"")
    file(GENERATE
        OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/core/awr_expr_grammar.hpp"
        CONTENT " // Generated at configure time from altawr src/core/awr_expr.peg. DO NOT EDIT.
// The committed .peg file is the auditable grammar artifact; this header
// embeds it byte-for-byte for the cpp-peglib parser generator.
#pragma once
#include <string_view>
namespace altawr::core {
inline constexpr std::string_view kAwrExprGrammar =
    ${ALTAWR_EXPR_GRAMMAR_EMBEDDED};
} // namespace altawr::core
")
    set(ALTAWR_BRIDGE_EVALUATOR_ERA "peglib")
  elseif(EXISTS "${ALTAWR_MUPARSERX_DIR}/parser/mpParser.cpp")
    # The same vendored-tree target the core builds (core CMakeLists
    # altawr_muparserx): its own static library keeps the third-party tree
    # warning-isolated from the certified fork; the callback signatures
    # carry unused parameters once NDEBUG removes the assert()s that
    # reference them, hence the scoped -Wno-unused-parameter.
    add_library(altawr_fork_muparserx STATIC
        "${ALTAWR_MUPARSERX_DIR}/parser/mpError.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpFuncCmplx.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpFuncCommon.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpFuncMatrix.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpFuncNonCmplx.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpFuncStr.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpICallback.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpIOprt.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpIOprtBinShortcut.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpIPackage.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpIToken.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpIValReader.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpIValue.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpValReader.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpIfThenElse.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpOprtBinAssign.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpOprtBinCommon.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpOprtBinShortcut.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpOprtCmplx.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpOprtIndex.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpOprtMatrix.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpOprtNonCmplx.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpOprtPostfixCommon.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpPackageCmplx.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpPackageCommon.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpPackageMatrix.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpPackageNonCmplx.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpPackageStr.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpPackageUnit.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpParser.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpParserBase.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpParserMessageProvider.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpRPN.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpScriptTokens.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpTokenReader.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpValue.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpValueCache.cpp"
        "${ALTAWR_MUPARSERX_DIR}/parser/mpVariable.cpp"
    )
    target_include_directories(altawr_fork_muparserx PUBLIC
        "${ALTAWR_MUPARSERX_DIR}/parser")
    target_compile_features(altawr_fork_muparserx PUBLIC cxx_std_17)
    if(MSVC)
      target_compile_options(altawr_fork_muparserx PRIVATE /W4 /permissive-)
    else()
      target_compile_options(altawr_fork_muparserx PRIVATE -Wall -Wextra
          -Wpedantic -Wno-unused-parameter)
      # MinGW-w64 kits: the pristine upstream mpTypes.h uses int64_t
      # (mpDefines.h: MUP_INT_TYPE) after including only <string> <iostream>
      # <sstream> <vector> <map> <complex> - a transitive <stdint.h> that
      # glibc provides but the MinGW-w64 libstdc++ headers do not. The TUs
      # whose first include is mpTypes.h then fail with "'int64_t' does not
      # name a type" (Qt's paired MinGW-w64 GCC 13.1.0, the altawr-win-dev MSI
      # kit: 5 of the first 6 TUs of a flagless build-msi.ps1 run on
      # altawr/base a9c05019 x core d83751e). Force the standard header for
      # this target only - the same third-party scoping as
      # -Wno-unused-parameter; the vendored tree stays pristine (the core's
      # own altawr_muparserx carries the same fix: altawr
      # vm/mingw-muparserx-cstdint).
      if(MINGW)
        target_compile_options(altawr_fork_muparserx PRIVATE -include cstdint)
      endif()
    endif()
    set(ALTAWR_BRIDGE_EVALUATOR_ERA "muparserx")
  else()
    message(FATAL_ERROR
        "Unsupported altawr core evaluator layout at ${ALTAWR_CORE_DIR}: "
        "neither the peglib grammar (src/core/awr_expr.peg) nor the "
        "vendored muParserX tree (vendor/source/muparserx/parser) is "
        "present; the fork bridge supports both committed eras")
  endif()

  add_library(qucs_altawr_bridge STATIC
    qucs/qucs-altawr-bridge.cpp
    qucs/qucs-altawr-canonical.cpp
    qucs/qucs-altawr-engine.cpp
    qucs/qucs-altawr-export.cpp
    qucs/qucs-altawr-goalvis.cpp
    qucs/qucs-altawr-layout.cpp
    qucs/qucs-altawr-monitor.cpp
    qucs/qucs-altawr-optsetup.cpp
    qucs/qucs-altawr-project.cpp
    qucs/qucs-altawr-projecttree.cpp
    qucs/qucs-altawr-resultplot.cpp
    qucs/qucs-altawr-runopt.cpp
    qucs/qucs-altawr-empdialog.cpp
    qucs/qucs-altawr-sync.cpp
    qucs/qucs-altawr-variablesdialog.cpp
    qucs/qucs-altawr-rundialog.cpp
    qucs/qucs-altawr-runsettings.cpp
    "${ALTAWR_CORE_DIR}/src/core/ast.cpp"
    "${ALTAWR_CORE_DIR}/src/core/circuit.cpp"
    "${ALTAWR_CORE_DIR}/src/core/qucs_s_importer.cpp"
    "${ALTAWR_CORE_DIR}/src/core/canonical_json_importer.cpp"
    "${ALTAWR_CORE_DIR}/src/core/awr_netlist_importer.cpp"
    "${ALTAWR_CORE_DIR}/src/core/expression.cpp"
    "${ALTAWR_CORE_DIR}/src/optimizer/objective.cpp"
    "${ALTAWR_CORE_DIR}/src/optimizer/optimization.cpp"
    "${ALTAWR_CORE_DIR}/src/optimizer/parallel_executor.cpp"
    "${ALTAWR_CORE_DIR}/src/optimizer/detail/jsonl.cpp"
    "${ALTAWR_CORE_DIR}/src/optimizer/multistart.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/evaluation.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/detail/mna.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/detail/solver_backend.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/ideal_rlc.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/awr_closed_form.cpp"
    # COAXI2 (core PR #108, altawr main 47bfa7c): mna.cpp and hybrid.cpp
    # reference the coaxi2 engine symbols, so the closed-form source must be
    # compiled into the bridge alongside them.
    "${ALTAWR_CORE_DIR}/src/engine/coaxi2.cpp"
    # RCCOAX (core PR #110, altawr main d83751e): mna.cpp, hybrid.cpp and
    # e2e_core.cpp reference the rccoax engine symbols (rccoaxParameters /
    # rccoaxResolveSection / RccoaxLibrary::resolve), and awr_netlist_importer
    # references the core-side geometry validator validateRccoaxGeometry — the
    # two engine sources plus the core geometry source must be compiled into
    # the bridge alongside them.
    "${ALTAWR_CORE_DIR}/src/core/rccoax.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/rccoax.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/rccoax_library.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/mlin.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/mlin_awr_model.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/mlin_geometry.cpp"
    "${ALTAWR_CORE_DIR}/src/engine/hybrid.cpp"
    "${ALTAWR_CORE_DIR}/src/emp_patcher/emp_patcher.cpp"
    "${ALTAWR_CORE_DIR}/src/tools/e2e_core.cpp"
    "${ALTAWR_CORE_DIR}/src/tools/opt_checkpoint.cpp"
    # The run-history sink (wave W-L, core PR #100): e2e_core and
    # optimization.cpp reference history::RunWriter, so the bridge compiles
    # the same three history sources (plus the vendored sqlite amalgamation)
    # the core's altawr_history library carries. The fork bridge compiles
    # the core sources directly, so a new core dependency must be mirrored
    # here — the W-P fork gate caught the stale list as undefined
    # history::RunWriter symbols.
    "${ALTAWR_CORE_DIR}/src/history/history_db.cpp"
    "${ALTAWR_CORE_DIR}/src/history/run_writer.cpp"
    "${ALTAWR_CORE_DIR}/src/history/jsonl_import.cpp"
    "${ALTAWR_CORE_DIR}/vendor/source/sqlite-3.45.1/sqlite3.c"
    # The remote worker stack (parallel-remote GUI slice): the control-side
    # transport, protocol, circuit codec and RemoteBackend — the same four
    # sources the altawr repository's altawr_remote library compiles
    # (worker_server/worker_main stay worker-daemon side and are not part
    # of the GUI). The Run dialog's remote-worker section binds
    # E2eConfig::remote_backend_factory through these and reuses the
    # RemoteBackend constructor as its GREETING connect probe.
    "${ALTAWR_CORE_DIR}/src/remote/socket.cpp"
    "${ALTAWR_CORE_DIR}/src/remote/protocol.cpp"
    "${ALTAWR_CORE_DIR}/src/remote/circuit_codec.cpp"
    "${ALTAWR_CORE_DIR}/src/remote/remote_backend.cpp"
    # The import-editability emp-export client (the GUI's Save as -> AWR
    # project route speaks the worker's EMP_EXPORT job directly).
    "${ALTAWR_CORE_DIR}/src/remote/emp_export_client.cpp"
  )
  target_include_directories(qucs_altawr_bridge PUBLIC
      "${ALTAWR_CORE_DIR}/src"
      "${CMAKE_CURRENT_BINARY_DIR}/generated"
      # the results view hosts the native diagram classes (qucs/diagrams),
      # whose headers resolve their siblings against the qucs source dir
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs")
  # The evaluator-era include: the peglib-era core parses the embedded
  # grammar through the vendored cpp-peglib header (SYSTEM: pristine
  # third-party); the muParserX-era core compiles src/core/expression.cpp
  # against mpParser.h, carried by the altawr_fork_muparserx target above
  # (linked below, next to the Qt/ZLIB leaf set). The vendored sqlite
  # amalgamation's headers (the history writer) are era-independent.
  if(ALTAWR_BRIDGE_EVALUATOR_ERA STREQUAL "peglib")
    target_include_directories(qucs_altawr_bridge SYSTEM PUBLIC
        "${ALTAWR_PEGLIB_DIR}")
  endif()
  target_include_directories(qucs_altawr_bridge SYSTEM PUBLIC
      # the vendored sqlite amalgamation's headers (the history writer).
      "${ALTAWR_CORE_DIR}/vendor/source/sqlite-3.45.1")
  target_compile_definitions(qucs_altawr_bridge PUBLIC ALTAWR_BRIDGE=1)
  # The certified RCCOAX RLGC library shipped with the core (the
  # AWR's-own-RLGC-tables route, docs/rccoax-rlgc-route.md; the file the
  # provenance pins by fnv1a64 hash): the fork's Run dialog resolves it as
  # the DEFAULT rccoax_library of a run whose circuit carries RCCOAX
  # elements (qucs-altawr-runopt.cpp), so a real AWR transcription runs
  # out of the box. The existence check stays at run time.
  target_compile_definitions(qucs_altawr_bridge PRIVATE
      ALTAWR_RCCOAX_LIBRARY_FILE="${ALTAWR_CORE_DIR}/tests/data/awr/rccoax/library/rccoax_rlgc_library.json")
  # The installed copy the Run dialog resolves relative to the binary (the
  # baked build-tree path exists only inside a build container).
  install(FILES "${ALTAWR_CORE_DIR}/tests/data/awr/rccoax/library/rccoax_rlgc_library.json"
      DESTINATION share/qucs-s/altawr)
  # The muParserX-era evaluator engine (private implementation detail of the
  # bridge, exactly like the core's altawr_core PRIVATE altawr_muparserx
  # link): the static target carries the engine symbols and the include
  # directory the core's expression.cpp compiles against; the public
  # expression header stays engine-free, so nothing else in the fork sees it.
  if(TARGET altawr_fork_muparserx)
    target_link_libraries(qucs_altawr_bridge PRIVATE altawr_fork_muparserx)
  endif()
  # The sqlite defaults of the core's altawr_sqlite library (the shared
  # multi-process contract relies on the serialized threadsafe default).
  set_source_files_properties(
      "${ALTAWR_CORE_DIR}/vendor/source/sqlite-3.45.1/sqlite3.c"
      PROPERTIES COMPILE_DEFINITIONS "SQLITE_ENABLE_API_ARMOR=0")
  # Sparse-default REV 2 core (results/sparse-default-20261216/REVIEW.md):
  # ONE multi-backend binary — the bridge compiles detail/mna.cpp and
  # detail/solver_backend.cpp directly, so the runtime registry (and the
  # Run dialog's solver-backend combo) is whatever this fork build includes.
  # own (the certified golden carrier) is always compiled in; the externals
  # mirror the altawr repository's inclusion rules: eigen auto-when-vendored
  # in ALTAWR_CORE_DIR, openblas/klu auto-when-found, with explicit
  # ALTAWR_WITH_SOLVER_<NAME>=on/off overrides (auto default). The runtime
  # default chain over the compiled-in set is klu > openblas > eigen > own
  # (sparse first per the approved direction; own = the certified fallback).
  set(ALTAWR_WITH_SOLVER_EIGEN "auto" CACHE STRING
      "Eigen solver backend in the fork bridge: auto|on|off")
  set(ALTAWR_WITH_SOLVER_OPENBLAS "auto" CACHE STRING
      "OpenBLAS solver backend in the fork bridge: auto|on|off")
  set(ALTAWR_WITH_SOLVER_KLU "auto" CACHE STRING
      "SuiteSparse KLU solver backend in the fork bridge: auto|on|off")

  string(TOLOWER "${ALTAWR_WITH_SOLVER_EIGEN}" ALTAWR_BRIDGE_EIGEN_MODE)
  set(ALTAWR_BRIDGE_EIGEN_INCLUDE FALSE)
  if(ALTAWR_BRIDGE_EIGEN_MODE MATCHES "^(off|false|0|no)$")
  elseif(ALTAWR_BRIDGE_EIGEN_MODE MATCHES "^(on|true|1|yes)$")
    if(NOT EXISTS "${ALTAWR_CORE_DIR}/vendor/source/eigen-3.4.0/Eigen/Dense")
      message(FATAL_ERROR "ALTAWR_WITH_SOLVER_EIGEN=on: the vendored Eigen 3.4.0 is missing "
          "at ${ALTAWR_CORE_DIR}/vendor/source/eigen-3.4.0")
    endif()
    set(ALTAWR_BRIDGE_EIGEN_INCLUDE TRUE)
  elseif(EXISTS "${ALTAWR_CORE_DIR}/vendor/source/eigen-3.4.0/Eigen/Dense")
    set(ALTAWR_BRIDGE_EIGEN_INCLUDE TRUE)
  endif()
  if(ALTAWR_BRIDGE_EIGEN_INCLUDE)
    target_compile_definitions(qucs_altawr_bridge PRIVATE ALTAWR_WITH_SOLVER_EIGEN=1)
    target_include_directories(qucs_altawr_bridge SYSTEM PRIVATE
        "${ALTAWR_CORE_DIR}/vendor/source/eigen-3.4.0")
    target_sources(qucs_altawr_bridge PRIVATE
        "${ALTAWR_CORE_DIR}/src/engine/detail/solver_eigen.cpp")
  endif()

  string(TOLOWER "${ALTAWR_WITH_SOLVER_OPENBLAS}" ALTAWR_BRIDGE_OPENBLAS_MODE)
  set(ALTAWR_BRIDGE_OPENBLAS_INCLUDE FALSE)
  if(NOT ALTAWR_BRIDGE_OPENBLAS_MODE MATCHES "^(off|false|0|no)$")
    find_path(ALTAWR_BRIDGE_OPENBLAS_INCLUDE_DIR NAMES cblas.h openblas_config.h
        PATH_SUFFIXES openblas-pthread openblas)
    find_library(ALTAWR_BRIDGE_OPENBLAS_LIBRARY NAMES openblas)
    if(ALTAWR_BRIDGE_OPENBLAS_INCLUDE_DIR AND ALTAWR_BRIDGE_OPENBLAS_LIBRARY)
      set(ALTAWR_BRIDGE_OPENBLAS_INCLUDE TRUE)
    elseif(ALTAWR_BRIDGE_OPENBLAS_MODE MATCHES "^(on|true|1|yes)$")
      message(FATAL_ERROR "ALTAWR_WITH_SOLVER_OPENBLAS=on: OpenBLAS not found")
    endif()
  endif()
  if(ALTAWR_BRIDGE_OPENBLAS_INCLUDE)
    target_compile_definitions(qucs_altawr_bridge PRIVATE ALTAWR_WITH_SOLVER_OPENBLAS=1)
    target_include_directories(qucs_altawr_bridge SYSTEM PRIVATE
        "${ALTAWR_BRIDGE_OPENBLAS_INCLUDE_DIR}")
    target_link_libraries(qucs_altawr_bridge PUBLIC "${ALTAWR_BRIDGE_OPENBLAS_LIBRARY}")
    target_sources(qucs_altawr_bridge PRIVATE
        "${ALTAWR_CORE_DIR}/src/engine/detail/solver_openblas.cpp")
  endif()

  string(TOLOWER "${ALTAWR_WITH_SOLVER_KLU}" ALTAWR_BRIDGE_KLU_MODE)
  set(ALTAWR_BRIDGE_KLU_INCLUDE FALSE)
  if(NOT ALTAWR_BRIDGE_KLU_MODE MATCHES "^(off|false|0|no)$")
    find_path(ALTAWR_BRIDGE_KLU_INCLUDE_DIR NAMES klu.h PATH_SUFFIXES suitesparse)
    find_library(ALTAWR_BRIDGE_KLU_LIBRARY NAMES klu)
    find_library(ALTAWR_BRIDGE_KLU_BTF_LIBRARY NAMES btf)
    find_library(ALTAWR_BRIDGE_KLU_AMD_LIBRARY NAMES amd)
    find_library(ALTAWR_BRIDGE_KLU_COLAMD_LIBRARY NAMES colamd)
    find_library(ALTAWR_BRIDGE_KLU_SUITESPARSECONFIG_LIBRARY NAMES suitesparseconfig)
    if(ALTAWR_BRIDGE_KLU_INCLUDE_DIR AND ALTAWR_BRIDGE_KLU_LIBRARY)
      set(ALTAWR_BRIDGE_KLU_INCLUDE TRUE)
    elseif(ALTAWR_BRIDGE_KLU_MODE MATCHES "^(on|true|1|yes)$")
      message(FATAL_ERROR "ALTAWR_WITH_SOLVER_KLU=on: SuiteSparse KLU not found")
    endif()
  endif()
  if(ALTAWR_BRIDGE_KLU_INCLUDE)
    target_compile_definitions(qucs_altawr_bridge PRIVATE ALTAWR_WITH_SOLVER_KLU=1)
    target_include_directories(qucs_altawr_bridge SYSTEM PRIVATE
        "${ALTAWR_BRIDGE_KLU_INCLUDE_DIR}")
    target_sources(qucs_altawr_bridge PRIVATE
        "${ALTAWR_CORE_DIR}/src/engine/detail/solver_klu.cpp")
    target_link_libraries(qucs_altawr_bridge PUBLIC "${ALTAWR_BRIDGE_KLU_LIBRARY}")
    foreach(_altawr_klu_dep BTF AMD COLAMD SUITESPARSECONFIG)
      if(ALTAWR_BRIDGE_KLU_${_altawr_klu_dep}_LIBRARY)
        target_link_libraries(qucs_altawr_bridge PUBLIC
            "${ALTAWR_BRIDGE_KLU_${_altawr_klu_dep}_LIBRARY}")
      endif()
    endforeach()
  endif()

  message(STATUS "AltAWR bridge solver backends: own (always) + "
      "${ALTAWR_BRIDGE_EIGEN_INCLUDE},${ALTAWR_BRIDGE_OPENBLAS_INCLUDE},${ALTAWR_BRIDGE_KLU_INCLUDE}"
      " (eigen,openblas,klu included)")
  target_compile_features(qucs_altawr_bridge PUBLIC cxx_std_17)
  set_target_properties(qucs_altawr_bridge PROPERTIES AUTOMOC ON)
  target_link_libraries(qucs_altawr_bridge PUBLIC
      Qt6::Core Qt6::Widgets ZLIB::ZLIB)
  # The W-L core run-history leaf embedded with the rest of the core
  # sources (the optimizer's run path references altawr::history::RunWriter,
  # so the bridge archive must carry it): the same three sources the
  # altawr repository's altawr_history target compiles plus the vendored
  # SQLite amalgamation it is pimpl'd over (sqlite3 stays an implementation
  # detail; compiled without the warning set like the core's own leaf).
  enable_language(C)
  set(ALTAWR_BRIDGE_SQLITE_C "${ALTAWR_CORE_DIR}/vendor/source/sqlite-3.45.1/sqlite3.c")
  target_sources(qucs_altawr_bridge PRIVATE
      "${ALTAWR_CORE_DIR}/src/history/history_db.cpp"
      "${ALTAWR_CORE_DIR}/src/history/run_writer.cpp"
      "${ALTAWR_CORE_DIR}/src/history/jsonl_import.cpp"
      "${ALTAWR_BRIDGE_SQLITE_C}")
  set_source_files_properties("${ALTAWR_BRIDGE_SQLITE_C}" PROPERTIES
      COMPILE_OPTIONS "-w" COMPILE_DEFINITIONS "SQLITE_ENABLE_API_ARMOR=0")
  target_include_directories(qucs_altawr_bridge PRIVATE
      "${ALTAWR_CORE_DIR}/vendor/source/sqlite-3.45.1")
  if(ALTAWR_ENABLE_NLOPT)
    enable_language(C)
    find_package(Git REQUIRED)
    # The same pinned serial NLopt build the altawr repository's
    # cmake/OptimizationDependencies.cmake fetches (official NLopt CMake
    # build, reduced to its C library).
    set(ALTAWR_NLOPT_VERSION "2.10.0")
    set(ALTAWR_NLOPT_COMMIT "7d04da19236148f9ae9d8dfa470a2264f5d2aa33")
    set(NLOPT_CXX OFF CACHE BOOL "AltAWR uses the NLopt C API" FORCE)
    set(NLOPT_FORTRAN OFF CACHE BOOL "" FORCE)
    set(NLOPT_PYTHON OFF CACHE BOOL "" FORCE)
    set(NLOPT_OCTAVE OFF CACHE BOOL "" FORCE)
    set(NLOPT_MATLAB OFF CACHE BOOL "" FORCE)
    set(NLOPT_GUILE OFF CACHE BOOL "" FORCE)
    set(NLOPT_JAVA OFF CACHE BOOL "" FORCE)
    set(NLOPT_SWIG OFF CACHE BOOL "" FORCE)
    # The LGPL Luksan family is ENABLED (DEFECT 2 fix, 2026-12-17): the
    # certified LD_LBFGS/LD_VAR1/LD_VAR2 registry entries run only when the
    # fetched NLopt carries the Luksan solvers — with OFF the combo listed
    # them and the run failed mid-flight ("produced no best evaluation").
    # Mirrors the altawr core's own pinned-NLopt build (S10 enablement,
    # 2026-12-15; the family is audited deterministic). LGPL applies to the
    # fetched build only and is informational — the fork is not distributed
    # (user decision, 2025-12-15).
    set(NLOPT_LUKSAN ON CACHE BOOL "" FORCE)
    set(NLOPT_TESTS OFF CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS OFF)
    include(FetchContent)
    FetchContent_Declare(nlopt
        GIT_REPOSITORY https://github.com/stevengj/nlopt.git
        GIT_TAG "${ALTAWR_NLOPT_COMMIT}"
        GIT_SHALLOW FALSE
        GIT_PROGRESS TRUE
    )
    FetchContent_MakeAvailable(nlopt)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${nlopt_SOURCE_DIR}"
        OUTPUT_VARIABLE ALTAWR_NLOPT_ACTUAL_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY
    )
    if(NOT ALTAWR_NLOPT_ACTUAL_COMMIT STREQUAL ALTAWR_NLOPT_COMMIT)
      message(FATAL_ERROR
          "NLopt source pin mismatch: ${ALTAWR_NLOPT_ACTUAL_COMMIT} != ${ALTAWR_NLOPT_COMMIT}")
    endif()
    # Mirrors the PRIVATE defines the altawr repository sets on its optimizer
    # library: the e2e core dispatches the nlopt algorithm on them, the run
    # dialog lists the NLopt entry on them, and the adapter reports the
    # pinned source version/commit through them.
    target_compile_definitions(qucs_altawr_bridge PUBLIC
        ALTAWR_WITH_NLOPT=1
        ALTAWR_NLOPT_SOURCE_VERSION="${ALTAWR_NLOPT_VERSION}"
        ALTAWR_NLOPT_SOURCE_COMMIT="${ALTAWR_NLOPT_COMMIT}")
    target_link_libraries(qucs_altawr_bridge PUBLIC nlopt)
  endif()
  if(ALTAWR_ENABLE_PAGMO)
    find_package(Git REQUIRED)
    find_package(Boost 1.74 REQUIRED COMPONENTS serialization)
    find_package(TBB REQUIRED)
    # The same pinned pagmo build the altawr repository's
    # cmake/OptimizationDependencies.cmake fetches (esa/pagmo2 2.20.0; the
    # pinned commit is asserted and the version re-checked like altawr).
    set(ALTAWR_PAGMO_COMMIT "f3f3932ea2bd4fce0aa7a07bb1626561ef8b84b9")
    set(ALTAWR_PAGMO_VERSION "2.20.0")
    include(FetchContent)
    set(PAGMO_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(PAGMO_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
    set(PAGMO_BUILD_TUTORIALS OFF CACHE BOOL "" FORCE)
    set(PAGMO_WITH_EIGEN3 OFF CACHE BOOL "" FORCE)
    set(PAGMO_WITH_NLOPT OFF CACHE BOOL "" FORCE)
    set(PAGMO_WITH_IPOPT OFF CACHE BOOL "" FORCE)
    set(PAGMO_ENABLE_IPO OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(pagmo_source
        GIT_REPOSITORY https://github.com/esa/pagmo2.git
        GIT_TAG "${ALTAWR_PAGMO_COMMIT}"
        GIT_SHALLOW FALSE
        GIT_PROGRESS TRUE
    )
    FetchContent_MakeAvailable(pagmo_source)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${pagmo_source_SOURCE_DIR}"
        OUTPUT_VARIABLE ALTAWR_PAGMO_ACTUAL_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        COMMAND_ERROR_IS_FATAL ANY
    )
    if(NOT ALTAWR_PAGMO_ACTUAL_COMMIT STREQUAL ALTAWR_PAGMO_COMMIT)
      message(FATAL_ERROR
          "pagmo source pin mismatch: ${ALTAWR_PAGMO_ACTUAL_COMMIT} != ${ALTAWR_PAGMO_COMMIT}")
    endif()
    file(READ "${pagmo_source_SOURCE_DIR}/CMakeLists.txt" ALTAWR_PAGMO_CMAKE_SOURCE)
    if(NOT ALTAWR_PAGMO_CMAKE_SOURCE MATCHES
        "project\\(pagmo VERSION 2\\.20\\.0 LANGUAGES CXX C\\)")
      message(FATAL_ERROR "Pinned pagmo source does not declare version 2.20.0")
    endif()
    target_compile_definitions(qucs_altawr_bridge PUBLIC
        ALTAWR_WITH_PAGMO=1
        ALTAWR_PAGMO_SOURCE_VERSION="${ALTAWR_PAGMO_VERSION}"
        ALTAWR_PAGMO_SOURCE_COMMIT="${ALTAWR_PAGMO_COMMIT}")
    target_link_libraries(qucs_altawr_bridge PUBLIC pagmo Boost::serialization TBB::tbb)
  endif()
  # WinSock2 is the Windows transport of src/remote/socket.cpp (the same
  # rule the altawr repository's altawr_remote target applies).
  if(WIN32)
    target_link_libraries(qucs_altawr_bridge PUBLIC ws2_32)
  endif()
  # plain signature: qucs/CMakeLists.txt links qucs-s with the plain form
  target_link_libraries(qucs-s qucs_altawr_bridge)
  # The results view hosts the native diagram classes of the qucs-s target
  # (RectDiagram/Graph/Diagram, compiled once into qucs-s), so its
  # translation unit lives in the qucs-s target, not in the bridge library.
  # qucs-altawr-plotwidgets is the plot selection (the Qt Charts default,
  # the native fallback — always compiled). The Qt Charts widgets compile
  # in when ALTAWR_WITH_QTCHARTS; Qt6::Charts links into qucs-s then (the
  # module is a build dependency of the AltAWR panels only, nothing
  # upstream touches it).
  target_compile_definitions(qucs_altawr_bridge PUBLIC
      $<$<BOOL:${ALTAWR_WITH_QTCHARTS}>:ALTAWR_WITH_QTCHARTS=1>)
  target_sources(qucs-s PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultview.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitordialog.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-plotwidgets.cpp")
  if(ALTAWR_WITH_QTCHARTS)
    target_sources(qucs-s PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartpanels.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultchart.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitorchart.cpp")
    find_package(Qt6 COMPONENTS Charts REQUIRED)
    # plain signature: the qucs-s target links with the plain form (the
    # qucs/CMakeLists.txt convention; mixing signatures is a CMake error)
    target_link_libraries(qucs-s Qt6::Charts)
  endif()
  if(NOT MSVC)
    # the qucs-s target builds with -w in Release; re-enable the altawr
    # warning level for these AltAWR-facing translation units
    set_source_files_properties(
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitordialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-plotwidgets.cpp"
        PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic")
    if(ALTAWR_WITH_QTCHARTS)
      set_source_files_properties(
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartview.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartpanels.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultchart.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitorchart.cpp"
          PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic")
    endif()
  endif()
  if(NOT MSVC)
    # the AltAWR-facing code is held to the altawr repository's own
    # warning level (it compiles altawr core sources with the same set)
    target_compile_options(qucs_altawr_bridge PRIVATE -Wall -Wextra -Wpedantic)
  endif()

  add_executable(altawr_bridge_test test/altawr/altawr_bridge_test.cpp)
  target_include_directories(altawr_bridge_test
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/qucs")
  target_link_libraries(altawr_bridge_test PRIVATE qucs_altawr_bridge)
  add_test(NAME altawr_bridge_test
      COMMAND altawr_bridge_test
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_lumped_ideal.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/msub_mlin.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_opt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/msub_mlin_opt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_opt_bad.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/r_opt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/msub_mlin_lopt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/coax_coaxi2.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/rccoax_rlgc.sch")

  # The readable import (canonical JSON -> schematic text): passthrough
  # round trip, the deterministic auto-layout on the real Filt6resT2
  # document (48 elements: 22 rccoax + 13 coaxi2 + 13 capacitor) and its
  # readability checks run headless.
  add_executable(altawr_layout_test test/altawr/altawr_layout_test.cpp)
  target_include_directories(altawr_layout_test
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/qucs")
  target_compile_features(altawr_layout_test PUBLIC cxx_std_17)
  target_link_libraries(altawr_layout_test PRIVATE qucs_altawr_bridge)
  add_test(NAME altawr_layout_test
      COMMAND altawr_layout_test
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/coax_coaxi2.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/filt6resT2_mean.altawr.json")

  # The AltAWR engine as the GUI simulator (the sidecar-backed Simulate
  # route): the sidecar property round trip (inject/parse/resolve with the
  # named fail-fasts), the W-O dataset targets of the canonical project,
  # the certified single evaluation of the real Filt6resT2 document (22
  # rccoax + 13 coaxi2, 241-point grid) with the provenance line and the
  # sub-5-second budget, the qucs dataset text of the restored graph
  # bindings, and the missing/corrupt sidecar error paths — all headless.
  add_executable(altawr_engine_test test/altawr/altawr_engine_test.cpp)
  target_include_directories(altawr_engine_test
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/qucs")
  target_compile_features(altawr_engine_test PUBLIC cxx_std_17)
  target_link_libraries(altawr_engine_test PRIVATE qucs_altawr_bridge)
  add_test(NAME altawr_engine_test
      COMMAND altawr_engine_test
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/filt6resT2_awrlayout.altawr.json")

  # The import-editability save path (dual save + editing): the certified
  # symbols travel verbatim, the no-edit save sync is byte-identical, an
  # edited page syncs with every other canonical member byte-exact, the
  # annotation moves follow the page, and the variables editor edits/
  # reverts/broken-expression paths -- all headless.
  add_executable(altawr_sync_test test/altawr/altawr_sync_test.cpp)
  target_include_directories(altawr_sync_test
      PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/qucs")
  target_compile_features(altawr_sync_test PUBLIC cxx_std_17)
  target_link_libraries(altawr_sync_test PRIVATE qucs_altawr_bridge)
  add_test(NAME altawr_sync_test
      COMMAND altawr_sync_test
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/filt6resT2_awrlayout.altawr.json"
              "${ALTAWR_CORE_DIR}/tests/data/qucs_s/filt6resT2.full.page.sch")

  # Headless end-to-end proof of the optimization loop: the bridge export of
  # Opt-marked schematics is consumed by the real altawr core canonical JSON
  # importer plus OptimizationVariable::fromCircuit (the optimizer's exact
  # entry point). Same sources as the altawr repository's altawr_optimizer /
  # altawr_engine libraries, minus the optional external solvers.
  add_executable(altawr_opt_e2e_test test/altawr/altawr_opt_e2e_test.cpp)
  target_include_directories(altawr_opt_e2e_test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs" "${ALTAWR_CORE_DIR}/src")
  target_compile_features(altawr_opt_e2e_test PUBLIC cxx_std_17)
  target_link_libraries(altawr_opt_e2e_test PRIVATE qucs_altawr_bridge)
  target_sources(altawr_opt_e2e_test PRIVATE
      "${ALTAWR_CORE_DIR}/src/core/canonical_json_importer.cpp"
      "${ALTAWR_CORE_DIR}/src/optimizer/objective.cpp"
      "${ALTAWR_CORE_DIR}/src/optimizer/optimization.cpp"
      "${ALTAWR_CORE_DIR}/src/optimizer/parallel_executor.cpp"
      "${ALTAWR_CORE_DIR}/src/optimizer/detail/jsonl.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/evaluation.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/detail/mna.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/ideal_rlc.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/awr_closed_form.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/coaxi2.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/rccoax.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/rccoax_library.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/mlin.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/mlin_awr_model.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/mlin_geometry.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/hybrid.cpp"
  )
  add_test(NAME altawr_opt_e2e_test
      COMMAND altawr_opt_e2e_test
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_opt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/msub_mlin_opt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/r_opt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/msub_mlin_lopt.sch")
  if(NOT MSVC)
    target_compile_options(altawr_bridge_test PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(altawr_opt_e2e_test PRIVATE -Wall -Wextra -Wpedantic)
  endif()

  # Headless proof of the one-click run: pre-flight of the current schematic
  # text -> in-process e2e run (Grid, deterministic) -> import-back plan.
  # Same sources as the bridge library (the orchestration under test lives
  # there); no widgets are involved.
  add_executable(altawr_runopt_test test/altawr/altawr_runopt_test.cpp)
  target_include_directories(altawr_runopt_test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/components"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/dialogs"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/geometry"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/paintings"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/extsimkernels"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/spicecomponents"
      "${CMAKE_BINARY_DIR}/qucs"
      "${ALTAWR_CORE_DIR}/src")
  target_compile_features(altawr_runopt_test PUBLIC cxx_std_20)
  set_target_properties(altawr_runopt_test PROPERTIES AUTOMOC ON)
  # mirrors the qucs target: config.h (QUCS_NAME/PACKAGE_VERSION) is used by
  # misc.cpp and the diagram classes when HAVE_CONFIG_H is set
  target_compile_definitions(altawr_runopt_test PRIVATE HAVE_CONFIG_H)
  target_link_libraries(altawr_runopt_test PRIVATE qucs_altawr_bridge)
  # The results-view smoke compiles the qucs-altawr-resultview widget and
  # the native diagram classes (qucs/diagrams, normally part of the qucs-s
  # target) plus misc.cpp into this headless binary; the stub carries the
  # global QucsSettings main.cpp normally defines. Warning flags follow the
  # qucs target conventions: the AltAWR-facing files at the altawr level,
  # the fork-owned diagram/misc files suppressed (-w, the qucs-s Release
  # convention).
  target_sources(altawr_runopt_test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultview.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitordialog.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-plotwidgets.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/diagram.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/graph.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/rectdiagram.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/marker.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/element.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/mnemo.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/misc.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/altawr_runopt_stubs.cpp")
  if(ALTAWR_WITH_QTCHARTS)
    # The Qt Charts widgets join the smoke binary (the plot factory the
    # dialogs use selects them by default).
    target_sources(altawr_runopt_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartpanels.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultchart.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitorchart.cpp")
    find_package(Qt6 COMPONENTS Charts REQUIRED)
    target_link_libraries(altawr_runopt_test PRIVATE Qt6::Charts)
  endif()
  add_test(NAME altawr_runopt_test
      COMMAND altawr_runopt_test
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_runopt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_opt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_opt_bad.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_lumped_ideal.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_runopt_dual.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/filt6resT2_mean.altawr.json")
  if(NOT MSVC)
    set_source_files_properties(
        "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/altawr_runopt_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitordialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-plotwidgets.cpp"
        PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic")
    if(ALTAWR_WITH_QTCHARTS)
      set_source_files_properties(
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartview.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartpanels.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultchart.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitorchart.cpp"
          PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic")
    endif()
    set_source_files_properties(
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/diagram.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/graph.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/rectdiagram.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/marker.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/element.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/mnemo.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/misc.cpp"
        PROPERTIES COMPILE_OPTIONS "-w")
  endif()

  # Headless proof of the "Save as -> AltAWR session..." export (the G5
  # bundle): the golden ind-l ring session of the G5 acceptance
  # (results/g5-awr-ring-20261216) exports a patched .emp byte-identical to
  # the certified golden ind-l.opt.emp, the checkpoint copy is
  # byte-identical, the manifest names the members with digests and the
  # '5' -> '1' nH patch step, and the fail-fasts (missing/stale checkpoint,
  # missing .emp, manifest suffix, overwrite) leave no partial bundles.
  add_executable(altawr_export_test test/altawr/altawr_export_test.cpp)
  target_include_directories(altawr_export_test PRIVATE
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs" "${ALTAWR_CORE_DIR}/src")
  target_compile_features(altawr_export_test PUBLIC cxx_std_17)
  target_link_libraries(altawr_export_test PRIVATE qucs_altawr_bridge)
  add_test(NAME altawr_export_test
      COMMAND altawr_export_test
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/indl_runopt.sch"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/ind-l.emp"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/ind-l.opt.emp"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/indl_runopt.sch.altawr.optstate.json"
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/lpf_opt.sch")
  if(NOT MSVC)
    set_source_files_properties(
        "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/altawr_export_test.cpp"
        PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra;-Wpedantic")
  endif()

  # Headless proof of the Qt Charts plot platform (the W-F slice): chart
  # construction from the fixture curves and goals (series counts, the dB
  # transform values, the dash/color mapping, the goal panels), the monitor
  # feed -> series growth on the K-th publish, the legend labels (the
  # QLegend replacing the G3 chips), the per-goal final-cost rename and the
  # zoom/pan surface of AltawrChartView. Offscreen platform (the runopt
  # test's convention); the binary doubles as the zoom/pan screenshot
  # source under Xvfb (ALTAWR_QTCHARTS_SHOT_DIR). Only built when the Qt
  # Charts widgets are compiled in.
  if(ALTAWR_WITH_QTCHARTS)
    add_executable(altawr_qtcharts_test test/altawr/altawr_qtcharts_test.cpp)
    target_include_directories(altawr_qtcharts_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/components"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/dialogs"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/geometry"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/paintings"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/extsimkernels"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/spicecomponents"
        "${CMAKE_BINARY_DIR}/qucs"
        "${ALTAWR_CORE_DIR}/src")
    target_compile_features(altawr_qtcharts_test PUBLIC cxx_std_20)
    set_target_properties(altawr_qtcharts_test PROPERTIES AUTOMOC ON)
    # mirrors the qucs target: config.h (QUCS_NAME/PACKAGE_VERSION) is used
    # by misc.cpp and the diagram classes when HAVE_CONFIG_H is set
    target_compile_definitions(altawr_qtcharts_test PRIVATE HAVE_CONFIG_H)
    target_link_libraries(altawr_qtcharts_test PRIVATE qucs_altawr_bridge
        Qt6::Charts)
    # The same widget set the runopt smoke compiles (both plot platforms —
    # the factory selection is part of the proof).
    target_sources(altawr_qtcharts_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitordialog.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-plotwidgets.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartview.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-chartpanels.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-resultchart.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/qucs-altawr-monitorchart.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/diagram.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/graph.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/rectdiagram.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/marker.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/element.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/mnemo.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/qucs/misc.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/altawr_runopt_stubs.cpp")
    add_test(NAME altawr_qtcharts_test COMMAND altawr_qtcharts_test)
    if(NOT MSVC)
      target_compile_options(altawr_qtcharts_test PRIVATE
          -Wall -Wextra -Wpedantic)
      set_source_files_properties(
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/diagram.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/graph.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/rectdiagram.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/marker.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/element.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/mnemo.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/qucs/misc.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/altawr_runopt_stubs.cpp"
          PROPERTIES COMPILE_OPTIONS "-w")
    endif()
  endif()
  message(STATUS "AltAWR canonical JSON bridge: enabled (core: ${ALTAWR_CORE_DIR})")
else()
  target_compile_definitions(qucs-s PRIVATE ALTAWR_BRIDGE=0)
  message(STATUS "AltAWR canonical JSON bridge: disabled "
      "(set -DALTAWR_CORE_DIR=<path to the altawr repository> to enable)")
endif()

# ------------------------------------------------------------------
# Headless diagram-marker test (the trace point markers, the W-C slice):
# the native Diagram/Graph classes compiled into a plain Qt binary — no
# altawr core, no bridge — so it builds (and runs under ctest) in both the
# bridge and the no-bridge fork configurations.
add_executable(altawr_diagram_marker_test
    test/altawr/altawr_diagram_marker_test.cpp)
target_include_directories(altawr_diagram_marker_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/components"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/dialogs"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/geometry"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/paintings"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/extsimkernels"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/spicecomponents"
    "${CMAKE_BINARY_DIR}/qucs")
target_compile_features(altawr_diagram_marker_test PUBLIC cxx_std_20)
set_target_properties(altawr_diagram_marker_test PROPERTIES AUTOMOC ON)
target_compile_definitions(altawr_diagram_marker_test PRIVATE HAVE_CONFIG_H)
target_link_libraries(altawr_diagram_marker_test PRIVATE
    Qt6::Widgets Qt6::Gui Qt6::Core)
target_sources(altawr_diagram_marker_test PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/diagram.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/graph.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/rectdiagram.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/marker.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/element.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/mnemo.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/qucs/misc.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/altawr_runopt_stubs.cpp")
add_test(NAME altawr_diagram_marker_test
    COMMAND altawr_diagram_marker_test)
if(NOT MSVC)
  target_compile_options(altawr_diagram_marker_test PRIVATE
      -Wall -Wextra -Wpedantic)
  set_source_files_properties(
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/diagram.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/graph.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/rectdiagram.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/diagrams/marker.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/element.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/mnemo.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/qucs/misc.cpp"
      "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/altawr_runopt_stubs.cpp"
      PROPERTIES COMPILE_OPTIONS "-w")
endif()

#add_subdirectory( converter )
add_subdirectory( qucs-activefilter )
add_subdirectory( qucs-attenuator )
#add_subdirectory( qucs-doc )
add_subdirectory( qucs-filter )
add_subdirectory( library )
add_subdirectory( qucs-transcalc )
add_subdirectory( qucs-powercombining )

if(EXISTS ${CMAKE_SOURCE_DIR}/qucs-s-spar-viewer/CMakeLists.txt)
    add_subdirectory( qucs-s-spar-viewer )
else()
    message("qucs-s-spar-viewer submodule not found. Please update submodules")
endif()

#add_subdirectory( examples )
if(EXISTS ${CMAKE_SOURCE_DIR}/qucsator_rf/CMakeLists.txt)
    add_subdirectory(qucsator_rf)
else()
    message("Qucsator RF submodule not found. Please update submodules")
endif()

if(EXISTS ${CMAKE_SOURCE_DIR}/rxcalc/CMakeLists.txt)
    add_subdirectory(rxcalc)
else()
	message("RxCalc submodule not found. Please update submodules")
endif()


IF (UPDATE_TRANSLATIONS)
  file(GLOB_RECURSE FILES_TO_TRANSLATE "*.cpp" "*.h" "*.ui")
ENDIF (UPDATE_TRANSLATIONS)
add_subdirectory( translations )

install(DIRECTORY "examples" DESTINATION "share/${QUCS_NAME}")

install(FILES contrib/io.github.ra3xdh.qucs_s.metainfo.xml DESTINATION ${CMAKE_INSTALL_PREFIX}/share/metainfo)

#
# Custom uninstall target. Guarded: the optional pinned pagmo adapter (the
# ALTAWR_ENABLE_PAGMO bridge option) also defines an "uninstall" custom
# target, and whichever subdirectory configures first would collide with
# this one (CMP0002).
if(NOT TARGET uninstall)
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/uninstall.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/uninstall.cmake"
    IMMEDIATE @ONLY)

add_custom_target(uninstall
    COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_BINARY_DIR}/uninstall.cmake)
endif()



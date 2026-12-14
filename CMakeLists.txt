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

enable_testing()

add_subdirectory( qucs )

# ------------------------------------------------------------------
# Optional AltAWR bridge (canonical JSON export/import of the current
# schematic). Point ALTAWR_CORE_DIR at the altawr repository to enable the
# "File -> Export AltAWR canonical JSON..." and "File -> Import AltAWR
# canonical JSON (patched)..." menu actions and the altawr_bridge_test
# ctest. Without it the fork builds exactly like upstream: no altawr
# sources are compiled and the menu items stay absent.
set(ALTAWR_CORE_DIR "" CACHE PATH
    "Path to the altawr repository (provides the canonical schematic importer)")

if(ALTAWR_CORE_DIR AND EXISTS "${ALTAWR_CORE_DIR}/src/core/qucs_s_importer.hpp")
  add_library(qucs_altawr_bridge STATIC
    qucs/qucs-altawr-bridge.cpp
    qucs/qucs-altawr-canonical.cpp
    "${ALTAWR_CORE_DIR}/src/core/ast.cpp"
    "${ALTAWR_CORE_DIR}/src/core/circuit.cpp"
    "${ALTAWR_CORE_DIR}/src/core/qucs_s_importer.cpp"
  )
  target_include_directories(qucs_altawr_bridge PUBLIC "${ALTAWR_CORE_DIR}/src")
  target_compile_definitions(qucs_altawr_bridge PUBLIC ALTAWR_BRIDGE=1)
  target_compile_features(qucs_altawr_bridge PUBLIC cxx_std_17)
  target_link_libraries(qucs_altawr_bridge PUBLIC Qt6::Core)
  # plain signature: qucs/CMakeLists.txt links qucs-s with the plain form
  target_link_libraries(qucs-s qucs_altawr_bridge)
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
              "${CMAKE_CURRENT_SOURCE_DIR}/test/altawr/msub_mlin_lopt.sch")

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
      "${ALTAWR_CORE_DIR}/src/engine/evaluation.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/detail/mna.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/ideal_rlc.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/awr_closed_form.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/mlin.cpp"
      "${ALTAWR_CORE_DIR}/src/engine/mlin_awr_model.cpp"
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
  message(STATUS "AltAWR canonical JSON bridge: enabled (core: ${ALTAWR_CORE_DIR})")
else()
  target_compile_definitions(qucs-s PRIVATE ALTAWR_BRIDGE=0)
  message(STATUS "AltAWR canonical JSON bridge: disabled "
      "(set -DALTAWR_CORE_DIR=<path to the altawr repository> to enable)")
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
# Custom uninstall target
#
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/cmake/uninstall.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/uninstall.cmake"
    IMMEDIATE @ONLY)

add_custom_target(uninstall
    COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_BINARY_DIR}/uninstall.cmake)



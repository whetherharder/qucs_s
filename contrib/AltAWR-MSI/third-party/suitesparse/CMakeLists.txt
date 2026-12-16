# Builds the minimal SuiteSparse set the AltAWR `klu` MNA solver backend
# needs (SuiteSparse 7.6.1, unmodified vendored sources — see
# VENDOR-NOTE.md for the pin/provenance):
#
#   klu 2.3.2              (int32 real + int32 complex = the klu_z_ API the
#                           core's src/engine/detail/solver_klu.cpp uses;
#                           int64 klu_l_*/klu_zl_* variants are NOT built)
#   amd 3.3.1, colamd 3.3.2, btf 2.3.1, suitesparse_config 7.6.1
#
# The upstream packages are plain pre-generated C99 (no BLAS/LAPACK, no
# template preprocessing: klu.c is the int32 real kernel amalgamation and
# klu_z.c re-includes it with -DCOMPLEX for the complex symbols), so a
# single flat build works for both the MSYS2 and the native MinGW kit.
# Static libs only: they link INTO qucs-s.exe / altawr-worker.exe, so the
# MSI payload needs no extra runtime DLLs.
#
# Install layout (a CMake prefix for the fork's and the core's KLU
# find_path/find_library blocks — both look for klu.h + libklu.a and the
# btf/amd/colamd/suitesparseconfig companions):
#   <prefix>/include/klu.h, amd.h, colamd.h, btf.h, SuiteSparse_config.h, ...
#   <prefix>/lib/libklu.a, libamd.a, libcolamd.a, libbtf.a, libsuitesparseconfig.a
cmake_minimum_required(VERSION 3.15)
project(altawr_suitesparse C)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

set(SS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(suitesparseconfig STATIC
    "${SS_ROOT}/suitesparse_config/SuiteSparse_config.c")
target_include_directories(suitesparseconfig PUBLIC
    "${SS_ROOT}/suitesparse_config")

add_library(amd STATIC
    "${SS_ROOT}/amd/Source/amd_1.c"
    "${SS_ROOT}/amd/Source/amd_2.c"
    "${SS_ROOT}/amd/Source/amd_aat.c"
    "${SS_ROOT}/amd/Source/amd_control.c"
    "${SS_ROOT}/amd/Source/amd_defaults.c"
    "${SS_ROOT}/amd/Source/amd_dump.c"
    "${SS_ROOT}/amd/Source/amd_info.c"
    "${SS_ROOT}/amd/Source/amd_order.c"
    "${SS_ROOT}/amd/Source/amd_postorder.c"
    "${SS_ROOT}/amd/Source/amd_post_tree.c"
    "${SS_ROOT}/amd/Source/amd_preprocess.c"
    "${SS_ROOT}/amd/Source/amd_valid.c"
    "${SS_ROOT}/amd/Source/amd_version.c")
target_include_directories(amd PUBLIC
    "${SS_ROOT}/amd/Include"
    "${SS_ROOT}/suitesparse_config")

add_library(colamd STATIC
    "${SS_ROOT}/colamd/Source/colamd.c"
    "${SS_ROOT}/colamd/Source/colamd_version.c")
target_include_directories(colamd PUBLIC
    "${SS_ROOT}/colamd/Include"
    "${SS_ROOT}/suitesparse_config")

add_library(btf STATIC
    "${SS_ROOT}/btf/Source/btf_maxtrans.c"
    "${SS_ROOT}/btf/Source/btf_order.c"
    "${SS_ROOT}/btf/Source/btf_strongcomp.c"
    "${SS_ROOT}/btf/Source/btf_version.c")
target_include_directories(btf PUBLIC
    "${SS_ROOT}/btf/Include"
    "${SS_ROOT}/suitesparse_config")

# KLU int32 real (klu.c kernels + the shared klu_*.c) + int32 complex
# (klu_z.c re-includes klu.c with COMPLEX; the klu_z_*.c overrides).
# Excluded: klu_l_* / klu_zl_* (the int64 API the AltAWR backend does not
# use) — the header still declares them; the int32 API is the one linked.
add_library(klu STATIC
    "${SS_ROOT}/klu/Source/klu.c"
    "${SS_ROOT}/klu/Source/klu_z.c"
    "${SS_ROOT}/klu/Source/klu_analyze.c"
    "${SS_ROOT}/klu/Source/klu_analyze_given.c"
    "${SS_ROOT}/klu/Source/klu_defaults.c"
    "${SS_ROOT}/klu/Source/klu_diagnostics.c"
    "${SS_ROOT}/klu/Source/klu_dump.c"
    "${SS_ROOT}/klu/Source/klu_extract.c"
    "${SS_ROOT}/klu/Source/klu_factor.c"
    "${SS_ROOT}/klu/Source/klu_free_numeric.c"
    "${SS_ROOT}/klu/Source/klu_free_symbolic.c"
    "${SS_ROOT}/klu/Source/klu_kernel.c"
    "${SS_ROOT}/klu/Source/klu_memory.c"
    "${SS_ROOT}/klu/Source/klu_refactor.c"
    "${SS_ROOT}/klu/Source/klu_scale.c"
    "${SS_ROOT}/klu/Source/klu_solve.c"
    "${SS_ROOT}/klu/Source/klu_sort.c"
    "${SS_ROOT}/klu/Source/klu_tsolve.c"
    "${SS_ROOT}/klu/Source/klu_version.c"
    "${SS_ROOT}/klu/Source/klu_z_diagnostics.c"
    "${SS_ROOT}/klu/Source/klu_z_dump.c"
    "${SS_ROOT}/klu/Source/klu_z_extract.c"
    "${SS_ROOT}/klu/Source/klu_z_factor.c"
    "${SS_ROOT}/klu/Source/klu_z_free_numeric.c"
    "${SS_ROOT}/klu/Source/klu_z_kernel.c"
    "${SS_ROOT}/klu/Source/klu_z_refactor.c"
    "${SS_ROOT}/klu/Source/klu_z_scale.c"
    "${SS_ROOT}/klu/Source/klu_z_solve.c"
    "${SS_ROOT}/klu/Source/klu_z_sort.c"
    "${SS_ROOT}/klu/Source/klu_z_tsolve.c")
target_include_directories(klu PUBLIC
    "${SS_ROOT}/klu/Include"
    "${SS_ROOT}/amd/Include"
    "${SS_ROOT}/colamd/Include"
    "${SS_ROOT}/btf/Include"
    "${SS_ROOT}/suitesparse_config")
target_link_libraries(klu PUBLIC amd colamd btf suitesparseconfig)

install(TARGETS klu amd colamd btf suitesparseconfig
        ARCHIVE DESTINATION lib)
install(FILES
        "${SS_ROOT}/klu/Include/klu.h"
        "${SS_ROOT}/klu/Include/klu_internal.h"
        "${SS_ROOT}/klu/Include/klu_version.h"
        "${SS_ROOT}/amd/Include/amd.h"
        "${SS_ROOT}/amd/Include/amd_internal.h"
        "${SS_ROOT}/colamd/Include/colamd.h"
        "${SS_ROOT}/btf/Include/btf.h"
        "${SS_ROOT}/btf/Include/btf_internal.h"
        "${SS_ROOT}/suitesparse_config/SuiteSparse_config.h"
        DESTINATION include)

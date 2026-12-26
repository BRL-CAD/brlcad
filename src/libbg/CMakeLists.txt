add_subdirectory(geogram)

# Check for and apply geogram-specific compile flags and definitions.
# -frounding-math and -ffp-contract=off are required to preserve the correctness
# of exact-arithmetic predicates.  -Wno-float-equal suppresses comparisons that
# are intrinsic to geogram's exact arithmetic.  The other suppressed warnings
# reflect code patterns in this third-party subset that do not indicate defects.
include(CheckCCompilerFlag)
include(CheckCXXCompilerFlag)
include(CheckLinkerFlag)
function(compiler_flag_chk cflag flag_list)
  string(MAKE_C_IDENTIFIER "${cflag}" cflag_id)
  string(TOUPPER "${cflag_id}" cflagup)
  check_c_compiler_flag("-${cflag}" BG_GEO_C_FLAG_${cflagup})
  check_cxx_compiler_flag("-${cflag}" BG_GEO_CXX_FLAG_${cflagup})
  if(BG_GEO_C_FLAG_${cflagup} AND BG_GEO_CXX_FLAG_${cflagup})
    list(APPEND ${flag_list} "-${cflag}")
    set(${flag_list} ${${flag_list}} PARENT_SCOPE)
  endif()
endfunction()

# If we need to all-up suppress, we want the -Wno- form of
# the flag, but the -Wno-error= form is the more reliable
# test.  This function handles that pattern for testing.
function(compiler_warning_suppress_chk warning flag_list)
  string(MAKE_C_IDENTIFIER "${warning}" warning_id)
  string(TOUPPER "${warning_id}" warningup)
  check_c_compiler_flag("-Wno-error=${warning}" BG_GEO_C_WARN_${warningup})
  check_cxx_compiler_flag("-Wno-error=${warning}" BG_GEO_CXX_WARN_${warningup})
  if(BG_GEO_C_WARN_${warningup} AND BG_GEO_CXX_WARN_${warningup})
    list(APPEND ${flag_list} "-Wno-${warning}")
    set(${flag_list} ${${flag_list}} PARENT_SCOPE)
  endif()
endfunction()

set(chk_geo_flags
  frounding-math
  ffp-contract=off
  Wno-error=unused-parameter
  )
set(_geo_flags)
foreach(cgf ${chk_geo_flags})
  compiler_flag_chk(${cgf} _geo_flags)
endforeach()
compiler_warning_suppress_chk(float-equal _geo_flags)
compiler_warning_suppress_chk(shadow _geo_flags)

# This is for a different compiler, so different invocation pattern
check_c_compiler_flag("/fp:precise" BG_C_FP_PRECISE)
check_cxx_compiler_flag("/fp:precise" BG_CXX_FP_PRECISE)
if(BG_C_FP_PRECISE AND BG_CXX_FP_PRECISE)
    list(APPEND _geo_flags "/fp:precise")
endif()

# This flag is only needed in a specific amgcl case
check_cxx_compiler_flag("-Wno-error=unknown-pragmas" BG_CXX_WNO_UNKNOWN_PRAGMAS)
set(_geo_amgcl_flags ${_geo_flags})
if(BG_CXX_WNO_UNKNOWN_PRAGMAS)
    list(APPEND _geo_amgcl_flags "-Wno-unknown-pragmas")
endif()

# These must be set in the parent scope (libbg) since set_source_files_properties
# is scoped to the directory where it is called and is not inherited by parents.
foreach(_src ${GEOGRAM_SRCS})
    set_source_files_properties(${_src} PROPERTIES COMPILE_DEFINITIONS "BRLCAD_GEOGRAM_EMBED;NL_WITH_AMGCL")
endforeach()
if(_geo_flags)
    foreach(_src ${GEOGRAM_SRCS})
        set_source_files_properties(${_src} PROPERTIES COMPILE_OPTIONS "${_geo_flags}")
    endforeach()
endif()

# Pointer analysis dominates GCC compile time for this translation unit.
check_cxx_compiler_flag("-fno-ipa-pta" BG_CXX_NO_IPA_PTA)
if(BG_CXX_NO_IPA_PTA)
    set_property(SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/geogram/voronoi/RVD.cpp"
        APPEND PROPERTY COMPILE_OPTIONS "-fno-ipa-pta")
endif()

# nl_amgcl.cpp includes AMGCL headers that use #pragma omp; suppress the
# resulting -Wunknown-pragmas diagnostic when that warning group is available
# (OpenMP is not required here).
if(_geo_amgcl_flags)
    set_source_files_properties(${GEOGRAM_AMGCL_SRC} PROPERTIES COMPILE_OPTIONS "${_geo_amgcl_flags}")
endif()
unset(_geo_amgcl_flags)
unset(_geo_flags)

find_package_eigen(REQUIRED)
find_package_gte(REQUIRED)
find_package_spsr(REQUIRED)
is_subpath("${BRLCAD_EXT_NOINSTALL_DIR}" "${EIGEN3_INCLUDE_DIR}" _bg_eigen_from_bext)
is_subpath("${BRLCAD_EXT_NOINSTALL_DIR}" "${GTE_INCLUDE_DIR}" _bg_gte_from_bext)
is_subpath("${BRLCAD_EXT_NOINSTALL_DIR}" "${SPSR_INCLUDE_DIR}" _bg_spsr_from_bext)
if(_bg_eigen_from_bext)
  set_property(GLOBAL APPEND PROPERTY BRLCAD_BEXT_INCORPORATED_COMPONENTS eigen)
endif()
if(_bg_gte_from_bext)
  set_property(GLOBAL APPEND PROPERTY BRLCAD_BEXT_INCORPORATED_COMPONENTS gte)
endif()
if(_bg_spsr_from_bext)
  set_property(GLOBAL APPEND PROPERTY BRLCAD_BEXT_INCORPORATED_COMPONENTS poissonrecon)
endif()
unset(_bg_eigen_from_bext)
unset(_bg_gte_from_bext)
unset(_bg_spsr_from_bext)
brlcad_find_package(manifold REQUIRED)

set(
  LIBBG_SOURCES
  aabb_ray.c
  ballpivot.cpp
  bezier.cpp
  chull.c
  chull2.cpp
  QuickHull.cpp
  chull3d.cpp
  clip.c
  clipper.cpp
  decimate.cpp
  lseg_lseg.cpp
  lseg_pt.cpp
  obr.cpp
  pca.cpp
  plane.cpp
  polygon.c
  polygon_op.cpp
  polygon_triangulate.cpp
  polygon_point_in.c
  sat.cpp
  spsr.cpp
  tri_pt.cpp
  tri_ray.cpp
  tri_tri.c
  trimesh.cpp
  trimesh_diff.cpp
  trimesh_isect.cpp
  trimesh_plot3.cpp
  trimesh_repair.cpp
  trimesh_remesh.cpp
  trimesh_self_isect.cpp
  trimesh_sync.cpp
  trimesh_split.cpp
  vert_tree.c
  util.c
  # Geogram sources compiled as part of libbg
  ${GEOGRAM_SRCS}
)

# Note - libbg_deps is defined by ${BRLCAD_SOURCE_DIR}/src/source_dirs.cmake
set(BG_PUBLIC_LIBS ${libbg_deps})
set(BG_PRIVATE_LIBS manifold::manifold Threads::Threads ${CMAKE_DL_LIBS})

set(BG_INCLUDE_DIRS
  ${LMDB_INCLUDE_DIR}
  ${EIGEN3_INCLUDE_DIR}
  # The in-tree GTE directory must come before the external GTE_INCLUDE_DIR so
  # that BRL-CAD's custom GTE headers (MeshRepair.h, MeshHoleFilling.h, etc.)
  # shadow any identically-named files in the external GTE install.
  ${CMAKE_CURRENT_SOURCE_DIR}/GTE
  ${GTE_INCLUDE_DIR}
  ${SPSR_INCLUDE_DIR}
  # Geogram internal include dirs (not installed as public API)
  ${GEOGRAM_INCLUDE_DIR}
  ${GEOGRAM_AMGCL_INCLUDE_DIR}
  )

brlcad_addlib(libbg "${LIBBG_SOURCES}" "" "${BG_INCLUDE_DIRS}"
  PUBLIC_LIBS ${BG_PUBLIC_LIBS}
  PRIVATE_LIBS ${BG_PRIVATE_LIBS}
  # These files define macros that conflict when batched into the same unity TU:
  # - polygon.c, polygon_triangulate.cpp, trimesh_isect.cpp, trimesh_plot3.cpp:
  #   all define PLOT_PREFIX_STR to remap plot3 function names, causing
  #   -Werror redefinition errors and unresolved bg_plot3_* symbols.
  # - geogram files need special rounding and fp-contract flags that must
  #   not affect the surrounding libbg unity TU.
  UNITY_BUILD_SKIP
    polygon.c
    polygon_triangulate.cpp
    bezier.cpp
    spsr.cpp
    trimesh_isect.cpp
    trimesh_plot3.cpp
    ${GEOGRAM_SRCS}
)

# LBFGS++ is a header-only third-party library used by Geogram's optimizer.
# Keep its diagnostics separate from BRL-CAD's -Werror policy.
foreach(_bg_target libbg libbg-obj libbg-static libbg-brlcad-obj)
  if(TARGET ${_bg_target})
    target_include_directories(${_bg_target} SYSTEM PRIVATE "${GEOGRAM_LBFGSPP_INCLUDE_DIR}")
  endif()
endforeach()
set_target_properties(libbg PROPERTIES VERSION 20.0.1 SOVERSION 20)

# Adaptive polygon predicates and conic expansions rely on their floating-point
# expression trees. Keep these translation units out of unity builds and forbid
# contraction, reassociation, and unsafe finite-only assumptions.
if(MSVC)
  set_source_files_properties(
    polygon_triangulate.cpp
    bezier.cpp
    PROPERTIES COMPILE_OPTIONS "/fp:strict"
  )
else()
  set(_bg_strict_options)
  foreach(_bg_strict_flag
      -ffp-contract=off
      -frounding-math
      -fno-associative-math
      -fno-finite-math-only
      -fno-unsafe-math-optimizations)
    string(MAKE_C_IDENTIFIER "${_bg_strict_flag}" _bg_strict_flag_id)
    set(_bg_strict_check_var "HAVE_${_bg_strict_flag_id}")
    check_cxx_compiler_flag("${_bg_strict_flag}" ${_bg_strict_check_var})
    if(${_bg_strict_check_var})
      list(APPEND _bg_strict_options "${_bg_strict_flag}")
    endif()
  endforeach()
  set_source_files_properties(
    polygon_triangulate.cpp
    bezier.cpp
    PROPERTIES COMPILE_OPTIONS "${_bg_strict_options}"
  )
  unset(_bg_strict_options)
  unset(_bg_strict_flag)
  unset(_bg_strict_flag_id)
  unset(_bg_strict_check_var)
endif()

check_linker_flag("CXX" "-Wno-error=maybe-uninitialized" BG_LINKER_WNO_MAYBE_UNINITIALIZED)
if(BG_LINKER_WNO_MAYBE_UNINITIALIZED)
  target_link_options(libbg PRIVATE -Wno-maybe-uninitialized)
endif()

# enable /bigobj for spsr.cpp if we can
# spsr has a lot of templates and inlines that will exceed (MSVC in particular)
# default section limit without /bigobj
check_cxx_compiler_flag("/bigobj" CXX_BIGOBJ_SUPPORTED)
if (CXX_BIGOBJ_SUPPORTED)
  set_source_files_properties(
    ${CMAKE_CURRENT_SOURCE_DIR}/spsr.cpp
    PROPERTIES COMPILE_OPTIONS "/bigobj"
  )
endif()

# altivec vectorization is broken in our bundled version of eigen.
# looks like it was fixed in upstream long time ago, so just disable
# for now.  TODO: remove this / retest after next Eigen upgrade.
foreach(_bg_target libbg libbg-obj libbg-static libbg-brlcad-obj)
  if(TARGET ${_bg_target})
    set_property(TARGET ${_bg_target} APPEND PROPERTY COMPILE_DEFINITIONS "EIGEN_DONT_VECTORIZE")
  endif()
endforeach()

add_subdirectory(tests)

set(
  bg_ignore
  BallPivot.hpp
  QuickHull.hpp
  bg_private.h
  clipper.hpp
  delaunator.hpp
  detria.hpp
  earcut.hpp
  nanoflann.hpp
  pointgen.c
  predicates.h
  GTE/Mathematics/BotSmooth.h
  GTE/Mathematics/BotSubdivide.h
  GTE/Mathematics/TriMesh.h
  GTE/Mathematics/LSCMParameterization.h
  GTE/Mathematics/MeshHoleFilling.h
  GTE/Mathematics/MeshPreprocessing.h
  GTE/Mathematics/MeshQuality.h
  GTE/Mathematics/MeshRepair.h
  GTE/Mathematics/MeshValidation.h
  RTree.h
)

cmakefiles(${bg_ignore})
cmakefiles(CMakeLists.txt)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

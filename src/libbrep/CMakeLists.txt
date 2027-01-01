brlcad_find_package(OPENNURBS REQUIRED SYSPATTERN openNURBS)
brlcad_find_package(manifold REQUIRED)

set(
  LIBBREP_SOURCES
  BBNode.cpp
  BRNode.cpp
  assembly.cpp
  PullbackCurve.cpp
  Subcurve.cpp
  Subsurface.cpp
  boolean.cpp
  boolean_caps.cpp
  boolean_convex.cpp
  boolean_manifold.cpp
  boolean_planar.cpp
  boolean_topology.cpp
  cdt/assembly.cpp
  cdt/chart.cpp
  cdt/cdt.cpp
  cdt/fast.cpp
  cdt/fast_face.cpp
  cdt/heal.cpp
  cdt/repair.cpp
  cdt/repair_boundary.cpp
  cdt/surf.cpp
  cdt/cdt_util.cpp
  cdt/validate.cpp
  cdt/edge.cpp
  cdt/mesh.cpp
  cdt/ovlps_simple.cpp
  cdt/tri_isect.cpp
  debug_plot.cpp
  edit.cpp
  intersect.cpp
  quality.cpp
  tools/tools.cpp
  opennurbs_ext.cpp
  px_event.cpp
  shape_recognition/shape_recognition.cpp
  shape_recognition/cone.cpp
  shape_recognition/cylinder.cpp
  shape_recognition/pipeline.cpp
  shape_recognition/planar.cpp
  shape_recognition/sphere.cpp
  shape_recognition/sr_util.cpp
  ssx_event.cpp
  tools/tools_util.cpp
)

# OpenNURBS include paths and usage requirements are supplied by its imported
# target below.
set(BREP_INCLUDE_DIRS)

# GTE headers (in-tree custom extensions + external base) are needed by
# cdt/mesh.cpp for the LSCM patch parameterization path.
find_package_gte(REQUIRED)
find_package_eigen(REQUIRED)

# locally used but not needed by users of the library
set(BREP_LOCAL_INCLUDE_DIRS
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${REGEX_INCLUDE_DIRS}
  ${EIGEN3_INCLUDE_DIR}
  ${BRLCAD_SOURCE_DIR}/src/libbg/GTE
  ${GTE_INCLUDE_DIR})

# Note - libbrep_deps is defined by ${BRLCAD_SOURCE_DIR}/src/source_dirs.cmake
set(BREP_PUBLIC_LIBS ${libbrep_deps} OPENNURBS::OPENNURBS Threads::Threads)
set(
  BREP_PRIVATE_LIBS
  manifold::manifold
  ${WINSOCK_LIB}
  ${RPCRT_LIB}
  ${STDCXX_LIBRARIES}
)

brlcad_addlib(libbrep "${LIBBREP_SOURCES}" "${BREP_INCLUDE_DIRS}" "${BREP_LOCAL_INCLUDE_DIRS}"
  PUBLIC_LIBS ${BREP_PUBLIC_LIBS}
  PRIVATE_LIBS ${BREP_PRIVATE_LIBS}
)
set_target_properties(libbrep PROPERTIES VERSION 20.0.1 SOVERSION 20)

add_subdirectory(tests)

cmakefiles(
  CMakeLists.txt
  affine_surface.h
  boolean_assembly.h
  bezier_lift.h
  boolean_caps.h
  PullbackCurve.h
  boolean_endpoint_pair.h
  boolean_provenance.h
  boolean_gap.h
  boolean_loop.h
  boolean_section.h
  boolean_contacts.h
  boolean_chart.h
  boolean_separation.h
  boolean_shell.h
  boolean_source.h
  boolean_topology.h
  boolean_manifold.h
  boolean_planar.h
  brep_defines.h
  brep_except.h
  cdt/assembly.h
  cdt/chart.h
  cdt/cdt.h
  cdt/fast_budget.h
  cdt/fast_face.h
  cdt/heal.h
  cdt/repair_boundary.h
  cdt/surface.h
  cdt/mesh.h
  cdt/owned.h
  cdt/test_api.h
  debug_plot.h
  ellipse_bounds.h
  intersect_matrix.h
  nurbs_closest.h
  nurbs_overlap.h
  pullback_seam_endpoint.h
  quadratic_bounds.h
  rim_separator.h
  ssi_fit.h
  spheroid_bounds.h
  ssi_point_pair.h
  quality.cpp
  shape_recognition/shape_recognition.h
  shape_recognition/torus.cpp
  tools/tools.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

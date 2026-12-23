# Tests for various GED commands

if(TARGET libged)
  brlcad_addexec(regress_mater mater.c libged TEST_USESDATA)
  brlcad_addexec(regress_regdef regdef.c libged TEST_USESDATA)
  if(TARGET regress_regdef)
    add_dependencies(regress_regdef ged_plugins)
  endif(TARGET regress_regdef)
  # Static-core libged builds do not create a standalone ged-regdef target.
  brlcad_regression_test(regress-ged_regdef "regress_regdef" TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-ged_regdef.cmake.in" EXEC regress_regdef)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-ged_regdef.log")
  distclean("${CMAKE_CURRENT_BINARY_DIR}/ged_regdef_test.g")
  brlcad_regression_test(regress-ged_mater "regress_mater;ged-mater;density_DATAFILES_cp" EXEC regress_mater)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-ged_mater.log")
  distclean("${CMAKE_CURRENT_BINARY_DIR}/ged_mater_test.g")

  brlcad_addexec(regress_push push.cpp libged TEST_USESDATA)
  brlcad_regression_test(regress-ged_push "regress_push;ged-npush" EXEC regress_push)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-ged_push.log")
  distclean("${CMAKE_CURRENT_BINARY_DIR}/ged_push.g")

  brlcad_addexec(regress_unpush unpush.cpp "libged;libwdb;librt;libbg;libbu" TEST_USESDATA)
  if(TARGET regress_unpush)
    add_dependencies(regress_unpush ged_plugins)
  endif(TARGET regress_unpush)
  brlcad_add_test(NAME regress-ged_unpush COMMAND regress_unpush)
  brlcad_regression_test(regress-ged_unpush "regress_unpush" TEST_DEFINED)

  # Phase D regression: coplanar window-frame subtraction pattern.
  # Exercises the instance-aware variant planning pass in the Manifold
  # facetize pipeline (plan.cpp + _booltree_leaf_tess variant resolution).
  brlcad_addexec(regress_facetize regress_facetize.cpp "libged;libwdb;librt;libbg;libbu" TEST_USESDATA)
  if(TARGET regress_facetize)
    add_dependencies(regress_facetize ged_plugins)
  endif(TARGET regress_facetize)
  brlcad_regression_test(regress-ged_facetize "regress_facetize;ged-facetize;ged_exec" EXEC regress_facetize)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-ged_facetize.log")

  # lint --raytrace regression: Crofton vs analytic / BoT validation pass.
  # Exercises the raytrace validation pipeline in lint/raytrace.cpp:
  brlcad_addexec(regress_lint_raytrace regress_lint_raytrace.cpp "libged;libwdb;librt;libbu" TEST_USESDATA)
  if(TARGET regress_lint_raytrace)
    add_dependencies(regress_lint_raytrace ged_plugins)
  endif(TARGET regress_lint_raytrace)
  brlcad_regression_test(regress-ged_lint_raytrace "regress_lint_raytrace;ged_exec" EXEC regress_lint_raytrace)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-ged_lint_raytrace.log")

  # Bounded B-Rep geometry diagnostics used by lint -I brep:*.
  brlcad_addexec(regress_lint_brep regress_lint_brep.cpp "libged;libwdb;librt;libbu" TEST_USESDATA)
  if(TARGET regress_lint_brep)
    add_dependencies(regress_lint_brep ged_plugins)
  endif(TARGET regress_lint_brep)
  brlcad_regression_test(regress-ged_lint_brep "regress_lint_brep;ged_exec" EXEC regress_lint_brep)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-ged_lint_brep.log")

  brlcad_addexec(regress_graph regress_graph.cpp "libged;libwdb;librt;libbu" TEST_USESDATA)
  brlcad_regression_test(regress-ged_graph "regress_graph;ged-graph;ged_exec" EXEC regress_graph)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress_graph.g")
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-ged_graph.log")
endif(TARGET libged)

cmakefiles(
  CMakeLists.txt
  mater.c
  regdef.c
  push.cpp
  unpush.cpp
  regress_facetize.cpp
  regress_lint_raytrace.cpp
  regress_lint_brep.cpp
  regress_graph.cpp
  d2push_tests.g
  dpush_tests.g
  dxpush_tests.g
  ppush_tests.g
  push_tests.g
  regress-ged_mater.cmake.in
  regress-ged_regdef.cmake.in
  regress-ged_push.cmake.in
  regress-ged_facetize.cmake.in
  regress-ged_lint_raytrace.cmake.in
  regress-ged_lint_brep.cmake.in
  regress-ged_graph.cmake.in
  rpush_tests.g
  xpush_tests.g
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

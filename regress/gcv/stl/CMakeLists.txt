if(TARGET gcv-assetimport)
  set(dep_str DEPS "gcv;gcv-stl;gcv-assetimport" CONVERTERS "assetimport")
else()
  set(dep_str "")
endif(TARGET gcv-assetimport)

gcv_regress_util("stl" "tetra.stl" ${dep_str} EXPECTED_FILE_SIZE "700")
gcv_regress_util("stl" "tetra.g" ${dep_str} EXPORTER)

if(TARGET stl-g AND TARGET gcv AND TARGET gcv-stl AND TARGET g2asc)
  brlcad_add_test(
    NAME regress-stl-ascii-loops
    COMMAND ${CMAKE_COMMAND}
      "-DSTL_G=$<TARGET_FILE:stl-g>"
      "-DGCV=$<TARGET_FILE:gcv>"
      "-DG2ASC=$<TARGET_FILE:g2asc>"
      "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/ascii_loops"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/ascii_loops.cmake"
  )
  brlcad_regression_test(regress-stl-ascii-loops "stl-g;gcv;gcv-stl;g2asc" TEST_DEFINED)
endif()
set_property(
  DIRECTORY
  APPEND
  PROPERTY ADDITIONAL_MAKE_CLEAN_FILES "${CMAKE_CURRENT_BINARY_DIR}/ascii_loops"
)
distclean("${CMAKE_CURRENT_BINARY_DIR}/ascii_loops")

if(TARGET gcv AND TARGET gcv-stl AND TARGET gcv-asc)
  brlcad_add_test(
    NAME regress-stl-multisolid
    COMMAND ${CMAKE_COMMAND}
      "-DGCV=$<TARGET_FILE:gcv>"
      "-DFIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/two-solid.stl"
      "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/stl-multisolid"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/check_multisolid.cmake"
  )
  brlcad_regression_test(regress-stl-multisolid "gcv;gcv-stl;gcv-asc" TEST_DEFINED)
endif()
set_property(
  DIRECTORY
  APPEND
  PROPERTY ADDITIONAL_MAKE_CLEAN_FILES "${CMAKE_CURRENT_BINARY_DIR}/stl-multisolid"
)
distclean("${CMAKE_CURRENT_BINARY_DIR}/stl-multisolid")

cmakefiles(
  CMakeLists.txt
  ascii_loops.cmake
  check_multisolid.cmake
  tetra.stl
  two-solid.stl
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

if(TARGET off-g)
  brlcad_add_test(
    NAME regress-off-vertex-indices
    COMMAND ${CMAKE_COMMAND}
      "-DOFF_G=$<TARGET_FILE:off-g>"
      "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/vertex_indices"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/vertex_indices.cmake"
  )
  brlcad_regression_test(regress-off-vertex-indices "off-g" TEST_DEFINED)
endif()

set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_MAKE_CLEAN_FILES "${CMAKE_CURRENT_BINARY_DIR}/vertex_indices")
distclean("${CMAKE_CURRENT_BINARY_DIR}/vertex_indices")

cmakefiles(
  CMakeLists.txt
  vertex_indices.cmake
)

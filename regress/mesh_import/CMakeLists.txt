# Mesh importer tests: faces with the wrong number of vertices, vertex indices
# that are out of range, and data carried over between objects.

# mesh_import_test(name target...)
# Run ${name}.cmake.  It gets the path of each target in a variable named after
# the target, such as STL_G for stl-g.
function(mesh_import_test name)
  set(definitions "")
  foreach(target ${ARGN})
    if(NOT TARGET ${target})
      return()
    endif()
    get_target_property(target_type ${target} TYPE)
    if(target_type STREQUAL "EXECUTABLE")
      string(TOUPPER "${target}" variable)
      string(REPLACE "-" "_" variable "${variable}")
      list(APPEND definitions "-D${variable}=$<TARGET_FILE:${target}>")
    endif()
  endforeach()

  brlcad_add_test(
    NAME regress-mesh-import-${name}
    COMMAND ${CMAKE_COMMAND} ${definitions}
      "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/${name}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/${name}.cmake"
  )
  brlcad_regression_test(regress-mesh-import-${name} "${ARGN}" TEST_DEFINED)
  set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_MAKE_CLEAN_FILES "${CMAKE_CURRENT_BINARY_DIR}/${name}")
  distclean("${CMAKE_CURRENT_BINARY_DIR}/${name}")
endfunction()

mesh_import_test(asc4 asc2g gcv gcv-asc g2asc)
mesh_import_test(csg csg-g g2asc)
mesh_import_test(dxf dxf-g g2asc)
mesh_import_test(enf enf-g g2asc)
mesh_import_test(jack jack-g g2asc)
mesh_import_test(off off-g g2asc)
mesh_import_test(stl stl-g gcv gcv-stl g2asc)
mesh_import_test(tgf tgf-g g2asc)
mesh_import_test(vrml gcv gcv-vrml g2asc)

cmakefiles(
  CMakeLists.txt
  asc4.cmake
  csg.cmake
  dxf.cmake
  enf.cmake
  jack.cmake
  mesh_import.cmake
  off.cmake
  stl.cmake
  tgf.cmake
  vrml.cmake
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

# VRML 2 faces end at -1 and can have any number of vertices.  A short face or
# a bad index must not disturb the faces around it.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

function(import_faces name expected_output coord_index mesh)
  file(
    WRITE "${TEST_DIR}/${name}.wrl"
    "#VRML V2.0 utf8
Shape {
  geometry IndexedFaceSet {
    coord Coordinate { point [ 0 0 0, 1 0 0, 1 1 0, 0 1 0, 0 0 1, 1 0 1, 0 1 1 ] }
    coordIndex [ ${coord_index} ]
  }
}
"
  )
  import(${name} 0 "${expected_output}" "${GCV}" ${name}.wrl ${name}.g)
  check_meshes(${name} "${mesh}")
endfunction()

set(quad_vertices "{ 0 0 0 } { 1 0 0 } { 1 1 0 } { 0 1 0 }")
set(triangle_vertices "{ 0 0 1 } { 1 0 1 } { 0 1 1 }")
set(quad_and_triangle " V { ${quad_vertices} ${triangle_vertices}} F { { 0 1 2 } { 0 2 3 } { 4 5 6 }}")

import_faces(
  triangles
  ""
  "0, 1, 2, -1, 4, 5, 6, -1"
  " V { { 0 0 0 } { 1 0 0 } { 1 1 0 } ${triangle_vertices}} F { { 0 1 2 } { 3 4 5 }}"
)
import_faces(quad "" "0, 1, 2, 3, -1, 4, 5, 6, -1" "${quad_and_triangle}")
import_faces(unterminated "" "0 1 2 3 -1 4 5 6" "${quad_and_triangle}")
import_faces(
  short
  "Skipping face with fewer than 3 vertices (2)"
  "0, 1, 2, 3, -1, 0, 1, -1, 4, 5, 6, -1"
  "${quad_and_triangle}"
)
foreach(index 7 100000000 -2)
  import_faces(
    index${index}
    "Skipping triangle with an invalid vertex index (0 1 ${index})"
    "0, 1, ${index}, -1, 0, 1, 2, 3, -1, 4, 5, 6, -1"
    "${quad_and_triangle}"
  )
endforeach()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

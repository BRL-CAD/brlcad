# Polyhedron faces with too few vertices, or vertices that don't exist, must be
# skipped without disturbing the other faces.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

set(good_mesh " V { { 0 0 0 } { 1 0 0 } { 0 1 0 } { 0 0 1 } { 5 5 5 }} F { { 0 1 2 } { 0 1 3 }}")

function(import_faces name faces)
  file(
    WRITE "${TEST_DIR}/${name}.csg"
    "polyhedron(points = [[0,0,0],[1,0,0],[0,1,0],[0,0,1],[5,5,5]], faces = [${faces}], convexity = 1);\n"
  )
  import(${name} 0 "skipping invalid polyhedron face" "${CSG_G}" ${name}.csg ${name}.g)
  check_meshes(${name} "${good_mesh}")
endfunction()

import_faces(empty "[0,1,2],[],[0,1,3]")
import_faces(one-vertex "[0],[0,1,2],[1],[2],[3],[0,1,3]")
import_faces(two-vertices "[0,1],[0,1,2],[0,1,3]")
import_faces(large-index "[0,1,2],[0,1,5],[0,1,3]")
import_faces(negative-index "[0,1,2],[0,1,3],[0,-1,2]")
import_faces(huge-index "[0,1,2],[0,1,1e30],[0,1,3]")

# import_csg(name expected_output text)
function(import_csg name expected_output text)
  file(WRITE "${TEST_DIR}/${name}.csg" "${text}\n")
  import(${name} 0 "${expected_output}" "${CSG_G}" ${name}.csg ${name}.g)
endfunction()

# Neither the vertices of a face nor the points or faces of a polyhedron are
# limited.  All but the first face are triangles, and come after a large one.
set(POINT_COUNT 300)
math(EXPR last_point "${POINT_COUNT} - 1")
set(points "")
set(face "")
set(mesh_points "")
foreach(i RANGE ${last_point})
  math(EXPR square "${i} * ${i}")
  list(APPEND points "[${i},${square},0]")
  list(APPEND face "${i}")
  string(APPEND mesh_points " { ${i} ${square} 0 }")
endforeach()
set(faces "")
set(mesh_faces "")
math(EXPR last_corner "${last_point} - 1")
foreach(i RANGE 1 ${last_corner})
  math(EXPR next "${i} + 1")
  list(APPEND faces "[0,${next},${i}]")
  string(APPEND mesh_faces " { 0 ${i} ${next} }")
endforeach()
foreach(i RANGE 1 ${last_corner})
  math(EXPR next "${i} + 1")
  string(APPEND mesh_faces " { 0 ${next} ${i} }")
endforeach()
string(REPLACE ";" "," points "${points}")
string(REPLACE ";" "," face "${face}")
string(REPLACE ";" "," faces "${faces}")
import_csg(large "" "polyhedron(points = [${points}], faces = [[${face}],${faces}], convexity = 1);")
check_meshes(large " V {${mesh_points}} F {${mesh_faces}}")

# check_sketch(name expected_segments)
function(check_sketch name expected_segments)
  import(${name}-g2asc 0 "" "${G2ASC}" ${name}.g ${name}.asc)
  file(STRINGS "${TEST_DIR}/${name}.asc" sketch REGEX "^put .* sketch ")
  string(REGEX REPLACE "[ \t]+" " " sketch "${sketch}")
  string(FIND "${sketch}" "${expected_segments}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "${name}: expected the segments '${expected_segments}' in:\n${sketch}")
  endif()
endfunction()

# The same goes for the points and paths of a polygon
set(POLYGON "linear_extrude(height = 1, center = false) { polygon(points = [[0,0],[1,0],[2,1],[3,3],[3,4],[2,5],[1,5],[0,4],[-1,3],[-1,1]]")
set(large_path "")
foreach(start RANGE 9)
  math(EXPR end "(${start} + 1) % 10")
  string(APPEND large_path " { line S ${start} E ${end} }")
endforeach()
import_csg(polygon-path "" "${POLYGON}, paths = [[0,1,2,3,4,5,6,7,8,9]]); }")
check_sketch(polygon-path "SL {${large_path} }")
import_csg(polygon-default-path "" "${POLYGON}, paths = undef); }")
check_sketch(polygon-default-path "SL {${large_path} }")
import_csg(polygon-bad-path "skipping invalid polygon path 0" "${POLYGON}, paths = [[0,1,10],[0,1,2],[0,-1,2]]); }")
check_sketch(polygon-bad-path "SL { { line S 0 E 1 } { line S 1 E 2 } { line S 2 E 0 } }")

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

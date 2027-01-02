# OFF faces with one or two vertices are skipped; the rest still convert.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

function(import_face name expected_result expected_output faces)
  file(WRITE "${TEST_DIR}/${name}.off" "name ${name}\ngeometry indexed_poly fff ${name}.geom\n")
  file(WRITE "${TEST_DIR}/${name}.geom" "4 5 6\n0 0 0\n100 0 0\n0 100 0\n0 0 100\n${faces}")
  import(${name} ${expected_result} "${expected_output}" "${OFF_G}" ${name}.off ${name}.g)
endfunction()

set(tetrahedron "3 1 3 2\n3 1 2 4\n3 2 3 4\n3 1 4 3\n")
import_face(one-vertex 0 "Skipping face 1 with fewer than 3 vertices (1)" "1 2\n${tetrahedron}")
import_face(two-vertices 0 "Skipping face 5 with fewer than 3 vertices (2)" "${tetrahedron}2 1 4\n")
import_face(no-faces 1 "No usable faces" "2 1 2\n2 1 2\n2 1 2\n2 1 2\n2 1 2\n")

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

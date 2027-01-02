# Psurf faces must refer to vertices that exist and fit the converter's fixed
# size arrays.  Faces with fewer than three vertices are skipped.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

# Matches MAX_NUM_PTS in jack-g.c
set(MAX_FACE_VERTICES 15360)

function(import_faces name expected_result expected_output faces)
  file(WRITE "${TEST_DIR}/${name}.pss" "0 0 0\n1 1 0\n2 0 0\n3 1 0\n4 0 0\n;;\n${faces};;\n")
  import(${name} ${expected_result} "${expected_output}" "${JACK_G}" ${name}.pss ${name}.g)
endfunction()

foreach(vertex 0 -1 6)
  import_faces(vertex${vertex} 1 "Invalid vertex number in face: ${vertex} " "1 2 ${vertex} ;\n")
endforeach()

math(EXPR repeats "${MAX_FACE_VERTICES} / 3")
string(REPEAT "1 2 3 " ${repeats} long_face)
import_faces(long 1 "Face contains more than ${MAX_FACE_VERTICES} vertices" "${long_face}1 ;\n")

import_faces(short 0 "Skipping face with fewer than 3 vertices (2)" "1 2 3 ;\n4 5 ;\n")
check_meshes(short " V { { 20 0 0 } { 0 0 0 } { 10 10 0 }} F { { 0 1 2 }}")

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

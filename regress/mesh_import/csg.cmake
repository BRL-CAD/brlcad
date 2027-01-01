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

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

# Old ASCII polysolid records always hold five points.  Polygons that claim
# more, or fewer than three, are skipped.  The polysolid ends the file, which
# gcv once failed to read.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

set(points "0 0 0 1 0 0 1 1 0 0 1 0 0 0 0")
set(normals "0 0 1 0 0 1 0 0 1 0 0 1 0 0 1")

set(good_mesh " V { { 0 0 0 } { 1 0 0 } { 1 1 0 } { 0 1 0 }} F { { 0 1 2 } { 0 2 3 }}")

# import_polygons(name expected_output mesh_count line...)
# Both importers must make mesh_count copies of good_mesh from the given lines,
# which are written with NEWLINE_STYLE line endings.
function(import_polygons name expected_output mesh_count)
  string(REPLACE ";" "\n" lines "${ARGN}")
  file(
    CONFIGURE
    OUTPUT "${TEST_DIR}/${name}.asc"
    CONTENT "I 4 v4\nT\n${lines}\n"
    @ONLY
    NEWLINE_STYLE ${NEWLINE_STYLE}
  )
  string(REPEAT "${good_mesh};" ${mesh_count} meshes)
  list(REMOVE_ITEM meshes "")
  foreach(importer ASC2G GCV)
    import(${importer}-${name} 0 "${expected_output}" "${${importer}}" ${name}.asc ${importer}-${name}.g)
    check_meshes(${importer}-${name} ${meshes})
  endforeach()
endfunction()

set(NEWLINE_STYLE UNIX)
foreach(vertex_count -1 0 2 6 127 300)
  import_polygons(
    polygon${vertex_count}
    "Skipping polygon with invalid vertex count (${vertex_count}) in [poly]"
    1
    "P poly"
    "Q ${vertex_count} ${points} ${normals}"
    "Q 4 ${points} ${normals}"
  )
endforeach()

# A polysolid with nothing left is dropped, and the next one still converts
import_polygons(
  no-polygons
  "Skipping polysolid [empty], it has no valid polygons"
  2
  "P first"
  "Q 4 ${points} ${normals}"
  "P empty"
  "Q 6 ${points} ${normals}"
  "P last"
  "Q 4 ${points} ${normals}"
)

# A carriage return at the end of a line is not part of the name
set(NEWLINE_STYLE CRLF)
import_polygons(
  crlf
  "in [poly]"
  1
  "P poly"
  "Q 6 ${points} ${normals}"
  "Q 4 ${points} ${normals}"
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

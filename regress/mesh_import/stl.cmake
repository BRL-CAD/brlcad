# A solid must not keep faces from the solid before it in the same file.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

set(
  facets
  "  facet normal 0 0 1
    outer loop
      vertex 0 0 0
      vertex 1 0 0
      vertex 0 1 0
    endloop
  endfacet
  facet normal 0 0 1
    outer loop
      vertex 1 0 0
      vertex 1 1 0
      vertex 0 1 0
    endloop
  endfacet
"
)
set(
  facet
  "  facet normal 0 0 1
    outer loop
      vertex 5 0 0
      vertex 6 0 0
      vertex 5 1 0
    endloop
  endfacet
"
)
file(WRITE "${TEST_DIR}/solids.stl" "solid one\n${facets}endsolid one\nsolid two\n${facet}endsolid two\n")

foreach(importer STL_G GCV)
  import(${importer} 0 "" "${${importer}}" solids.stl ${importer}.g)
  check_meshes(
    ${importer}
    " V { { 0 0 0 } { 1 0 0 } { 0 1 0 } { 1 1 0 }} F { { 0 1 2 } { 1 3 2 }}"
    " V { { 5 0 0 } { 6 0 0 } { 5 1 0 }} F { { 0 1 2 }}"
  )
endforeach()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

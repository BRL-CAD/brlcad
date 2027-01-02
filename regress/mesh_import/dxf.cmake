# A 3DFACE must not take missing corners or coordinates from the one before it.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

# append_3dface(text_variable corner...)
# Append a 3DFACE.  Each corner is a list of coordinates.
function(append_3dface text_variable)
  set(text "${${text_variable}}0\n3DFACE\n8\nlayer\n")
  set(corner_number 0)
  foreach(corner ${ARGN})
    string(REPLACE "," ";" coordinates "${corner}")
    set(axis 1)
    foreach(coordinate ${coordinates})
      string(APPEND text "${axis}${corner_number}\n${coordinate}\n")
      math(EXPR axis "${axis} + 1")
    endforeach()
    math(EXPR corner_number "${corner_number} + 1")
  endforeach()
  set(${text_variable} "${text}" PARENT_SCOPE)
endfunction()

function(import_faces name expected_output entities mesh)
  file(WRITE "${TEST_DIR}/${name}.dxf" "0\nSECTION\n2\nENTITIES\n${entities}0\nENDSEC\n0\nEOF\n")
  import(${name} 0 "${expected_output}" "${DXF_G}" ${name}.dxf ${name}.g)
  check_meshes(${name} "${mesh}")
endfunction()

set(quad "")
append_3dface(quad 0,0,9 1,0,9 1,1,9 0,1,9)
set(quad_vertices "{ 0 0 9 } { 1 0 9 } { 1 1 9 } { 0 1 9 }")

set(entities "${quad}")
append_3dface(entities 5,0,0 6,0,0)
import_faces(
  two-corners
  "Skipping 3DFACE with fewer than 3 corners"
  "${entities}"
  " V { ${quad_vertices}} F { { 0 1 2 } { 2 3 0 }}"
)

# Three corners make a triangle, and a missing Z is 0
set(entities "${quad}")
append_3dface(entities 5,0 6,0 5,1)
import_faces(
  three-corners
  ""
  "${entities}"
  " V { ${quad_vertices} { 5 0 0 } { 6 0 0 } { 5 1 0 }} F { { 0 1 2 } { 2 3 0 } { 4 5 6 }}"
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

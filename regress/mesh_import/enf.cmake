# ENF facets with too many vertices keep the first three; facets with too few
# are dropped.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

# Write one facet per vertex count.  No vertex is used twice.
function(write_enf name)
  set(text "FileName test\nPartCount 1\nPartId 1\nPartName part\nFaceCount 1\nFace 1\n")
  set(x 0)
  foreach(vertex_count ${ARGN})
    string(APPEND text "Facet 1\n")
    foreach(vertex RANGE 1 ${vertex_count})
      math(EXPR y "${x} % 2")
      string(APPEND text "Vertex ${vertex} ${x} ${y} 0\n")
      math(EXPR x "${x} + 1")
    endforeach()
  endforeach()
  file(WRITE "${TEST_DIR}/${name}.enf" "${text}EndPartId 1\n")
endfunction()

# One extra vertex is the smallest overflow; the long facet runs far past the
# end of the stack frame.
foreach(vertex_count 4 5000)
  write_enf(facet-${vertex_count} ${vertex_count})
  import(
    facet-${vertex_count}
    0
    "Ignoring all but the first 3 vertices of a facet"
    "${ENF_G}"
    -i
    1
    facet-${vertex_count}.enf
    facet-${vertex_count}.g
  )
  check_meshes(facet-${vertex_count} " V { { 0 0 0 } { 1 1 0 } { 2 0 0 }} F { { 0 1 2 }}")
endforeach()

write_enf(facet-2 3 2)
import(facet-2 0 "" "${ENF_G}" -i 1 facet-2.enf facet-2.g)
check_meshes(facet-2 " F { { 0 1 2 }}")

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

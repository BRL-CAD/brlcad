# Convert ASCII STL facets whose loops do not have exactly three vertices.  Both
# STL importers must keep the first three vertices of a longer loop, skip a
# shorter loop, warn about either and not crash.

file(REMOVE_RECURSE "${TEST_DIR}")
file(MAKE_DIRECTORY "${TEST_DIR}")

function(run_tool)
  execute_process(
    COMMAND ${ARGN}
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output
  )
  if(NOT result STREQUAL "0")
    string(SUBSTRING "${output}" 0 2000 output)
    message(FATAL_ERROR "${ARGN} failed: ${result}\n${output}")
  endif()
  set(tool_output "${output}" PARENT_SCOPE)
endfunction()

# Write one facet per vertex count.  No vertex is used twice.
function(write_stl path)
  set(facets "")
  set(x 0)
  foreach(vertex_count ${ARGN})
    string(APPEND facets "  facet normal 0 0 1\n    outer loop\n")
    foreach(vertex RANGE 1 ${vertex_count})
      math(EXPR y "${x} % 2")
      string(APPEND facets "      vertex ${x} ${y} 0\n")
      math(EXPR x "${x} + 1")
    endforeach()
    string(APPEND facets "    endloop\n  endfacet\n")
  endforeach()
  file(WRITE "${path}" "solid loop\n${facets}endsolid loop\n")
endfunction()

function(check_import importer name expected_warning expected_mesh)
  set(stl "${TEST_DIR}/${name}.stl")
  set(database "${TEST_DIR}/${importer}-${name}.g")
  set(ascii "${TEST_DIR}/${importer}-${name}.asc")

  run_tool(${ARGN} "${stl}" "${database}")
  string(FIND "${tool_output}" "${expected_warning}" warning)
  if(warning EQUAL -1)
    string(SUBSTRING "${tool_output}" 0 2000 tool_output)
    message(FATAL_ERROR "${importer} did not report the ${name} loop correctly:\n${tool_output}")
  endif()

  run_tool("${G2ASC}" "${database}" "${ascii}")
  file(STRINGS "${ascii}" bots REGEX "^put .* bot ")
  string(REGEX REPLACE "[ \t]+" " " bots "${bots}")
  string(FIND "${bots}" "${expected_mesh}" mesh)
  if(mesh EQUAL -1)
    string(SUBSTRING "${bots}" 0 2000 bots)
    message(FATAL_ERROR "${importer} did not import exactly one triangle from ${name}:\n${bots}")
  endif()
endfunction()

function(check_importers name expected_warning expected_mesh)
  write_stl("${TEST_DIR}/${name}.stl" ${ARGN})
  check_import(stl-g "${name}" "${expected_warning}" "${expected_mesh}" "${STL_G}")
  check_import(gcv "${name}" "${expected_warning}" "${expected_mesh}" "${GCV}")
endfunction()

# One extra vertex is the smallest overflow; the long loop runs far past the
# end of the stack frame.
foreach(vertex_count 4 5000)
  check_importers(
    "loop-${vertex_count}"
    "Non-triangular loop:\n\t(0 0 0)\n\t(1 1 0)\n\t(2 0 0)\n\t(3 1 0)\n"
    " V { { 0 0 0 } { 1 1 0 } { 2 0 0 }} F { { 0 1 2 }}"
    ${vertex_count}
  )
endforeach()

# The triangle comes first so that a missing corner, read as vertex 0, would
# complete a second triangle.
check_importers(
  "loop-2"
  "Skipping loop with fewer than 3 vertices (2)\n"
  " F { { 0 1 2 }}"
  3
  2
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

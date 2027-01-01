# Convert ASCII STL facets whose loops have more than three vertices.  Both STL
# importers must keep the first three, warn about the rest and not crash.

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

function(write_facet path vertex_count)
  set(vertices "")
  math(EXPR last "${vertex_count} - 1")
  foreach(x RANGE ${last})
    math(EXPR y "${x} % 2")
    string(APPEND vertices "      vertex ${x} ${y} 0\n")
  endforeach()
  file(
    WRITE "${path}"
    "solid loop\n  facet normal 0 0 1\n    outer loop\n${vertices}    endloop\n  endfacet\nendsolid loop\n"
  )
endfunction()

function(check_import name vertex_count)
  set(stl "${TEST_DIR}/loop-${vertex_count}.stl")
  set(database "${TEST_DIR}/${name}-${vertex_count}.g")
  set(ascii "${TEST_DIR}/${name}-${vertex_count}.asc")

  run_tool(${ARGN} "${stl}" "${database}")
  set(expected_warning "Non-triangular loop:\n\t(0 0 0)\n\t(1 1 0)\n\t(2 0 0)\n\t(3 1 0)\n")
  string(FIND "${tool_output}" "${expected_warning}" warning)
  if(warning EQUAL -1)
    string(SUBSTRING "${tool_output}" 0 2000 tool_output)
    message(FATAL_ERROR "${name} did not report the extra vertex correctly:\n${tool_output}")
  endif()

  run_tool("${G2ASC}" "${database}" "${ascii}")
  file(STRINGS "${ascii}" bots REGEX "^put .* bot ")
  set(expected_mesh " V { { 0 0 0 } { 1 1 0 } { 2 0 0 }} F { { 0 1 2 }}")
  string(REGEX REPLACE "[ \t]+" " " bots "${bots}")
  string(FIND "${bots}" "${expected_mesh}" mesh)
  if(mesh EQUAL -1)
    string(SUBSTRING "${bots}" 0 2000 bots)
    message(FATAL_ERROR "${name} did not import exactly one triangle:\n${bots}")
  endif()
endfunction()

# One extra vertex is the smallest overflow; the long loop runs far past the
# end of the stack frame.
foreach(vertex_count 4 5000)
  write_facet("${TEST_DIR}/loop-${vertex_count}.stl" ${vertex_count})
  check_import(stl-g ${vertex_count} "${STL_G}")
  check_import(gcv ${vertex_count} "${GCV}")
endforeach()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

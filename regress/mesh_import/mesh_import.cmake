# Helpers for the mesh importer tests.  Each test script writes small input
# files, converts them, and checks the messages and the resulting BoTs.

file(REMOVE_RECURSE "${TEST_DIR}")
file(MAKE_DIRECTORY "${TEST_DIR}")

set(MAX_REPORT_LENGTH 2000)

# import(name expected_result expected_output command...)
# Run a converter that writes ${TEST_DIR}/${name}.g.  An empty expected_output
# accepts any output.
function(import name expected_result expected_output)
  execute_process(
    COMMAND ${ARGN}
    WORKING_DIRECTORY "${TEST_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output
  )
  string(FIND "${output}" "${expected_output}" found)
  if(NOT result STREQUAL "${expected_result}" OR found EQUAL -1)
    string(SUBSTRING "${output}" 0 ${MAX_REPORT_LENGTH} output)
    message(
      FATAL_ERROR
      "${name}: expected result ${expected_result} and output '${expected_output}', got ${result}:\n${output}"
    )
  endif()
endfunction()

# check_meshes(name mesh...)
# The database must hold exactly the given BoTs, in any order.  A mesh is the
# g2asc text from V on, with single spaces.
function(check_meshes name)
  set(ascii "${TEST_DIR}/${name}.asc")
  import("${name}-g2asc" 0 "" "${G2ASC}" "${TEST_DIR}/${name}.g" "${ascii}")
  file(STRINGS "${ascii}" bots REGEX "^put .* bot ")
  string(REGEX REPLACE "[ \t]+" " " bots "${bots}")
  list(LENGTH bots bot_count)
  math(EXPR mesh_count "${ARGC} - 1")
  if(NOT bot_count EQUAL mesh_count)
    message(FATAL_ERROR "${name}: expected ${mesh_count} BoTs, found ${bot_count}:\n${bots}")
  endif()
  foreach(mesh IN LISTS ARGN)
    string(FIND "${bots}" "${mesh}" found)
    if(found EQUAL -1)
      string(SUBSTRING "${bots}" 0 ${MAX_REPORT_LENGTH} bots)
      message(FATAL_ERROR "${name}: expected the mesh '${mesh}' in:\n${bots}")
    endif()
  endforeach()
endfunction()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

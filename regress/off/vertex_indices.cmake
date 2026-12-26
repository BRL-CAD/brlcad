# Convert a tetrahedron, then check that faces whose vertex count or 1-based
# vertex indices are out of range are rejected.

file(MAKE_DIRECTORY "${TEST_DIR}")

# Replace the last face of the tetrahedron with last_face and convert it
function(run_off_g name last_face)
  file(REMOVE "${TEST_DIR}/${name}.g")
  file(WRITE "${TEST_DIR}/${name}.off" "name ${name}\ngeometry indexed_poly fff ${name}.geom\n")
  file(
    WRITE "${TEST_DIR}/${name}.geom"
    "4 4 6\n0 0 0\n100 0 0\n0 100 0\n0 0 100\n3 1 3 2\n3 1 2 4\n3 2 3 4\n${last_face}\n"
  )
  execute_process(
    COMMAND "${OFF_G}" "${name}.off" "${name}.g"
    WORKING_DIRECTORY "${TEST_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output
  )
  set(result "${result}" PARENT_SCOPE)
  set(output "${output}" PARENT_SCOPE)
endfunction()

run_off_g(valid "3 1 4 3")
if(NOT result STREQUAL "0")
  message(FATAL_ERROR "off-g failed on a valid model: ${result}\n${output}")
endif()

function(expect_rejected name last_face message)
  run_off_g(${name} "${last_face}")
  string(FIND "${output}" "${message}" found)
  if(NOT result STREQUAL "1" OR found EQUAL -1)
    message(FATAL_ERROR "off-g did not reject '${last_face}': ${result}\n${output}")
  endif()
endfunction()

expect_rejected(zero_index "3 0 4 3" "Invalid vertex index for face 4: 0")
expect_rejected(negative_index "3 1 -4 3" "Invalid vertex index for face 4: -4")
expect_rejected(large_index "3 1 5 3" "Invalid vertex index for face 4: 5")
expect_rejected(no_vertices "0" "Invalid vertex count for face 4: 0")

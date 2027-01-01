if(NOT GCV OR NOT FIXTURE OR NOT TEST_DIR)
  message(FATAL_ERROR "check_multisolid.cmake requires GCV, FIXTURE and TEST_DIR")
endif()

file(REMOVE_RECURSE "${TEST_DIR}")
file(MAKE_DIRECTORY "${TEST_DIR}")

function(run)
  execute_process(
    COMMAND ${ARGN}
    RESULT_VARIABLE status
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
  )
  if(NOT status STREQUAL "0")
    message(FATAL_ERROR "Command failed (${status}): ${ARGN}\n${stdout}${stderr}")
  endif()
endfunction()

function(expect_bot_faces asc solid expected_faces)
  file(STRINGS "${asc}" bot_lines REGEX "^put \"${solid}\"")
  list(LENGTH bot_lines bot_count)
  if(NOT bot_count EQUAL 1)
    message(FATAL_ERROR "Expected one ${solid} record in ${asc}, found ${bot_count}")
  endif()
  list(GET bot_lines 0 bot_line)
  if(NOT bot_line MATCHES "F \\{ (.*)\\}$")
    message(FATAL_ERROR "${solid} record has no face list: ${bot_line}")
  endif()
  if(NOT "${CMAKE_MATCH_1}" STREQUAL "${expected_faces}")
    message(FATAL_ERROR "${solid} faces are '${CMAKE_MATCH_1}', expected '${expected_faces}'")
  endif()
endfunction()

set(two_g "${TEST_DIR}/two-solid.g")
set(two_asc "${TEST_DIR}/two-solid.asc")
set(two_stl "${TEST_DIR}/two-solid-out.stl")

run("${GCV}" "${FIXTURE}" "${two_g}")
run("${GCV}" "${two_g}" "${two_asc}")

expect_bot_faces("${two_asc}" "tri.s" "{ 0 1 2 }")
expect_bot_faces("${two_asc}" "tetra.s" "{ 0 1 2 } { 0 3 1 } { 0 2 3 } { 1 3 2 }")

run("${GCV}" "${two_g}" "${two_stl}")
if(NOT EXISTS "${two_stl}")
  message(FATAL_ERROR "Exporting ${two_g} to STL did not produce ${two_stl}")
endif()

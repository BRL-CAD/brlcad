# BRL-CAD
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
# SPDX-License-Identifier: BSD-3-Clause

file(MAKE_DIRECTORY "${TEST_DIR}/cache")
set(ENV{LIBRT_CACHE} "${TEST_DIR}/cache")
set(ENV{BU_DIR_CACHE} "${TEST_DIR}/cache")

function(run_checked step)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE status
    OUTPUT_FILE "${TEST_DIR}/${step}.log" ERROR_FILE "${TEST_DIR}/${step}.log"
    WORKING_DIRECTORY "${TEST_DIR}" TIMEOUT 120)
  if(NOT "${status}" STREQUAL "0")
    file(READ "${TEST_DIR}/${step}.log" output)
    string(JOIN "\" \"" command ${ARGN})
    if("${status}" MATCHES "^-?[0-9]+$")
      set(result "exit status ${status}")
      set(abnormal_note "")
    else()
      set(result "non-numeric process result '${status}'")
      set(abnormal_note
        "\nCMake reports a textual result when the process cannot start or terminates abnormally; a debugger or crash dump is needed for a stack trace.\n")
    endif()
    message(FATAL_ERROR
      "${step} failed with ${result}.\n"
      "Command: \"${command}\"\n"
      "Working directory: ${TEST_DIR}\n"
      "Process log: ${TEST_DIR}/${step}.log\n"
      "${abnormal_note}"
      "Process output:\n${output}")
  endif()
endfunction()

function(check_complete_report path)
  file(READ "${path}" report)
  string(JSON success GET "${report}" success)
  if(NOT success)
    message(FATAL_ERROR "Import reported failure: ${path}")
  endif()
  foreach(statistic omitted unresolved_members unresolved_output_references)
    string(JSON count GET "${report}" statistics ${statistic})
    if(NOT count EQUAL 0)
      message(FATAL_ERROR "${path} reported ${statistic}=${count}")
    endif()
  endforeach()
endfunction()

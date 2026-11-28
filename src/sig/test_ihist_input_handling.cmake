if(NOT DEFINED BW_D OR NOT DEFINED DMOD OR NOT DEFINED D_I OR NOT DEFINED IHIST OR NOT DEFINED TEST_DIR)
  message(FATAL_ERROR "BW_D, DMOD, D_I, IHIST, and TEST_DIR are required")
endif()

set(input_file "${TEST_DIR}/ihist-input.bw")
set(empty_file "${TEST_DIR}/ihist-empty-input.i")
file(REMOVE "${input_file}" "${empty_file}")
file(WRITE "${empty_file}" "")

execute_process(
  COMMAND "${IHIST}"
  INPUT_FILE "${empty_file}"
  RESULT_VARIABLE ihist_result
  OUTPUT_VARIABLE ihist_output
  ERROR_VARIABLE ihist_error
)
if(ihist_result EQUAL 0)
  message(FATAL_ERROR "ihist accepted empty input:\n${ihist_output}")
endif()
if(NOT ihist_error MATCHES "input contains no values")
  message(FATAL_ERROR "ihist did not explain the empty-input error:\n${ihist_error}")
endif()

string(ASCII 1 input_data)
file(WRITE "${input_file}" "${input_data}")
execute_process(
  COMMAND "${BW_D}"
  COMMAND "${DMOD}" -a -2
  COMMAND "${D_I}"
  COMMAND "${IHIST}"
  INPUT_FILE "${input_file}"
  RESULTS_VARIABLE pipeline_results
  OUTPUT_VARIABLE ihist_output
  ERROR_VARIABLE pipeline_error
)
if(NOT pipeline_results STREQUAL "0;0;0;0")
  message(FATAL_ERROR "signal pipeline failed (${pipeline_results}): ${pipeline_error}")
endif()
if(NOT ihist_output MATCHES "Max = -1" OR NOT ihist_output MATCHES "Min = -1")
  message(FATAL_ERROR "ihist did not preserve the negative input value:\n${ihist_output}")
endif()

file(REMOVE "${input_file}" "${empty_file}")

if(NOT DEFINED BW_D OR NOT DEFINED DMOD OR NOT DEFINED DSTATS OR NOT DEFINED TEST_DIR)
  message(FATAL_ERROR "BW_D, DMOD, DSTATS, and TEST_DIR are required")
endif()

set(input_file "${TEST_DIR}/dstats-negative-input.bw")
file(REMOVE "${input_file}")
string(ASCII 1 2 input_data)
file(WRITE "${input_file}" "${input_data}")

execute_process(
  COMMAND "${BW_D}"
  COMMAND "${DMOD}" -a -10
  COMMAND "${DSTATS}"
  INPUT_FILE "${input_file}"
  RESULTS_VARIABLE pipeline_results
  OUTPUT_VARIABLE dstats_output
  ERROR_VARIABLE pipeline_error
)
if(NOT pipeline_results STREQUAL "0;0;0")
  message(FATAL_ERROR "signal pipeline failed (${pipeline_results}): ${pipeline_error}")
endif()
if(NOT dstats_output MATCHES "Max  +-8")
  message(FATAL_ERROR "dstats reported the wrong maximum:\n${dstats_output}")
endif()

file(REMOVE "${input_file}")

# BRL-CAD
#
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 2.1.

if(NOT DEFINED MGED OR NOT DEFINED BREP_CORPUS OR NOT DEFINED TEST_DB OR
   NOT DEFINED REPORT)
  message(FATAL_ERROR "MGED, BREP_CORPUS, TEST_DB, and REPORT must be defined")
endif()

get_filename_component(TEST_DIR "${TEST_DB}" DIRECTORY)
file(MAKE_DIRECTORY "${TEST_DIR}")
file(REMOVE "${TEST_DB}" "${REPORT}")

function(run_mged COMMAND_TEXT)
  execute_process(
    COMMAND "${MGED}" -c "${TEST_DB}" "${COMMAND_TEXT}"
    RESULT_VARIABLE RESULT
    OUTPUT_VARIABLE STDOUT
    ERROR_VARIABLE STDERR)
  if(NOT RESULT EQUAL 0)
    message(FATAL_ERROR
      "${COMMAND_TEXT} failed with ${RESULT}: ${STDOUT}${STDERR}")
  endif()
endfunction()

# The first component supplies ordinary volume and matching partitions.  The
# second is a broad 0.00045 mm slab represented as a box subtraction.  CSG and
# B-Rep shotline cleanup disagree about that real but sub-tolerance material on
# more than one percent of rays, while chord and volume errors stay small.
run_mged("in main.s rpp 0 10 0 10 0 10")
run_mged("in slab-outer.s rpp 0 10 12 22 0 10")
run_mged("in slab-inner.s rpp 0 10 12.00045 22 0 10")
run_mged("put thin-partition.r comb region yes tree {u {l main.s} {- {l slab-outer.s} {l slab-inner.s}}}")

function(compare_partition component output)
  execute_process(
    COMMAND "${BREP_CORPUS}"
      --database "${TEST_DB}"
      --component "${component}"
      --output "${output}"
      --rays 4096
      --timeout-ms 30000
      --require-semantic-pass
      ${ARGN}
    RESULT_VARIABLE CORPUS_RESULT
    OUTPUT_VARIABLE CORPUS_STDOUT
    ERROR_VARIABLE CORPUS_STDERR)
  if(NOT CORPUS_RESULT EQUAL 0)
    message(FATAL_ERROR
      "thin-partition corpus run failed with ${CORPUS_RESULT}: "
      "${CORPUS_STDOUT}${CORPUS_STDERR}")
  endif()
endfunction()

compare_partition(thin-partition.r "${REPORT}")
file(READ "${REPORT}" REPORT_TEXT)
# Exact agreement is a stronger outcome and can become possible as Boolean
# topology improves.  Otherwise the valid solid must be retained with the
# explicit thin-partition note.
if(NOT REPORT_TEXT MATCHES
   ",(success|approximate_success),0,[^\n]*,1,1,pass," AND
   NOT REPORT_TEXT MATCHES
   ",thin_partition_divergence,0,[^\n]*,1,1,retained_with_note,")
  message(FATAL_ERROR
    "thin-partition result was neither a semantic pass nor retained with a note:\n${REPORT_TEXT}")
endif()

# Set both ray tracers well below the slab thickness.  Require the override
# to reach the child process and the two traces to agree on segment counts.
set(TIGHT_REPORT "${TEST_DIR}/thin-tight.csv")
set(TIGHT_TOLERANCE 0.000005)
compare_partition(thin-partition.r "${TIGHT_REPORT}" --ray-tolerance ${TIGHT_TOLERANCE})
file(READ "${TIGHT_REPORT}" TIGHT_TEXT)
if(NOT TIGHT_TEXT MATCHES "ray tolerance" OR
   NOT TIGHT_TEXT MATCHES ",pass,[0-9]+,([1-9][0-9]*),([1-9][0-9]*),0,0,0,0,0,")
  message(FATAL_ERROR "Tight tolerance did not resolve the thin partitions.\n${TIGHT_TEXT}")
endif()
if(NOT CMAKE_MATCH_1 EQUAL CMAKE_MATCH_2)
  message(FATAL_ERROR "Thin partition counts differ at tight tolerance.\n${TIGHT_TEXT}")
endif()

# On this unit cube the same rays hit the same material at both settings.
# Recomputing the sampling sphere from tolerance-padded bounds moves a
# grazing ray across the edge, even though the two tracers still agree.
run_mged("in cube.s rpp 0 1 0 1 0 1")
run_mged("put cube.r comb region yes tree {l cube.s}")
function(cube_segment_count result)
  set(output "${TEST_DIR}/${result}.csv")
  compare_partition(cube.r "${output}" --require-material-match ${ARGN})
  file(READ "${output}" text)
  if(NOT text MATCHES ",pass,[0-9]+,([1-9][0-9]*),")
    message(FATAL_ERROR "Missing cube segment count.\n${text}")
  endif()
  set(${result} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

cube_segment_count(default_count)
cube_segment_count(tight_count --ray-tolerance ${TIGHT_TOLERANCE})
if(NOT default_count EQUAL tight_count)
  message(FATAL_ERROR "Cube ray coverage changed from ${default_count} to ${tight_count}")
endif()

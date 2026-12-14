# BRL-CAD
#
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 2.1.

if(NOT DEFINED MGED OR NOT DEFINED BREP_CORPUS OR NOT DEFINED SOURCE_DB OR
   NOT DEFINED TEST_DB)
  message(FATAL_ERROR
    "MGED, BREP_CORPUS, SOURCE_DB, and TEST_DB must be defined")
endif()

get_filename_component(TEST_DIR "${TEST_DB}" DIRECTORY)
file(MAKE_DIRECTORY "${TEST_DIR}")
file(COPY_FILE "${SOURCE_DB}" "${TEST_DB}")

function(execute_brep_command COMMAND_TEXT)
  execute_process(
    COMMAND "${MGED}" -c "${TEST_DB}" "${COMMAND_TEXT}"
    RESULT_VARIABLE RESULT
    OUTPUT_VARIABLE STDOUT
    ERROR_VARIABLE STDERR)
  if(NOT RESULT EQUAL 0)
    message(FATAL_ERROR "${COMMAND_TEXT} failed with ${RESULT}: ${STDOUT}${STDERR}")
  endif()
  set(BREP_COMMAND_OUTPUT "${STDOUT}${STDERR}" PARENT_SCOPE)
endfunction()

function(require_output COMMAND_TEXT EXPECTED_OUTPUT)
  execute_brep_command("${COMMAND_TEXT}")
  string(STRIP "${BREP_COMMAND_OUTPUT}" OUTPUT)
  if(NOT OUTPUT MATCHES "${EXPECTED_OUTPUT}")
    message(FATAL_ERROR "${COMMAND_TEXT} produced unexpected output: ${OUTPUT}")
  endif()
  # Callers also check the conversion log for primitive regularization.
  set(BREP_COMMAND_OUTPUT "${OUTPUT}" PARENT_SCOPE)
endfunction()

function(check_retry_solid COMBINATION OPERATION)
  set(RESULT "${COMBINATION}.brep")
  execute_brep_command("brep ${COMBINATION} brep")
  if(NOT BREP_COMMAND_OUTPUT MATCHES "Retrying Boolean operation ${OPERATION} with regularized primitive operands")
    message(FATAL_ERROR "${COMBINATION} did not exercise operation ${OPERATION} retry: ${BREP_COMMAND_OUTPUT}")
  endif()
  if(NOT BREP_COMMAND_OUTPUT MATCHES "${RESULT} is made")
    message(FATAL_ERROR "${COMBINATION} retry produced no B-Rep: ${BREP_COMMAND_OUTPUT}")
  endif()
  require_output("brep ${RESULT} valid" "brep is valid")
  require_output("brep ${RESULT} solid" "brep is solid")
endfunction()

function(check_exact_solid COMBINATION FACES)
  set(RESULT "${COMBINATION}.brep")
  require_output("brep ${COMBINATION} brep" "${RESULT} is made")
  if(BREP_COMMAND_OUTPUT MATCHES "Retrying .*regularized")
    message(FATAL_ERROR "${COMBINATION} used perturbed operands: ${BREP_COMMAND_OUTPUT}")
  endif()
  require_output("brep ${RESULT} info" "faces: +${FACES}[\r\n]")
  require_output("brep ${RESULT} valid" "brep is valid")
  require_output("brep ${RESULT} solid" "brep is solid")
endfunction()

# The thin Havoc union and its difference now succeed directly.  Exercise
# their retry paths with near-coplanar boxes instead.  The union extends
# through the high X face. The cutter extends far enough past that
# face that the centers of its near-coplanar sides lie outside the
# base. A direct pair of boxes now takes the planar path in the worker.
# Nest one operand to keep exercising the general evaluator's retries.
execute_brep_command("units mm")
set(INSET 0.00005)
set(INSET_MAX 9.99995)
execute_brep_command("in retry-base.s rpp 0 10 0 10 0 10")
execute_brep_command("put retry-base.c comb region no tree {l retry-base.s}")
execute_brep_command("in retry-extension.s rpp 2 12 ${INSET} ${INSET_MAX} ${INSET} 10")
execute_brep_command("in retry-cutter.s rpp 2 20 ${INSET} ${INSET_MAX} ${INSET} 10")
execute_brep_command(
  "put retry_union comb region yes tree {u {l retry-base.c} {l retry-extension.s}}")
check_retry_solid(retry_union 2)

set(TRANSLATION_MATRIX "1 0 0 100 0 1 0 0 0 0 1 0 0 0 0 1")
execute_brep_command(
  "put retry_transformed comb region yes tree {u {l retry-base.c {${TRANSLATION_MATRIX}}} {l retry-extension.s {${TRANSLATION_MATRIX}}}}")
check_retry_solid(retry_transformed 2)

execute_brep_command(
  "put retry_difference comb region yes tree {- {l retry-base.c} {l retry-cutter.s}}")
check_retry_solid(retry_difference 4)

# The two near-coplanar ends cross. Regularizing these operands used
# to erase the thin wedge, leaving an empty intersection. Check both
# the stored solid and its intervals at a scale below the overlap.
execute_brep_command(
  "put thin_intersection comb region yes tree {+ {l 3_s.wipe1} {l 3_s.wipe2}}")
execute_brep_command(
  "put thin_reverse comb region yes tree {+ {l 3_s.wipe2} {l 3_s.wipe1}}")

execute_brep_command(
  "put retry_xor comb region yes tree {^ {l 3_s.wipe1} {l 3_s.wipe2}}")
require_output("get retry_xor tree" "^\\^")
check_retry_solid(retry_xor 5)

# A transformed XOR exercises transformed retry leaves together with both
# inner and outer regularization bounds used to construct the two differences.
execute_brep_command(
  "put retry_xor_transformed comb region yes tree {^ {l 3_s.wipe1 {${TRANSLATION_MATRIX}}} {l 3_s.wipe2 {${TRANSLATION_MATRIX}}}}")
require_output("get retry_xor_transformed tree" "^\\^")
check_retry_solid(retry_xor_transformed 5)

# A transform on a combination leaf is applied after that combination's local
# Boolean has been evaluated.  Its regularization must account for the pending
# scale: the local perturbation may be smaller, but its final model-space
# displacement must remain below the modeling tolerance.
set(SCALE_MATRIX "1.5 0 0 0 0 1.5 0 0 0 0 1.5 0 0 0 0 1")
execute_brep_command(
  "put retry_scaled_nested comb region yes tree {l retry_union {${SCALE_MATRIX}}}")
check_retry_solid(retry_scaled_nested 2)

function(check_intervals COMBINATION FIDELITY)
  execute_process(
    COMMAND "${BREP_CORPUS}"
      --database "${TEST_DB}"
      --component "${COMBINATION}"
      --output "${TEST_DIR}/${COMBINATION}.csv"
      --rays 16384
      --timeout-ms 30000
      --require-semantic-pass
      --require-material-match
      --require-fidelity "${FIDELITY}"
      ${ARGN}
    RESULT_VARIABLE RESULT
    OUTPUT_VARIABLE STDOUT
    ERROR_VARIABLE STDERR)
  if(NOT RESULT EQUAL 0)
    message(FATAL_ERROR "${COMBINATION} failed with ${RESULT}: ${STDOUT}${STDERR}")
  endif()
endfunction()

check_intervals(retry_scaled_nested approximate)

# The two end planes agree within the closure tolerance on the clipped
# wedge but diverge on the original facets. Losing one of the seven
# faces can still pass the ray comparison in either operand order.
foreach(wedge IN ITEMS thin_intersection thin_reverse)
  check_exact_solid(${wedge} 7)
  check_intervals(${wedge} exact --require-faces 7 --max-trim-gap 0.00000001 --ray-tolerance 0.00000005)
endforeach()

# The isolated worker wraps the named combination in a database leaf.
# Both entry points must find the absorption inside the union. A
# whole-tree retry added material to r.rot428 and a local retry did
# the same to r.rot128 before it could try the exact expression.
check_intervals(r.rot428 exact --require-faces 26 --require-trim-closure --ray-tolerance 0.000005)
foreach(region IN ITEMS r.rot428 r.rot128)
  check_exact_solid(${region} 26)
endforeach()

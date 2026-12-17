# BRL-CAD
#
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# This library is free software; you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 2.1.

# Use a fresh directory even on repeated runs. The dot in the path exercises
# legacy plot name resolution. Never open the shared regression DB for editing.
string(RANDOM LENGTH 12 run)
set(work "${TEST_DIR}/${run}")
file(MAKE_DIRECTORY "${work}")
configure_file("${TEST_DB}" "${work}/test.g" COPYONLY)

execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "LIBBREP_DPLOT=${work}" LIBBREP_DPLOT_CALL=1
    "${BREP_CORPUS}" --database "${work}/test.g" --component edge_wall.r
    --rays 64 --timeout-ms 30000 --output "${work}/result.csv"
    --require-fidelity exact --require-trim-closure --require-faces 12
  RESULT_VARIABLE rc OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
file(GLOB logs "${work}/*.dplot")
list(LENGTH logs count)
if(NOT rc EQUAL 0 OR NOT count EQUAL 1)
  message(FATAL_ERROR "Expected one evaluation trace. Got ${count}. ${stdout}${stderr}")
endif()
get_filename_component(log "${logs}" NAME)
file(READ "${logs}" contents)
foreach(section surfaces ssx linkedcurves splitfaces)
  if(NOT contents MATCHES "${section} ")
    message(FATAL_ERROR "Missing ${section} in ${logs}")
  endif()
endforeach()

function(check_plot command expected)
  execute_process(
    COMMAND "${MGED}" -c test.g "dplot ${command}"
    WORKING_DIRECTORY "${work}"
    RESULT_VARIABLE rc OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
  if(NOT rc EQUAL 0 OR NOT "${stdout}${stderr}" MATCHES "${expected}")
    message(FATAL_ERROR "dplot ${command} failed (${rc})\n${stdout}${stderr}")
  endif()
endfunction()

check_plot("./${log} ssx 0" "transverse")
check_plot("${log} pairs" "[0-9]+ [0-9]+ [0-9]+ [a-z_-]+ (analytic|intersection) [0-9]+ [0-9]+ [0-9]+ [1-9]")
# A killed process can leave a final candidate without a result or a main log.
file(WRITE "${work}/partial.dplot.pairs" "dplot_pairs 1\n0 1 4 domains")
check_plot("partial.dplot pairs" "0 1 4 domains unfinished")
check_plot("${log} loops" "loop 0 intersection")
check_plot("${log} loop 0 uv" "rejected")
check_plot("${log} loop 0 model 1" "selected")
check_plot("${log} gap 0 0 1" "Sampled maximum gap")

# A reversed reference with no sample at the peak distinguishes segment
# distance from point distance. Its UV separation differs from the model gap.
file(WRITE "${work}/sample.dplot.loops" [=[dplot_loops 1 2
loop 0 2 retry 1 -1 1 2
edge 0 1 3 2 5 1 4 1 boundary
point 0 0 0 0 0
point 1 1 1 0 0.000001
point 2 0 2 0 0
edge 1 2 4 5 2 0 4 0 other
point 2 0 2 0 0
point 0 0 0 0 0
end
]=])
check_plot("sample.dplot gap 0 0 1 1000" "maximum gap 1e-0*6 mm, length 2 mm, vertical gain 1000")
check_plot("sample.dplot loop 0 uv 1" "nodes 5 -> 2 rejected group 4 pair 0")
file(REMOVE_RECURSE "${work}")

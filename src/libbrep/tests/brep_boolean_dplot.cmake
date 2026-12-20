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

function(record_trace directory database component call faces result)
  file(MAKE_DIRECTORY "${directory}")
  configure_file("${database}" "${directory}/test.g" COPYONLY)
  if(call STREQUAL "last")
    set(call "")
  endif()
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env "LIBBREP_DPLOT=${directory}" "LIBBREP_DPLOT_CALL=${call}"
      "LIBBREP_DPLOT_BREP=1"
      "${BREP_CORPUS}" --database "${directory}/test.g" --component ${component}
      --rays 64 --timeout-ms 30000 --output "${directory}/result.csv"
      --require-fidelity exact --require-trim-closure --require-faces ${faces}
    RESULT_VARIABLE rc OUTPUT_VARIABLE stdout ERROR_VARIABLE stderr)
  file(GLOB logs "${directory}/*.dplot")
  list(LENGTH logs count)
  if(NOT rc EQUAL 0 OR count EQUAL 0 OR (call AND NOT count EQUAL 1))
    message(FATAL_ERROR "Unexpected trace count ${count} for ${component}. ${stdout}${stderr}")
  endif()
  list(SORT logs COMPARE NATURAL)
  list(GET logs -1 log)
  # Even a face with no fitted trim comparisons gets a readable table.
  file(STRINGS "${log}.lifts.csv" header LIMIT_COUNT 1)
  if(NOT header MATCHES "polyline,initial_gap,composed_gap,tolerance,accepted$")
    message(FATAL_ERROR "Missing trim comparison columns in ${log}.lifts.csv")
  endif()
  file(STRINGS "${log}.connectors.csv" header LIMIT_COUNT 1)
  if(NOT header MATCHES "input_span0,input_span1,identified$")
    message(FATAL_ERROR "Missing connector ancestry columns in ${log}.connectors.csv")
  endif()
  file(STRINGS "${log}.coincidence.csv" header LIMIT_COUNT 1)
  if(NOT header MATCHES "orientation,method,tolerance$")
    message(FATAL_ERROR "Missing coincidence decision columns in ${log}.coincidence.csv")
  endif()
  file(READ "${log}.edges.csv" edges)
  file(STRINGS "${log}.edges.csv" header LIMIT_COUNT 1)
  if(NOT header MATCHES "edge_tolerance,trim_tolerance_u,trim_tolerance_v,vertex_tolerance0,vertex_tolerance1,edge_key,vertex_key0,vertex_key1$")
    message(FATAL_ERROR "Missing fit tolerances or topology keys in ${log}.edges.csv")
  endif()
  if(NOT edges MATCHES "\ninput_left," OR NOT edges MATCHES "\ninput_right,")
    message(FATAL_ERROR "Missing operand baselines in ${log}.edges.csv")
  endif()
  file(GLOB snapshots "${log}.*.brep")
  if(NOT snapshots)
    message(FATAL_ERROR "Missing native B-Rep snapshots for ${log}")
  endif()
  foreach(snapshot IN LISTS snapshots)
    execute_process(
      COMMAND "${BREP_SNAPSHOT}" "${snapshot}" "${snapshot}.csv"
      RESULT_VARIABLE snapshot_status OUTPUT_VARIABLE snapshot_out ERROR_VARIABLE snapshot_err)
    if(NOT snapshot_status EQUAL 0)
      message(FATAL_ERROR "Cannot recover snapshot ${snapshot}: ${snapshot_out}${snapshot_err}")
    endif()
    file(SIZE "${snapshot}" size)
    file(STRINGS "${snapshot}.csv" snapshot_header LIMIT_COUNT 1)
    file(READ "${snapshot}.csv" rows)
    string(FIND "${rows}" "\n" data_start)
    math(EXPR data_start "${data_start} + 1")
    string(SUBSTRING "${rows}" ${data_start} -1 rows)
    string(FIND "${edges}" "${rows}" position)
    if(size EQUAL 0 OR NOT snapshot_header STREQUAL header OR rows STREQUAL "" OR position LESS 0)
      message(FATAL_ERROR "Snapshot provenance does not match the edge trace: ${snapshot}")
    endif()
  endforeach()
  file(GLOB loop_snapshots "${log}.loop_*.3dm")
  file(STRINGS "${log}.loops" arrangements REGEX "^loop ")
  list(LENGTH loop_snapshots snapshot_count)
  list(LENGTH arrangements arrangement_count)
  if(snapshot_count EQUAL 0 OR NOT snapshot_count EQUAL arrangement_count)
    message(FATAL_ERROR "Missing native loop attempts for ${log}")
  endif()
  foreach(snapshot IN LISTS loop_snapshots)
    if(NOT snapshot MATCHES "\\.loop_([0-9]+)\\.3dm$")
      message(FATAL_ERROR "Invalid native loop snapshot name ${snapshot}")
    endif()
    execute_process(
      COMMAND "${BREP_SNAPSHOT}" --loop "${snapshot}" "${log}.trims.csv" "${CMAKE_MATCH_1}"
      RESULT_VARIABLE snapshot_status OUTPUT_VARIABLE snapshot_out ERROR_VARIABLE snapshot_err)
    if(NOT snapshot_status EQUAL 0)
      message(FATAL_ERROR "Cannot recover loop ${snapshot}: ${snapshot_out}${snapshot_err}")
    endif()
  endforeach()
  set(${result} "${log}" PARENT_SCOPE)
endfunction()

# These cuts converge on one source-edge root. Synchronizing their
# different representations avoids constructing a gap connector.
record_trace("${work}/profile" "${PROFILE_DB}" failure.r last 5 profile)
file(READ "${profile}.crossings.csv" representations)
if(NOT representations MATCHES "model_a,model_degree_a,model_spans_a,trace_a," OR
    NOT representations MATCHES ",ON_NurbsCurve,3,[1-9][0-9]*,")
  message(FATAL_ERROR "Missing fitted curve representation in ${profile}.crossings.csv")
endif()
file(STRINGS "${profile}.crossings.csv" header LIMIT_COUNT 1)
string(REPLACE "," ";" columns "${header}")
list(FIND columns edge source_edge_column)
file(STRINGS "${profile}.crossings.csv" joins REGEX ",joined,-1$")
set(identified_root FALSE)
foreach(row IN LISTS joins)
  string(REPLACE "," ";" fields "${row}")
  list(GET fields ${source_edge_column} source_edge)
  if(source_edge GREATER_EQUAL 0)
    set(identified_root TRUE)
  endif()
endforeach()
if(NOT identified_root)
  message(FATAL_ERROR "Missing source edge for a synchronized root in ${profile}.crossings.csv")
endif()

# A circular bite has a shared rim followed by an interior cut.
# Keep the two directed intervals together even when their domains differ.
record_trace("${work}/bite" "${TEST_DB}" bite.r 1 8 bite)
file(READ "${bite}.coincidence.csv" coincidence)
if(NOT coincidence MATCHES ",overlap_span,0\n")
  message(FATAL_ERROR "Missing overlap ancestry in ${bite}.coincidence.csv")
endif()
# Geometry alone cannot reproduce an assembly decision. The reader must
# reject a companion that has lost all of its temporary provenance.
file(GLOB bite_snapshots "${bite}.*.brep")
list(GET bite_snapshots 0 bite_snapshot)
file(STRINGS "${bite_snapshot}.csv" snapshot_header LIMIT_COUNT 1)
file(WRITE "${work}/missing.csv" "${snapshot_header}\n")
execute_process(
  COMMAND "${BREP_SNAPSHOT}" "${bite_snapshot}" "${work}/missing.csv"
  RESULT_VARIABLE missing_status OUTPUT_VARIABLE missing_out ERROR_VARIABLE missing_err)
if(missing_status EQUAL 0)
  message(FATAL_ERROR "Snapshot reader accepted a missing provenance table")
endif()
# The fit budget is part of the evidence, even when the curve positions
# are unchanged. Replacing one declared fit must fail independently.
file(STRINGS "${bite_snapshot}.csv" records)
string(REPLACE "," ";" columns "${snapshot_header}")
list(FIND columns edge_tolerance tolerance_column)
list(GET records 1 row)
string(REPLACE "," ";" fields "${row}")
list(REMOVE_AT fields ${tolerance_column})
list(INSERT fields ${tolerance_column} -1)
list(JOIN fields "," row)
list(REMOVE_AT records 1)
list(INSERT records 1 "${row}")
list(JOIN records "\n" records)
file(WRITE "${work}/changed-fit.csv" "${records}\n")
execute_process(
  COMMAND "${BREP_SNAPSHOT}" "${bite_snapshot}" "${work}/changed-fit.csv"
  RESULT_VARIABLE fit_status OUTPUT_VARIABLE fit_out ERROR_VARIABLE fit_err)
if(fit_status EQUAL 0 OR NOT "${fit_out}${fit_err}" MATCHES "Snapshot fit tolerance differs")
  message(FATAL_ERROR "Snapshot reader did not detect the changed fit: ${fit_out}${fit_err}")
endif()
file(MAKE_DIRECTORY "${work}/no-snapshots")
execute_process(
  COMMAND "${CMAKE_COMMAND}" -E env "LIBBREP_DPLOT=${work}/no-snapshots"
    "LIBBREP_DPLOT_CALL=1" "LIBBREP_DPLOT_BREP=0"
    "${BREP_CORPUS}" --database "${work}/bite/test.g" --component bite.r
    --rays 64 --timeout-ms 30000 --output "${work}/no-snapshots/result.csv"
    --require-fidelity exact --require-faces 8
  RESULT_VARIABLE no_snapshot_status OUTPUT_VARIABLE no_snapshot_out ERROR_VARIABLE no_snapshot_err)
file(GLOB disabled_snapshots "${work}/no-snapshots/*.brep" "${work}/no-snapshots/*.3dm")
file(GLOB enabled_traces "${work}/no-snapshots/*.dplot")
if(NOT no_snapshot_status EQUAL 0 OR disabled_snapshots OR NOT enabled_traces)
  message(FATAL_ERROR "Snapshot opt-out failed: ${no_snapshot_out}${no_snapshot_err}")
endif()
# The arc enters and leaves through the same trim. Follow its chain
# from linking to the directed hits before any rim is split.
file(READ "${bite}.sections.csv" chains)
file(READ "${bite}.splits.csv" splits)
if(NOT chains MATCHES "\nlinked,([0-9]+),[0-9]+,[0-9]+,-1,([0-9]+),")
  message(FATAL_ERROR "Missing linked arc in ${bite}.sections.csv")
endif()
set(chain "${CMAKE_MATCH_1},${CMAKE_MATCH_2},-1")
if(NOT splits MATCHES "\n${chain},raw,[^\n]+")
  message(FATAL_ERROR "Missing boundary contacts for chain ${chain}")
endif()
foreach(direction in out in)
  if(NOT splits MATCHES "\n${chain},classified,[^\n]+,${direction}\n")
    message(FATAL_ERROR "Missing ${direction} hit for chain ${chain}")
  endif()
endforeach()

# The cut continues across two faces at a common edge. Match the
# section numbers before checking their direction in the linked chain.
file(READ "${bite}.crossings.csv" crossings)
if(NOT crossings MATCHES "\n([0-9]+),([0-9]+),[01],([0-9]+),([0-9]+),[01],([0-9]+),[^\n]*,coincident,-1\n")
  message(FATAL_ERROR "Missing coincident endpoints in ${bite}.crossings.csv")
endif()
set(first "${CMAKE_MATCH_1},${CMAKE_MATCH_3},${CMAKE_MATCH_2}")
set(second "${CMAKE_MATCH_1},${CMAKE_MATCH_5},${CMAKE_MATCH_4}")
foreach(pair "${first}" "${second}")
  if(NOT chains MATCHES "\nincoming,${pair},")
    message(FATAL_ERROR "Missing section for crossing ${pair}")
  endif()
endforeach()

file(READ "${bite}.trims.csv" trims)
if(NOT trims MATCHES "\n0,0,input,1,1,0,0,-1," OR
    NOT trims MATCHES "\n0,0,input,1,2,1,-1,[0-9]+,")
  message(FATAL_ERROR "Missing original rim or cut in ${bite}.trims.csv")
endif()
foreach(kind overlap point)
  if(NOT trims MATCHES "\n0,([1-9][0-9]*),${kind},1,1,0,0,-1,")
    message(FATAL_ERROR "Missing ${kind} on the original rim")
  endif()
  set(event "${CMAKE_MATCH_1}")
  if(NOT trims MATCHES "\n0,${event},${kind},1,2,")
    message(FATAL_ERROR "Missing other side of ${kind} event ${event}")
  endif()
endforeach()

# A retry can finish before the ordinary edge selection trace.
# Its four returning spans must still have trim inputs and samples.
record_trace("${work}/rim" "${RIM_DB}" arch.r 1 5 rim)
file(STRINGS "${rim}.loops" decisions REGEX "^loop ")
if(NOT "${decisions}" MATCHES "loop [0-9]+ 1 retry [^;]+;loop ([0-9]+) 1 retraced_second ")
  message(FATAL_ERROR "Missing retraced intersection after retry in ${rim}.loops")
endif()
set(retrace "${CMAKE_MATCH_1}")
file(READ "${rim}.loops" samples)
if(NOT samples MATCHES "\nedge [^\n]+ short span collapsed at a shared node [^\n]+\npoint ")
  message(FATAL_ERROR "Missing collapsed span samples in ${rim}.loops")
endif()
if(NOT samples MATCHES "\nloop ${retrace} [^\n]+\nedge [^\n]+\npoint ")
  message(FATAL_ERROR "Missing retraced rim samples in ${rim}.loops")
endif()
file(STRINGS "${rim}.trims.csv" header LIMIT_COUNT 1)
if(NOT header MATCHES "point_tolerance,parameter_tolerance,arc_tolerance$")
  message(FATAL_ERROR "Missing loop tolerances in ${rim}.trims.csv")
endif()
file(STRINGS "${rim}.trims.csv" inputs REGEX "^${retrace},0,input,1,2,")
list(LENGTH inputs count)
if(count LESS 4)
  message(FATAL_ERROR "Missing returning rim inputs in ${rim}.trims.csv")
endif()

# A retry when constructing either operand changes the number of
# evaluations before the final union. Inspect its last attempt.
# An isolated endpoint contact partitions a planar face along an
# internal edge while preserving its complete external boundary.
record_trace("${work}/return" "${RETURN_DB}" return.r last 18 panel)
file(READ "${panel}.probes.csv" probes)
if(NOT probes MATCHES "\n([0-9]+,[0-9]+,[0-9]+),normal_outside,")
  message(FATAL_ERROR "Missing oriented normal test in ${panel}.probes.csv")
endif()
set(sample "${CMAKE_MATCH_1}")
if(NOT probes MATCHES "\n${sample},trim_band,[^\n]*\n${sample},solid_outside,")
  message(FATAL_ERROR "Missing trim clearance or containment confirmation in ${panel}.probes.csv")
endif()

record_trace("${work}" "${TEST_DB}" edge_wall.r 1 12 logs)
get_filename_component(log "${logs}" NAME)
file(READ "${logs}" contents)
foreach(section surfaces ssx linkedcurves splitfaces)
  if(NOT contents MATCHES "${section} ")
    message(FATAL_ERROR "Missing ${section} in ${logs}")
  endif()
endforeach()

# Each operand is a capped cylinder. Its seam occurs twice in opposite
# directions. A plane between the caps distinguishes them despite roundoff.
set(middle_x 12000)
file(READ "${logs}.edges.csv" input_edges)
foreach(side left right)
  file(STRINGS "${logs}.corners.csv" corners REGEX "^${side},")
  list(LENGTH corners count)
  if(NOT count EQUAL 12)
    message(FATAL_ERROR "Expected both ends of six trims in ${side}")
  endif()
  set(reversed_caps)
  foreach(row IN LISTS corners)
    string(REPLACE "," ";" fields "${row}")
    list(GET fields 1 face)
    list(GET fields 3 trim)
    list(GET fields 5 edge)
    list(GET fields 6 reversed)
    if(NOT input_edges MATCHES "\ninput_${side},${edge},[0-9]+,${trim},[0-9]+,${face},")
      message(FATAL_ERROR "Input baseline disagrees with corner provenance: ${row}")
    endif()
    list(GET fields 9 12 15 positions)
    if((side STREQUAL "left" AND face GREATER_EQUAL 3) OR
       (side STREQUAL "right" AND face LESS 3))
      message(FATAL_ERROR "Incorrect face offset in ${row}")
    endif()
    set(caps)
    foreach(x IN LISTS positions)
      if(x LESS middle_x)
        list(APPEND caps lower)
      else()
        list(APPEND caps upper)
      endif()
    endforeach()
    list(REMOVE_DUPLICATES caps)
    list(LENGTH caps count)
    if(NOT count EQUAL 1)
      message(FATAL_ERROR "Inconsistent input corner in ${row}")
    endif()
    if(reversed)
      list(APPEND reversed_caps "${caps}")
    endif()
  endforeach()
  list(REMOVE_DUPLICATES reversed_caps)
  list(LENGTH reversed_caps count)
  if(NOT count EQUAL 2)
    message(FATAL_ERROR "Missing reversed trim in ${side}")
  endif()
endforeach()

# A split can fail before there are any sections to plot. Check that
# this earlier decision uses the same combined face numbering.
file(READ "${logs}.clips.csv" clips)
if(NOT clips MATCHES "face,peer,action,t0,t1,chord,tolerance,sync_a,a0,a1,vertex_a,radius_a,sync_b,b0,b1,vertex_b,radius_b\n[0-9]+,[0-9]+,split,")
  message(FATAL_ERROR "Missing clipped intersection parameters in ${logs}.clips.csv")
endif()

# Both faces see the same section. Only one uses it as an interior cut.
file(READ "${logs}.sections.csv" trace)
if(NOT trace MATCHES "incoming,([0-9]+),([0-9]+),([0-9]+),")
  message(FATAL_ERROR "Missing section identifiers in ${logs}.sections.csv")
endif()
set(face "${CMAKE_MATCH_1}")
set(peer "${CMAKE_MATCH_2}")
set(section "${CMAKE_MATCH_3}")
if(NOT clips MATCHES "\n${face},${peer},split,")
  message(FATAL_ERROR "No split recorded for faces ${face} and ${peer}")
endif()
file(READ "${logs}.inclusion.csv" inclusion)
if(NOT inclusion MATCHES "\n${face},${peer},([0-9]+),common,m,0,")
  message(FATAL_ERROR "No common model interval for faces ${face} and ${peer}")
endif()
set(event "${CMAKE_MATCH_1}")
foreach(side a b)
  foreach(stage "inside,${side}" "rim,${side}" "mapped_${side},m")
    if(NOT inclusion MATCHES "\n${face},${peer},${event},${stage},0,")
      message(FATAL_ERROR "Missing ${stage} for intersection ${event}")
    endif()
  endforeach()
endforeach()
foreach(row
    "incoming,${peer},${face},${section},"
    "retained,${face},${peer},${section},"
    "linked,${face},${peer},${section},-1,[0-9]+,-1,[0-9]+,"
    "outside,[0-9]+,-1,-1,-1,[0-9]+,-1,-1,"
    "kept,[0-9]+,-1,-1,[0-9]+,[0-9]+,0,[0-9]+,")
  if(NOT trace MATCHES "${row}")
    message(FATAL_ERROR "Missing section trace row matching ${row}")
  endif()
endforeach()
if(trace MATCHES "retained,${peer},${face},${section},")
  message(FATAL_ERROR "Section ${section} survived boundary filtering on both faces")
endif()

# A classification sample must identify a piece in the section trace.
file(READ "${logs}.probes.csv" probes)
if(NOT probes MATCHES "\n[0-9]+,([0-9]+),([0-9]+),initial,-1,-1,-1,")
  message(FATAL_ERROR "Missing classification sample in ${logs}.probes.csv")
endif()
set(sample_face "${CMAKE_MATCH_1}")
set(piece "${CMAKE_MATCH_2}")
if(NOT trace MATCHES "(inside|outside|surface),${sample_face},-1,-1,-1,${piece},-1,-1,")
  message(FATAL_ERROR "Missing classification for face ${sample_face} piece ${piece}")
endif()

# A closed result has two oppositely oriented uses of every edge.
# Include the face reversal when comparing trim traversal directions.
file(READ "${logs}.edges.csv" edges)
if(NOT edges MATCHES "support_key,origin_key,section,span0,span1,trace_only,input_edge,input_span0,input_span1,tx0,ty0,tz0,tx1,ty1,tz1,vx0,vy0,vz0,vx1,vy1,vz1" OR
    NOT edges MATCHES "result,[^\n]*,[1-9][0-9]*,[1-9][0-9]*,[01],[^,\n]+,[^,\n]+,[01],[1-9][0-9]*,[^,\n]+,[^,\n]+,")
  message(FATAL_ERROR "Missing directed trim origins in ${logs}.edges.csv")
endif()
foreach(stage assembled merged open_sections closed_sections tracked joined stitched rims partitioned result)
  if(NOT edges MATCHES "\n${stage},[0-9]+,")
    message(FATAL_ERROR "Missing ${stage} edges in ${logs}.edges.csv")
  endif()
endforeach()
file(STRINGS "${logs}.edges.csv" header LIMIT_COUNT 1)
string(REPLACE "," ";" columns "${header}")
list(FIND columns tx0 trim_start)
list(FIND columns vx0 vertex_start)
list(LENGTH columns width)
foreach(end 0 1)
  list(FIND columns "vertex_gap${end}" column_${end})
  if(column_${end} LESS 0)
    message(FATAL_ERROR "Missing vertex_gap${end} in ${logs}.edges.csv")
  endif()
endforeach()
# Match the model distance used by --require-trim-closure above.
set(distance_tolerance 0.0005)
file(STRINGS "${logs}.edges.csv" uses REGEX "^result,")
set(pending)
foreach(row IN LISTS uses)
  if(NOT row MATCHES "^result,([0-9]+),2,[0-9]+,[0-9]+,[0-9]+,[0-9]+,[0-9]+,[0-9]+,([01]),([01]),")
    message(FATAL_ERROR "Invalid result edge use in ${row}")
  endif()
  set(edge "${CMAKE_MATCH_1}")
  math(EXPR sense "${CMAKE_MATCH_2} ^ ${CMAKE_MATCH_3}")
  # Both uses must measure the same vertices in edge order.
  string(REPLACE "," ";" fields "${row}")
  list(LENGTH fields count)
  if(NOT count EQUAL width)
    message(FATAL_ERROR "Incomplete edge record in ${row}")
  endif()
  list(SUBLIST fields ${trim_start} -1 positions)
  foreach(value IN LISTS positions)
    if(NOT value MATCHES "^-?[0-9]")
      message(FATAL_ERROR "Missing endpoint coordinate in ${row}")
    endif()
  endforeach()
  list(SUBLIST fields ${vertex_start} 6 vertices)
  list(GET fields ${column_0} ${column_1} gaps)
  foreach(gap IN LISTS gaps)
    if(NOT gap MATCHES "^[0-9]" OR gap GREATER distance_tolerance)
      message(FATAL_ERROR "Unexpected vertex distance in ${row}")
    endif()
  endforeach()
  if(DEFINED first_sense_${edge})
    list(FIND pending "${edge}" position)
    if(position LESS 0 OR sense EQUAL first_sense_${edge})
      message(FATAL_ERROR "Inconsistent edge traversal in ${row}")
    endif()
    if(NOT gaps STREQUAL first_gaps_${edge} OR NOT vertices STREQUAL first_vertices_${edge})
      message(FATAL_ERROR "Inconsistent vertices in ${row}")
    endif()
    list(REMOVE_ITEM pending "${edge}")
  else()
    set(first_sense_${edge} "${sense}")
    set(first_gaps_${edge} "${gaps}")
    set(first_vertices_${edge} "${vertices}")
    list(APPEND pending "${edge}")
  endif()
endforeach()
if(NOT "${pending}" STREQUAL "")
  message(FATAL_ERROR "Missing second uses of edges ${pending}")
endif()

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

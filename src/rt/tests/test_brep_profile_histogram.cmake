# Verify opt-in BREP profiling reports bounded work and time distributions.

foreach(required_variable RT DB TEST_DIR)
  if(NOT DEFINED ${required_variable} OR "${${required_variable}}" STREQUAL "")
    message(FATAL_ERROR "${required_variable} is required")
  endif()
endforeach()

set(profile_image "${TEST_DIR}/brep-profile-histogram.pix")
file(REMOVE "${profile_image}")
execute_process(
  COMMAND
    "${CMAKE_COMMAND}" -E env
    "LIBRT_CACHE=off"
    "LIBRT_BREP_SOLVER="
    "LIBRT_BREP_PROFILE=restrictions"
    "LIBRT_BREP_EARLY_CONTRACTION=1"
    "LIBRT_BREP_EVENT_CONTRACTION="
    "LIBRT_BREP_CAPTURE=2"
    "LIBRT_BREP_ROUTE_DIRECT="
    "LIBRT_BREP_ROUTE_PUBLISH="
    "LIBRT_BREP_ROUTE_PROFILE="
    "${RT}" -B -P 1 -s 16 -a 35 -e 25 -o "${profile_image}"
    "${DB}" recursive_child_linkage_complex_subtractions.s
  RESULT_VARIABLE profile_result
  OUTPUT_VARIABLE profile_stdout
  ERROR_VARIABLE profile_stderr
)
set(profile_log "${profile_stdout}${profile_stderr}")
if(NOT profile_result EQUAL 0 OR NOT EXISTS "${profile_image}")
  message(FATAL_ERROR
    "BREP histogram profile failed (${profile_result})\n${profile_log}"
  )
endif()

string(REGEX MATCH "BREP prepared result: reason=0 rays=([0-9]+)"
  selected_match "${profile_log}")
set(selected_rays "${CMAKE_MATCH_1}")
string(REGEX MATCH "BREP shot fallback: reason=6 rays=([0-9]+)"
  uncertified_match "${profile_log}")
set(uncertified_rays "${CMAKE_MATCH_1}")
if("${selected_match}" STREQUAL "" OR "${uncertified_match}" STREQUAL "")
  message(FATAL_ERROR
    "Profile did not exercise selected and uncertified populations\n${profile_log}"
  )
endif()

# The independent profile and capture must see the same production
# decisions, including misses. Only the retained sample is capped.
function(require_capture path reason expected)
  string(REGEX MATCHALL
    "BREP_CAPTURE_V2 group ${path} ${reason} [0-9]+ [01] - [0-9]+ [0-9]+ [0-9]+"
    groups "${profile_log}")
  set(total 0)
  foreach(group IN LISTS groups)
    string(REGEX MATCH " ([0-9]+) [0-9]+ ([0-9]+)$" counts "${group}")
    math(EXPR total "${total} + ${CMAKE_MATCH_1}")
    if(NOT CMAKE_MATCH_2 EQUAL 2 AND NOT (CMAKE_MATCH_2 EQUAL 1 AND CMAKE_MATCH_1 EQUAL 1))
      message(FATAL_ERROR "Unexpected sample size in ${group}")
    endif()
  endforeach()
  if(NOT total EQUAL expected)
    message(FATAL_ERROR "Captured ${total} ${path}/${reason} calls, expected ${expected}")
  endif()
endfunction()
require_capture(prepared 0 "${selected_rays}")
require_capture(fast 6 "${uncertified_rays}")

# Match final dispositions, even when a shot took several passes. Exclusive
# times must partition the solve exactly, independent of clock resolution.
function(require_detail group path hit)
  string(REGEX MATCHALL
    "BREP_CAPTURE_V2 group ${path} [0-9]+ [0-9]+ ${hit} [^ ]+ [0-9]+"
    captures "${profile_log}")
  set(expected 0)
  foreach(capture IN LISTS captures)
    string(REGEX MATCH "[0-9]+$" count "${capture}")
    math(EXPR expected "${expected} + ${count}")
  endforeach()

  set(prefix "BREP prepared detail group=${group} stage=")
  string(REGEX MATCH "${prefix}solve calls=([0-9]+) total-ns=([0-9]+)"
    solve "${profile_log}")
  set(total "${CMAKE_MATCH_2}")
  if(NOT solve OR NOT expected OR NOT CMAKE_MATCH_1 EQUAL expected)
    message(FATAL_ERROR "Expected ${expected} prepared ${group} solves, got ${solve}")
  endif()
  string(REGEX MATCHALL
    "${prefix}[a-z-]+ calls=[0-9]+ total-ns=[0-9]+ self-ns=[0-9]+"
    rows "${profile_log}")
  set(accounted 0)
  foreach(row IN LISTS rows)
    string(REGEX MATCH "[0-9]+$" elapsed "${row}")
    math(EXPR accounted "${accounted} + ${elapsed}")
  endforeach()
  if(NOT accounted EQUAL total)
    message(FATAL_ERROR "Prepared ${group} accounted for ${accounted} of ${total} ns")
  endif()
endfunction()
require_detail(hit prepared 1)
require_detail(miss prepared 0)
require_detail(fallback fast "[01]")
# The fixture exercises both the bounded proof and an exact rerun.
foreach(stage isolate restriction krawczyk early-accepted early-rejected
              local-root taylor-term first-radius grow-radius)
  if(NOT profile_log MATCHES "BREP prepared detail group=hit stage=${stage} calls=[1-9]")
    message(FATAL_ERROR "Missing prepared hit timings for ${stage}")
  endif()
endforeach()

# Each bounded restriction has one caller and at most one shape.
# Identity domains use neither axis. Opportunities may overlap.
string(REGEX MATCH "BREP prepared detail group=hit stage=restriction calls=([0-9]+)"
  restriction_match "${profile_log}")
set(restrictions "${CMAKE_MATCH_1}")
set(classified 0)
foreach(use pending clipped child distance other)
  string(REGEX MATCH
    "BREP restriction work group=hit use=${use} calls=([0-9]+) u-only=([0-9]+) v-only=([0-9]+) both=([0-9]+) same-u=([0-9]+) screened=([0-9]+)"
    work "${profile_log}")
  if(work)
    math(EXPR classified "${classified} + ${CMAKE_MATCH_1}")
    math(EXPR restricted "${CMAKE_MATCH_2} + ${CMAKE_MATCH_3} + ${CMAKE_MATCH_4}")
    if(restricted GREATER CMAKE_MATCH_1 OR CMAKE_MATCH_5 GREATER CMAKE_MATCH_4 OR CMAKE_MATCH_6 GREATER CMAKE_MATCH_1)
      message(FATAL_ERROR "Inconsistent restriction counts in ${work}")
    endif()
  endif()
endforeach()
if(NOT classified EQUAL restrictions)
  message(FATAL_ERROR "Classified ${classified} of ${restrictions} hit restrictions")
endif()

function(require_histogram reason name metric unit finite_max expected_rays)
  string(REGEX MATCH
    "BREP prepared distribution: reason=${reason} name=${name} metric=${metric} unit=${unit} rays=([0-9]+) p50-upper=[0-9]+ p90-upper=[0-9]+ p99-upper=[0-9]+ finite-max=${finite_max} overflow=[0-9]+"
    histogram_match "${profile_log}"
  )
  if("${histogram_match}" STREQUAL "")
    message(FATAL_ERROR
      "Missing ${name}/${metric} BREP histogram\n${profile_log}"
    )
  endif()
  if(NOT "${CMAKE_MATCH_1}" STREQUAL "${expected_rays}")
    message(FATAL_ERROR
      "${name}/${metric} histogram population ${CMAKE_MATCH_1} does not match ${expected_rays}"
    )
  endif()
endfunction()

foreach(metric subdivision isolated)
  require_histogram(0 none ${metric} boxes 1024 "${selected_rays}")
  require_histogram(6 uncertified ${metric} boxes 1024 "${uncertified_rays}")
endforeach()
require_histogram(0 none sunk microseconds 1048576 "${selected_rays}")
require_histogram(6 uncertified sunk microseconds 1048576 "${uncertified_rays}")

foreach(capacity_reason
    "0|leaf-workspace"
    "1|hit-workspace")
  string(REPLACE "|" ";" capacity_fields "${capacity_reason}")
  list(GET capacity_fields 0 reason)
  list(GET capacity_fields 1 name)
  string(REGEX MATCH
    "BREP legacy capacity fallback: reason=${reason} name=${name} rays=[0-9]+"
    capacity_match "${profile_log}"
  )
  if("${capacity_match}" STREQUAL "")
    message(FATAL_ERROR
      "Missing ${name} legacy capacity telemetry\n${profile_log}"
    )
  endif()
endforeach()

set(legacy_cleanup_names
  coincident-grazing
  near-miss-shadow
  near-miss-crack-merge
  near-miss-crack-cancel
  near-miss-nonadjacent-drop
  clean-overlap
  near-hit-shadow
  near-hit-crack-merge
  trimmed-invalid
  parameter-oob
  isolated-grazing
  duplicate-cancel
  duplicate-collapse
  solid-coincident
  solid-unmatched-enter
  solid-unmatched-leave
  solid-interior-winding
  open-same-direction
  open-odd-endpoint
)
set(action 0)
foreach(name IN LISTS legacy_cleanup_names)
  string(REGEX MATCH
    "BREP legacy cleanup action: reason=${action} name=${name} rays=[0-9]+ events=[0-9]+"
    cleanup_match "${profile_log}"
  )
  if("${cleanup_match}" STREQUAL "")
    message(FATAL_ERROR
      "Missing ${name} legacy cleanup telemetry\n${profile_log}"
    )
  endif()
  math(EXPR action "${action} + 1")
endforeach()

file(REMOVE "${profile_image}")

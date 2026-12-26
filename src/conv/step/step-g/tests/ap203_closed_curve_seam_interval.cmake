if(NOT DEFINED STEP_G OR NOT DEFINED INPUT OR NOT DEFINED REPORT)
  message(FATAL_ERROR "STEP_G, INPUT, and REPORT are required")
endif()

function(check_interval input report_file)
  file(REMOVE "${report_file}")
  execute_process(
    COMMAND "${STEP_G}" -D --exact --report "${report_file}" "${input}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
    TIMEOUT 60
  )
  if(NOT result EQUAL 0)
    message(FATAL_ERROR
      "closed curve seam interval import failed (${result})\n${output}\n${error}")
  endif()

  file(READ "${report_file}" report)
  foreach(expected
      "\"geometry_attempted\":1"
      "\"geometry_written\":1"
      "\"geometry_skipped\":0"
      "\"invalid_breps\":0"
      "\"repairs\":0"
      "selected the exact closed source-curve interval across its parameter seam"
      "preserved a short conic arc between distinct STEP topology vertices")
    string(FIND "${report}" "${expected}" found)
    if(found EQUAL -1)
      message(FATAL_ERROR "report does not contain ${expected}:\n${report}")
    endif()
  endforeach()
endfunction()

check_interval("${INPUT}" "${REPORT}")

# The two topology vertices lie just inside the last and first spans.
# Use unequal knot intervals and repeat the same polygon with weights.
# Only the polynomial curve maps a chord fraction directly to a knot
# fraction.  Both must select the short interval without repairs.
file(READ "${INPUT}" fixture)
set(points "(#90,#91,#93,#95,#97,#98)")
set(knots "(2,1,1,1,1,2),(-5.,-4.,0.,1.,5.,8.),.UNSPECIFIED.")
set(linear "B_SPLINE_CURVE_WITH_KNOTS('',1,${points},.UNSPECIFIED.,.T.,.F.,${knots})")
string(CONCAT weighted
  "(BOUNDED_CURVE() B_SPLINE_CURVE(1,${points},.UNSPECIFIED.,.T.,.F.) "
  "B_SPLINE_CURVE_WITH_KNOTS(${knots}) CURVE() GEOMETRIC_REPRESENTATION_ITEM() "
  "RATIONAL_B_SPLINE_CURVE((1.,2.,1.,1.,3.,1.)) REPRESENTATION_ITEM(''))")
get_filename_component(directory "${REPORT}" DIRECTORY)
foreach(kind IN ITEMS linear weighted)
  set(base "${directory}/ap203_closed_curve_seam_${kind}")
  string(REGEX REPLACE "#24=[^;]*;" "#24=${${kind}};" data "${fixture}")
  if(data STREQUAL fixture)
    message(FATAL_ERROR "Could not replace the closed curve in ${INPUT}")
  endif()
  file(WRITE "${base}.stp" "${data}")
  check_interval("${base}.stp" "${base}.json")
endforeach()

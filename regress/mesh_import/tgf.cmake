# The converter stores shapes in fixed size arrays.  The largest shape that fits
# must convert, however many points the file repeats, and anything more must be
# rejected.

include("${CMAKE_CURRENT_LIST_DIR}/mesh_import.cmake")

file(WRITE "${TEST_DIR}/materials" "title\n1 1 steel\n")

# Write a shape with point_count points on a curve, so no three are in a line.
# Any further arguments are lines to put before them.
function(write_tgf name header point_count)
  set(text "title\n${header}\n")
  foreach(line ${ARGN})
    string(APPEND text "${line}\n")
  endforeach()
  foreach(x RANGE 1 ${point_count})
    math(EXPR y "${x} * ${x}")
    math(EXPR z "${x} % 7")
    string(APPEND text "${x} ${y} ${z}\n")
  endforeach()
  file(WRITE "${TEST_DIR}/${name}.tgf" "${text}")
endfunction()

function(check_limit name header point_count)
  write_tgf(${name} "${header}" ${point_count} ${ARGN})
  import(${name} 0 "" "${TGF_G}" materials ${name}.tgf ${name}.g)
endfunction()

function(check_rejected name header point_count message)
  write_tgf(${name} "${header}" ${point_count})
  import(${name} 1 "${message}" "${TGF_G}" materials ${name}.tgf ${name}.g)
endfunction()

# The first number is the shape id, which also holds the point or triangle
# count.  The component numbers follow, then any thickness and width.
check_limit(long-form "1002 1 1" 1002)
check_limit(plate "-1002 1 1 10" 1002)
check_limit(ring "-10500 1 1 10 10" 500)
check_limit(cad "-21000 1 1" 3000)

# Repeated points and the empty triangles they make take no space
string(REPEAT "1 1 1;" 2000 repeated_points)
check_limit(long-form-repeats "3002 1 1" 1002 ${repeated_points})
check_limit(plate-repeats "-3002 1 1 10" 1002 ${repeated_points})
check_limit(cad-repeats "-21600 1 1" 3000 ${repeated_points})

check_rejected(long-form-over "1003 1 1" 1003 "more than 1000 different triangles")
check_rejected(long-form-negative "-2 1 1" 3 "LongForm: invalid count -2")
check_rejected(plate-over "-1003 1 1 10" 1003 "more than 1000 different triangles")
check_rejected(ring-over "-10501 1 1 10 10" 501 "more than 1000 different triangles")
check_rejected(cad-over "-21001 1 1" 3003 "more than 3000 different points")
check_rejected(ring-points-over "-11501 1 1 10 10" 1501 "RingModeBox: invalid count 1501")
check_rejected(pipe-over "-1 1 1 3001" 3001 "Pipe: invalid count 3001")

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

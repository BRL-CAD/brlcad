include_directories(${CMAKE_CURRENT_SOURCE_DIR}/..)

find_package(Threads REQUIRED)
brlcad_find_package(manifold REQUIRED)

brlcad_addexec(test_brep_ppx ppx.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_ppx COMMAND test_brep_ppx)

brlcad_addexec(test_brep_assembly assembly.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_assembly COMMAND test_brep_assembly)

brlcad_addexec(test_brep_fast_budget brep_fast_budget.cpp "libbu" TEST)
brlcad_add_test(NAME brep_fast_budget COMMAND test_brep_fast_budget)

brlcad_addexec(test_brep_point_inside brep_point_inside.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_point_inside COMMAND test_brep_point_inside)

brlcad_addexec(test_brep_boolean_tolerances brep_boolean_tolerances.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_tolerances COMMAND test_brep_boolean_tolerances)

brlcad_addexec(test_brep_boolean_xor brep_boolean_xor.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_xor COMMAND test_brep_boolean_xor)
set_tests_properties(brep_boolean_xor PROPERTIES TIMEOUT 30)
brlcad_add_test(NAME brep_boolean_xor_manifold_shadow COMMAND test_brep_boolean_xor)
set_tests_properties(
  brep_boolean_xor_manifold_shadow
  PROPERTIES
    ENVIRONMENT "LIBBREP_BOOLEAN_MANIFOLD_SHADOW=1"
    FAIL_REGULAR_EXPRESSION
      "[1-9][0-9]* selection disagreements;[1-9][0-9]* orientation disagreements"
    PASS_REGULAR_EXPRESSION "Boolean Manifold shadow: [1-9][0-9]* decisions"
    TIMEOUT 120
)

brlcad_addexec(test_brep_boolean_closed_ssi brep_boolean_closed_ssi.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_closed_ssi_direct COMMAND test_brep_boolean_closed_ssi)
set_tests_properties(brep_boolean_closed_ssi_direct PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_vertex_hits brep_boolean_vertex_hits.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_vertex_hits COMMAND test_brep_boolean_vertex_hits)
set_tests_properties(brep_boolean_vertex_hits PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_resource_limit brep_boolean_resource_limit.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_resource_limit COMMAND test_brep_boolean_resource_limit)
set_tests_properties(brep_boolean_resource_limit PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_failures brep_boolean_failures.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_failures COMMAND test_brep_boolean_failures)
set_tests_properties(brep_boolean_failures PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_comb_conversion_failures brep_comb_conversion_failures.cpp "libwdb;librt;libbrep;libbu" TEST)
brlcad_add_test(NAME brep_comb_conversion_failures COMMAND test_brep_comb_conversion_failures)
set_tests_properties(brep_comb_conversion_failures PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_crofton_degenerate_partition brep_crofton_degenerate_partition.cpp "libwdb;librt;libbrep;libbu" TEST)
brlcad_add_test(NAME brep_crofton_degenerate_partition COMMAND test_brep_crofton_degenerate_partition)
set_tests_properties(brep_crofton_degenerate_partition PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_corpus brep_corpus.cpp "librt;libbrep;libwdb;libbu" TEST)
brlcad_addexec(test_brep_boolean_snapshot brep_boolean_snapshot.cpp "libbrep;libbu" TEST)
set(brep_boolean_script_timeout 60)
set(brep_boolean_script_serial OFF)
if(WIN32)
  target_link_libraries(test_brep_corpus Dbghelp)
  # Repeated editor launches took about three minutes for dplot and two
  # for tree retries. Under load even the shorter database scripts can
  # exceed their limits. Isolate those runs without extending all limits.
  set(brep_boolean_script_timeout 300)
  set(brep_boolean_script_serial ON)
endif()

brlcad_add_test(
  NAME brep_corpus_thin_partition_policy
  COMMAND test_brep_corpus --classification-self-test)
set_tests_properties(brep_corpus_thin_partition_policy PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_corpus_thin_partition_divergence
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DBREP_CORPUS=$<TARGET_FILE:test_brep_corpus>
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_thin_partition/thin.g
    -DREPORT=${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_thin_partition/thin.csv
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_corpus_thin_partition.cmake)
set_tests_properties(brep_corpus_thin_partition_divergence PROPERTIES TIMEOUT 30)

# This small extraction from havoc.asc exercises a three-operand subtraction
# whose second Boolean leaves a full 3/1 source-edge partition separated by
# three tolerance-scale connector edges.  The connectors must be collapsed
# transactionally, after which the remaining narrow planar opening is capped
# using canonical topology vertices rather than independently fitted edge-end
# averages.  The formerly produced 12-face solid was topologically valid but
# semantically wrong, so keep the dense ray comparison as part of the gate.
set(BREP_BOOLEAN_ARMOR2_ASC ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean_armor2.asc)
set(BREP_BOOLEAN_ARMOR2_DB ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_armor2.g)
if(BRLCAD_ENABLE_TCL)
  set(BREP_BOOLEAN_ASC_CONVERTER $<TARGET_FILE:asc2g>)
  set(BREP_BOOLEAN_ASC_DEPENDENCY asc2g)
else()
  set(BREP_BOOLEAN_ASC_CONVERTER $<TARGET_FILE:gcv>)
  set(BREP_BOOLEAN_ASC_DEPENDENCY gcv)
endif()

add_custom_command(
  OUTPUT ${BREP_BOOLEAN_ARMOR2_DB}
  COMMAND ${CMAKE_COMMAND} -E remove ${BREP_BOOLEAN_ARMOR2_DB}
  COMMAND ${BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER}
    ${BREP_BOOLEAN_ASC_CONVERTER} ${BREP_BOOLEAN_ARMOR2_ASC} ${BREP_BOOLEAN_ARMOR2_DB}
  DEPENDS ${BREP_BOOLEAN_ASC_DEPENDENCY} ${BREP_BOOLEAN_ARMOR2_ASC}
  VERBATIM
)
add_custom_target(brep_boolean_armor2_fixture DEPENDS ${BREP_BOOLEAN_ARMOR2_DB})
add_dependencies(test_brep_corpus brep_boolean_armor2_fixture)

function(add_brep_boolean_fixture fixture)
  set(fixture_asc ${CMAKE_CURRENT_SOURCE_DIR}/${fixture}.asc)
  if(EXISTS ${fixture_asc}.in)
    set(fixture_asc ${CMAKE_CURRENT_BINARY_DIR}/${fixture}.asc)
    configure_file(${CMAKE_CURRENT_SOURCE_DIR}/${fixture}.asc.in ${fixture_asc} @ONLY)
  endif()
  set(fixture_db ${CMAKE_CURRENT_BINARY_DIR}/${fixture}.g)
  add_custom_command(
    OUTPUT ${fixture_db}
    COMMAND ${CMAKE_COMMAND} -E remove ${fixture_db}
    COMMAND ${BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER}
      ${BREP_BOOLEAN_ASC_CONVERTER} ${fixture_asc} ${fixture_db}
    DEPENDS ${BREP_BOOLEAN_ASC_DEPENDENCY} ${fixture_asc}
    VERBATIM
  )
  add_custom_target(${fixture}_fixture DEPENDS ${fixture_db})
  add_dependencies(test_brep_corpus ${fixture}_fixture)
endfunction()

function(add_brep_boolean_success_case name fixture component)
  cmake_parse_arguments(CASE "" "TIMEOUT_SECONDS;FIDELITY" "" ${ARGN})
  if(NOT CASE_FIDELITY)
    set(CASE_FIDELITY exact)
  endif()
  if(NOT CASE_TIMEOUT_SECONDS)
    set(CASE_TIMEOUT_SECONDS 30)
  endif()
  math(EXPR timeout_ms "${CASE_TIMEOUT_SECONDS} * 1000")
  math(EXPR test_timeout "${CASE_TIMEOUT_SECONDS} + 15")
  set(fixture_db ${CMAKE_CURRENT_BINARY_DIR}/${fixture}.g)
  brlcad_add_test(
    NAME brep_corpus_${name}
    COMMAND test_brep_corpus
      --database ${fixture_db}
      --component ${component}
      --output ${CMAKE_CURRENT_BINARY_DIR}/${name}.csv
      --rays 16384
      --timeout-ms ${timeout_ms}
      --require-semantic-pass
      --require-fidelity ${CASE_FIDELITY}
      ${CASE_UNPARSED_ARGUMENTS}
  )
  set_tests_properties(brep_corpus_${name} PROPERTIES TIMEOUT ${test_timeout})
endfunction()

function(add_brep_boolean_binary_fixture fixture)
  configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean_${fixture}.g
    ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_${fixture}.g COPYONLY
  )
  foreach(part failure reverse)
    add_brep_boolean_success_case(
      brep_boolean_${fixture}_${part} brep_boolean_${fixture} ${part}.r
      --rays 65536 --check-trim-loops --require-distinct-corners
      --require-connected-fans --require-material-match --ray-tolerance 0.000005
      ${ARGN}
    )
  endforeach()
endfunction()

# These toleranced operands exercise source-edge geometry across sewing
# and subdivision. Keep material and loop-topology checks on inherited fits.
foreach(fixture partition_vertex retained_fit)
  add_brep_boolean_binary_fixture(${fixture})
endforeach()

# A circular profile crosses a shortened elliptical extrusion. A local
# transverse chart must retain their common generator in both subtractions.
# Synchronize both representations at their shared input-edge root.
add_brep_boolean_binary_fixture(parallel_profiles --max-trim-gap 0.00003)

# A tolerant crossing moves the cylinder trim off an exact planar cap.
# Resolve the shared corner before a later cut can create a false sliver.
add_brep_boolean_binary_fixture(precise_crossings --require-faces 6 --max-trim-gap 0.0000001)

# A partial input rim can stay beside a new cut inside its inherited
# fit. Preserve their distinct construction identities during assembly.
add_brep_boolean_binary_fixture(inherited_rims TIMEOUT_SECONDS 60 --require-faces 28)

# Keep just the connected shell meeting the next six-face wall in
# r.mid1. One order lost a section while the reverse union closed.
# The same panels without the accumulated trims recover on retry.
add_brep_boolean_binary_fixture(
  clipped_shell TIMEOUT_SECONDS 240 --require-faces 84 --require-trim-closure
)

# The last union in a Havoc blade divides a curved overlap and crosses
# several neighboring faces in less than the usual section tolerance.
# Use the actual intermediate solids to test both operand orders.
add_brep_boolean_binary_fixture(
  short_chain TIMEOUT_SECONDS 90 --require-faces 33 --require-trim-closure --max-trim-gap 0.00012
)

# The supports differ by less than the intersection tolerance but have
# no common point. Retain both the separation proof and the local side.
add_brep_boolean_binary_fixture(nested_supports --require-faces 11 --max-trim-gap 0.0001)
# A flat 257 by 257 map exceeds the standalone DSP sample budget.
# Generate its repeated 16-bit network-order heights at configure time.
string(REPEAT "0008" 257 DENSE_ROW)
string(REPEAT "${DENSE_ROW}\n" 257 DENSE_SAMPLES)
add_brep_boolean_fixture(brep_boolean_dsp_window)
unset(DENSE_SAMPLES)
unset(DENSE_ROW)
function(add_dsp_window_case part)
  add_brep_boolean_success_case(
    brep_boolean_dsp_window_${part} brep_boolean_dsp_window ${part}.r
    --require-trim-closure --check-trim-loops --require-distinct-corners
    --require-connected-fans --require-material-match --ray-tolerance 0.000005
    ${ARGN}
  )
endfunction()

# Check both sides of the adaptive diagonal and both partial strips.
# The asymmetric window covers different cells after reflection.
add_dsp_window_case(slope --require-faces 28
  --require-interval 0,6.1,3,1,0,0,5.75,12.5
  --require-interval 8.75,6.5,-1,0,0,1,3,10.5
  --require-interval 10.25,7.5,-1,0,0,1,3,14)
add_dsp_window_case(reflected --require-faces 29
  --require-interval 0,6.1,3,1,0,0,5.75,12.5
  --require-interval 10.25,6.5,-1,0,0,1,3,10.5
  --require-interval 8.75,7.5,-1,0,0,1,3,14)
# A ceiling inside the height range must still cut the roof.
add_dsp_window_case(low --require-interval 8.75,6.5,-1,0,0,1,3,7)
# A whole side of the ramp coincides with the bottom rim.
add_dsp_window_case(ramp --require-faces 18 --require-interval -1,1.25,1,1,0,0,2,3.5)
# Along a shared clip face the higher roof alternates. Both exposed
# steps must survive, while a continuous roof leaves no internal wall.
add_dsp_window_case(tiles FIDELITY approximate
  --require-interval 0,5.5,9.8,1,0,0,8.875,15
  --require-interval 0,9.5,11.25,1,0,0,9.5,9.875
  --require-interval 0,6.1,3,1,0,0,5,15)
add_dsp_window_case(continuous FIDELITY approximate --require-interval 0,6.1,3,1,0,0,5,15)
# Three prisms meet along one vertical edge. The heights on all three
# sides differ, so the lower roofs also split the taller wall.
add_dsp_window_case(junction FIDELITY approximate
  --require-interval 0,5,10.2,1,0,0,9.013513513513514,14
  --require-interval 9.2,9.75,0,0,0,1,2,10)

# The ball crosses both the clip boundary and several roof panels.
add_dsp_window_case(ball FIDELITY approximate
  --require-interval 0,7.1,6.4,1,0,0,4.5543030662773525,5)
# The section crosses the same diagonal twice. A sign change at
# each endpoint alone would miss part of this shallow cap.
add_dsp_window_case(shallow FIDELITY approximate
  --require-interval 13.075,6.075,0,0,0,1,10,10.002947916214547)

add_brep_boolean_fixture(brep_boolean_nested_spheroids)
foreach(part union common shell moved)
  set(spheroid_faces 1)
  set(spheroid_interval)
  if(part STREQUAL "shell" OR part STREQUAL "moved")
    set(spheroid_faces 2)
    # At radial distance sqrt(10), the poles along this ray occur at
    # +/-a*sqrt(1 - 10/r^2). Probe both thin material intervals.
    set(spheroid_origin -20,3,1)
    if(part STREQUAL "moved")
      set(spheroid_origin 9980,20003,-9999)
    endif()
    set(spheroid_interval --require-interval
      ${spheroid_origin},1,0,0,11.501634144012025,11.501648090058219,28.498351909941781,28.498365855987975)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_nested_spheroids_${part} brep_boolean_nested_spheroids ${part}.r
    --require-faces ${spheroid_faces} --check-trim-loops --require-distinct-corners
    --require-connected-fans --require-material-match --ray-tolerance 0.00000005
    ${spheroid_interval}
  )
endforeach()
unset(spheroid_faces)
unset(spheroid_interval)
unset(spheroid_origin)

# The two tools overlap inside a triaxial ellipsoid. In a narrower
# spheroid their bounds still fit the body box, but a corner pierces
# the wall. Both operations must preserve the cavity orientation.
foreach(part cavity crossing)
  if(part STREQUAL "cavity")
    set(cavity_probe -20,4,0,1,0,0,11.339745962155613,17,24,28.660254037844386)
  else()
    set(cavity_probe -20,4,0,1,0,0,12.5464400750007,17,24,27.4535599249993)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_nested_spheroids_${part} brep_boolean_nested_spheroids ${part}.r
    --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-material-match --require-interval ${cavity_probe}
  )
endforeach()
unset(cavity_probe)

# Sewing the whole curved rims removes a narrow cap lens while
# still passing broad material sampling. Probe inside it explicitly.
# On MSVC both the failing and passing interval checks had 13 faces.
# On Linux compare all three intervals in both orders even if the
# partition has 14 faces. The count alone cannot distinguish these.
add_brep_boolean_binary_fixture(
  rim_lens --max-trim-gap 0.0002
  --require-interval 15760,-521.38355259734271,1193.2890676171637,1,0,0,2.4085470784704182,7.33984375
  --require-interval 15760,-565.82768957362305,1162.6037364059539,1,0,0,2.5752456143346887,7.33984375
  --require-interval 15760,-591.90818060300012,1128.7486654822192,1,0,0,2.7567836662220895,7.33984375
)

function(add_brep_boolean_success_fixture fixture)
  add_brep_boolean_fixture(${fixture})
  add_brep_boolean_success_case(${fixture} ${fixture} failure.r ${ARGN})
endfunction()

# Each snapshot isolates a previously failing Boolean node.  Keep the
# original diagnostic names so each repair can be replayed independently.
add_brep_boolean_success_fixture(brep_boolean_m35_open_ssi_missing_mate)
add_brep_boolean_success_fixture(brep_boolean_m35_naked_edge_partition)
add_brep_boolean_success_fixture(brep_boolean_m35_arrangement_excess_outgoing)

# The sphere's seam grazes the section on a cylinder generator. A
# displaced sphere also passes the ray test, so require exact fidelity.
add_brep_boolean_fixture(brep_boolean_sphere_seam)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_sphere_seam_${order} brep_boolean_sphere_seam ${order}.r
    --require-faces 4 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# The cap and the extrusion give different subdivisions of the same
# meridian. Keep the pole trims and the vertices on the elliptical rim.
add_brep_boolean_fixture(brep_boolean_polar_rim)
foreach(part forward reverse half cut)
  set(polar_faces 3)
  if(part STREQUAL "cut")
    set(polar_faces 2)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_polar_rim_${part} brep_boolean_polar_rim ${part}.r
    --require-faces ${polar_faces} --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()
unset(polar_faces)
# The inclined planes contain the polar axis between knot lines. A
# spurious curve along the collapsed pole used to block both cuts.
foreach(part notch wedge)
  add_brep_boolean_success_case(
    brep_boolean_polar_rim_${part} brep_boolean_polar_rim ${part}.r
    --require-faces 4 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# A short arc can follow the rim or turn onto the cutter cap.
# The wider crossing must still partition the pipe end.
add_brep_boolean_fixture(brep_boolean_pipe_rim)
# The 0.0000006 mm clearance leaves two short arcs on the same
# end face. Sewing either arc to the rim exceeds this gap limit.
add_brep_boolean_success_case(
  brep_boolean_pipe_rim_near brep_boolean_pipe_rim near.r
  --max-trim-gap 0.0000001 --require-material-match --check-trim-loops
  --require-distinct-corners --require-connected-fans --ray-tolerance 0.000005
)
foreach(part turn cross)
  add_brep_boolean_success_case(
    brep_boolean_pipe_rim_${part} brep_boolean_pipe_rim ${part}.r
    --require-faces 7 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# The top of the intersected pyramids has one vertex a few ulps
# above the base of the parapet. The first union can look closed
# even with an internal sheet. Cross the contact with another solid.
# A single panel also leaves three consecutive collinear vertices
# on the sloping face. Check both orders of the subsequent union.
add_brep_boolean_fixture(brep_boolean_flush_parapet)
foreach(side forward reverse panel_first panel_last)
  add_brep_boolean_success_case(
    brep_boolean_flush_parapet_${side} brep_boolean_flush_parapet ${side}.r
    --require-trim-closure --check-trim-loops --require-distinct-corners
    --require-connected-fans --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# The arch is tangent to the wall at one end and leans past
# it at the other. Probe the projecting lip near both ends and
# the narrow overlap where the arch meets the back of the wall.
add_brep_boolean_fixture(brep_boolean_leaning_arch)
foreach(side first last)
  add_brep_boolean_success_case(
    brep_boolean_leaning_arch_${side} brep_boolean_leaning_arch ${side}.r
    --require-material-match --ray-tolerance 0.000005
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-interval 0,4000,3000.5,1,0,0,1200,1252.42301213038,4000.00033791654,4600.00017922334
    --require-interval 0,6500,3000.1,1,0,0,1200,1252.08308329131,4000.00002769291,4600.00001521185
    --require-interval 4627.7803294097175,4898.410444246108,3741.2007298709054,-0.2778032940971714,0.880636072379233,-0.3838039054168663,100,1932.22786247748
    --require-interval 4091,6599,-1,0,0,1,1,7001
  )
endforeach()

# The cap crosses the underside of the arch at a very shallow
# angle. Check the gap as it narrows and the solid beyond it.
foreach(part cap cap_reverse cap_back)
  add_brep_boolean_success_case(
    brep_boolean_leaning_arch_${part} brep_boolean_leaning_arch ${part}.r
    --require-material-match --ray-tolerance 0.00000005
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-interval 4200,4900,-1,0,0,1,1,3001.000045,3001.00007674417,7001
    --require-interval 4200,5400,-1,0,0,1,1,3001.000045,3001.00005542635,7001
    --require-interval 4200,6000,-1,0,0,1,1,7001
  )
endforeach()

# Two cuts from the landing rim end on a closed section around
# the doorway and the right post. Check both sides of the floor
# and a ray that crossed a spurious internal face under the post.
foreach(part landing_first landing_last wide_first wide_last)
  add_brep_boolean_success_case(
    brep_boolean_leaning_arch_${part} brep_boolean_leaning_arch ${part}.r
    --require-material-match --ray-tolerance 0.000005
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-interval 0,5000,1600.1,1,0,0,1200,1800,4000,4600
    --require-interval 2900,0,1599.9,0,1,0,2400,7400
    --require-interval 1220,5000,-1,0,0,1,1,7001
    --require-interval 4580,5000,-1,0,0,1,1,7001
    --require-interval 4639.2492373383975,5661.684727926312,1884.9442025344313,-0.392492373383975,0.6223789196342018,-0.6771958485035021,100,2783.4550473099707
  )
endforeach()

# The front and rear cuts can be evaluated separately. The inner
# shell of the middle cutter must stay with its enclosing shell
# so that the material between 4000 and 5000 survives.
add_brep_boolean_fixture(brep_boolean_remote_cut)
add_brep_boolean_success_case(
  brep_boolean_remote_cut_cavity brep_boolean_remote_cut cavity.r
  --require-material-match --ray-tolerance 0.000005
  --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 8800,8000,10300,0,1,0,720.156259538,3900,4000,5000,5100,6540.000344951
)

# A shared cut through the plates may reach the sleeve. The wall
# inside that cut has to survive. The last two cases retain plate
# material below a short sleeve or beyond its outside diameter.
add_brep_boolean_fixture(brep_boolean_bored_plate)
set(plate_checks --require-material-match --ray-tolerance 0.000005
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners)
add_brep_boolean_success_case(
  brep_boolean_bored_plate_through brep_boolean_bored_plate through.r
  ${plate_checks} --require-interval -6,0,0.5,1,0,0,1,4.75,7.25,10
)
add_brep_boolean_success_case(
  brep_boolean_bored_plate_intersect brep_boolean_bored_plate intersect.r
  ${plate_checks} --require-interval -6,0,0.5,1,0,0,1,4.75,7.25,7.5,8,11
  --require-interval 1.375,0,-2,0,0,1,1,5
)
add_brep_boolean_success_case(
  brep_boolean_bored_plate_blind brep_boolean_bored_plate blind.r
  ${plate_checks} --require-interval 0,0,-2,0,0,1,2,2.25
)
add_brep_boolean_success_case(
  brep_boolean_bored_plate_offcenter brep_boolean_bored_plate offcenter.r
  ${plate_checks} --require-interval 1.625,0,-2,0,0,1,2,3
)
unset(plate_checks)

# The cylinders extend 2^-20 mm below the bar. Check both end
# levels and shoot along the step, halfway below the bar.
add_brep_boolean_fixture(brep_boolean_offset_boss)
foreach(part left first both)
  set(faces 11)
  set(intervals 2.75,7.25)
  if(part STREQUAL "both")
    set(faces 16)
    string(APPEND intervals ",12.75,17.25")
  endif()
  add_brep_boolean_success_case(
    brep_boolean_offset_boss_${part} brep_boolean_offset_boss ${part}.r
    --require-faces ${faces} --require-trim-closure --check-trim-loops
    --require-connected-fans --require-distinct-corners
    --max-trim-gap 0.00000005 --require-material-match --ray-tolerance 0.00000005
    --require-interval -5,0,-1,0,0,1,0.9999990463256836,5
    --require-interval -5,2.125,-1,0,0,1,0.9999990463256836,4.999999046325684
    --require-interval -10,0,-0.000000476837158203125,1,0,0,${intervals}
  )
endforeach()
unset(faces)
unset(intervals)

# Four cuts cross the tapered pipe end. Two turn from the other
# pipe's wall onto its cap. Probe the taper alone, the merged walls
# and the two separate walls on each side of the bore.
add_brep_boolean_fixture(brep_boolean_pipe_corner)
foreach(part taper taperreverse)
  add_brep_boolean_success_case(
    brep_boolean_pipe_corner_${part} brep_boolean_pipe_corner ${part}.r
    --require-faces 12 --require-trim-closure --check-trim-loops
    --require-connected-fans --require-distinct-corners
    --require-material-match --ray-tolerance 0.000005
    --require-interval 0.5,-1,-12,0,0,1,2.0401748092,3.0457654793,20.9542345207,21.9598251908
    --require-interval 0.5,1,-12,0,0,1,2.0079239315,3.0457654793,20.9542345207,21.9920760685
    --require-interval 0.5,6,-12,0,0,1,2.0004950618,3.0005500718,3.9876272034,5.2785183292,18.7214816708,20.0123727966,20.9994499282,21.9995049382
  )
endforeach()

# The sphere touches the outer rim along its equator and cuts
# the bore farther in. Probe both walls and the ball between them.
foreach(part cap capreverse)
  add_brep_boolean_success_case(
    brep_boolean_pipe_corner_${part} brep_boolean_pipe_corner ${part}.r
    --require-faces 5 --require-trim-closure --check-trim-loops
    --require-connected-fans --require-distinct-corners
    --require-material-match --ray-tolerance 0.000005
    --require-interval 0.8,8,-12,0,0,1,2,3,6.0535725011,17.9464274989,21,22
  )
endforeach()

# A shallow notch can disappear without opening the solid. A ray
# through the notch should meet only the opposite wall of the pipe.
add_brep_boolean_fixture(brep_boolean_pipe_notch)
foreach(part coaxial tilted wide)
  add_brep_boolean_success_case(
    brep_boolean_pipe_notch_${part} brep_boolean_pipe_notch ${part}.r
    --require-faces 6 --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005
    --require-interval -0.00004,-20,0.00002,0,1,0,10,13
  )
endforeach()

# The middle pocket leaves a wall only 0.00006 mm thick. Check it
# directly, then check that a difference used as a cutter still
# preserves the material inside its bore.
add_brep_boolean_fixture(brep_boolean_plate_pockets)
foreach(part straight tilted annular)
  if(part STREQUAL "annular")
    set(pocket_ray -2,16,10,1,0,0,2,3)
  else()
    set(pocket_ray -1,0,39.5,1,0,0,1,1.00006)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_plate_pockets_${part} brep_boolean_plate_pockets ${part}.r
    --max-trim-gap 0.000001 --require-material-match --ray-tolerance 0.000005
    --require-interval ${pocket_ray}
  )
endforeach()
unset(pocket_ray)

add_brep_boolean_fixture(brep_boolean_isolated_shells)
# A cylinder spans a 0.00005 mm gap between two boxes. The larger
# cylinder also touches both outer planes. A closed result can still
# attach a circular trim to the opposite wall, so bound its endpoint gap.
foreach(part pin pin_rev rod rod_rev)
  add_brep_boolean_success_case(
    brep_boolean_isolated_shells_${part} brep_boolean_isolated_shells ${part}.r
    --require-faces 15 --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005 --require-interval 0.000025,5,2,1,0,0,0.000025,9.999975
  )
endforeach()
# The peg crosses only the second cylinder. Both bounding boxes reach
# across the 0.00004 mm gap between the oblique cylinder ends.
foreach(part oblique swapped)
  add_brep_boolean_success_case(
    brep_boolean_isolated_shells_${part} brep_boolean_isolated_shells ${part}.r
    --require-faces 8 --require-trim-closure --require-material-match --ray-tolerance 0.000005
  )
endforeach()
# The blocks have a gap that widens from 0.00002 to 0.00012 mm.
# A separate sphere must not change the joint in any operand order.
foreach(part gap reverse late)
  add_brep_boolean_success_case(
    brep_boolean_isolated_shells_${part} brep_boolean_isolated_shells ${part}.r
    --require-faces 13 --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005 --require-interval 0.00001,1,2,1,0,0,0.00002,9.99999
  )
endforeach()
# Keep a nested cavity, retain or discard the remote sphere according
# to the operation, and exercise an empty local subtraction.
foreach(part cavity cross cut tool common)
  set(shell_faces 6)
  if(part STREQUAL "cavity" OR part STREQUAL "cross")
    set(shell_faces 12)
  elseif(part STREQUAL "cut")
    set(shell_faces 1)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_isolated_shells_${part} brep_boolean_isolated_shells ${part}.r
    --require-faces ${shell_faces} --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()
unset(shell_faces)

# The bore keeps the union on the surface intersection path. Only
# the diverging walls should retain both faces along the shared edge.
add_brep_boolean_fixture(brep_boolean_wall_contact)
foreach(part touch reverse abut overlap)
  set(wall_faces 13)
  if(part STREQUAL "abut")
    set(wall_faces 12)
  elseif(part STREQUAL "overlap")
    set(wall_faces 14)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_wall_contact_${part} brep_boolean_wall_contact ${part}.r
    --require-faces ${wall_faces} --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()
unset(wall_faces)

# At y = -8 the circular ends of the 0.00005 mm floor lie at
# x = +/-sqrt(12^2 - 8^2). A ray along the floor checks both ends.
add_brep_boolean_fixture(brep_boolean_recessed_wall)
add_brep_boolean_success_case(
  brep_boolean_recessed_wall_floor brep_boolean_recessed_wall floor.r
  --require-faces 12 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -20,-8,0.000025,1,0,0,11.05572809,28.94427191
)
add_brep_boolean_success_case(
  brep_boolean_recessed_wall_flush brep_boolean_recessed_wall flush.r
  --require-faces 8 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -20,8,0.000025,1,0,0,11.05572809,28.94427191
)

# The ramp crosses the floor at x = 1. The inclined ray enters
# the taper at x = 3.5 and exits through the floor at x = 3.75.
add_brep_boolean_success_case(
  brep_boolean_recessed_wall_ramp brep_boolean_recessed_wall ramp.r
  --require-faces 12 --max-trim-gap 0.000001 --require-material-match
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --ray-tolerance 0.000005 --require-interval 6,0,-1,0,0,1,1,1.00005
  --require-interval -20,1,0.002375,1,0,-0.0001,10,12,23.5,23.75
)

# The wedge penetrates the translated floor by 5e-10 mm. The two
# corners are too close for an OpenNURBS line at this location.
add_brep_boolean_success_case(
  brep_boolean_recessed_wall_contact brep_boolean_recessed_wall contact.r
  --require-faces 10 --max-trim-gap 0.0000000009 --require-material-match
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --ray-tolerance 0.000005 --require-interval 14011,-5,-1,0,0,1,1,2
  --require-interval 13990,-5,5,1,0,0,10,15,25,30
)

# A clip starting just above a cylinder cap can leave a closed
# result with the circular edge still on the original cap.
foreach(part clip flipped)
  add_brep_boolean_success_case(
    brep_boolean_recessed_wall_${part} brep_boolean_recessed_wall ${part}.r
    --require-faces 4 --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005 --require-interval 1,-2,-1,0,0,1,1.00005,11
  )
endforeach()

# An interior sample on the taper can land within tolerance of the
# cutter's rim. The subtraction used to discard part of the outer wall.
# Both operations also closed with an edge on the cap almost 0.0001 mm
# from its trim on the recessed cutter.
add_brep_boolean_fixture(brep_boolean_tapered_wall)
add_brep_boolean_success_case(
  brep_boolean_tapered_wall_trim brep_boolean_tapered_wall trim.r
  --require-faces 8 --max-trim-gap 0.000001 --require-material-match
  --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_tapered_wall_common brep_boolean_tapered_wall common.r
  --require-faces 7 --max-trim-gap 0.000001 --require-material-match
  --ray-tolerance 0.000005
)

# The remote sphere keeps the mixed tree on the surface intersection
# path.  Clipping at the narrow rim discards a tiny prefix of a line.
# Requiring a valid prefix used to force a perturbed 11-face result.
add_brep_boolean_fixture(brep_boolean_short_remainder)
add_brep_boolean_success_case(
  brep_boolean_short_remainder brep_boolean_short_remainder tray.r
  --require-faces 15 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)

# The two orientations of the same nearly tangent wall must expose
# the same hemisphere. A narrow or sufficiently oblique wall still cuts it.
add_brep_boolean_fixture(brep_boolean_finite_cap)
foreach(part near back)
  add_brep_boolean_success_case(
    brep_boolean_finite_cap_${part} brep_boolean_finite_cap ${part}.r
    --require-faces 2 --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005 --require-interval 6,0,-12,0,0,1,4,12
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_finite_cap_narrow brep_boolean_finite_cap narrow.r
  --require-faces 3 --max-trim-gap 0.000001 --require-material-match --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_finite_cap_lean brep_boolean_finite_cap lean.r
  --require-faces 4 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -11,0,5,1,0,0,2.33974596216,3
)
# The native B-Rep tracer misses a grazing chord on the upper sphere.
# Check the second cap by requiring the material beyond it directly.
add_brep_boolean_success_case(
  brep_boolean_finite_cap_short brep_boolean_finite_cap short.r
  --require-faces 4 --max-trim-gap 0.000001
  --ray-tolerance 0.000005 --require-interval -11,0,9,1,0,0,6.64110105646,15.3588989435
)

# The same end planes and rulings let the outer tool absorb the inner
# one in either order. A tilted end can still cut beyond that tool.
add_brep_boolean_fixture(brep_boolean_nested_cuts)
foreach(part grow shrink tilt)
  set(nested_faces 9)
  if(part STREQUAL "tilt")
    set(nested_faces 14)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_nested_cuts_${part} brep_boolean_nested_cuts ${part}.r
    --require-faces ${nested_faces} --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()
unset(nested_faces)

# A named pocket disappears only if the full tool is put back
# at the original placement. Moving either operand leaves a void.
add_brep_boolean_success_case(
  brep_boolean_nested_cuts_filled brep_boolean_nested_cuts filled.r
  --require-faces 6 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 0,0,-12,0,0,1,2,22
)
add_brep_boolean_success_case(
  brep_boolean_nested_cuts_displaced brep_boolean_nested_cuts displaced.r
  --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 0,0,-12,0,0,1,2,8,16,22
)
add_brep_boolean_success_case(
  brep_boolean_nested_cuts_shifted brep_boolean_nested_cuts shifted.r
  --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 20,0,-12,0,0,1,2,8,16,22
)

# Two copies of a bore occur in opposite orders. A third placement
# belongs only to the second block and must still cut its own hole.
add_brep_boolean_success_case(
  brep_boolean_nested_cuts_crossed brep_boolean_nested_cuts crossed.r
  --require-faces 15 --max-trim-gap 0.000001 --require-material-match
  --ray-tolerance 0.000005
)

# The common cutter contains the island. Moving it past the uncut
# term would silently remove that entire component.
add_brep_boolean_success_case(
  brep_boolean_nested_cuts_island brep_boolean_nested_cuts island.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
)

# The extra pocket on the block must not let a shared cutter
# reach the island. The middle span belongs only to the island.
add_brep_boolean_success_case(
  brep_boolean_nested_cuts_private brep_boolean_nested_cuts private.r
  --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-material-match --ray-tolerance 0.000005
  --require-interval 0,0,-12,0,0,1,2,8,11,13,16,22
)

# The deeper pocket has the larger bounding box but tapers in plan.
# Only the shallow pocket cuts the block down to z = 8 at this point.
add_brep_boolean_success_case(
  brep_boolean_nested_cuts_pockets brep_boolean_nested_cuts pockets.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
  --require-interval 7,2.5,-11,0,0,1,1,19
)

# The bore belongs to the cylinder only. The top millimeter of the
# block must survive in both orders and with either an inline or a
# named clip. Clipping the named tool twice exhausted the SSI budget.
add_brep_boolean_fixture(brep_boolean_overhang)
foreach(part body_first block_first clipped named)
  add_brep_boolean_success_case(
    brep_boolean_overhang_${part} brep_boolean_overhang ${part}.r
    --require-faces 11 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 --require-interval -3,1,-1,0,0,1,11,12
  )
endforeach()

# The end of the blind cut and the cylinder cap must stay distinct on
# both copies of the seam. Only the thin end wall intersects this ray.
add_brep_boolean_fixture(brep_boolean_blind_seam)
add_brep_boolean_success_case(
  brep_boolean_blind_seam brep_boolean_blind_seam pocket.r
  --require-faces 6 --max-trim-gap 0.000001 --require-material-match
  --ray-tolerance 0.000005 --require-interval 81,0,-2,-1,0,-1,1.41421356237,1.41428427305
)

# The clip starts at z = 0.000013 + y * 1e-8. Losing the short
# seam and retrying with perturbed inputs removed the entire floor.
add_brep_boolean_success_case(
  brep_boolean_short_seam brep_boolean_blind_seam step.r
  --require-faces 5 --max-trim-gap 0.000001 --require-material-match
  --ray-tolerance 0.0000005 --require-interval -12,9,-1,0,0,1,1,1.00001309
)

# The upper caps leave a short step. The lower cut extends beyond the
# original notch. Exercise both boundaries with and without a hole.
add_brep_boolean_fixture(brep_boolean_stepped_notch)
foreach(part end ring)
  set(notch_faces 8)
  if(part STREQUAL "ring")
    set(notch_faces 10)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_stepped_notch_${part} brep_boolean_stepped_notch ${part}.r
    --require-faces ${notch_faces} --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005 --require-interval -7,5.9,4.999975,1,0,0,1,13
  )
endforeach()
unset(notch_faces)

# The cap provides the meridian at tangency. A smaller extrusion
# crosses the curved face and must retain its own section.
add_brep_boolean_fixture(brep_boolean_meridian_cap)
# The crown overhangs the barrel by 0.0000004 mm. Its section is
# about 0.00115 mm below the end plane. The wider cap tests a displaced
# equator and puts the spheroid first.
# At the smaller end a tapered wall only meets the meridian. The
# larger cap also crosses the wall on a closed curve inside the rim.
# The slanted plane connects the outer and inner rims of the curved
# face twice. Both sides of the cut must survive the partition.
# The bulb and stem leave a half ellipsoid. Keep opposite sides of
# an oblique section, with the plane in each operand position.
# The two oblique cutters in layer.r differ by 0.0002 mm along Y.
# The narrow remnant adds three faces to the two of the larger piece.
# Only shared.r can lift both cuts. Moving the second floor in
# distinct.r changes the material while preserving the face count.
foreach(part join reverse inside crossed clipped angled opposite crown wide
    growing shrinking tapered annular sliced retained layer shared distinct)
  if(part STREQUAL "inside")
    set(meridian_faces 2)
  elseif(part STREQUAL "annular" OR part STREQUAL "distinct")
    set(meridian_faces 6)
  elseif(part MATCHES "^(shrinking|tapered|sliced|retained|layer|shared)$")
    set(meridian_faces 5)
  elseif(part STREQUAL "join" OR part STREQUAL "reverse")
    set(meridian_faces 4)
  else()
    set(meridian_faces 3)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_meridian_cap_${part} brep_boolean_meridian_cap ${part}.r
    --require-faces ${meridian_faces} --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()
unset(meridian_faces)

# The oblique taper shares the equator and crosses the sphere a
# second time. An axial ray should see the two pieces meet at the
# pole, even with the two longitude seams a quarter turn apart.
foreach(part lean socket close)
  if(part STREQUAL "lean")
    set(axial_interval 40,200)
  elseif(part STREQUAL "close")
    # At the seam the transverse cut is less than a micron from
    # the cap. The subtraction must still remove the whole pole.
    set(axial_interval 30,210)
  else()
    set(axial_interval 10,40)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_meridian_cap_${part} brep_boolean_meridian_cap ${part}.r
    --require-faces 3 --require-trim-closure --require-material-match
    --check-trim-loops --require-connected-fans --require-distinct-corners
    --ray-tolerance 0.000005 --require-interval 0,0,10,0,0,-1,${axial_interval}
  )
endforeach()
unset(axial_interval)

# The sphere center misses the end circle both laterally and axially.
# Near the cap only the positive Y side has a wall. Farther up both
# sides do. Changing the sphere's polar axis must not fill the opening.
foreach(part bell side oblate)
  add_brep_boolean_success_case(
    brep_boolean_meridian_cap_${part} brep_boolean_meridian_cap ${part}.r
    --require-faces 4 --require-trim-closure --require-material-match
    --check-trim-loops --require-connected-fans --require-distinct-corners
    --ray-tolerance 0.000005
    --require-interval 0,-40,0.0001,0,1,0,60,60.000009
    --require-interval 0,-40,0.001,0,1,0,19.999969,20,60,60.000009
  )
endforeach()

# The sphere's axis is transverse to the cylinder. Its far pole
# touches the base from inside and the equator covers the cap.
foreach(part tangent swapped)
  add_brep_boolean_success_case(
    brep_boolean_meridian_cap_${part} brep_boolean_meridian_cap ${part}.r
    --require-faces 3 --max-trim-gap 0.000001 --require-material-match
    --check-trim-loops --require-connected-fans --require-distinct-corners
    --ray-tolerance 0.000005 --require-interval -2,1.8,2.4,1,0,0,2,11
  )
endforeach()

# One end piece shares a plane with the block. The other cuts across
# that plane. Either operand order must preserve both modifications.
add_brep_boolean_fixture(brep_boolean_split_caps)
foreach(part side caps swap)
  add_brep_boolean_success_case(
    brep_boolean_split_caps_${part} brep_boolean_split_caps ${part}.r
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
  )
endforeach()
# The sloping bar and clipped ellipse meet along part of each bottom
# edge. Mating the unequal edges directly loses a 0.04727 mm segment.
# Probe just inside that segment on the elliptical side.
foreach(part staggered reversed)
  add_brep_boolean_success_case(
    brep_boolean_split_caps_${part} brep_boolean_split_caps ${part}.r
    --require-faces 11 --require-trim-closure --max-trim-gap 0.000001
    --require-material-match --ray-tolerance 0.000005
    --require-interval -1,0.04,-1,0,0,1,1,5.331815180029821
  )
endforeach()

# The projected profiles share just one supporting plane. Move the
# smaller cylinder to either side by half the intersection tolerance.
add_brep_boolean_fixture(brep_boolean_common_support)
foreach(part outer inner joined outset)
  add_brep_boolean_success_case(
    brep_boolean_common_support_${part} brep_boolean_common_support ${part}.r
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
  )
endforeach()
# Halfway across the remaining wall, the full height must survive.
add_brep_boolean_success_case(
  brep_boolean_common_support_inset brep_boolean_common_support inset.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
  --require-interval 939.999975,-800,3710,0,0,1,10,90
)

# The cutter reaches 0.00025 mm across the outer wall in each
# direction. A ray through the centers checks where the cut starts.
add_brep_boolean_fixture(brep_boolean_grazing_cylinders)
add_brep_boolean_success_case(
  brep_boolean_grazing_cylinders_outside brep_boolean_grazing_cylinders shallow.r
  --require-faces 5 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -40,0,5,1,0,0,10,69.99975
)
add_brep_boolean_success_case(
  brep_boolean_grazing_cylinders_inside brep_boolean_grazing_cylinders bore.r
  --require-faces 6 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -40,0,5,1,0,0,10,50.00025
)

add_brep_boolean_fixture(brep_boolean_crossed_cylinders)

# Each shaft excludes the other two. Probe the void between the
# surviving walls and check that reordering the shafts preserves it.
foreach(part shafts swapped)
  add_brep_boolean_success_case(
    brep_boolean_crossed_cylinders_${part} brep_boolean_crossed_cylinders ${part}.r
    --rays 65536 --require-faces 22 --require-material-match --ray-tolerance 0.000005
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-interval -3,0.6,-0.2,1,0,0,2.020204102886729,3,3.979795897113271,103
  )
endforeach()

# Parts cut with a displaced copy can overlap. Extrusions on the same
# axis can share a whole cap. Both still need an ordinary union.
add_brep_boolean_success_case(
  brep_boolean_crossed_cylinders_moved brep_boolean_crossed_cylinders moved.r
  --require-faces 6 --require-material-match --ray-tolerance 0.000005
  --require-interval -3,0.6,-0.2,1,0,0,2.020204102886729,103
)
add_brep_boolean_success_case(
  brep_boolean_crossed_cylinders_caps brep_boolean_crossed_cylinders caps.r
  --require-faces 4 --require-material-match --ray-tolerance 0.000005
  --require-interval 0.2,0.3,-10,0,0,1,10,210
)

# Equal radii put both turns close to a common support. At 0.00015 mm
# offset the branches are distinct but the overlap search can join them.
foreach(part union intersection)
  add_brep_boolean_success_case(
    brep_boolean_crossed_cylinders_${part} brep_boolean_crossed_cylinders ${part}.r
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
  )
endforeach()
# Probe the full height through the thin wall. Repeat with the cutter
# offset by 0.00025 mm, just beyond the overlap tolerance.
foreach(part difference outside)
  add_brep_boolean_success_case(
    brep_boolean_crossed_cylinders_${part} brep_boolean_crossed_cylinders ${part}.r
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
    --require-interval -11.99994,0,-45,0,0,1,5,85
  )
endforeach()

# A blind bore reaches the axis of an equal cylinder. At its two
# turns the walls and the bore cap must share corners. The first
# probe crosses a 0.0005 mm lip in the tangent cases. The second
# ends on the bore cap. Extending the wall separates two edge fans.
foreach(part tangent rotated deep)
  if(part STREQUAL "deep")
    set(top_distance 70)
  else()
    set(top_distance 60)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_crossed_cylinders_${part} brep_boolean_crossed_cylinders ${part}.r
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
    --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-interval 6,0.1,-50,0,0,1,10,40.0005000125,59.9994999875,${top_distance}
    --require-interval -12,0,1,1,0,0,2,12
  )
endforeach()
unset(top_distance)

# Reverse the subtraction. The cap now belongs to the minuend.
add_brep_boolean_success_case(
  brep_boolean_crossed_cylinders_endcut brep_boolean_crossed_cylinders endcut.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval -12,0,1,1,0,0,22,42 --require-interval -12,6,1,1,0,0,20,42
)

# The axes miss by 0.0042 mm. The first ray runs 0.002 mm inside
# the post but outside the cutter. The second passes through the
# center of the post and exits the cutter at sqrt(25^2 - 0.0042^2).
add_brep_boolean_success_case(
  brep_boolean_crossed_cylinders_skew brep_boolean_crossed_cylinders skew.r
  --require-faces 6 --require-trim-closure --require-material-match
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --ray-tolerance 0.000005 --require-interval -19.9984,14.9988,10,0,0,-1,10,210
  --require-interval 0,0,10,0,0,-1,34.9999996472,210
)

# Both cylinders touch at the ends of the common diameter. The
# intersection can pass every ray with two edge cycles at a vertex.
add_brep_boolean_success_case(
  brep_boolean_crossed_cylinders_lens brep_boolean_crossed_cylinders lens.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
  --check-trim-loops --require-connected-fans --require-distinct-corners
)

# At the crossing the rail is narrower than the picket. The intersection
# takes the rail width and the union takes the picket width. Check the
# original taper away from the crossing and both panel placements too.
foreach(part grate notch overlap panel perforated)
  if(part STREQUAL "grate")
    set(interval --require-interval 0,-100,-500,0,1,0,75.00000647619,124.99999352381)
  elseif(part STREQUAL "notch")
    set(interval --require-interval -350,0,0,1,0,0,50,325,375,1100)
  elseif(part STREQUAL "overlap")
    set(interval --require-interval 0,-100,0,0,1,0,75.00000571429,124.99999428571)
  elseif(part STREQUAL "panel")
    set(interval --require-interval 900,-100,0,0,1,0,50,150)
  elseif(part STREQUAL "perforated")
    set(interval --require-interval 900,-100,0,0,1,0,50,75.00000266667,124.99999733333,150)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_crossed_cylinders_${part} brep_boolean_crossed_cylinders ${part}.r
    FIDELITY exact TIMEOUT_SECONDS 60
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
    --check-trim-loops --require-connected-fans --require-distinct-corners ${interval}
  )
endforeach()

# A seam close to the turn used to exhaust analytic subdivision.
# Probe midway through the 0.000032 mm wall left by the offset bore.
add_brep_boolean_success_case(
  brep_boolean_crossed_cylinders_turn brep_boolean_crossed_cylinders turn.r
  --require-faces 4 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 7999.999984,0,-6500,0,0,1,500,12500
)

# Rotate the upright seam by twice atan(1/100) from a common tangent.
# The strip between the seam and the cut lies in the contact band.
# The bent wall sets both endpoints at y = +/-sqrt(4 - 0.0184^2).
foreach(order elbow reversed)
  add_brep_boolean_success_case(
    brep_boolean_crossed_cylinders_${order} brep_boolean_crossed_cylinders ${order}.r
    --require-faces 6 --require-trim-closure --require-material-match
    --check-trim-loops --require-connected-fans --require-distinct-corners
    --ray-tolerance 0.000005 --require-interval 0.02,-3,-0.004,0,1,0,1.0000846418,4.9999153582
  )
endforeach()

# Two elbows share a cylinder under different names. Keep the
# translated instance and probe both copies of the middle wall.
add_brep_boolean_success_case(
  brep_boolean_crossed_cylinders_duplicate brep_boolean_crossed_cylinders duplicate.r TIMEOUT_SECONDS 60
  --require-faces 12 --require-trim-closure --require-material-match
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --ray-tolerance 0.000005 --require-interval 0,-25,-5,0,0,1,3,7,103,107
)

# Refer to the bore through a combination on one side to prevent
# factoring it out of the union. The continuous bore has one wall.
# Shoot across the rounded end through the center of the bore to
# verify both material intervals after the common surface is merged.
foreach(order common opposite)
  add_brep_boolean_success_case(
    brep_boolean_shared_bore_${order} brep_boolean_crossed_cylinders ${order}.r
    --require-faces 10 --require-trim-closure --require-material-match
    --check-trim-loops --require-connected-fans --require-distinct-corners
    --ray-tolerance 0.000005
    --require-interval 1148.138289998,-632,3671.254196050,0.605293956626,0,-0.796002026425,20.00004049,80,100,159.99993171
  )
endforeach()

# Equal elliptical profiles with a small relative shear used to exhaust
# the intersection budget. Probe the thin wall, common core and outer span.
# Keep the ray tolerance below the shear so the reference must resolve
# the displaced rim instead of using the right cylinder approximation.
set(shear_parts web shared both)
set(shear_faces 7 5 6)
set(shear_rays 29.99935,0.01,-100,0,0,1,5,195 0,0,-100,0,0,1,15,185 -40,0,0,1,0,0,9.998701,70)
foreach(part faces ray IN ZIP_LISTS shear_parts shear_faces shear_rays)
  add_brep_boolean_success_case(
    brep_boolean_crossed_cylinders_${part} brep_boolean_crossed_cylinders ${part}.r
    --require-faces ${faces} --require-trim-closure --require-material-match
    --ray-tolerance 0.0000005 --require-interval ${ray}
  )
endforeach()
unset(shear_parts)
unset(shear_faces)
unset(shear_rays)

# The two arcs of the last cut must be joined along different holes.
add_brep_boolean_success_fixture(
  brep_boolean_hole_cycle --require-faces 11 --require-trim-closure
  --require-material-match --ray-tolerance 0.000005 TIMEOUT_SECONDS 90
)

# The notch turns at two cutter edges. Its three sections form a
# directed cycle from the outer rim through both holes and back.
add_brep_boolean_success_case(
  brep_boolean_notch_cycle brep_boolean_hole_cycle notch.r
  --require-faces 14 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)

# Two cuts run from the opening to the outer loop of a cylinder.
# The axial probe through the remaining wall sees only the lid if
# the cut crosses the seam, and the full height if it stops short.
add_brep_boolean_success_case(
  brep_boolean_cycle_across_seam brep_boolean_hole_cycle across.r
  --require-faces 8 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 9.5,0,-6,0,0,1,10,11
)
add_brep_boolean_success_case(
  brep_boolean_cycle_before_seam brep_boolean_hole_cycle short.r
  --require-faces 9 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 9.5,0,-6,0,0,1,1,11
)

# The tilted cylinder crosses the larger cap at a knot and at
# the periodic seam. A closed section loses one exposed half-disk.
add_brep_boolean_fixture(brep_boolean_crossing_caps)
foreach(order large small)
  add_brep_boolean_success_case(
    brep_boolean_crossing_caps_${order} brep_boolean_crossing_caps ${order}.r
    --require-faces 6 --require-trim-closure --require-material-match
    --ray-tolerance 0.000001
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_crossing_caps_flat brep_boolean_crossing_caps flat.r
  --require-faces 5 --require-trim-closure --require-material-match --ray-tolerance 0.000001
)
add_brep_boolean_success_case(
  brep_boolean_crossing_caps_gap brep_boolean_crossing_caps gap.r
  --require-faces 6 --require-trim-closure --require-material-match --ray-tolerance 0.000001
)
# The tilted bore leaves a half disk at each end. At x = 40 the
# lower one is 40/45 of the 0.000006 mm tilt at the seam.
add_brep_boolean_success_case(
  brep_boolean_crossing_caps_bore brep_boolean_crossing_caps bore.r
  --require-faces 6 --require-trim-closure --require-material-match --ray-tolerance 0.000005
  --require-interval 40,0,-1,0,0,1,1,1.000005333333
)
add_brep_boolean_success_case(
  brep_boolean_crossing_caps_through brep_boolean_crossing_caps through.r
  --require-faces 4 --require-trim-closure --require-material-match --ray-tolerance 0.000005
)

# Reversing the order of two concentric bores that meet inside
# the stock must leave the same annulus between their walls.
add_brep_boolean_fixture(brep_boolean_opposing_bores)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_opposing_bores_${order} brep_boolean_opposing_bores ${order}.r
    --require-faces 6 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# Both bores miss the rim. Depending on the clearance, the spurious
# overlap left either naked edges or an unpaired closed section.
add_brep_boolean_fixture(brep_boolean_bore_clearance)
foreach(clearance narrow wider)
  add_brep_boolean_success_case(
    brep_boolean_bore_clearance_${clearance} brep_boolean_bore_clearance ${clearance}.r
    --require-faces 7 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# A cylinder cuts the outer wall in two arcs. On the inner wall
# the cap and equator are only 0.000113 mm apart.
add_brep_boolean_success_fixture(
  brep_boolean_eccentric_rim --require-faces 7 --require-trim-closure
  --check-trim-loops --require-material-match --ray-tolerance 0.000005
)

# A taper grazes the remaining wall. Most generators intersect
# twice, but the base clips one branch near the seam.
add_brep_boolean_success_case(
  brep_boolean_tapered_rim brep_boolean_eccentric_rim taper.r
  --require-faces 8 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)

# Opposing annular caps leave two narrow crescents at the bore.
add_brep_boolean_success_case(
  brep_boolean_crescent_rims brep_boolean_eccentric_rim joined.r TIMEOUT_SECONDS 120
  --require-faces 11 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)

# The cylinder walls all meet at two points. A cut visiting either
# point twice can wind in opposite directions around the two lobes.
# Keeping the original walks at shared corners leaves four open edges.
add_brep_boolean_fixture(brep_boolean_common_junctions)
foreach(group three four)
  add_brep_boolean_success_case(
    brep_boolean_common_junctions_${group} brep_boolean_common_junctions ${group}.r
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005
    --require-interval 16,12,-20,0,0,1,10,30
    --require-interval -30,-6,-20,0,0,1,12,28
  )
endforeach()

# Equal tube radii give two shared junctions at each end of the
# diameter. Later cuts must also work on the shortened ring faces.
foreach(group join common bored wheel wheelrev)
  if(group STREQUAL common)
    set(probe 0,0,0,0.8,0.6,0,990,1010)
  elseif(group STREQUAL bored)
    set(probe 0,0,0,1,0,0,990,1010)
  else()
    set(probe 0,1000,-20,0,0,1,10,30)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_common_junctions_${group} brep_boolean_common_junctions ${group}.r
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005 --require-interval ${probe}
  )
endforeach()
unset(probe)

# The common diameter cuts both tubes. The two outermost intervals
# left by subtraction are just 0.2 mm long.
add_brep_boolean_fixture(brep_boolean_crossed_rings)
foreach(component joined common wall close)
  set(ring_checks)
  if(component STREQUAL "joined")
    set(ring_checks --require-interval -60,0,0,1,0,0,8,12.2,107.8,112)
  elseif(component STREQUAL "common")
    set(ring_checks --require-interval -60,0,0,1,0,0,8.2,12,108,111.8)
  elseif(component STREQUAL "wall")
    set(ring_checks --require-interval -60,0,0,1,0,0,8,8.2,111.8,112)
  else()
    # A rotation seam splits the arcs between two pairs of junctions
    # separated by about 0.000063 mm. Welding either pair loses a cut.
    set(ring_checks --require-faces 4 --max-trim-gap 0.000001)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_crossed_rings_${component} brep_boolean_crossed_rings ${component}.r
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005 ${ring_checks}
  )
endforeach()
unset(ring_checks)

# A radial cylinder ends inside the torus. Its narrow planar cap
# clips two arcs out of the oval on the supporting plane.
add_brep_boolean_success_fixture(
  brep_boolean_torus_rim --require-faces 7 --require-trim-closure
  --require-material-match --ray-tolerance 0.000005
)

# The cylinder's seam differs from the torus seam. Both orders
# must retain the narrow cylindrical wall between the two sections.
add_brep_boolean_fixture(brep_boolean_shallow_tire)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_shallow_tire_${order} brep_boolean_shallow_tire ${order}.r
    --require-faces 6 --require-trim-closure --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# The exposed end of the tube has two narrow annuli. Check that both
# survive and that the ring closes the wall without filling the bore.
foreach(order lip reversed-lip)
  add_brep_boolean_success_case(
    brep_boolean_shallow_tire_${order} brep_boolean_shallow_tire ${order}.r
    --require-faces 6 --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
    --require-interval 1.1,0,-1,0,0,1,1,3.15
    --require-interval -2,0,2.09,1,0,0,0.78,1.02,2.98,3.22
  )
endforeach()

# The disk extends just beyond the center plane of the torus.
# Treating the thin strip inside the fillet as coincident leaves
# an annular face with no matching edge.
add_brep_boolean_fixture(brep_boolean_shallow_fillet)
add_brep_boolean_success_case(
  brep_boolean_shallow_fillet brep_boolean_shallow_fillet failure.r
  --require-faces 5 --require-trim-closure --require-material-match --ray-tolerance 0.000005
)

# Away from the seam a nearly coincident arc closes the hole at
# the offset extension. Removing it loses a material interval.
add_brep_boolean_success_case(
  brep_boolean_shallow_extension brep_boolean_shallow_fillet joined.r
  --require-faces 11 --require-trim-closure --require-material-match --ray-tolerance 0.000005
  TIMEOUT_SECONDS 90
)

# The rounded rim and bore floor meet tangentially. One trim
# spans the whole circle, while two trimmed arcs cover its mate.
add_brep_boolean_fixture(brep_boolean_tangent_bore)
add_brep_boolean_success_case(
  brep_boolean_tangent_bore brep_boolean_tangent_bore floor.r
  --require-faces 5 --require-trim-closure --require-material-match --ray-tolerance 0.000005
)

# Part of the torus trim follows the circular hole in the end cap.
# Treating that arc as another cut loses an exposed crescent.
add_brep_boolean_success_case(
  brep_boolean_offset_rim brep_boolean_tangent_bore joined.r
  --require-faces 12 --require-trim-closure --require-material-match --ray-tolerance 0.000005
)

# The second subtraction in r1078 crosses an open cylindrical profile.
# A partial cut can leave a valid solid missing a substantial interval.
add_brep_boolean_success_fixture(
  brep_boolean_m35_open_profile --require-faces 9 --require-material-match
)
# The second cut in r6 runs partly along a coplanar face of the first.
# Use the repaired s17 for the source rays as well as for conversion.
add_brep_boolean_success_fixture(
  brep_boolean_m35_partial_cap --require-faces 12 --require-material-match
  --ray-tolerance 0.000005
)
add_brep_boolean_success_fixture(brep_boolean_havoc_inner_loop_open_ssi)

# Both rails of the taper cross the side planes of the block.  Sampling
# these sections left short arcs that never reached the block edges.
add_brep_boolean_success_fixture(
  brep_boolean_havoc_taper_cut --require-faces 7 --require-material-match
  --ray-tolerance 0.000005
)

# The plane offset between the two rails is constant and much smaller
# than the intersection tolerance.  A perturbed retry also passed the
# ray check for this cut, so require the original five-face section.
add_brep_boolean_success_fixture(
  brep_boolean_havoc_parallel_cut --require-faces 5 --require-material-match
  --ray-tolerance 0.000005
)

# Reduced from r.bld108. Both rails cross the plane within the
# overlap tolerance. Losing the thin planar fragment can still
# leave a closed shell, so check its face count and trim endpoints.
add_brep_boolean_success_fixture(
  brep_boolean_shallow_taper --require-faces 12 --require-trim-closure
  --require-material-match --ray-tolerance 0.000005
)

# Two shallow sections join the inner trim to the outer rim in r.bld301.
# A perturbed retry can give the same ray counts and still move the walls.
add_brep_boolean_success_fixture(
  brep_boolean_shallow_cycle TIMEOUT_SECONDS 90
  --require-faces 9 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)

# Reduced from lt_r.irsup1. The rounded ends share a rim with a
# narrow return. Adding the walls exposes another split on the same
# source trim. Pairing the wrong ends leaves a 0.054 mm trim gap.
add_brep_boolean_fixture(brep_boolean_duct)
add_brep_boolean_success_case(
  brep_boolean_duct_return brep_boolean_duct return.r
  --require-faces 10 --max-trim-gap 0.000005 --require-material-match --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_duct_division brep_boolean_duct division.r TIMEOUT_SECONDS 90
  --require-faces 26 --max-trim-gap 0.000005 --require-material-match --ray-tolerance 0.000005
  --require-interval 10480.0001,1200,2353.74206543,0,1,0,60,340
)
# The cylinder trim at the inside of this bend stays at one height.
# Oscillation along the trim creates false crossings at the next union.
add_brep_boolean_success_case(
  brep_boolean_duct_bend brep_boolean_duct bend.r TIMEOUT_SECONDS 90
  --require-faces 7 --require-trim-closure --require-material-match --ray-tolerance 0.000005
)
# The inlet cuts a narrow strip from the inside of the bend. A
# distance-based partition used to merge vertices 0.077 mm apart.
add_brep_boolean_success_case(
  brep_boolean_duct_inlet brep_boolean_duct inlet.r TIMEOUT_SECONDS 90
  --require-faces 36 --max-trim-gap 0.0002 --require-material-match --ray-tolerance 0.000005
)
# Each side of the round inlet leaves a short section on the bend.
# Sewing the long edges across the intervening strip loses both ends.
# Check the two separated walls on either side and the joined interval
# between them. The broad sample also grazes the inner torus away from
# this joint, where the B-Rep tracer misses two crossings.
add_brep_boolean_success_case(
  brep_boolean_duct_rim brep_boolean_duct rim.r TIMEOUT_SECONDS 90
  --require-faces 24 --max-trim-gap 0.00002 --check-trim-loops --require-distinct-corners
  --require-connected-fans --ray-tolerance 0.000005
  --require-interval 8875.67,1539,2119.072315,-1,1,0,1.412714028,1.413791197,1.414213562,2.446632873
  --require-interval 8874.67,1539,2118.072915,0,1,1,1.413757515,2.405876939
  --require-interval 8874.67,1539,2118.073715,0,1,1,1.412626144,1.413627100,1.414213562,2.404772911
)

# The rounded shell meets two walls along a previously divided
# intersection. Refitting the rim introduced hundreds of crossings
# and stitching across the two short returns lost a wall.
# Straddle the end of the outlet cut at x = 9438, then check the
# solid return and the opening made by the radius-39 cutter.
add_brep_boolean_success_case(
  brep_boolean_duct_shell brep_boolean_duct shell.r TIMEOUT_SECONDS 120
  --max-trim-gap 0.0001 --require-trim-closure --check-trim-loops --require-distinct-corners
  --require-connected-fans --require-material-match --ray-tolerance 0.000005
  --require-interval 9437.9,1000,1595,0,1,0,260,261,579,580
  --require-interval 9438.1,1000,1595,0,1,0,579,580
  --require-interval 9439.5,1000,1553,0,1,0,260,580
  --require-interval 9439.5,1000,1555,0,1,0,260,261,544.476930613,580
)

# Reduced from r.trot58. Two separate crossings of the same curved
# edge must join a short section to the adjacent traces at both ends.
add_brep_boolean_fixture(brep_boolean_curved_crossing)
add_brep_boolean_success_case(
  brep_boolean_curved_crossing brep_boolean_curved_crossing rotor.r TIMEOUT_SECONDS 120
  --require-faces 13 --max-trim-gap 0.00007 --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)

# One cylinder ends at the sphere center. The other stops just
# beyond it. Both handednesses must keep the partial cap at the pole.
add_brep_boolean_fixture(brep_boolean_round_elbow)
foreach(side left right)
  # The five-face result can omit the partial cap. Enter through
  # the exposed sliver along the long leg in each handedness.
  if(side STREQUAL "left")
    set(cap_ray 10270.805137,1808.517338,692.070795,0,0.4,-0.92)
  else()
    set(cap_ray 10270.805137,-1808.517338,692.070795,0,-0.4,-0.92)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_round_elbow_${side} brep_boolean_round_elbow ${side}.r TIMEOUT_SECONDS 90
    --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners
    --require-material-match --ray-tolerance 0.000005
    --require-interval ${cap_ray},10.031948793,193.595420864
  )
endforeach()
unset(cap_ray)

# The straight section on a clipped cylinder lies 0.000049 mm above
# the bottom of the plate. Moving either end onto the rim loses the
# strip. At the opposite wall the section ends on the cap outline
# itself. Both the crossing and the endpoint must split the outline.
add_brep_boolean_fixture(brep_boolean_plate_strip)
# Boring the second wall leaves another strip at the top of the
# plate. One end of that strip is part of a longer, unsplit edge.
foreach(order forward reverse flush flush_rev hollow hollow_rev)
  if(order MATCHES "^hollow")
    set(plate_strip_faces 11)
  else()
    set(plate_strip_faces 10)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_plate_strip_${order} brep_boolean_plate_strip ${order}.r
    --require-faces ${plate_strip_faces} --max-trim-gap 0.000005 --check-trim-loops
    --require-connected-fans --require-distinct-corners --require-trim-closure
    --require-material-match --ray-tolerance 0.000005
    --require-interval 11845,-2000,-0.000038,0,1,0,1414.8755825643,2585.1241736524
    --require-interval 12200,-2000,-0.000038,0,1,0,1414.9516126062,2585.0481689875
    --require-interval 12339.95,-2000,-0.000038,0,1,0,1414.9815855763,2585.0182060218
  )
endforeach()
unset(plate_strip_faces)

# Reduced from r.ant13. A curved cut away from the joint keeps the
# panel union on the general surface path. Its middle interval is
# only 0.00005 mm thick. On the tapered ends a stitch can instead
# close the loop by visiting the same corner twice. Cutting the
# lower end away from the joint must preserve the thin cap in
# either union order.
add_brep_boolean_fixture(brep_boolean_hollow_joint)
foreach(part panel panel_rev ends ends_rev clipped_ends clipped_ends_rev)
  if(part MATCHES "^panel")
    set(joint_rays --require-interval 15550,-325,1300,0,0,1,78.409476207,80.356326751,111.258267894,111.258317473,122.245286022,123.466051986)
  else()
    set(joint_rays
      --require-interval 15660,-328,1300,0,0,1,89.916096909,91.867967206,120.144561082,121.365335765
      --require-interval 15634.8,-338,1300,0,0,1,102.155513603,102.155610150
    )
  endif()
  add_brep_boolean_success_case(
    brep_boolean_hollow_joint_${part} brep_boolean_hollow_joint ${part}.r TIMEOUT_SECONDS 120
    --max-trim-gap 0.00001 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005 ${joint_rays}
  )
endforeach()
unset(joint_rays)

# The mast touches the two ends of the panel. Check both sides of
# the footprint and the thin back wall on the same three rays.
foreach(part mast mast_rev)
  add_brep_boolean_success_case(
    brep_boolean_hollow_joint_${part} brep_boolean_hollow_joint ${part}.r
    --rays 65536 --max-trim-gap 0.00001 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005
    --require-interval 15564.91796875,-332.3078613281,1300,0,0,1,106.141288092,106.141301001,117.128266262,127.066111247
    --require-interval 15494.92796875,-332.3078613281,1300,0,0,1,106.141288092,106.141301001,117.128266262,118.496219844
    --require-interval 15634.90796875,-332.3078613281,1300,0,0,1,106.141288092,106.141301001,117.128266262,118.496219844
  )
endforeach()

# Joining the clipped panel to its end before adding the other end
# can leave a folded face with three edges returning along a fourth.
# Rays alone miss this face. Probe the nearby thin material as well.
add_brep_boolean_success_case(
  brep_boolean_hollow_joint_partition brep_boolean_hollow_joint partition.r TIMEOUT_SECONDS 120
  --rays 65536 --max-trim-gap 0.0001 --check-trim-loops --require-trim-closure
  --require-connected-fans --require-distinct-corners --require-material-match
  --ray-tolerance 0.000005
  --require-interval 15634.91,-318,1300,0,0,1,66.719985489,68.666840981,116.159721573,116.159770918,120.772738955,120.772880547
  --require-interval 15634.925,-318,1300,0,0,1,66.720039889,68.749855663,119.572418877,120.772880619
)

# A shell and an insert share the rim where an ellipsoid meets a
# cylinder. Clipping a new polyline across the fitted edges fragmented
# the rim and left four unpaired sides in either operand order.
add_brep_boolean_fixture(brep_boolean_common_rim)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_common_rim_${order} brep_boolean_common_rim ${order}.r TIMEOUT_SECONDS 120
    --require-faces 9 --max-trim-gap 0.000005 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005
    --require-interval 11000,1439.5,1910,1,0,0,680,1134.2929652552
    --require-interval 11000,1438.5,1910,1,0,0,1134.1432709285,1136.8676894970
    --require-interval 11000,1435.1,2000,1,0,0,680,1121.6124250191
  )
endforeach()

# The trims of the cylindrical wall and the ellipsoid meet at a cap.
# An interior node on just one traversal of an overlap left the
# selected boundary with an extra incoming edge at the junction.
# Bound the lifted trims by the surface intersection tolerance.
# The two rays straddle the cap and check both one-millimeter walls.
add_brep_boolean_fixture(brep_boolean_overlap_cuts)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_overlap_cuts_${order} brep_boolean_overlap_cuts ${order}.r TIMEOUT_SECONDS 120
    --rays 65536 --require-faces 28 --max-trim-gap 0.0001 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005
    --require-interval 11679,-999.996,1300,0,0,1,90.0000000154,91.0000000154,1128.9999999846,1129.9999999846
    --require-interval 11681,-999.996,1300,0,0,1,90.0003598771,91.0003600317,1128.9996399683,1129.9996401229
  )
endforeach()

# Two cuts leave a strip about 0.000185 mm wide across the joint
# between a taper and its rounded end. Both faces retain the same
# corner but their independently split trim controls round differently.
# Check the strip across its width and along the rounded end.
add_brep_boolean_fixture(brep_boolean_retained_corner)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_retained_corner_${order} brep_boolean_retained_corner ${order}.r TIMEOUT_SECONDS 120
    --rays 65536 --require-faces 15 --max-trim-gap 0.000005 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005
    --require-interval 15618.855248,600,800,0,1,0,33.602100279,33.602284791,34.629278868,120.749253525
    --require-interval 15618.85535,633.6022,700,0,0,1,79.556387658,167.984627967
  )
endforeach()

# The cutter crosses an elliptical rim just beside two knots. A
# split at the knot can report the requested parameter while missing
# the endpoint, leaving an arc in place of the straight cut. Check
# the complementary material intervals near both ends of the taper.
add_brep_boolean_fixture(brep_boolean_rim_knot)
foreach(part cut common reverse)
  if(part STREQUAL "cut")
    set(rim_knot_limits
      --require-faces 4
      --require-interval 1284.7855,-632,3300,0,0,1,274.158798484,525.414499842
      --require-interval 1628.7247,-632,3300,0,0,1,284.440703406,284.440866096
    )
  else()
    set(rim_knot_limits
      --require-faces 3
      --require-interval 1284.7855,-632,3300,0,0,1,274.158727424,274.158798484
      --require-interval 1628.7247,-632,3300,0,0,1,284.440610816,284.440703406
    )
  endif()
  add_brep_boolean_success_case(
    brep_boolean_rim_knot_${part} brep_boolean_rim_knot ${part}.r
    --rays 65536 --max-trim-gap 0.000005 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005 ${rim_knot_limits}
  )
endforeach()
unset(rim_knot_limits)

# The wedge enters the round cap by about 0.00002 mm. A gap at
# the joint can leave two individually closed shells. Check a ray
# through the tip as well as one farther inside the wedge.
add_brep_boolean_fixture(brep_boolean_tangent_joint)
foreach(part forward reverse plate drilled)
  if(part STREQUAL "plate" OR part STREQUAL "drilled")
    set(joint_exit 160.00007243)
    set(tip_exit 160.00007208)
  else()
    set(joint_exit 160.00000089)
    set(tip_exit 160.00000262)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_tangent_joint_${part} brep_boolean_tangent_joint ${part}.r
    --rays 65536 --max-trim-gap 0.000005 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005
    --require-interval 1297.0156735883,-632,3690.2422817673,-0.79600198047537,0,-0.60529401705228,37.99961042,${joint_exit}
    --require-interval 1287.9423148951,-632,3702.1743504071,-0.79600198047537,0,-0.60529401705228,79.97160129,${tip_exit}
  )
endforeach()
unset(joint_exit)
unset(tip_exit)

# The spoke seam ends on the hub rim. Both halves of the section
# must survive the opposite tangency. Probe each side of the spoke.
add_brep_boolean_fixture(brep_boolean_seam_return)
foreach(part forward reverse cut overlap)
  if(part STREQUAL "cut")
    set(spoke_range 0.50333704529,3.4)
  elseif(part STREQUAL "overlap")
    set(spoke_range 3.4,3.49666295471)
  else()
    set(spoke_range 0.50333704529,5.21000008)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_seam_return_spoke_${part} brep_boolean_seam_return ${part}.r
    --rays 65536 --max-trim-gap 0.00000005 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005
    --require-interval 0,1.66,-1.12,0,-0.8,0.6,${spoke_range}
    --require-interval 0,1.54,-1.28,0,-0.8,0.6,${spoke_range}
  )
endforeach()
unset(spoke_range)

# The knight repeats three tools after cutting the toroidal neck.
# A different placement of the same drill must still cut both holes.
add_brep_boolean_fixture(brep_boolean_repeated_tools)
add_brep_boolean_success_case(
  brep_boolean_repeated_tools_neck brep_boolean_repeated_tools duplicate.r
  TIMEOUT_SECONDS 120 --require-faces 9 --check-trim-loops --require-trim-closure
  --require-connected-fans --require-distinct-corners --require-material-match
  --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_repeated_tools_shift brep_boolean_repeated_tools shifted.r
  --require-faces 8 --check-trim-loops --require-trim-closure
  --require-connected-fans --require-distinct-corners --require-material-match
  --ray-tolerance 0.000005 --require-interval -6,0.6,0,1,0,0,1,3.2,4.8,7.2,8.8,11
)

# Only the complete array can share both masks. The upper plate
# lacks one post in the second case and has it shifted in the third.
foreach(layout complete missing moved)
  set(upper_posts 3.5,4.5,5.5,6.5)
  if(layout STREQUAL "complete")
    string(APPEND upper_posts ",7.5,8.5")
  elseif(layout STREQUAL "moved")
    string(APPEND upper_posts ",8.5,9.5")
  endif()
  add_brep_boolean_success_case(
    brep_boolean_shared_masks_${layout} brep_boolean_repeated_tools ${layout}.r
    --require-material-match --require-trim-closure --check-trim-loops
    --require-connected-fans --require-distinct-corners --ray-tolerance 0.000005
    --require-interval -6,0,6,1,0,0,${upper_posts}
    --require-interval -6,0,0,1,0,0,3.5,4.5,5.5,6.5,7.5,8.5
  )
endforeach()
unset(upper_posts)

# The inclined lip touches the plate without dividing it. Tilting
# one wall through the plate keeps the crease but closes the gap.
add_brep_boolean_fixture(brep_boolean_crease)
foreach(order forward reverse)
  foreach(part lip across)
    if(part STREQUAL "lip")
      set(crease_intervals 2,5,5.25,7.75)
      set(crease_faces 17)
    else()
      set(crease_intervals 2,7.75)
      set(crease_faces 14)
    endif()
    add_brep_boolean_success_case(
      brep_boolean_crease_${part}_${order} brep_boolean_crease ${part}_${order}.r
      --require-faces ${crease_faces} --max-trim-gap 0.000001 --check-trim-loops
      --require-trim-closure --require-connected-fans --require-distinct-corners
      --require-material-match --ray-tolerance 0.000005
      --require-interval 0.5,4,-5,0,0,1,${crease_intervals}
    )
  endforeach()
endforeach()
unset(crease_intervals)
unset(crease_faces)

# The cap seams lie close to the ends of a chord. One cap loses
# both point events to overlaps, another loses just one.
add_brep_boolean_fixture(brep_boolean_chord_caps)
add_brep_boolean_success_case(
  brep_boolean_chord_caps brep_boolean_chord_caps rails.r
  --rays 65536 --max-trim-gap 0.00002 --check-trim-loops --require-trim-closure
  --require-connected-fans --require-distinct-corners --require-material-match
  --ray-tolerance 0.000005
)

# Two thin panels meet at a corner. Separating the lobes closes
# the loop but can leave a displaced trim. The next curved wall
# needs the short return as well as the two distinct lobes.
add_brep_boolean_fixture(brep_boolean_panel_joint)
foreach(part panels reverse)
  add_brep_boolean_success_case(
    brep_boolean_panel_joint_${part} brep_boolean_panel_joint ${part}.r
    --max-trim-gap 0.000005 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005
    --require-interval 10319.9996,-1100,350.0003,0,1,0,194.23913577913,195.23913577913
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_panel_joint_curved brep_boolean_panel_joint joint.r TIMEOUT_SECONDS 120
  --rays 65536 --check-trim-loops --require-trim-closure --require-connected-fans
  --require-distinct-corners --require-material-match --ray-tolerance 0.000005
)

# Reduced from r.bel_arm. A chain returns to the same trim and
# one straight end stops 0.000306 mm short. Joining the extension
# requires retaining the narrow side face through a second cut.
add_brep_boolean_fixture(brep_boolean_straight_return)
add_brep_boolean_success_case(
  brep_boolean_straight_return_cut brep_boolean_straight_return cut.r
  --require-faces 7 --max-trim-gap 0.00002 --require-material-match --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_straight_return_joined brep_boolean_straight_return joined.r
  --require-faces 9 --max-trim-gap 0.00006 --require-material-match --ray-tolerance 0.000005
)

# Reduced from r.fuse8. Two corners of the outer loop are less than
# 0.00009 mm apart. Projecting one onto the opposite side of the wedge
# after refinement leaves an outgoing edge with no return path.
add_brep_boolean_success_fixture(
  brep_boolean_wedge_corners --require-faces 11 --max-trim-gap 0.000005
  --require-material-match --ray-tolerance 0.000005
)

# The adjoining panel tapers to a shared edge. Both caps were split,
# but joining the apparent fold on one of them left a 0.073 mm gap
# in an otherwise closed solid. Check both orders of the union.
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_wedge_corners_${order} brep_boolean_wedge_corners ${order}.r
    --require-faces 18 --max-trim-gap 0.000005 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# The axial ranges of these two shells overlap by 0.00046 mm. A
# spurious intersection along the outer walls forced an approximate
# union, which lost material even when the total hit counts agreed.
add_brep_boolean_fixture(brep_boolean_conic_strips)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_conic_strips_${order} brep_boolean_conic_strips ${order}.r
    --require-faces 18 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# These valid operands leave an isolated folded face beside a separate
# opening. Remove the component that cannot bound material before the cap
# trial validates the whole shell. Both orders failed before that cleanup.
add_brep_boolean_fixture(brep_boolean_folded_cap)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_folded_cap_${order} brep_boolean_folded_cap ${order}.r
    --require-trim-closure --max-trim-gap 0.0001 --require-material-match
    --ray-tolerance 0.000005 --require-connected-fans
  )
endforeach()

# The shared curved rim extends beyond the receiving wall's cropped
# support. Transfer its verified common interval before the fitted
# section breaks into unattached pieces in the planar donor chart.
add_brep_boolean_fixture(brep_boolean_partial_wall)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_partial_wall_${order} brep_boolean_partial_wall ${order}.r
    TIMEOUT_SECONDS 60 --rays 65536 --require-trim-closure --max-trim-gap 0.000001
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
    --require-interval 11860,700,2586.5,0,-1,0,60.3125763313015,140.357256814797,1259.64274318520,1339.68742366870
    --require-interval 11839.93,700,2589.4,0,-1,0,60.000003828125,140.000004375,1259.999995625,1339.99999617188
    --require-interval 11860,638.5,2700,0,0,-1,112.872860522748,113.883208169919
  )
endforeach()

# The curved roof is 0.000045 to 0.00009 mm above the body's plane.
# A sample inside the contact band must retain its resolved side.
# Check the roof directly since a closed result can silently flatten it.
add_brep_boolean_fixture(brep_boolean_curved_roof)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_curved_roof_${order} brep_boolean_curved_roof ${order}.r
    --rays 65536 --require-trim-closure --max-trim-gap 0.0001
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
    --require-interval 0,0,10,0,0,-1,9.99991,12
    --require-interval 0,0.299,10,0,0,-1,9.9999547005,12
  )
endforeach()

# A certified cap crossing leaves a curved exterior tail entirely inside
# the contact band. Re-admitting that tail moved one end independently
# and produced a closed result with a trim gap above the SSI tolerance.
add_brep_boolean_fixture(brep_boolean_crossing_tail)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_crossing_tail_${order} brep_boolean_crossing_tail ${order}.r
    --rays 65536 --require-trim-closure --max-trim-gap 0.0001
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
    --require-interval 8921.192,-110.26,2300,0,0,-1,119.99976105141162,119.99984700652762
  )
endforeach()

# Close curved cuts leave sampled trim boundaries unbalanced. Cell
# winding must recover closed loops without losing their short connections.
add_brep_boolean_fixture(brep_boolean_cell_winding)
foreach(order failure reverse)
  add_brep_boolean_success_case(
    brep_boolean_cell_winding_${order} brep_boolean_cell_winding ${order}.r
    --rays 65536 --require-trim-closure --max-trim-gap 0.0001
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
  )
endforeach()

# Several planar patches meet a holed face. Assign shared material in a
# common chart while retaining the bounded supports of the narrow faces.
add_brep_boolean_fixture(brep_boolean_coplanar_ownership)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_coplanar_ownership_${order} brep_boolean_coplanar_ownership ${order}.r
    --rays 65536 --require-trim-closure --max-trim-gap 0.0001
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
  )
endforeach()

# A planar parameter fit can cross a nearby rim while its native model
# curve remains correct. Check the complete result and probe the cavity
# against the original CSG, independently of the fitted B-Rep operands.
add_brep_boolean_fixture(brep_boolean_trim_carrier)
foreach(order failure reverse)
  add_brep_boolean_success_case(
    brep_boolean_trim_carrier_${order} brep_boolean_trim_carrier ${order}.r
    TIMEOUT_SECONDS 60 --require-faces 116 --rays 65536
    --require-trim-closure --require-material-match --check-trim-loops
    --require-distinct-corners --require-connected-fans --ray-tolerance 0.000005
  )
endforeach()
brlcad_addexec(test_brep_boolean_trim_carrier brep_boolean_trim_carrier.cpp "libwdb;librt;libbrep;libbu" TEST)
add_dependencies(test_brep_boolean_trim_carrier brep_boolean_trim_carrier_fixture)
brlcad_add_test(
  NAME brep_boolean_trim_carrier_material
  COMMAND test_brep_boolean_trim_carrier ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_trim_carrier.g
)
set_tests_properties(brep_boolean_trim_carrier_material PROPERTIES TIMEOUT 60 ENVIRONMENT "LIBRT_CACHE=0")

# A retained model ruling and its curved-wall trace can disagree within
# the input fit. Keep the carrier and bound the complete trace adjustment.
# The input already has a 0.000139 mm fit; a new gap must not replace it.
add_brep_boolean_fixture(brep_boolean_ruled_trim_carrier)
foreach(order failure reverse)
  add_brep_boolean_success_case(
    brep_boolean_ruled_trim_carrier_${order} brep_boolean_ruled_trim_carrier ${order}.r
    TIMEOUT_SECONDS 120 --rays 65536 --require-trim-closure --max-trim-gap 0.00015
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
  )
endforeach()

# A transverse planar strip lies inside the coarse contact band. Its
# normal and finer solid-containment tests must resolve the same side.
add_brep_boolean_fixture(brep_boolean_transverse_contact)
foreach(order failure reverse)
  add_brep_boolean_success_case(
    brep_boolean_transverse_contact_${order} brep_boolean_transverse_contact ${order}.r
    TIMEOUT_SECONDS 60 --rays 65536 --require-trim-closure --max-trim-gap 0.0001
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
  )
endforeach()

# Collapsing a connector can leave adjacent polyline samples inside the
# UV coincidence floor. Preserve their native parameters during assembly.
# The input already has a 0.000139 mm fit.
add_brep_boolean_fixture(brep_boolean_polyline_endpoint)
add_brep_boolean_success_case(
  brep_boolean_polyline_endpoint_failure brep_boolean_polyline_endpoint failure.r
  TIMEOUT_SECONDS 60 --rays 65536 --require-trim-closure --max-trim-gap 0.00015
  --require-material-match --check-trim-loops --require-distinct-corners
  --require-connected-fans --ray-tolerance 0.000005
)

# A compressed planar chart hides a short self-overlap while a fitted
# model edge selects the wrong partial source interval. The inherited
# 0.000197 mm fit must remain bounded through the complete union.
add_brep_boolean_fixture(brep_boolean_metric_winding)
foreach(order failure reverse)
  add_brep_boolean_success_case(
    brep_boolean_metric_winding_${order} brep_boolean_metric_winding ${order}.r
    TIMEOUT_SECONDS 120 --require-faces 294 --rays 65536
    --require-trim-closure --max-trim-gap 0.0002 --require-material-match
    --check-trim-loops --require-distinct-corners --require-connected-fans
    --ray-tolerance 0.000005
  )
endforeach()

# Independent rim projections can disagree even when the incoming SSI
# triplet is coherent. Preserve its common endpoint, then cancel the
# isolated planar return identified by the shared model edge.
# The left input already contains a folded planar return. Removing
# that sheet leaves 41 faces with both ruled sectors still separate.
# A false seam between the sectors can pass the interval checks.
# MSVC builds with and without AVX2 disagreed on initial corner
# separation. Verify both sectors after the stitch retry on Linux.
add_brep_boolean_fixture(brep_boolean_paired_endpoints)
add_brep_boolean_success_case(
  brep_boolean_paired_endpoints_failure brep_boolean_paired_endpoints failure.r
  TIMEOUT_SECONDS 90 --require-faces 41 --rays 65536
  --require-trim-closure --max-trim-gap 0.0001 --require-material-match
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --ray-tolerance 0.000005
  --require-interval 15495,280,1416,0,1,0,32.042183715,33.330254108,38.228106003,38.228176486
)

# A third trace cuts one use of a retained trim. Its coincident peer
# must inherit that cut before winding cells form their atomic arcs.
# Keep the input fits while checking the result's topology and material.
add_brep_boolean_fixture(brep_boolean_shared_trim_cuts)
foreach(order failure reverse)
  add_brep_boolean_success_case(
    brep_boolean_shared_trim_cuts_${order} brep_boolean_shared_trim_cuts ${order}.r
    TIMEOUT_SECONDS 60 --require-faces 215 --rays 65536
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
  )
endforeach()

# Both model sections meet on the block edge. Their clipped spline
# traces must lift to that same vertex on the spheroid.
add_brep_boolean_fixture(brep_boolean_section_corner)
foreach(part cut inside)
  add_brep_boolean_success_case(
    brep_boolean_section_corner_${part} brep_boolean_section_corner ${part}.r
    --max-trim-gap 0.000000001 --require-trim-closure --check-trim-loops
  )
endforeach()

# These toleranced closed operands require contacts on the retained
# native curves, including rational line overlaps and conic crossings.
# In reverse order a refined shared boundary loses its continuation.
# Changing its owner must preserve the original trim fits.
add_brep_boolean_fixture(brep_boolean_native_contacts)
foreach(order failure reverse)
  add_brep_boolean_success_case(
    brep_boolean_native_contacts_${order} brep_boolean_native_contacts ${order}.r
    TIMEOUT_SECONDS 120 --rays 65536 --require-material-match
    --check-trim-loops --require-distinct-corners --require-connected-fans
    --ray-tolerance 0.000005
  )
endforeach()

# A coplanar difference supplies a missing endpoint of a transverse
# cut. Repartition its remainder before classifying the narrow face.
add_brep_boolean_fixture(brep_boolean_coplanar_recut)
foreach(order failure reverse)
  add_brep_boolean_success_case(
    brep_boolean_coplanar_recut_${order} brep_boolean_coplanar_recut ${order}.r
    TIMEOUT_SECONDS 120 --rays 65536 --require-trim-closure
    --require-material-match --check-trim-loops --require-distinct-corners
    --require-connected-fans --ray-tolerance 0.000005
  )
endforeach()

# At the end of the box the two rims meet the same side at different
# vertices. The shortest interval between junctions is 0.000271 mm.
add_brep_boolean_fixture(brep_boolean_split_sides)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_split_sides_${order} brep_boolean_split_sides ${order}.r
    --require-faces 19 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
    --require-interval 10758.468,-173.30,3096.162,0,1,0,0.000095600,0.000366393
  )
endforeach()

# The two wall trims meet 0.01987 mm along a straight side from the
# split on the cap. The closed result must also have matching trims.
add_brep_boolean_success_case(
  brep_boolean_split_sides_junction brep_boolean_split_sides junction.r
  --require-trim-closure --require-material-match --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 15347.83888514339,2976.688390014603,2966.8166230688025,0.6180107362160828,0.5774808008806438,0.5334591404558603,1,1.00031715472727
  --ray-tolerance 0.000005
)

# Closing the split loop changes one trim endpoint by roundoff on
# the far side of the hole. Keep the 0.000012 mm wall at the ledge.
add_brep_boolean_success_case(
  brep_boolean_split_sides_cut brep_boolean_split_sides cut.r
  --require-faces 19 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
  --require-interval 11598.73645,119.999994,3068,0,0,-1,1.180731585,1.180743592
)

# A second cut on the far side must retain the short cylinder seam.
# Its two parameter spans differ by about 4.5 percent.
add_brep_boolean_fixture(brep_boolean_sleeve)
add_brep_boolean_success_case(
  brep_boolean_sleeve_seam brep_boolean_sleeve seam.r
  --require-faces 7 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
  --require-interval 12790,-520,2920,0,0,1,10.161474199,10.161487052
)

# The pocket and sleeve use the same block on opposite sides of a
# subtraction. A stitch across their gap loses this part of the wall.
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_sleeve_${order} brep_boolean_sleeve ${order}.r
    --require-faces 17 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
    --require-interval 12799.023,-555,2935,0,1,0,1.274044060,65.443135396
  )
endforeach()

# One instance of the tool is clear of the joint. The untransformed
# instance overlaps the sleeve and requires a full intersection.
add_brep_boolean_success_case(
  brep_boolean_sleeve_attached brep_boolean_sleeve attached.r
  --require-faces 23 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
  --require-interval 12799.023,-555,2935,0,1,0,1.274044060,65.443135396
)
add_brep_boolean_success_case(
  brep_boolean_sleeve_overlap brep_boolean_sleeve overlap.r
  --require-faces 24 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
  --require-interval 12830,-525,3000,1,0,0,5,70
)

add_brep_boolean_fixture(brep_boolean_tangent_rims)

# The clipping ARB has only an edge at its maximum extent. Matching
# its inherited rim by model proximity adds a tiny triangular cap.
foreach(order tip tip_first)
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_${order} brep_boolean_tangent_rims ${order}.r
    --require-faces 7 --max-trim-gap 0.000001 --check-trim-loops
    --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_tangent_rims_wall brep_boolean_tangent_rims wall.r
  --require-faces 12 --max-trim-gap 0.000001 --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-material-match --ray-tolerance 0.000005
)

# Two clipped elliptical walls clear each other by less than the
# intersection tolerance near their common tangent plane. Shifting
# the upper wall by 0.001 mm leaves an additional exposed face.
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_${order} brep_boolean_tangent_rims ${order}.r
    --require-faces 8 --max-trim-gap 0.000005 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_tangent_rims_offset brep_boolean_tangent_rims offset.r
  --require-faces 9 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)

# The two profiles share a ruling. The adjacent plane cuts the
# narrower profile between its end knots, only 0.00015 mm apart.
# Closing a single straight cut against itself loses the triangular
# face at the shared tip. Check the end faces and fit in both orders.
foreach(order shared swapped)
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_${order} brep_boolean_tangent_rims ${order}.r
    --require-faces 23 --max-trim-gap 0.000005 --check-trim-loops
    --rays 65536 --require-distinct-corners --require-connected-fans --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# Clipping the hollow extrusion close to its elliptical rim can
# leave the cut without a matching edge on the planar operand.
foreach(order clip clip_first)
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_${order} brep_boolean_tangent_rims ${order}.r
    --require-faces 9 --max-trim-gap 0.0001 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# Both orders retain the short transverse face between the long walls.
# Probe the end caps and the long hollow interval from each direction.
foreach(order joined reversed)
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_${order} brep_boolean_tangent_rims ${order}.r
    --require-faces 16 --max-trim-gap 0.00025 --require-material-match
    --rays 65536 --check-trim-loops --require-distinct-corners --require-connected-fans
    --ray-tolerance 0.000005
    --require-interval 641.74311381587859,-1000,3449.9239501348043,0,1,0,1210,1211,2999,2999.9998939064872
    --require-interval 641.74311381587859,3000,3449.9239501348043,0,-1,0,1000.0001060935131,1001,2789,2790
  )
endforeach()

# Retain the partitions along the shared cut. Check for the original
# retraced segment directly. Collapsing the side next to the long seam
# as a spike in the fourth union leaves a three-edge opening.
set(rim_section_3 700,1000,3300,0,0,1,53.508557109,54.531108543,200.530102714,201.585313134)
set(rim_section_4 400,1000,3300,0,0,1,77.674574873,78.752723279,225.525926617,226.616785971)
foreach(stage triple four)
  if(stage STREQUAL "triple")
    set(rim_faces 29)
    set(rim_section ${rim_section_3})
  else()
    set(rim_faces 36)
    set(rim_section ${rim_section_4})
  endif()
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_${stage} brep_boolean_tangent_rims ${stage}.r
    --require-faces ${rim_faces} --max-trim-gap 0.0003 --require-material-match
    --rays 65536 --check-trim-loops --require-distinct-corners --require-connected-fans
    --ray-tolerance 0.000005 --require-interval ${rim_section}
  )
endforeach()

# The end of the insert overlaps a chain of three sides. A second
# junction needs a short edge between two distinct corners. The ray
# beside that edge passes even with the corners merged, so also check
# that the model and trim endpoints agree. The third and fourth
# walls have no inserts and must both survive regrouping.
add_brep_boolean_success_case(
  brep_boolean_tangent_rims_insert brep_boolean_tangent_rims insert.r
  TIMEOUT_SECONDS 180
  --require-faces 42 --max-trim-gap 0.0003 --require-material-match
  --rays 65536 --check-trim-loops --require-distinct-corners --require-connected-fans
  --ray-tolerance 0.000005
  --require-interval ${rim_section_3}
  --require-interval ${rim_section_4}
  --require-interval 800.175680475,1998.772065868,3436.531009749,-0.086824111,0.087155858,-0.992403865,0.019860006,1.122995132
)

# The two inserts clip a line to the same endpoint. A second branch
# on the way to the rim prevents a direct continuation across the wall.
add_brep_boolean_success_case(
  brep_boolean_tangent_rims_insert_wall brep_boolean_tangent_rims insert_wall.r
  TIMEOUT_SECONDS 120
  --require-faces 18 --max-trim-gap 0.00025 --require-material-match
  --rays 65536 --check-trim-loops --require-distinct-corners --require-connected-fans
  --ray-tolerance 0.000005
  --require-interval 633.1255034,1827.742,3346.42448977,0,0,1,4.8930322785473,5.5794265184852
  --require-interval 633.1255034,1827.742,3356.42448977,0,0,-1,4.4205734815155,5.106967721453
)

# The two inserts meet at a thin strip. Sewing across its short
# returns can pinch the wall or invert the surviving triangle.
add_brep_boolean_success_case(
  brep_boolean_tangent_rims_inserts brep_boolean_tangent_rims inserts.r
  TIMEOUT_SECONDS 180
  --max-trim-gap 0.00025 --require-material-match
  --rays 65536 --check-trim-loops --require-distinct-corners --require-connected-fans
  --ray-tolerance 0.000005
  --require-interval 641.74311381587859,-1000,3449.9239501348043,0,1,0,1210,1211,2998.0000899071,2999.9998939065
  --require-interval 641.74311381587859,3000,3449.9239501348043,0,-1,0,1000.0001060935,1001.9999100929,2789,2790
)

# The two orders preserve the same subdivisions where the inserts
# meet the shells. Probe both ends of the recovered planar strip and
# the short return at the crossing. Sewing to the longer branch can
# leave a closed result with a trim almost 0.019 mm off its edge.
foreach(order grouped flat)
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_${order} brep_boolean_tangent_rims ${order}.r
    TIMEOUT_SECONDS 180
    --require-faces 67 --require-trim-closure --check-trim-loops --require-distinct-corners
    --require-connected-fans --max-trim-gap 0.00025
    --require-material-match --rays 65536 --ray-tolerance 0.000005
    --require-interval 400,0,3471.53,0,1,0,210,211,1995.82717204,1998.75109871,1998.78735756,1999
    --require-interval 700,2200,3445.3,0,-1,0,201,201.183745674,201.294720967,204.218562375,1989,1990
    --require-interval 800.1381,0,3436.0662,0,1,0,210,211,1997.0756484,1999.99994076
  )
endforeach()

# These pieces share an elliptical wall whose ends turn back along
# its chord. Treating the overlap as a curve exhausts the SSI budget.
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_eccentric_${order} brep_boolean_tangent_rims eccentric_${order}.r
    --require-faces 14 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
  # Only the last part of the periodic seam meets the shorter piece.
  # Subdividing the common generator used the entire work budget.
  # Its extreme cap is a line in the clipping ARB. Check geometry and
  # topology rather than requiring a numerically generated cap face.
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_partial_${order} brep_boolean_tangent_rims partial_${order}.r
    --require-faces 17 --require-trim-closure --check-trim-loops --require-distinct-corners
    --require-connected-fans --max-trim-gap 0.000005 --require-material-match
    --ray-tolerance 0.000005
  )
  # Clipping one side of a curved edge leaves its mate undivided.
  # Reusing a nearby intersection vertex also pinches the planar cap.
  add_brep_boolean_success_case(
    brep_boolean_tangent_rims_divided_${order} brep_boolean_tangent_rims divided_${order}.r
    --require-faces 14 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# A clipped rim ends on a vertex of the three remaining naked
# edges. Dividing the opposite trim closes the subtraction.
add_brep_boolean_success_case(
  brep_boolean_tangent_rims_divided_cut brep_boolean_tangent_rims divided_cut.r
  --require-faces 10 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)

# A hole interrupts a straight section on both surfaces. The
# planar wall also crosses two faces along their common edge.
add_brep_boolean_fixture(brep_boolean_interrupted_section)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_interrupted_section_${order} brep_boolean_interrupted_section ${order}.r
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# The ray runs between the wall planes, 0.000156 mm apart. Its
# first hit must lie on the cylinder and its last on the far wall.
add_brep_boolean_success_case(
  brep_boolean_interrupted_section_strip brep_boolean_interrupted_section strip.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
  --require-interval 10650,-2000,2345.367441356112,0,1,0,1284.350472141392,3260
)

# Both walls share the same cylindrical cut. Giving the curved
# wall first choice of the common boundary left ten unpaired edges.
# Straddle the planar-to-round transition at x = 11520. The first
# two rays see the full wall thickness. At y = 735 the radius-520
# cutter leaves only the outside of each wall.
foreach(order ownership ownership_reversed)
  add_brep_boolean_success_case(
    brep_boolean_interrupted_section_${order} brep_boolean_interrupted_section ${order}.r
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005
    --require-interval 11519.9,470,1000,0,0,1,462,463,1357,1358
    --require-interval 11520.1,470,1000,0,0,1,462.308116637,463.308116662,1356.691883338,1357.691883363
    --require-interval 11519.9,735,1000,0,0,1,462,462.590791333,1357.409208667,1358
    --require-interval 11520.1,735,1000,0,0,1,462.308116637,462.590791333,1357.409208667,1357.691883363
    TIMEOUT_SECONDS 90
  )
endforeach()

# Six curved sections cross one hole on a periodic surface. Closing
# only the two sections at the seam leaves two open boundaries.
add_brep_boolean_success_case(
  brep_boolean_interrupted_section_annulus brep_boolean_interrupted_section annulus.r
  --require-faces 35 --require-trim-closure --require-material-match --ray-tolerance 0.000005
  TIMEOUT_SECONDS 90
)

# Four chains connect two holes to the outer rim. Check closure and
# material counts. Ray 13489 has a B-Rep endpoint discrepancy on the
# far side of the wall. Direct trimmed surface solves agree with CSG.
brlcad_add_test(
  NAME brep_corpus_brep_boolean_interrupted_section_holes
  COMMAND test_brep_corpus
    --database ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_interrupted_section.g
    --component holes.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_interrupted_section_holes.csv
    --rays 65536 --ray-tolerance 0.000005 --timeout-ms 120000
    --require-fidelity exact --require-faces 51 --max-trim-gap 0.000001
    --require-trim-closure --require-material-match
)
set_tests_properties(brep_corpus_brep_boolean_interrupted_section_holes PROPERTIES TIMEOUT 135)

# A fourth wall buries part of a planar face. Both wall planes fit
# the open rim. Check the thin partition and the far wall in both orders.
foreach(order wall wall_reversed)
  add_brep_boolean_success_case(
    brep_boolean_interrupted_section_${order} brep_boolean_interrupted_section ${order}.r
    TIMEOUT_SECONDS 120
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
    --require-interval 10000,0,1500,1,0,0,68.838726216,68.839285714,1697.295371174,1699.799978946
  )
endforeach()

# The bore and plug share a conical surface with opposite winding.
# Subdividing their whole contact area exhausted the intersection budget.
add_brep_boolean_fixture(brep_boolean_cone_axis)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_cone_axis_${order} brep_boolean_cone_axis ${order}.r
    --require-faces 7 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# The narrow end of a curved wall clears the adjacent plane by less
# than the section tolerance. Subdivision exhausted the work budget.
add_brep_boolean_fixture(brep_boolean_rail_clearance)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_rail_clearance_${order} brep_boolean_rail_clearance ${order}.r
    --require-faces 9 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# The curved sides touch the walls at the end of the panel. The
# planar rim crosses the wall and leaves two tapering ledges.
add_brep_boolean_fixture(brep_boolean_rail_contact)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_${order} brep_boolean_rail_contact ${order}.r
    --require-faces 21 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# A second panel crosses the narrow ledge. An apparent hit between
# two diverging lines truncated the cut before the wall corner.
# A section only 0.00000212 mm long separates the exposed strip
# extending another 653 mm up the wall from the covered patch.
# Both faces must also retain the short return at the curved rim.
# Absorbing it into a longer edge reverses a two-trim outer loop.
foreach(suffix "" _reverse)
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_pair${suffix} brep_boolean_rail_contact pair${suffix}.r
    TIMEOUT_SECONDS 90 --require-faces 31 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
  # The last two walls share a cap. Merging their different slopes
  # displaces the next crossing by almost 94 mm along the thin wall.
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_longer${suffix} brep_boolean_rail_contact longer${suffix}.r
    TIMEOUT_SECONDS 90 --require-faces 36 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_ledge${suffix} brep_boolean_rail_contact ledge${suffix}.r
    TIMEOUT_SECONDS 90 --require-faces 22 --require-trim-closure
    --require-material-match --ray-tolerance 0.000005
  )
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_panels${suffix} brep_boolean_rail_contact panels${suffix}.r
    TIMEOUT_SECONDS 120 --require-faces 42 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
  # The floor crosses the curved rim 0.0000706 mm above its bottom.
  # The coincident faces can be partitioned differently in either order.
  # Compare with skin_joint on Linux. Splitting a near-endpoint contact
  # helped exact conversion here on MSVC but opened a trim in that case.
  # Check conversion fidelity even when the material rays pass.
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_floor${suffix} brep_boolean_rail_contact floor${suffix}.r
    TIMEOUT_SECONDS 120 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
  # Two edges at one vertex end on different rims. Refining the
  # section alone loses the short arc between the two crossings.
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_ramp${suffix} brep_boolean_rail_contact ramp${suffix}.r
    TIMEOUT_SECONDS 120 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# The tapered walls break through one another twice near the end.
# A section walker stopped at one turn and left a hole in the shell.
add_brep_boolean_fixture(brep_boolean_taper_turn)
add_brep_boolean_success_case(
  brep_boolean_taper_turn_shell brep_boolean_taper_turn shell.r
  --require-faces 5 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_taper_turn_panel brep_boolean_taper_turn panel.r
  --require-faces 13 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)

# Both ends of the cap edge are displaced by 0.000061 mm after
# clipping. At the next cut this separates the sections by 0.089 mm.
add_brep_boolean_fixture(brep_boolean_windshield)
foreach(side a g)
  add_brep_boolean_success_case(
    brep_boolean_windshield_${side} brep_boolean_windshield ${side}clip.r
    --require-faces 8 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# The wall meets the clip along a line. Their gap widens to only
# 0.00003052 mm. Check the opening with and without the curved panel.
add_brep_boolean_success_case(
  brep_boolean_diverging_planes brep_boolean_windshield planes.r
  --require-faces 12 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_diverging_panel brep_boolean_windshield panel.r
  --require-faces 10 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)

# At the tangent the two ends of the circle meet a seam and
# a separate pair of straight edges. Reversing the bore changes
# which end reaches the flange. The side seam misses the contact.
add_brep_boolean_fixture(brep_boolean_bore_seam)
foreach(position start end side)
  add_brep_boolean_success_case(
    brep_boolean_bore_seam_${position} brep_boolean_bore_seam ${position}.r
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-material-match --ray-tolerance 0.000005
    --require-interval -1,0,-4,0,0,1,1,3,5,8
    --require-interval -3,0,1.5,1,0,0,1,7
  )
endforeach()

# Each half-round rib reaches the hole in the flange at a tangent.
# At radius 3 the taper is 1/3 mm thick. The pin extends 1 mm.
add_brep_boolean_fixture(brep_boolean_bearing_ribs)
foreach(joint single both reverse)
  if(joint STREQUAL "single")
    set(rib_faces 10)
  else()
    set(rib_faces 14)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_bearing_ribs_${joint} brep_boolean_bearing_ribs ${joint}.r
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-faces ${rib_faces} --require-material-match --ray-tolerance 0.000005
    --require-interval 3,-2,0,0,1,0,1.6666666667,7
    --require-interval 1,-2,0.125,0,1,0,1,7
  )
endforeach()
unset(rib_faces)

# A lug extending through the inner rim must reopen the hole.
add_brep_boolean_success_case(
  brep_boolean_bearing_ribs_crossing brep_boolean_bearing_ribs crossing.r
  --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-faces 11 --require-material-match --ray-tolerance 0.000005
  --require-interval 1.5,-2,0,0,1,0,1,2
  --require-interval 3,-2,0,0,1,0,1,7
)

# The bead splits the rim at a different seam from the shaft.
# Probe half a millimeter below the rim through the three spans.
add_brep_boolean_fixture(brep_boolean_beaded_rim)
add_brep_boolean_success_case(
  brep_boolean_beaded_rim brep_boolean_beaded_rim full.r
  --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-faces 8 --require-material-match --ray-tolerance 0.000005
  --require-interval 120,-31.5,2,1,0,0,5.903856317,10.685093491,11.05572809,28.94427191,29.314906509,34.096143683
)

# A cap cut lands close to the midpoint knot of a circular rim.
# Splitting the rim at that knot leaves a gap of 0.00000627 mm
# in the loop. Both intersection orders must use the original cut.
add_brep_boolean_fixture(brep_boolean_annular_rim_knot)
foreach(component cut reverse)
  brlcad_add_test(
    NAME brep_corpus_brep_boolean_annular_rim_knot_${component}
    COMMAND test_brep_corpus
      --database ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_annular_rim_knot.g
      --component ${component}.r
      --output ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_annular_rim_knot_${component}.csv
      --rays 65536 --ray-tolerance 0.000005 --timeout-ms 120000
      --require-semantic-pass --require-fidelity exact --require-faces 6
      --require-trim-closure --require-material-match --check-trim-loops
      --require-distinct-corners --require-connected-fans
  )
  set_tests_properties(brep_corpus_brep_boolean_annular_rim_knot_${component} PROPERTIES TIMEOUT 135)
endforeach()

# The finest split either collapsed a corner or left an open edge.
# Falling back to the coarse clip then lost a 0.00162 mm return.
add_brep_boolean_fixture(brep_boolean_clip_return)
foreach(side a g)
  add_brep_boolean_success_case(
    brep_boolean_clip_return_${side} brep_boolean_clip_return ${side}.r
    --require-faces 10 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# In one cut the open loop is an entire detached face. In the
# other its four sides come from three different faces.
add_brep_boolean_fixture(brep_boolean_tapered_notch)
foreach(side a g)
  # In source order the second tool touches the first along an
  # edge that the final cut crosses.
  add_brep_boolean_success_case(
    brep_boolean_edge_contact_${side} brep_boolean_clip_return ${side}_contact.r
    --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
  add_brep_boolean_success_case(
    brep_boolean_crossed_return_${side} brep_boolean_clip_return ${side}_cross.r
    --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
  add_brep_boolean_success_case(
    brep_boolean_tapered_notch_${side} brep_boolean_tapered_notch ${side}.r
    --require-faces 8 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# Crossing rims on the first wall leave three extra faces when
# split at their common point. Sewing the two rims directly can
# pass the material rays with a trim displaced by 0.000458 mm.
# Recheck the first wall on Linux alongside the near-tangent conics
# in brep_curve_overlap_events. Resolving the crossings changed the
# MSVC partition from 22 to 24 faces. Inspect arcs and panel below too.
add_brep_boolean_fixture(brep_boolean_wall_junction)
add_brep_boolean_success_case(
  brep_boolean_wall_junction_a brep_boolean_wall_junction a.r
  --require-faces 24 --max-trim-gap 0.0001 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)
# On the opposite side a point outside the cap is 0.0000095 mm
# from its edge. The refined classification uses 0.000001 mm.
add_brep_boolean_success_case(
  brep_boolean_wall_junction_g brep_boolean_wall_junction g.r
  --max-trim-gap 0.0002 --require-trim-closure --check-trim-loops
  --require-connected-fans --require-distinct-corners
  --require-interval 15800,-560.530654,1167.296354,-1,0,0,32.66015625,37.449225348
  --require-material-match --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_windshield_rims_opposite brep_boolean_wall_junction opposite.r
  --max-trim-gap 0.0002 --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)
foreach(side a g)
  # Adding another wall reconstructs the joint from both trims.
  add_brep_boolean_success_case(
    brep_boolean_wall_extension_${side} brep_boolean_wall_junction ${side}_next.r
    --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
    TIMEOUT_SECONDS 90
  )
endforeach()

# The two outer rims cross. Sewing them directly leaves a closed
# shell with a displaced trim. The next wall partitions a common
# edge at different positions on each side of the joint.
foreach(part arcs panel)
  add_brep_boolean_success_case(
    brep_boolean_windshield_rims_${part} brep_boolean_wall_junction ${part}.r
    --max-trim-gap 0.0001 --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()
# The near end of the second panel crosses the trim just inside
# the section domain. Using only the endpoints loses the return.
foreach(part both joined)
  add_brep_boolean_success_case(
    brep_boolean_windshield_rims_${part} brep_boolean_wall_junction ${part}.r
    --max-trim-gap 0.00025 --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
    TIMEOUT_SECONDS 90
  )
endforeach()

# Staggered cuts on opposite sides of the joint leave a 0.000030 mm
# interval between them. Stitching across it loses a shared vertex.
foreach(part port starboard)
  add_brep_boolean_success_case(
    brep_boolean_plate_joint_${part} brep_boolean_wall_junction ${part}.r
    --require-faces 36 --max-trim-gap 0.00005 --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
    TIMEOUT_SECONDS 90
  )
endforeach()

# The common clipping plane meets two tapered shells at a T.
# Test both orientations separately and together. The one-sided
# joints kept a duplicate patch and the pair lost both copies.
add_brep_boolean_fixture(brep_boolean_panel_overlap)
foreach(part negative positive cwall)
  add_brep_boolean_success_case(
    brep_boolean_panel_overlap_${part} brep_boolean_panel_overlap ${part}.r
    --max-trim-gap 0.00025 --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
    TIMEOUT_SECONDS 90
  )
endforeach()

# A wedge touches the underside of a panel at a single corner
# on each side. Extending either contact into a cut displaced a
# trim by 0.002 mm and prevented the following panel from joining.
add_brep_boolean_fixture(brep_boolean_floor_corner)
# Joining a tapered side to the wedge and floor in either order
# puts a section endpoint just inside a short vertical trim.
# The two tapered shells share an end plane whose edges have
# different roundoff errors in the direction normal to that plane.
# The upper wall in crown.r makes the same cap meet two faces.
# In seat.r the first clipped chord is 0.000000175 mm long.
# Both UV chords fall below the polyline validity threshold.
# The additional walls in lap.r and mate.r make two complete cuts
# cross near the corner of a cap with partially shared curved edges.
# In rim.r every section of the curved contact has a second use
# on the cap. Cutting the same outline again fragments both arcs.
foreach(part joint extension side side_reverse caps caps_reverse crown seat seat_reverse lap mate rim)
  add_brep_boolean_success_case(
    brep_boolean_floor_corner_${part} brep_boolean_floor_corner ${part}.r
    --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
    TIMEOUT_SECONDS 90
  )
endforeach()

# The first two area estimates for a rational quartic trim agree on
# the wrong winding. The approximate fallback also passes the rays.
add_brep_boolean_fixture(brep_boolean_strip_winding)
add_brep_boolean_success_case(
  brep_boolean_strip_winding brep_boolean_strip_winding strip.r
  --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)

# The clipping plane passes within 0.00017 mm of the seam. A later
# cut across that strip previously left the trims 0.000565 mm apart.
# An internal planar partition can survive on either operand. Check
# both sides of the clipped shell and the adjoining panel directly,
# independent of how many faces represent the same exterior.
add_brep_boolean_fixture(brep_boolean_strip_tip)
foreach(order forward reverse joined swapped pair other)
  set(strip_tip_checks)
  if(order STREQUAL "joined" OR order STREQUAL "swapped")
    # The roof intersection used to disagree by 0.00854 mm.
    list(APPEND strip_tip_checks --require-interval 8450,220,0,0,0,1,1557.767906603,1558.773549839)
  elseif(order STREQUAL "pair" OR order STREQUAL "other")
    # A folded loop could lose the lower panel despite closed trims.
    list(APPEND strip_tip_checks --require-interval 8340.1,0,940,0,1,0,518.777765286,519.957863605)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_strip_tip_${order} brep_boolean_strip_tip ${order}.r
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-material-match --ray-tolerance 0.000005
    --require-interval 8340.1,0,955,0,1,0,518.874444051,520.054389872
    --require-interval 8340.1,0,1500,0,1,0,334.046682083,335.589870256
    ${strip_tip_checks}
  )
endforeach()
unset(strip_tip_checks)

# The underside meets the wall at its end. Solving the two shallow
# planes separately gave a second cut 0.001019 mm from the end face.
foreach(part eave eave_reverse)
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_${part} brep_boolean_rail_contact ${part}.r
    --require-trim-closure --check-trim-loops --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# Probe the exposed end of the canopy and the supporting wall.
# The second wall used to leave a 124 mm fold along the joint.
foreach(order joint turn walls)
  add_brep_boolean_success_case(
    brep_boolean_rail_contact_roof_${order} brep_boolean_rail_contact roof_${order}.r
    TIMEOUT_SECONDS 90 --require-trim-closure
    --require-connected-fans --require-distinct-corners
    --check-trim-loops --require-material-match --ray-tolerance 0.000005
    --require-interval 9500,-606.80247,1483.839226,-1,0,0,62.203125,74.962147149
    --require-interval 9437.9,-950,800,0,1,0,45.198374185,46.198374185
  )
endforeach()

# The center of a single-rim cap lies on or just outside a corner
# of the clip. Neither case contributes a disk to the intersection.
add_brep_boolean_fixture(brep_boolean_cap_corner)
foreach(corner flush tilted)
  add_brep_boolean_success_case(
    brep_boolean_cap_corner_${corner} brep_boolean_cap_corner ${corner}.r
    --require-faces 9 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()
# Two cuts of the sloping end meet a short side of the clip. Dropping
# that side opens the loop used to classify the second cut.
add_brep_boolean_success_case(
  brep_boolean_cap_corner_connector brep_boolean_cap_corner connector.r
  --require-faces 10 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)

# The earlier wall union sews two caps with slightly different trims.
# The next bend exposes the discrepancy. Joining the two clipped skins
# first keeps the source geometry. Moving the input yields five extra
# material intervals on this grid.
add_brep_boolean_fixture(brep_boolean_skin_joint)
# Bound endpoint displacement independently of face subdivision. Half
# the intersection tolerance rejects a new displacement beyond the
# established fit of these thin skins.
# In particular, treating a lone crossing near an endpoint as a new
# split gave a 0.0000574 mm gap on MSVC. Check this gap on Linux too.
brlcad_add_test(
  NAME brep_corpus_brep_boolean_skin_joint
  COMMAND test_brep_corpus
    --database ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_skin_joint.g
    --component joint.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_skin_joint.csv
    --rays 65536 --ray-tolerance 0.000005 --timeout-ms 180000
    --require-semantic-pass --require-fidelity exact
    --require-trim-closure --max-trim-gap 0.00005 --require-material-match --check-trim-loops
    --require-distinct-corners --require-connected-fans
)
set_tests_properties(brep_corpus_brep_boolean_skin_joint PROPERTIES TIMEOUT 195)

# The wall union retains a whole edge opposite a shorter input interval.
# Preserve the existing junction before clipping both walls with a box.
# A displaced reverse union also yields 18 faces but adds ray intervals.
add_brep_boolean_fixture(brep_boolean_input_edge)
foreach(order forward reverse)
  brlcad_add_test(
    NAME brep_corpus_brep_boolean_input_edge_${order}
    COMMAND test_brep_corpus
      --database ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_input_edge.g
      --component ${order}.r
      --output ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_input_edge_${order}.csv
      --rays 65536 --ray-tolerance 0.000005 --timeout-ms 120000
      --require-semantic-pass --require-fidelity exact --require-faces 18
      --max-trim-gap 0.00002 --require-material-match --check-trim-loops
      --require-distinct-corners --require-connected-fans
      --require-interval 14561.344703125,819,0,0,0,1,15.93774414063,351.782274280409
  )
  set_tests_properties(brep_corpus_brep_boolean_input_edge_${order} PROPERTIES TIMEOUT 135)
endforeach()

# A step between adjacent panel faces leaves a short section between
# two cuts. Losing it discards a 922 mm strip only 0.00012 to 0.00015 mm
# wide. Probe the strip near the corner and across its middle.
function(add_brep_panel_test name component faces far_exit)
  add_brep_boolean_success_case(
    brep_boolean_${name} brep_boolean_wall_cut ${component}.r
    TIMEOUT_SECONDS 120 --require-faces ${faces} --max-trim-gap 0.0001
    --rays 65536 --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005
    --require-interval 9400,904.8015836719,617.5573930469,1,0,0,37.796875,37.797211552,37.861245963,${far_exit}
    --require-interval 9800,903.195461138,509.707510245,0,1,-1,1.4141134,2.828326962,2.828427125,2.828527287
  )
endfunction()

# The oblique extension crosses the wall within the contact band.
# The roof's end plane passes through the resulting strip, but its
# trimmed face lies above it. Reversing the union used to open a gap.
add_brep_boolean_fixture(brep_boolean_wall_cut)
foreach(order forward reverse)
  # One order retains an additional coplanar partition. Both orders
  # must close at the crossing without pinching or retracing a trim.
  if(order STREQUAL "forward")
    set(wall_faces 20)
  else()
    set(wall_faces 19)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_wall_cut_${order} brep_boolean_wall_cut ${order}.r
    --require-faces ${wall_faces} --max-trim-gap 0.0001 --require-material-match
    --rays 65536 --check-trim-loops --require-distinct-corners --require-connected-fans
    --ray-tolerance 0.000005
  )
  # Below the same walls two tapering patches touch at a single
  # point. The two incident faces also retain the 0.0000706 mm
  # interval from the crossing to the end of their common edge.
  add_brep_panel_test(wall_return_${order} return_${order} 29 2440)
  # The two returns at the crossing locate their common tip about
  # 0.00019 mm apart. An approximate union also matches the rays.
  add_brep_boolean_success_case(
    brep_boolean_wall_crossing_${order} brep_boolean_wall_cut crossing_${order}.r
    --require-faces 12 --max-trim-gap 0.000005 --check-trim-loops
    --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()

foreach(suffix "" _reverse)
  add_brep_panel_test(panel_corner_pair${suffix} pair${suffix} 32 3293.817382813)
  add_brep_panel_test(panel_corner_longer${suffix} longer${suffix} 37 3293.817382813)
  add_brep_panel_test(panel_corner_panels${suffix} panels${suffix} 43 3293.817382813)
endforeach()

# The identical wall caps at x = 0 are internal even though the
# clipped cylinder shares their upper rim. The wall is continuous.
add_brep_boolean_fixture(brep_boolean_internal_caps)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_internal_caps_${order} brep_boolean_internal_caps ${order}.r
    --require-faces 8 --require-trim-closure --require-material-match
    --require-interval -12,0.5,4,1,0,0,2,22 --ray-tolerance 0.000005
  )
endforeach()
# Lowering the left wall opens a gap beneath the cylinder. Raising
# it leaves a short exposed side above the top of the right wall.
add_brep_boolean_success_case(
  brep_boolean_internal_caps_gap brep_boolean_internal_caps gap.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
  --require-interval -5,0.5,-1,0,0,1,1,5.9999,6,8.179449472
)
add_brep_boolean_success_case(
  brep_boolean_internal_caps_step brep_boolean_internal_caps step.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
  --require-interval -12,0.5,5.00005,1,0,0,2,12
)

# A sloped block fits against the side of an elliptical cylinder.
# Capping the opening on the block left two closed shells with an
# internal wall. The cylinder wall needs an inner loop instead.
add_brep_boolean_fixture(brep_boolean_curved_attachment)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_curved_attachment_${order} brep_boolean_curved_attachment ${order}.r
    --require-faces 8 --max-trim-gap 0.000001 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# Near tangency, a cut can appear to follow the elliptical cap rim.
# Both crossings and the thin fragment between them must survive
# regardless of which operand would own a coincident face.
add_brep_boolean_fixture(brep_boolean_shallow_cap)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_shallow_cap_${order} brep_boolean_shallow_cap ${order}.r
    --require-faces 11 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
  # Projecting the block and elliptical cap onto one support moves
  # the shared rim. Check the cap heights near opposite ends of the
  # major axis, independent of how the two orders split the faces.
  add_brep_boolean_success_case(
    brep_boolean_shallow_cap_tilt_${order} brep_boolean_shallow_cap tilt_${order}.r
    --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-trim-closure --require-material-match --ray-tolerance 0.000005
    --require-interval 12641.124490876,337.81396737186,2967.3797804816,-194.0458068848,-141.0684509277,6.776228904724,10,250.00000061434
    --require-interval 12645.521827359,337.81396737186,3093.303036402,-194.0458068848,-141.0684509277,6.776228904724,10,250.00000061434
  )
  # The inset boss already meets the section tolerance in either order.
  add_brep_boolean_success_case(
    brep_boolean_shallow_cap_inset_${order} brep_boolean_shallow_cap inset_${order}.r
    --require-faces 8 --max-trim-gap 0.0001 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# A short part of a curved section follows the rim of a tapered
# shell. Losing the cut on one side used to force an approximation
# that added material even though the resulting shell was closed.
add_brep_boolean_fixture(brep_boolean_rim_section)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_rim_section_${order} brep_boolean_rim_section ${order}.r
    --require-faces 16 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 TIMEOUT_SECONDS 90
  )
endforeach()

# One end of a long section falls on a trim about 0.027 mm from
# the other face's rim. Snapping to both left a closed shell with
# a gap the length of the short return. The forward union could
# close that gap while still folding a long edge back onto itself.
add_brep_boolean_fixture(brep_boolean_trim_clearance)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_trim_clearance_${order} brep_boolean_trim_clearance ${order}.r
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-material-match --ray-tolerance 0.000005
    # Enter the two narrow returns from opposite sides of the joint.
    --require-interval 8950,-131.18692,2173.7718,-1,0,0,28.80859375,31.000216978
    --require-interval 8900,-131.328527,2174.805447,1,0,0,21.190948486,24.097588994
    TIMEOUT_SECONDS 90
  )
endforeach()

# Losing the short return on the first union still produced a solid.
# Adding the opposite rim then required an approximate reconstruction.
add_brep_boolean_success_case(
  brep_boolean_trim_clearance_joined brep_boolean_trim_clearance joined.r
  --require-faces 12 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)

# The cap extends the wall's supporting planes past a real gap of
# 0.000059 mm. Joining the wall to the lower panel loses a ray interval.
add_brep_boolean_success_case(
  brep_boolean_trim_clearance_capped brep_boolean_trim_clearance capped.r
  --require-trim-closure --require-material-match --ray-tolerance 0.000005
)

# Two hits on the seam of the last taper are only 0.000026 mm
# apart. Joining their nodes removed the loop around the far end.
# Collapsing the seam at assembly left a gap larger than the ray tolerance.
add_brep_boolean_success_case(
  brep_boolean_trim_clearance_seam brep_boolean_trim_clearance seam.r
  --require-faces 11 --max-trim-gap 0.000005 --require-material-match
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 120
)

# Merging the nearly coplanar sides moved the outer face through
# the inner face of the second panel. Both solids still passed the
# validity and trim checks, so also check material at high precision.
add_brep_boolean_fixture(brep_boolean_tapered_panels)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_tapered_panels_${order} brep_boolean_tapered_panels ${order}.r
    --require-faces 13 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# Two cuts in r.fuse8 leave less than one span of each of two long
# polylines. The faces must retain both pairs of boundary uses.
add_brep_boolean_success_fixture(
  brep_boolean_trim_ends --require-faces 14 --require-trim-closure
  --require-material-match --ray-tolerance 0.000005 TIMEOUT_SECONDS 90
)
brlcad_add_test(
  NAME brep_boolean_dplot
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DBREP_CORPUS=$<TARGET_FILE:test_brep_corpus>
    -DBREP_SNAPSHOT=$<TARGET_FILE:test_brep_boolean_snapshot>
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_trim_ends.g
    -DRIM_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_rim_chain.g
    -DRETURN_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_return_clearance.g
    -DPROFILE_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_parallel_profiles.g
    -DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean.dplot
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean_dplot.cmake)

# Both directions of two short edges fit the distance tolerance.
# Preserve their distinct corners and the opposite boundary uses.
add_brep_boolean_success_case(
  brep_boolean_oriented_edges brep_boolean_trim_ends oriented.r
  --require-faces 21 --require-trim-closure --require-material-match
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 180
)
# Cutting the inner wall last forces the section through a face
# less than 0.0004 mm wide. The strip.c boundary keeps the bore
# after the planar cuts so both short edges must survive a second cut.
add_brep_boolean_success_case(
  brep_boolean_tapered_shell brep_boolean_trim_ends hollow.r
  --require-faces 38 --require-trim-closure --require-material-match
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 300
)
# The clipped strip is narrower than the stitching tolerance. Probe
# along it and across it since the sampling grid misses both end caps.
add_brep_boolean_success_case(
  brep_boolean_shell_connectors brep_boolean_trim_ends section.r
  --require-faces 22 --require-trim-closure --require-material-match
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 9625.877043109369,-368.38060883128304,1700,0,1,0,1.55,2.487128362249
  --require-interval 9624.876975017136,-366.38060883128304,1700,1,0,0,1,1.000136184464
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 360
)
# Snapping both ends of a short trim to their common seed on the
# inner ellipsoid hides the edge until the next intersection. Probe
# both ends of the cap, including the 0.000583 mm strip at Y = 741.
brlcad_add_test(
  NAME brep_corpus_brep_boolean_shell_cap_vertices
  COMMAND test_brep_corpus
    --database ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_trim_ends.g
    --component shell.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_shell_cap_vertices.csv
    --rays 65536 --ray-tolerance 0.000005 --timeout-ms 420000
    --require-fidelity exact --require-semantic-pass --require-material-match
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-interval 10719,1258,2400,0,0,-1,42.137673408,42.180620032,937,937.862326592
    --require-interval 10719,741,2400,0,0,-1,43.317247299,43.317830752,937,937.284767883
)
set_tests_properties(brep_corpus_brep_boolean_shell_cap_vertices PROPERTIES TIMEOUT 435)
# The cutter stops close to the end of a tapered wall. The first
# subtraction leaves two different chords on the same cap edge.
# Both orders of intersection must recover without moving a solid.
foreach(side first last)
  add_brep_boolean_success_case(
    brep_boolean_grazing_clip_${side} brep_boolean_trim_ends grazing_${side}.r
    --require-faces 4 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 TIMEOUT_SECONDS 90
  )
endforeach()
# Two arcs along an almost coincident cap have the same endpoints.
# Their first pairing leaves the other two trims with the same sense.
# In the staggered order the prefix can split the shared wall before
# the pieces on opposite sides of the mask meet.
# Probe on either side of the cap and through the bevel. The mask
# can subdivide the same exterior differently in each union order.
set(rim_checks
  --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-material-match --ray-tolerance 0.000005
  --require-interval 1507.65,-650,3200,0,0,1,380.821230680,642.791973503
  --require-interval 1507.7,-650,3200,0,0,1,380.822725407,642.828554002
  --require-interval 2540,-632,3200,0,0,1,1077.390174964,1366.811236688
)
foreach(layout paired staggered)
  add_brep_boolean_success_case(
    brep_boolean_${layout}_rims brep_boolean_trim_ends ${layout}.r
    ${rim_checks} TIMEOUT_SECONDS 120
    --require-interval 1300,-650,3200,0,0,1,374.613628996,385.728189809,433.887055005,531.799087382
  )
endforeach()
# The adjoining panel must fill precisely the gap between the two
# intervals above. Losing its corner used to leave an open strip.
add_brep_boolean_success_case(
  brep_boolean_panel_rim brep_boolean_trim_ends panel.r
  ${rim_checks} TIMEOUT_SECONDS 120
  --require-interval 1300,-650,3200,0,0,1,374.613628996,531.799087382
)
unset(rim_checks)
# The fitted planar trim ends short at both corners. A notch
# splits the rim, leaving the model curve short as well. Splitting
# a face at the rim is valid if its trims close and its fan connects.
foreach(layout fitted parted)
  add_brep_boolean_success_case(
    brep_boolean_${layout}_corner brep_boolean_trim_ends ${layout}.r
    --check-trim-loops --require-distinct-corners --require-connected-fans
    --max-trim-gap 0.000005 --require-material-match
    --ray-tolerance 0.000005 TIMEOUT_SECONDS 120
  )
endforeach()
# A wedge penetrates the cylinder by 0.00002 mm. A ray through
# the overlap must cross one continuous interval in both orders.
foreach(order shallow reversed)
  add_brep_boolean_success_case(
    brep_boolean_rim_${order} brep_boolean_trim_ends ${order}.r
    --require-faces 8 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 --require-interval -20,0,-100,0,0,1,43.99968,180
  )
endforeach()
# Reflect the same shell through the XZ plane. Even with the bore
# first, an inward base frame lost two strips on the last cutter.
add_brep_boolean_success_case(
  brep_boolean_reflected_shell brep_boolean_trim_ends reflected.r
  --require-faces 38 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 300
)
# Reversing a cylindrical shell as well lost the matching edge
# where the last clipping plane cuts the outer wall. A fitted section
# should survive clipping as a spline. Chord reconstruction gives 100
# spans and the original sampled sections exceed 300 spans.
add_brep_boolean_success_case(
  brep_boolean_cylindrical_shell brep_boolean_trim_ends cylinder.r
  --require-faces 24 --max-trim-gap 0.000001 --max-edge-spans 32 --require-material-match
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 180
)
# A shallow cut across the sampled cylinder section left one loop
# 0.000624 mm past the corner shared by the other two faces.
add_brep_boolean_success_case(
  brep_boolean_rim_corner brep_boolean_trim_ends rim_corner.r
  --require-faces 10 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)
# At a shallow crossing, opposite ends of the apparent overlap on
# the two planar faces put the same corner over 17 mm apart.
add_brep_boolean_success_case(
  brep_boolean_shallow_crossing brep_boolean_trim_ends edge_wall.r
  --require-faces 12 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 90
)
# The opposite clip leaves a 0.00033 mm strip along the seam.
# Stitching across it gave a closed seven-face shell that matched
# the sampled rays but came apart when the rim cut crossed the seam.
add_brep_boolean_success_case(
  brep_boolean_seam_band brep_boolean_trim_ends seam_band.r
  --require-faces 8 --max-trim-gap 0.000001 --require-material-match --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_seam_cut brep_boolean_trim_ends seam_cut.r
  --require-faces 12 --require-trim-closure --require-material-match --ray-tolerance 0.000005
)
# A sloping facet enters the cap by 0.0000001 mm. Losing either
# short edge can leave a closed solid with a gap as deep as the cut.
add_brep_boolean_success_case(
  brep_boolean_step_cap brep_boolean_trim_ends step_cap.r
  --require-faces 6 --max-trim-gap 0.000000001 --require-material-match --ray-tolerance 0.000005
)
# Both walls of the hollow taper meet the same shallow step. The
# near-tangent sections used to extend past the rim by over 0.27 mm.
add_brep_boolean_success_case(
  brep_boolean_step_shell brep_boolean_trim_ends step_shell.r
  --require-faces 17 --max-trim-gap 0.00002 --require-material-match --ray-tolerance 0.000005
)
# The adjacent cylindrical faces share a support. Discarding the rim
# cuts leaves 34 unmatched edges. Keep the short connecting edges in
# the refined result to close the gap within 0.0002 mm.
# Three flush openings each had an extra face across the end of the
# panel. Reconstructing the ARB corners on the end plane removes them.
add_brep_boolean_success_case(
  brep_boolean_clipped_corner brep_boolean_trim_ends corners.r
  --require-faces 64 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --max-trim-gap 0.0002 TIMEOUT_SECONDS 240
)
# The same flange meets one wall along most of its width and the
# neighboring wall over only a small part of its end.
add_brep_boolean_success_case(
  brep_boolean_rim_join brep_boolean_trim_ends rim_join.r
  --require-trim-closure --require-material-match
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 11820,639.5,2589.3,1,0,0,20,24.872548903
  --require-interval 11850,-660,2588.5,0,1,0,20.078129769,100.089292833,1219.910707167,1299.921870231
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 120
)
add_brep_boolean_success_case(
  brep_boolean_sliver_join brep_boolean_trim_ends sliver_join.r
  --require-faces 24 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 120
)
# The elliptical rims overlap by 0.000185 mm and are offset laterally
# by 0.00013 mm. Operand order can change which open edge is reported
# first. Both orders must resolve the cuts on the original surfaces.
foreach(order IN ITEMS forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_offset_rims_${order} brep_boolean_trim_ends offset_rims_${order}.r
    --require-faces 6 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 TIMEOUT_SECONDS 120
  )
  # Cutting both hollow tapers puts two junctions in one node and
  # leaves three trims on one section. Preserve the inner wall in
  # both orders and let the complete boundary determine the mates.
  add_brep_boolean_success_case(
    brep_boolean_wall_joint_${order} brep_boolean_trim_ends wall_joint_${order}.r
    --require-trim-closure --require-material-match
    --check-trim-loops --require-connected-fans --require-distinct-corners
    # Both walls must survive the cut with a 0.0000091 mm gap between them.
    --require-interval 15600.118,332.18,1350,0,0,1,56.230721678,56.230817547,56.230826653,56.23094777
    --ray-tolerance 0.000005 TIMEOUT_SECONDS 120
  )
endforeach()
# A clipped section doubles back along the seam for 0.00015 mm.
# The two uses enclose no material. Moving the cutter instead changes
# the exit by more than 0.01 mm on this nearly tangent ray.
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_seam_return_${order} brep_boolean_trim_ends seam_return_${order}.r
    --require-faces 7 --require-trim-closure --require-material-match
    --require-interval 8700,0,1550.81086107225,0,-1,0,245.402064675,248.373780792
    --ray-tolerance 0.000005
  )
endforeach()
# A shallow crossing ends on a long side. The cut must reach the
# same vertex when the face is split and when each piece is clipped.
# Probe the return from two directions. The second chord crosses
# a 0.000845 mm gap before entering a 0.000111 mm end wall.
add_brep_boolean_success_case(
  brep_boolean_wall_joint_return brep_boolean_trim_ends wall_joint_return.r
  --require-trim-closure --require-material-match
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 15400,337.94201654282045,1402.1962361676633,1,0,0,219.751740905,230.893159679,234.91796875,250.084196595
  --require-interval 15654.288356,304.3501,1401.301936,0,0.57357645542,0.81915203094,5.42415833,19.999154837,20.000000195,20.000110725
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 120
)
# A spline leaves a straight side at an existing trim vertex. A
# spurious overlap on the final union unbalances the corner.
# The first ray follows both steps along the cap. The second crosses
# the thin return at the other end, which can disappear independently.
# The number of faces depends on how the common rim is subdivided.
add_brep_boolean_success_case(
  brep_boolean_wall_corner brep_boolean_trim_ends wall_corner.r
  --require-trim-closure --require-material-match --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 15400,-337.89286742096425,1402.2306507549886,1,0,0,79.366984003,94.91796875,100.319733692,110.468953497,219.366984003,229.516203808,234.91796875,250.468953497
  --require-interval 15400,-302.7181038169332,1341.4061021650425,1,0,0,234.519985210408,234.91796875
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 240
)
# A narrow corner of the panel cuts across the ledge. Merging the
# original coplanar outlines would erase that cut on both sides.
add_brep_boolean_success_case(
  brep_boolean_ledge_join brep_boolean_trim_ends ledge_join.r
  --require-faces 116 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --max-trim-gap 0.00025 TIMEOUT_SECONDS 480
)
# Both ends of the clip touch the outer wall along a ruling. Either
# operand order must preserve the thin shell without displacing it.
foreach(order tangent tangent_flip)
  add_brep_boolean_success_case(
    brep_boolean_prism_${order} brep_boolean_trim_ends ${order}.r
    --require-faces 12 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()
# A real cut 0.00025 mm inside the wall and an oblique side whose
# slope changes under stretching both rule out extending the clip.
add_brep_boolean_success_case(
  brep_boolean_prism_bite brep_boolean_trim_ends bite.r
  --require-faces 8 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 0,-15,10,0,1,0,5,24.99975
)
add_brep_boolean_success_case(
  brep_boolean_prism_oblique brep_boolean_trim_ends oblique.r
  --require-faces 6 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -15,0,10,1,0,0,10,21
)

# The cutter touches the original ARB on a sloping plane. After the
# earlier cuts it used to add faces spanning the opening of the shell.
# Keep the distant first cutter to reproduce the original evaluation order.
add_brep_boolean_fixture(brep_boolean_arb_contact)
add_brep_boolean_success_case(
  brep_boolean_arb_contact brep_boolean_arb_contact contact.r
  --require-faces 5 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_arb_shell_contact brep_boolean_arb_contact shell.r
  --require-faces 12 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 TIMEOUT_SECONDS 90
)
# The same cutter removes just over a micron on this vertical ray.
add_brep_boolean_success_case(
  brep_boolean_arb_shallow_overlap brep_boolean_arb_contact overlap.r
  --require-faces 10 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
  --require-interval 12693.8193359375,0,1000,0,0,1,310.000091681477,1029.99952208118
)
# Both ends of the channel are flush with the cutter. Rounding the
# reconstructed ARB corners used to leave two extra faces across the
# opening even when all material intervals matched.
add_brep_boolean_success_case(
  brep_boolean_arb_flush_ends brep_boolean_arb_contact channel.r
  --require-faces 10 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 10050,0,-1,0,0,1,615,616
)
# One face of the shell spans coplanar patches on two disconnected
# pieces of its neighbour. Either operand may partition a shared patch.
# Probe both walls along their length and across the hollow section so
# a different subdivision cannot hide a gap or fill the opening.
foreach(order joined reversed)
  add_brep_boolean_success_case(
    brep_boolean_spanning_face_${order} brep_boolean_arb_contact ${order}.r
    --require-trim-closure --require-material-match --check-trim-loops
    --require-connected-fans --require-distinct-corners
    --require-interval 12200,615.5,0,0,0,1,1356.36075576,2370.14727535
    --require-interval 12200,-615.5,0,0,0,1,1356.36075576,2370.14703803
    --require-interval 12200,-1000,2200,0,1,0,384.09578572,385.09856601,1614.90167813,1615.90411954
    --ray-tolerance 0.000005 TIMEOUT_SECONDS 90
  )
endforeach()

# The inner ellipse touches the cylinder at both poles. The end
# plane still cuts it and leaves two crescents 0.00708 mm wide.
# Probe both crescents on each cap and check controls on both sides
# of the change from point contact to a pair of closed sections.
add_brep_boolean_fixture(brep_boolean_ellipsoid_contact)
foreach(side upper lower)
  if(side STREQUAL "upper")
    set(cap_y 1518.996)
    set(opposite_y 481.004)
  else()
    set(cap_y -1518.996)
    set(opposite_y -481.004)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_ellipsoid_contact_${side} brep_boolean_ellipsoid_contact ${side}.r
    --require-material-match --require-trim-closure --check-trim-loops
    --require-distinct-corners --require-connected-fans --ray-tolerance 0.000005
    --require-interval 10000,${cap_y},1910,1,0,0,640,1680
    --require-interval 10000,${opposite_y},1910,1,0,0,640,1680
  )
endforeach()
unset(cap_y)
unset(opposite_y)
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_contact_clear brep_boolean_ellipsoid_contact clear.r
  --require-faces 1 --require-trim-closure --ray-tolerance 0.000005 --require-material-match
)
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_contact_crossed brep_boolean_ellipsoid_contact crossed.r
  --require-faces 3 --require-trim-closure --ray-tolerance 0.000005 --require-material-match
)

# A 0.001 mm penetration puts two small cuts across meridian
# knots. Rotate the profile to place a knot at its periodic seam
# and swap operands. Both must trim the same material at the pole.
foreach(order near rotated)
  if(order STREQUAL "near")
    set(section_faces 3)
  else()
    set(section_faces 4)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_ellipsoid_contact_${order} brep_boolean_ellipsoid_contact ${order}.r
    --require-faces ${section_faces} --require-trim-closure --ray-tolerance 0.000005 --require-material-match
    --require-interval 0.02,0.02,-10,0,0,1,5.00104000816,14.99895999184
  )
endforeach()
unset(section_faces)

# Both caps cut the ellipsoid. The extrusion wall touches the
# equator in either direction. An offset or smaller profile cuts
# the wall as well, leaving material beside the slot at Z = 1.
foreach(part band back wide inner offset)
  set(equator_ray 3,0,-10,0,0,1,4.4,10,12,15.6)
  if(part STREQUAL "inner")
    set(equator_ray -10,0,1,1,0,0,5.05128340695,5.25,14.75,14.94871659305)
  elseif(part STREQUAL "offset")
    set(equator_ray -10,0,1,1,0,0,5.05128340695,5.5)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_ellipsoid_contact_${part} brep_boolean_ellipsoid_contact ${part}.r
    --require-faces 4 --check-trim-loops --require-trim-closure
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005 --require-interval ${equator_ray}
  )
endforeach()
unset(equator_ray)

# Independently fitted edges meet on the same ellipsoid and
# extruded wall. Follow the wall through the join and out the cap.
add_brep_boolean_fixture(brep_boolean_fitted_rim)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_fitted_rim_${order} brep_boolean_fitted_rim ${order}.r TIMEOUT_SECONDS 120
    --require-faces 9 --require-trim-closure --ray-tolerance 0.000005 --require-material-match
    --require-interval 11000,1439.5,1910,1,0,0,680,1134.2929652551593
  )
endforeach()

# The planar cut collapses two strips along an elliptical shell.
# Shoot through both 9.5 mm walls just inside the cut, with and
# without a transverse bore in the shell.
add_brep_boolean_fixture(brep_boolean_collapsed_strip)
foreach(profile simple crossed)
  if(profile STREQUAL "simple")
    set(strip_faces 10)
  else()
    set(strip_faces 13)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_collapsed_strip_${profile} brep_boolean_collapsed_strip ${profile}.r
    --require-faces ${strip_faces} --require-trim-closure --max-trim-gap 0.000005
    --require-material-match --ray-tolerance 0.000005
    --require-interval 1158.968495621,-732,3541.299282196,0,1,0,50.000025,59.500034829,140.499965171,149.999975
  )
endforeach()
unset(strip_faces)

# The cone touches the support along its upper rim. Lowering the
# support by 0.001 mm leaves a second material interval at the tip.
add_brep_boolean_fixture(brep_boolean_rim_chain)
add_brep_boolean_success_case(
  brep_boolean_rim_chain_touch brep_boolean_rim_chain arch.r
  --require-faces 5 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8901.786880493165,105.38,0,0,0,1,927.500088293277,1550
)
add_brep_boolean_success_case(
  brep_boolean_rim_chain_strip brep_boolean_rim_chain strip.r
  --require-faces 7 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8901.786880493165,105.38,0,0,0,1,927.500088293277,1550,2172.499005897636,2172.499911706723
)

# The oval meets two opposed caps along a shared curved rim.
# Shoot across both intervals at the narrow return by the rim.
add_brep_boolean_fixture(brep_boolean_curved_cap_rim)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_curved_cap_rim_${order} brep_boolean_curved_cap_rim ${order}.r TIMEOUT_SECONDS 120
    --require-faces 13 --require-trim-closure --max-trim-gap 0.0001
    --require-material-match --ray-tolerance 0.000005
    --require-interval 8941.75,-115.36,0,0,0,1,914.70259717,1550,2184.26468415,2185.29740283
  )
endforeach()

# An offset plane cuts a spheroid without crossing its axis.
# Shoot through the lower arc where the generic walk lost a section.
# The prism sides have slightly different slopes. Both exits are
# fixed by the radial extent of the same ellipsoid section.
add_brep_boolean_fixture(brep_boolean_inclined_spheroid)
foreach(side upper lower)
  if(side STREQUAL "upper")
    set(section_entry 1,0,630.9116528114961)
  else()
    set(section_entry -1,0,630.9116840176133)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_inclined_spheroid_${side} brep_boolean_inclined_spheroid ${side}.r
    --require-faces 3 --max-trim-gap 0.0005 --ray-tolerance 0.000005 --require-material-match
    --require-interval 11990,0,1600,0,${section_entry},1371.932780324059
  )
endforeach()
unset(section_entry)

# Parallel side planes cross an oblate spheroid just below the pole.
# The probe passes through radius 2 where the roof height is
# 2 * sqrt(1 - (2 / 10)^2). Check both sides of the same section.
foreach(side above below)
  if(side STREQUAL "above")
    set(section_span 1.9595917942265424,4)
  else()
    set(section_span 1.8,1.9595917942265424)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_inclined_spheroid_${side} brep_boolean_inclined_spheroid ${side}.r
    --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
    --require-material-match --ray-tolerance 0.000005 --require-interval 1.6,1.2,0,0,0,1,${section_span}
  )
endforeach()
unset(section_span)

# The cylinder and prism cut the same cap section in either order.
# In the longer chain the last two tools do not reach the shared
# overlap of the first three. Joining all five loses a trim mate.
add_brep_boolean_fixture(brep_boolean_profile_cuts)
foreach(order round_first block_first chain)
  add_brep_boolean_success_case(
    brep_boolean_profile_cuts_${order} brep_boolean_profile_cuts ${order}.r
    --max-trim-gap 0.0005 --ray-tolerance 0.000005 --require-material-match TIMEOUT_SECONDS 90
  )
endforeach()

# The last two ends of a linked section meet on the same peer edge.
# The inner ellipsoid needs a closed cut to retain its wall.
add_brep_boolean_success_case(
  brep_boolean_profile_shell brep_boolean_profile_cuts shell.r
  --require-faces 13 --max-trim-gap 0.0005 --ray-tolerance 0.000005 --require-material-match
)

# The cap and the clipped dome share a circular rim. Comparing the
# bounds of the native arc and the spline gave it two owners.
add_brep_boolean_success_fixture(
  brep_boolean_cover_rim --max-trim-gap 0.000001 --ray-tolerance 0.000005 --require-material-match
)

# The circular rim lies inside a single surface chart. The seam
# divides the side's section into two pieces opposite one cap arc.
add_brep_boolean_success_case(
  brep_boolean_partial_rim brep_boolean_cover_rim partial.r
  --require-faces 3 --max-trim-gap 0.0005 --ray-tolerance 0.000005 --require-material-match
  --require-interval 9904.945753871849,-1000,2186.311326473181,0.8374899564226207,0,-0.54645271789171,99.9998613260656,249.447613691243
)

# The strip at the end of the panel is narrower than twice the
# usual contact tolerance. Its two sections both need a mate.
add_brep_boolean_fixture(brep_boolean_return_clearance)
add_brep_boolean_success_case(
  brep_boolean_return_clearance brep_boolean_return_clearance return.r
  --require-faces 18 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8843.575,-90.86803,0,0,0,1,2148.928280475,2150.0004274973
)

# Joining the first wall to the support splits the panel contact.
# The second wall needs the recovered pair before it meets the support.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_joined brep_boolean_return_clearance joined.r
  --require-distinct-corners --require-connected-fans
  --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  TIMEOUT_SECONDS 120
)

# A straight cut overshoots the two sides of a thin panel. The
# transverse branches separate material inside the union from a rim
# that stays exposed. Both probes lie on the same side of the panel.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_overlap brep_boolean_return_clearance overlap.r
  --require-distinct-corners --require-connected-fans
  --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8840,85.58,2149.36,1,0,0,2.746291666666,4.691975897455
  --require-interval 8840,86,2148.85,1,0,0,2.086537272135,3.574218750000
  TIMEOUT_SECONDS 90
)

# The planar rim and the curved wall lift the same input edge
# to slightly different endpoints. Keep the connecting side and
# preserve the rational arc on both sides of the short return.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_reach brep_boolean_return_clearance reach.r
  --require-distinct-corners --require-connected-fans
  --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8840,90.9359,2149.9998,1,0,0,3.573760986330,6.347305408394
  --require-interval 8840,90.9361,2149,1,0,0,2.282068139176,3.760557444810
  TIMEOUT_SECONDS 150
)

# Keeping offset panels on their own supports can subdivide the
# return differently. Check the fans and the actual material spans.
# Joining the opposite wall leaves two pairs of almost parallel
# edges. Each pair shares a vertex at one end. The second probe
# crosses a strip only 0.000061 mm wide at the other end.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_anchored brep_boolean_return_clearance anchored.r
  --require-connected-fans --require-distinct-corners --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8800,-81.24798,2119.5,1,0,0,4.765136718750,5.753366029748
  --require-interval 8800,-81.249,2117,1,0,0,4.769199957636,4.769260625595
  TIMEOUT_SECONDS 180
)

# A section follows a trim before crossing a 0.00003148 mm neck.
# The two sides of the cut have different inner wall heights.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_neck brep_boolean_return_clearance neck.r
  --require-distinct-corners --require-connected-fans
  --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8843.5744,90.93599,2140,0,0,1,8.928048570479,10.000246983385
  --require-interval 8843.5741,90.93599,2140,0,0,1,8.735979718648,10.000131031292
  TIMEOUT_SECONDS 240
)

# A narrow return visits the same arrangement node twice. The
# transition across the removed wall and the return must both survive.
# Merging either wall into the panel moves its entry by 0.00003052 mm.
# Probe both walls and the panel to distinguish their support planes.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_splice brep_boolean_return_clearance splice.r
  --require-connected-fans --require-distinct-corners --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8800,214,1867,1,0,0,4.76516723633,6.76512049543
  --require-interval 8800,-214,1867,1,0,0,4.76516723633,6.76512049543
  --require-interval 8800,-81.24798,2119.5,1,0,0,4.765136718750,5.753366029748
  TIMEOUT_SECONDS 90
)
# Both curved walls split the rib at its end. A merged outline
# can cover its concave cut with an opposing interior cap. Check
# the exposed material on both sides and reject folded boundaries.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_partitioned brep_boolean_return_clearance partitioned.r
  --require-connected-fans --require-distinct-corners --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8800,85,2149.1,1,0,0,42.409946289062,44.019285142246
  --require-interval 8800,-85,2149.1,1,0,0,42.409946289062,44.019285142246
  TIMEOUT_SECONDS 120
)

# At the end cap, two distinct crossings reach the same rim less
# than 8 nanometers apart. A bridge between
# them fills the gap on the first ray and shortens the second ray.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_crossing brep_boolean_return_clearance crossing.r
  --require-connected-fans --require-distinct-corners --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8800,81.2479,2118.4,1,0,0,3.731198547,4.765625,4.765861191,4.766113281
  --require-interval 8800,81.248,2118.4,1,0,0,3.731198920,4.765625
  TIMEOUT_SECONDS 180
)

# One end plane carries both an aligned wall and an opposing cap.
# A short return lies inside a second return. At the other corner
# two retained sides share an input edge with different ancestors.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_cap brep_boolean_return_clearance cap.r
  --require-faces 72 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8760,0,2057.4,1,0,0,5.180849609377,5.95703125
  --require-interval 8760,71.5,2057.4,1,0,0,5.180920915325,5.95703125
  --require-interval 8760,71.559886,2056.5042,1,0,0,4.913695596031,5.95703125
  --require-interval 8760,71.559895,2056.5037,1,0,0,4.913546427168,5.957048286667
  TIMEOUT_SECONDS 180
)

# Two separate fans of edges can share a vertex after stitching.
# The two returns pinch at different operations in this chain.
# The folded result passes the volume check even with dense sampling.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_corners brep_boolean_return_clearance corners.r
  --require-distinct-corners --require-connected-fans
  --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8900,-110.31205,2179,1,0,0,18.616611151,21.19140625
  --require-interval 8900,-110.31209,2179,1,0,0,18.616612689,21.191475336
  --require-interval 8800,-81.249,2117,1,0,0,4.769199958,4.769260626
  TIMEOUT_SECONDS 180
)

# The same two joints appear in a flat union after a thin return.
# Attach each recessed insert to its walls before the preceding
# return can split their common cut. Check both junctions.
add_brep_boolean_success_case(
  brep_boolean_return_clearance_joints brep_boolean_return_clearance joints.r
  --require-faces 77 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8800,-81.2479,2118.4,1,0,0,3.731198547,4.765625,4.765952793,4.766113281
  --require-interval 8800,-81.248,2118.4,1,0,0,3.731198920,4.765625
  --require-interval 8760,71.559895,2056.5037,1,0,0,4.913546427168,5.957048286667
  TIMEOUT_SECONDS 180
)

# The straight and curved sides of a thin corner return to within
# 0.00011 mm of each other. Each belongs to a longer edge on a
# different face. Folding them together opens a 0.073 mm trim gap.
add_brep_boolean_fixture(brep_boolean_split_corner)
add_brep_boolean_success_case(
  brep_boolean_split_corner brep_boolean_split_corner corner.r
  --require-distinct-corners --require-connected-fans
  --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
  --require-interval 8920,110.25,2178.96731,1,0,0,1.190948486330,1.191502666697
  --require-interval 8920,110.28,2178.96731,1,0,0,1.190948486330,1.191205384908,1.191406250000,1.191502666697
)

# The walls overlap by about 0.002 mm along X. Across the overlap
# their planes are only 0.0000073 mm apart. Rejecting both strips
# moves the entrance to the inner wall and opens four trim gaps.
add_brep_boolean_fixture(brep_boolean_offset_walls)
add_brep_boolean_success_case(
  brep_boolean_offset_walls brep_boolean_offset_walls overlap.r
  --require-trim-closure --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-material-match --ray-tolerance 0.000005
  --require-interval 11267.0634765625,-600,2461,0,1,0,25.174923089712,26.182491447905,1173.817630621681,1174.825313714209
)

# The shell tapers to a shared edge far below the cut. Both end
# sections are shorter than the ordinary point contact tolerance.
add_brep_boolean_fixture(brep_boolean_tapered_rib)
foreach(order turn recess)
  add_brep_boolean_success_case(
    brep_boolean_tapered_rib_${order} brep_boolean_tapered_rib ${order}.r
    --require-faces 7 --require-trim-closure --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
    --require-interval 8800,0,2000,0,1,0,80.058171621525,80.058177644733
  )
endforeach()

# The recesses start on opposite sides of the bottom plane within
# roundoff. Shoot along the step between their upper faces.
add_brep_boolean_fixture(brep_boolean_planar_step)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_planar_step_${order} brep_boolean_planar_step ${order}.r
    --require-faces 15 --max-trim-gap 0.000001 --check-trim-loops
    --require-material-match --ray-tolerance 0.000005
    --require-interval 0,0,2178.95,1,0,0,8918.474770507812,8921.19140625
  )
endforeach()

# Both unions have a cut across a diagonal within roundoff of a
# corner. In one orientation, removing all the diagonals also gives
# a connected region whose boundary visits the same vertex twice.
add_brep_boolean_fixture(brep_boolean_planar_joint)
foreach(side joint mirror)
  add_brep_boolean_success_case(
    brep_boolean_planar_joint_${side} brep_boolean_planar_joint ${side}.r
    --max-trim-gap 0.000001 --ray-tolerance 0.000005 --require-material-match
  )
endforeach()

# On the rational section in r.tail40, snapping the last 6e-12 of
# the parameter interval moves the endpoint almost 0.0005 mm.
add_brep_boolean_fixture(brep_boolean_oblique_wall)
foreach(order failure swapped)
  add_brep_boolean_success_case(
    brep_boolean_oblique_wall_${order} brep_boolean_oblique_wall ${order}.r
    --require-faces 8 --max-trim-gap 0.000005 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# A clipped wall is already inside its outer cylinder. Check both
# orders, a separately named copy and two clips that remove material.
add_brep_boolean_fixture(brep_boolean_repeated_envelope)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_repeated_envelope_${order} brep_boolean_repeated_envelope ${order}.r
    --require-faces 4 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 --require-interval 10460,0,1910,0,1,0,1439,1440
    TIMEOUT_SECONDS 90
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_repeated_envelope_moved brep_boolean_repeated_envelope moved.r
  --require-faces 4 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 2,0,-1,0,0,1,3,13
)
add_brep_boolean_success_case(
  brep_boolean_repeated_envelope_short brep_boolean_repeated_envelope short.r
  --require-faces 4 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 2,0,-1,0,0,1,1,10
)

# The cylinder cap cuts across the equator of a triaxial ellipsoid.
# Probe the thin wall beside the cap on each side of the seam plane.
add_brep_boolean_fixture(brep_boolean_ellipsoid_section)
# The plane cuts two holes on the same ellipsoid face. One pair of
# cuts lands at smooth joins between trims. At |z| = 450 the material
# starts at the plane. At |z| = 400 it starts on the socket wall.
# All four rays exit through the ellipsoid.
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_section_paired brep_boolean_ellipsoid_section paired.r
  --require-faces 8 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans --require-material-match
  --ray-tolerance 0.000005
  --require-interval -1000,200,450,1,0,0,1000,1268.0973973507691
  --require-interval -1000,-200,-450,1,0,0,1000,1268.0973973507691
  --require-interval -1000,200,-400,1,0,0,1038.8307034637073,1430.818742348506
  --require-interval -1000,-200,400,1,0,0,1038.8307034637073,1430.818742348506
)
# The annular face needs a finer polygon before a sample clears both
# loops. At y = z = 10 the negative X crossings are the two ellipsoids.
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_section_rim brep_boolean_ellipsoid_section rim.r
  --require-faces 4 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -1000,10,10,1,0,0,150.3144072606176,151.315253225275
  TIMEOUT_SECONDS 90
)
# A rounded B axis shifts the unit-sphere coordinate by x * 0.0001
# divided by its squared length. At x = 600 the Y interval has
# midpoint -0.0003 and half length 0.8 * |B|^2 / 200.
# Tightening the ray tolerance below the normalized axis dot product
# must leave the ellipsoid in the prepared source tree.
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_section_rounded brep_boolean_ellipsoid_section rounded.r
  --require-faces 1 --require-trim-closure --require-material-match
  --ray-tolerance 0.00000005 --require-interval 600,-400,0,0,1,0,239.99969999996,559.99970000004
)
foreach(side upper lower)
  if(side STREQUAL "upper")
    set(section_direction 1)
  else()
    set(section_direction -1)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_ellipsoid_section_${side} brep_boolean_ellipsoid_section ${side}.r
    --require-faces 4 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 --require-interval 623.4,0,10,0,${section_direction},0,259,259.9806638109
    TIMEOUT_SECONDS 90
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_section_common brep_boolean_ellipsoid_section common.r
  --require-faces 4 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 610,-600,10,0,1,0,325.45066202521,859
)

# The first clip leaves a band of each ellipsoid. The sloping cut
# crosses the longitude seam of the original surfaces. Probe from
# the cutting plane to the outside of the wall.
add_brep_boolean_fixture(brep_boolean_ellipsoid_band)
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_band_cut brep_boolean_ellipsoid_band clipped.r
  --require-faces 7 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -100,-101.5,0,0,0,1,58.432203389831,61.368424240812
)
# The wedge and box share four planes. In both operand orders the
# ray enters at the sloped side of the wedge and exits the ellipsoid.
foreach(order direct reverse)
  add_brep_boolean_success_case(
    brep_boolean_ellipsoid_band_${order} brep_boolean_ellipsoid_band ${order}.r
    --require-faces 5 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 --require-interval -100,150,224.5,0,-1,0,147.91666666667,154.851385438615
  )
endforeach()

# The oblique section of the extrusion is a single rational span.
# A second clip retains the whole edge, then a subtraction shortens
# it. Both can pass the ray check even with a coarse polygonal edge.
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_band_section brep_boolean_ellipsoid_band section.r
  --require-faces 5 --max-edge-spans 1 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -100,50,0,0,0,1,2,224.953313057522
)
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_band_shorter brep_boolean_ellipsoid_band shorter.r
  --require-faces 7 --max-edge-spans 1 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval -100,50,0,0,0,1,58.432203389831,224.953313057522
)

# A box clips the upper component just beyond its base. The lower
# component survives even if the entire upper layer is lost.
add_brep_boolean_fixture(brep_boolean_clip_layer)
foreach(part layer reverse flush apart narrow)
  set(layer_faces 5)
  set(layer_ray 3,0,-10,0,0,1,4.4,10,12,12.00001)
  if(part MATCHES "^(flush|apart)$")
    set(layer_faces 2)
    set(layer_ray 3,0,-10,0,0,1,4.4,10)
  elseif(part STREQUAL "narrow")
    # An oblique probe crosses 0.0000001 mm of material on a chord
    # long enough for both tracers to distinguish the two hits.
    set(layer_ray -1,0,37.995,200,0,1,1.00001249992,1.00003250017)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_clip_layer_${part} brep_boolean_clip_layer ${part}.r
    --require-faces ${layer_faces} --max-trim-gap 0.000000001
    --check-trim-loops --require-trim-closure --require-connected-fans
    --require-distinct-corners --require-material-match --ray-tolerance 0.000005
    --require-interval ${layer_ray}
  )
endforeach()
unset(layer_faces)
unset(layer_ray)

# A small offset separates the turns of the intersection from the
# end rim. Probe the ellipsoid half an axial radius from its center
# on either side of the rim. The union must include the entire dome.
add_brep_boolean_fixture(brep_boolean_ellipsoid_tip)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_ellipsoid_tip_${order} brep_boolean_ellipsoid_tip ${order}.r
    --require-faces 4 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 --require-interval 5.8006,-10,0.0008,0,1,0,6.535898384862,13.464101615138
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_ellipsoid_tip_common brep_boolean_ellipsoid_tip common.r
  --require-faces 3 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 2.2006,-10,0.0008,0,1,0,6.535898384862,13.464101615138
)

# A spheroid extends 0.000003 mm beyond the tip. Probe below and
# above the turn where a thin second interval of material appears.
# Exercise the split shell, both ends in sequence and the full shell.
foreach(part bow ends full)
  if(part STREQUAL "ends")
    set(near_tip 44.999996944,175.000003056)
    set(past_turn 10.000408164,10.000557009,44.999436991,175.000563009,209.999442991,209.999591836)
  else()
    set(near_tip 44.999996944,209.999999959)
    set(past_turn 10.000408164,10.000557009,44.999436991,209.999591836)
  endif()
  add_brep_boolean_success_case(
    brep_boolean_ellipsoid_tip_${part} brep_boolean_ellipsoid_tip ${part}.r
    --require-material-match --require-trim-closure --check-trim-loops
    --require-distinct-corners --require-connected-fans --ray-tolerance 0.000005
    --require-interval 0,-110,0.001,0,1,0,${near_tip}
    --require-interval 0,-110,0.1,0,1,0,${past_turn}
  )
endforeach()
unset(near_tip)
unset(past_turn)

# A rib divides the annulus between the dome and the sleeve. The
# two lobes at each pole need separate outer loops, even though a
# single loop visiting the pole twice also passes the volume check.
add_brep_boolean_fixture(brep_boolean_touching_loops)
add_brep_boolean_success_case(
  touching_loops_joined brep_boolean_touching_loops joined.r
  TIMEOUT_SECONDS 90
  --require-faces 24 --require-material-match --require-trim-closure
  --check-trim-loops --require-distinct-corners --ray-tolerance 0.000005
  --require-interval -100,119.35,159.2,1,0,0,100,181.086373701135
  --require-interval -100,-119.35,-159.2,1,0,0,100,181.086373701135
)

# Opposing trims on the same ruled wall can fragment into hundreds
# of apparent crossings. A bore interrupts the shared boundary twice.
add_brep_boolean_fixture(brep_boolean_wall_trims)
add_brep_boolean_success_case(
  wall_trims_pair brep_boolean_wall_trims pair.r
  TIMEOUT_SECONDS 120
  --require-faces 9 --require-material-match --require-trim-closure
  --check-trim-loops --require-distinct-corners --ray-tolerance 0.000005
  --require-interval 0,-0.2,1500,1,0,0,1111.728707962199,1113.556840261023
)
foreach(order notched reverse)
  add_brep_boolean_success_case(
    wall_trims_${order} brep_boolean_wall_trims ${order}.r
    TIMEOUT_SECONDS 120
    --require-material-match --require-trim-closure --require-connected-fans
    --check-trim-loops --require-distinct-corners --ray-tolerance 0.000005
    --require-interval 0,-0.2,1500,1,0,0,1111.728707962199,1113.556840261023
    --require-interval 0,-0.2,3300,1,0,0,94.272206216045,95.052202529765
    --require-interval 0,0.2,3310,1,0,0,87.256727116951,89.489057165860
    # Beyond the bore, an internal sheet truncates this chord at X = 82.98744.
    --require-interval 0,-0.28,3320,1,0,0,81.847614332,84.084382159
  )
endforeach()

# Two independently fitted cuts meet at a socket in the same wall.
# Check the short return at the corner and both ends of the bore.
add_brep_boolean_success_case(
  wall_trims_socket brep_boolean_wall_trims socket.r
  TIMEOUT_SECONDS 180
  --require-faces 14 --require-material-match --require-trim-closure
  --check-trim-loops --require-distinct-corners --ray-tolerance 0.000005
  --require-interval 0,13.8,3026.95,1,0,0,271.220512446441,273.475174903420
  --require-interval 0,119,3180,1,0,0,183.540983748186,545.211558968675
)

# This oblique chord passes through the part of the common wall
# where opposing interior faces can cancel both exterior hits.
set(recess_chord 9444.54960267034,1257.8641181171356,1549.821957977939,-0.4549595998787926,0.2500013944285746,-0.8546994005274002,10,12.543457568)

# The two hollow prisms share cutters with each other. Joining
# one to the box first loses a mate on the second. Reverse the
# planar cuts on just one prism and check both original box walls.
add_brep_boolean_fixture(brep_boolean_shared_recess)
foreach(layout joint cross)
  add_brep_boolean_success_case(
    shared_recess_${layout} brep_boolean_shared_recess ${layout}.r
    --require-material-match --require-trim-closure --require-connected-fans
    --check-trim-loops --require-distinct-corners --ray-tolerance 0.000005
    --require-interval 9550,1400,1500,0,0,1,53.7421875,54.7421875,852.7421875,853.7421875
    --require-interval ${recess_chord}
  )
endforeach()

# The return on a clipped circular wall doubles back when the
# short connecting arc collapses. Exercise the original tree and
# the factored joint, including a ray through the thin end wall.
add_brep_boolean_fixture(brep_boolean_folded_return)
foreach(layout source joint)
  add_brep_boolean_success_case(
    folded_return_${layout} brep_boolean_folded_return ${layout}.r
    --require-material-match --require-trim-closure
    --check-trim-loops --require-distinct-corners --require-connected-fans --ray-tolerance 0.000005
    --require-interval 9000,1200,2100,0,1,0,379,380
    --require-interval ${recess_chord}
  )
endforeach()
unset(recess_chord)

# Two long edges cross at the ends of independently clipped
# returns. Sewing the whole edges closes the solid but leaves a
# gap of nearly 0.002 mm. Both orders must keep the thin top cap.
add_brep_boolean_fixture(brep_boolean_crossed_rulings)
foreach(order left right)
  add_brep_boolean_success_case(
    crossed_rulings_${order} brep_boolean_crossed_rulings ${order}.r
    TIMEOUT_SECONDS 120
    --require-faces 13 --require-material-match --require-trim-closure
    --check-trim-loops --require-distinct-corners --ray-tolerance 0.000005
    --require-interval 570,40,3420,0,0,1,16.458371227549,16.458402137986
  )
endforeach()

# The wall has different parameter limits on the two clips. The
# shared strip is an area, and the union spans both end planes.
add_brep_boolean_fixture(brep_boolean_ruled_overlap)
add_brep_boolean_success_case(
  brep_boolean_ruled_overlap_join brep_boolean_ruled_overlap join.r
  --require-faces 11 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 2,1.5,0,0,0,1,1,11
)
# Covering a missed cut with an inverted patch used to give a closed
# eight-face shell. Only the ledge at x < 1.5 reaches z = 7.
add_brep_boolean_success_case(
  brep_boolean_ruled_overlap_cut brep_boolean_ruled_overlap cut.r
  --require-faces 7 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 2,1,0,0,0,1,1,5
)
# Both clips use the same wall. The translated occurrence of lower.s
# in moved.r still limits the bottom of the intersection to z = 3.
add_brep_boolean_success_case(
  brep_boolean_ruled_overlap_clip brep_boolean_ruled_overlap clip.r
  --require-faces 5 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 2,1.5,0,0,0,1,5,7
)
add_brep_boolean_success_case(
  brep_boolean_ruled_overlap_moved brep_boolean_ruled_overlap moved.r
  --require-faces 5 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 2,1.5,0,0,0,1,3,7
)
# The direct union retains three patches of the taper, including the
# common patch. It used to fail and retry with the boxes joined first.
foreach(side join right)
  add_brep_boolean_success_case(
    brep_boolean_ruled_overlap_taper_${side} brep_boolean_ruled_overlap taper_${side}.r
    --require-faces 11 --require-trim-closure --require-material-match
    --ray-tolerance 0.000005 --require-interval 2,1.5,0,0,0,1,1,11
  )
endforeach()
# Joining the boxes first gives the same material with one tapered wall.
add_brep_boolean_success_case(
  brep_boolean_ruled_overlap_taper_factored brep_boolean_ruled_overlap taper_factored.r
  --require-faces 9 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005 --require-interval 2,1.5,0,0,0,1,1,11
)

# The oval is lifted onto nonparallel caps. In the controls the
# side of the clip cuts into the cylinder, or the clips differ.
add_brep_boolean_fixture(brep_boolean_clipped_section)
set(section_components oval side mixed)
set(section_faces 6 8 12)
foreach(component faces IN ZIP_LISTS section_components section_faces)
  add_brep_boolean_success_case(
    brep_boolean_clipped_section_${component} brep_boolean_clipped_section ${component}.r
    --require-faces ${faces} --require-trim-closure --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# A cut just inside the rim leaves a narrow crescent on the cap.  A
# four-face solid missing that crescent can still pass the ray comparison.
add_brep_boolean_fixture(brep_boolean_havoc_crescent)
# Resolving the crossings by both seams can require a second intersection
# and a split of the resulting long edge into matching trim intervals.
# The two ends of a full circuit can map to one vertex. Collapsing it
# as a short connector drags one seam trim across the cylinder.
foreach(component IN ITEMS r.rot147 r.rot447 r.rot247 r.rot347)
  add_brep_boolean_success_case(
    brep_boolean_havoc_crescent_${component} brep_boolean_havoc_crescent ${component}
    TIMEOUT_SECONDS 120 --require-faces 5 --require-trim-closure --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# Nearly coincident corners on the two end planes used to give an
# approximate seven-face intersection or eleven faces in reverse order.
add_brep_boolean_fixture(brep_boolean_oblique_prism)
foreach(order IN ITEMS forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_oblique_prism_${order} brep_boolean_oblique_prism ${order}.r
    --require-faces 10 --max-trim-gap 0.00000001 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# The middle of a curved patch touches the flat end of the other solid.
# Keeping that interior patch left three unmatched edges in one order.
add_brep_boolean_fixture(brep_boolean_tangent_plane)
foreach(order IN ITEMS forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_tangent_plane_${order} brep_boolean_tangent_plane ${order}.r
    --require-faces 7 --max-trim-gap 0.00000001 --require-material-match
    --ray-tolerance 0.000005
  )
endforeach()

# Both unions previously produced valid but displaced solids on retry.
# The first overlap tapers to zero and the second consumes a whole face.
add_brep_boolean_fixture(brep_boolean_havoc_thin_union)
foreach(order IN ITEMS r.wipe1 reverse.r)
  add_brep_boolean_success_case(
    brep_boolean_havoc_wedge_${order} brep_boolean_havoc_thin_union 2_${order}
    --require-faces 12 --require-material-match --ray-tolerance 0.000005
  )
  add_brep_boolean_success_case(
    brep_boolean_havoc_flush_${order} brep_boolean_havoc_thin_union 3_${order}
    --require-faces 11 --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# Each cap is cut by three adjacent faces of the slot.  Both ends of
# each chain meet the same hole and never touch the outside cylinder.
add_brep_boolean_success_fixture(
  brep_boolean_annular_slot --require-faces 8 --require-material-match
)

# Two passes across the rim of an annulus produce four disjoint cuts.
# Linking a tangent generator to one of them used to produce a retraced
# tenth face that passed the solid check but lost material on test rays.
add_brep_boolean_success_fixture(
  brep_boolean_havoc_annular_rim --require-faces 9 --require-material-match
  --ray-tolerance 0.000005
)

# Reduced CSG subtractions from r.bld208 and r.bld308.  The first needs
# unpadded plane intersections.  The second needs both roots of a ruled
# section and a trim strip just wider than the intersection tolerance.
add_brep_boolean_success_fixture(brep_boolean_havoc_planar_bounds)
# Continue through the intersection with the repaired ARB6. Resolve
# the short seam without keeping a two-edge sliver between the planes.
add_brep_boolean_success_case(
  brep_boolean_havoc_short_seam brep_boolean_havoc_planar_bounds intersection.r
  --require-faces 8 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
)
# The other operand of r.bld208 needs the return trim to be checked
# against the complete interval of a subdivided shared boundary.
add_brep_boolean_success_case(
  brep_boolean_havoc_retraced_union brep_boolean_havoc_planar_bounds union.r
  --require-faces 14 --require-material-match
)
# The six original faces, end cap and curved strip must all survive.  A
# seven-face result can pass the ray comparison when the strip is missed.
add_brep_boolean_success_fixture(brep_boolean_havoc_narrow_strip --require-faces 8)
# The next plane crosses the strip on two open sections shorter than
# twice the intersection tolerance.  Both must split the curved face.
add_brep_boolean_success_case(
  brep_boolean_havoc_open_section brep_boolean_havoc_narrow_strip section.r --require-faces 11
)
# The original tree subtracts the same cutter again at this node.
add_brep_boolean_success_case(
  brep_boolean_havoc_repeat_cut brep_boolean_havoc_narrow_strip repeat.r --require-faces 11
)
# Reversing the two cuts in the second operand must not force the
# completed section to be intersected with its own boundaries.
add_brep_boolean_success_case(
  brep_boolean_havoc_reordered_cuts brep_boolean_havoc_narrow_strip reordered.r
  --require-faces 11 --require-material-match
)

# A cut crosses from the outer boundary to a hole on the curved
# cover. Joining the adjacent crossings loses a thin wall at the joint.
add_brep_boolean_success_fixture(
  brep_boolean_havoc_pylon_joint TIMEOUT_SECONDS 120
  --require-faces 32 --require-trim-closure
  --require-material-match --ray-tolerance 0.000005
)

# The three elliptical rims have the same axes but distinct centers.
# Moving a shared endpoint to each face's nearest rim breaks the cut.
add_brep_boolean_fixture(brep_boolean_havoc_blade_joints)
# A repair over the uncut part of the ARB face made an eleven-face
# solid with an internal sheet. The ray near the rim should cross
# the whole blade, including the small extension past the ARB.
foreach(cap IN ITEMS cap201 cap201rev)
  add_brep_boolean_success_case(
    brep_boolean_havoc_blade_${cap} brep_boolean_havoc_blade_joints ${cap}.r
    --require-faces 9 --max-trim-gap 0.000005 --check-trim-loops
    --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005
    --require-interval 12160.761111884276,-475.00068288660566,3047.1931877447983,0.8085242259740766,-0.5877851661811541,-0.02823427757909474,59.999972484846,300.00182246668
  )
endforeach()
# Two arcs cover an elliptical rim. Switching loops at both ends of
# the short section from seam to rim loses a face. The isolated rays
# still agree, but a later union in r.bld101 loses a matching edge.
foreach(order IN ITEMS "" rev)
  add_brep_boolean_success_case(
    brep_boolean_havoc_blade_seam${order} brep_boolean_havoc_blade_joints joint101${order}.r
    --require-faces 9 --max-trim-gap 0.00012 --check-trim-loops
    --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()
# The short section crosses the periodic seam and reaches an ARB rim.
# One operand order lost an edge. The other closed with a gap as long
# as the missing section, which ordinary material sampling missed.
foreach(tip IN ITEMS tip101 tip101rev)
  add_brep_boolean_success_case(
    brep_boolean_havoc_blade_${tip} brep_boolean_havoc_blade_joints ${tip}.r
    --require-faces 8 --max-trim-gap 0.000005 --check-trim-loops
    --require-distinct-corners --require-connected-fans
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()
add_brep_boolean_success_case(
  brep_boolean_havoc_blade_trio101 brep_boolean_havoc_blade_joints trio101.r
  TIMEOUT_SECONDS 60 --require-faces 15 --max-trim-gap 0.00001 --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-material-match --ray-tolerance 0.000005
)
foreach(blade IN ITEMS 201 401)
  add_brep_boolean_success_case(
    brep_boolean_havoc_blade_joint_${blade} brep_boolean_havoc_blade_joints joint${blade}.r
    TIMEOUT_SECONDS 120 --require-faces 10 --require-trim-closure
    --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# A short arc on the first operand shares a rim with the second.
# Its fitted plane alone cannot certify that the interiors are apart.
add_brep_boolean_success_case(
  brep_boolean_havoc_blade_rim brep_boolean_havoc_blade_joints rim401.r
  TIMEOUT_SECONDS 60 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 11767,859,2900,0,0,1,79.5825743328693,244.994499755657
  --require-material-match --ray-tolerance 0.000005
)

# Two tangent lines on the extended side planes of the r.rot28 cutter
# lie outside the actual faces.  Retaining them reverses two edge uses.
add_brep_boolean_success_fixture(
  brep_boolean_havoc_tangent_lines --require-faces 5 --require-material-match --ray-tolerance 0.000005
)

# A short section of the cylinder seam bounds a 0.00125 mm lip.  If
# stitching consumes it the next cutter misses a whole rectangular face.
add_brep_boolean_success_case(
  brep_boolean_havoc_cut_lip brep_boolean_havoc_tangent_lines lip.r
  --require-faces 7 --require-material-match --ray-tolerance 0.000005
)

# Both orders of the union must preserve the extra face and its mates.
foreach(part IN ITEMS forward reverse)
  add_brep_boolean_success_case(
    brep_boolean_havoc_thin_face_${part} brep_boolean_havoc_tangent_lines ${part}.r
    --require-faces 10 --require-material-match --ray-tolerance 0.000005
  )
endforeach()

# An offset ARB4 plane cuts a 40-km planetary-scale spheroid shell within a
# fraction of a millimeter of two trim endpoints.  Model-space tolerances must
# be converted to each face's UV metric while clipping the SSI curves, and the
# assembled trims must retain the certified 3D SSI arcs rather than refitting
# their interiors from revolution-surface UV curves.
set(BREP_BOOLEAN_OFFSET_SPHEROID_ASC
  ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean_offset_spheroid.asc)
set(BREP_BOOLEAN_OFFSET_SPHEROID_DB
  ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_offset_spheroid.g)
add_custom_command(
  OUTPUT ${BREP_BOOLEAN_OFFSET_SPHEROID_DB}
  COMMAND ${CMAKE_COMMAND} -E remove ${BREP_BOOLEAN_OFFSET_SPHEROID_DB}
  COMMAND ${BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER}
    ${BREP_BOOLEAN_ASC_CONVERTER} ${BREP_BOOLEAN_OFFSET_SPHEROID_ASC}
    ${BREP_BOOLEAN_OFFSET_SPHEROID_DB}
  DEPENDS ${BREP_BOOLEAN_ASC_DEPENDENCY}
    ${BREP_BOOLEAN_OFFSET_SPHEROID_ASC}
  VERBATIM
)
add_custom_target(brep_boolean_offset_spheroid_fixture
  DEPENDS ${BREP_BOOLEAN_OFFSET_SPHEROID_DB})
add_dependencies(test_brep_corpus brep_boolean_offset_spheroid_fixture)

brlcad_add_test(
  NAME brep_corpus_offset_spheroid_cut
  COMMAND test_brep_corpus
    --database ${BREP_BOOLEAN_OFFSET_SPHEROID_DB}
    --component offset_spheroid_cut.c
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_offset_spheroid_cut.csv
    --rays 2048
    --timeout-ms 30000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_offset_spheroid_cut PROPERTIES TIMEOUT 45)

brlcad_add_test(
  NAME brep_corpus_armor2_source_edge_partition
  COMMAND test_brep_corpus
    --database ${BREP_BOOLEAN_ARMOR2_DB}
    --component armor2_source_edge_partition.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_armor2_source_edge_partition.csv
    --rays 262144
    --timeout-ms 30000
    --require-semantic-pass
)
set_tests_properties(brep_corpus_armor2_source_edge_partition PROPERTIES TIMEOUT 45)

# Four SSI arcs from two adjacent source faces form a transverse closed loop
# on the cutter's closed surface.  Their input ordering leaves two open chains
# after the ordinary greedy linking pass; the chains must be joined only after
# certifying that their remaining endpoints are opposite representations of
# the same periodic seam point.
set(BREP_BOOLEAN_PERIODIC_CHAIN_ASC
  ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean_periodic_chain.asc)
set(BREP_BOOLEAN_PERIODIC_CHAIN_DB
  ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_periodic_chain.g)
add_custom_command(
  OUTPUT ${BREP_BOOLEAN_PERIODIC_CHAIN_DB}
  COMMAND ${CMAKE_COMMAND} -E remove ${BREP_BOOLEAN_PERIODIC_CHAIN_DB}
  COMMAND ${BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER}
    ${BREP_BOOLEAN_ASC_CONVERTER} ${BREP_BOOLEAN_PERIODIC_CHAIN_ASC}
    ${BREP_BOOLEAN_PERIODIC_CHAIN_DB}
  DEPENDS ${BREP_BOOLEAN_ASC_DEPENDENCY} ${BREP_BOOLEAN_PERIODIC_CHAIN_ASC}
  VERBATIM
)
add_custom_target(brep_boolean_periodic_chain_fixture
  DEPENDS ${BREP_BOOLEAN_PERIODIC_CHAIN_DB})
add_dependencies(test_brep_corpus brep_boolean_periodic_chain_fixture)

brlcad_add_test(
  NAME brep_corpus_periodic_ssi_chain
  COMMAND test_brep_corpus
    --database ${BREP_BOOLEAN_PERIODIC_CHAIN_DB}
    --component rim_tenth_hole
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_periodic_ssi_chain.csv
    --rays 4096
    --timeout-ms 30000
    --require-semantic-pass
)
set_tests_properties(brep_corpus_periodic_ssi_chain PROPERTIES TIMEOUT 45)

# The first union leaves a rectangular inner trimming loop on a closed
# cylinder.  During the second union, each cutter face meets that cylinder in
# two SSI fragments: one on either side of the parameter seam, with the other
# endpoints on the existing inner loop.  Those fragments must be paired with
# the corresponding inner- and outer-loop paths before the annular face can be
# partitioned.
set(BREP_BOOLEAN_PERIODIC_INNER_LOOP_ASC
  ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean_periodic_inner_loop.asc)
set(BREP_BOOLEAN_PERIODIC_INNER_LOOP_DB
  ${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_periodic_inner_loop.g)
add_custom_command(
  OUTPUT ${BREP_BOOLEAN_PERIODIC_INNER_LOOP_DB}
  COMMAND ${CMAKE_COMMAND} -E remove ${BREP_BOOLEAN_PERIODIC_INNER_LOOP_DB}
  COMMAND ${BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER}
    ${BREP_BOOLEAN_ASC_CONVERTER} ${BREP_BOOLEAN_PERIODIC_INNER_LOOP_ASC}
    ${BREP_BOOLEAN_PERIODIC_INNER_LOOP_DB}
  DEPENDS ${BREP_BOOLEAN_ASC_DEPENDENCY}
    ${BREP_BOOLEAN_PERIODIC_INNER_LOOP_ASC}
  VERBATIM
)
add_custom_target(brep_boolean_periodic_inner_loop_fixture
  DEPENDS ${BREP_BOOLEAN_PERIODIC_INNER_LOOP_DB})
add_dependencies(test_brep_corpus
  brep_boolean_periodic_inner_loop_fixture)

brlcad_add_test(
  NAME brep_corpus_periodic_inner_loop_partition
  COMMAND test_brep_corpus
    --database ${BREP_BOOLEAN_PERIODIC_INNER_LOOP_DB}
    --component periodic_inner_loop_union.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_periodic_inner_loop.csv
    --rays 65536 --ray-tolerance 0.000005 --require-material-match
    --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-trim-closure
    --timeout-ms 30000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_periodic_inner_loop_partition
  PROPERTIES TIMEOUT 45)

# The first subtraction leaves inner loops on the two sloped ARB6 faces.  The
# TGC subtraction then produces one open SSI chain on each face whose two
# endpoints lie on the same inner-loop edge.  Those chains must replace the
# corresponding old hole-boundary intervals; treating them as outer-loop cuts
# leaves full source edges opposite partial adjacent-face edges and produces a
# valid but non-solid B-Rep.
brlcad_add_test(
  NAME brep_corpus_inner_loop_subtraction
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/boolean-ops.g
    --component c-a-b
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_inner_loop_subtraction.csv
    --rays 16384
    --timeout-ms 60000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_inner_loop_subtraction PROPERTIES TIMEOUT 75)

brlcad_add_test(
  NAME brep_corpus_semantic_smoke
  COMMAND test_brep_corpus
    --database ${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    --component 00004_non-trivally_disjoint_union.c
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_semantic_smoke.csv
    --rays 2048
    --timeout-ms 30000
    --require-semantic-pass
)
set_tests_properties(brep_corpus_semantic_smoke PROPERTIES TIMEOUT 45)

# This used to stop at the primitive budget. The assembled boundary
# now has over a million faces. Exercise all its trims without building
# another copy and a ray hierarchy. The smaller tile tests check rays.
brlcad_add_test(
  NAME brep_corpus_dsp_no_crash
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/gaia.g
    --component terrain.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_dsp_no_crash.csv
    --geometry-only --require-trim-closure --require-connected-fans
    --require-distinct-corners --require-fidelity approximate
    --timeout-ms 420000
)
set_tests_properties(brep_corpus_dsp_no_crash PROPERTIES RUN_SERIAL TRUE TIMEOUT 435)

brlcad_add_test(
  NAME brep_corpus_revolve_semantics
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/primitives.g
    --component revolve.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_revolve_semantics.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
)
set_tests_properties(brep_corpus_revolve_semantics PROPERTIES TIMEOUT 30)

# A transformed real-world PIPE contains a genuine sub-tolerance bend whose
# direction dot product rounds to -1.  Omitting its tolerance-coincident bend
# face is robust but must be reported as an approximation rather than exact
# conversion.
brlcad_add_test(
  NAME brep_corpus_pipe_sub_tolerance_fidelity
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/bicycle_wheel.g
    --component spki_1_1_1
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_pipe_sub_tolerance_fidelity.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity approximate
)
set_tests_properties(brep_corpus_pipe_sub_tolerance_fidelity PROPERTIES TIMEOUT 30)

# Ordinary representable PIPE bends remain exact; the data-dependent fidelity
# path must not classify every PIPE conversion as approximate.
brlcad_add_test(
  NAME brep_corpus_pipe_exact_fidelity
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/primitives.g
    --component pipe.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_pipe_exact_fidelity.csv
    --rays 4096
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_pipe_exact_fidelity PROPERTIES TIMEOUT 30)

# PART cone roots can lie numerically on a tangent join plane.  The analytic
# shot path must still test both clipped spherical caps; otherwise it emits a
# zero-thickness source partition where the exact B-Rep contains material.
brlcad_add_test(
  NAME brep_corpus_part_tangent_join_semantics
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/primitives.g
    --component part.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_part_tangent_join_semantics.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_part_tangent_join_semantics PROPERTIES TIMEOUT 30)

# EBM extrusion may leave several disconnected OT_SAME loops on each planar
# cap faceuse.  NMG permits that representation, but OpenNURBS requires one
# outer loop per face, so conversion must split the cap into planar faces
# without triangulating it or changing its semantics.
brlcad_add_test(
  NAME brep_corpus_ebm_multi_outer_loop_semantics
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/primitives.g
    --component ebm.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_ebm_multi_outer_loop_semantics.csv
    --rays 8192
    --timeout-ms 15000
    --require-semantic-pass
)
set_tests_properties(brep_corpus_ebm_multi_outer_loop_semantics PROPERTIES TIMEOUT 30)

# A simple planar concave NMG face is directly representable as a trimmed
# planar B-Rep face; triangulation must not be required to preserve either
# topology or ray semantics.
brlcad_add_test(
  NAME brep_corpus_concave_arb_planar_semantics
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/primitives.g
    --component concave_arb.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_concave_arb_planar_semantics.csv
    --rays 32768
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_concave_arb_planar_semantics PROPERTIES TIMEOUT 30)

# This subtraction has a linked face loop containing a model-space
# tolerance-scale arc.  Omitting that arc must also merge its endpoint nodes;
# otherwise the selected arrangement has an artificial open boundary and the
# formerly exact three-ARB result becomes indeterminate.  The coplanar end
# cut also joins within model tolerance but beyond the scalar UV tolerance.
brlcad_add_test(
  NAME brep_corpus_truck_r14_degenerate_arc
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/truck.g
    --component r14
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_truck_r14_degenerate_arc.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_truck_r14_degenerate_arc PROPERTIES TIMEOUT 30)

# The tire tree first intersects periodic surfaces whose independently pulled
# SSI curves leave tolerance-scale endpoint spikes.  A later subtraction then
# reuses those repaired faces: periodic seam assembly must preserve loop vertex
# identity, and the two output uses of each inherited source edge must be mated
# using their source topology plus complete bidirectional curve coverage.
brlcad_add_test(
  NAME brep_corpus_bicycle_rtire_source_edge_provenance
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/bicycle_wheel.g
    --component rtire.r1
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_bicycle_rtire_source_edge_provenance.csv
    --rays 4096
    --timeout-ms 120000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_bicycle_rtire_source_edge_provenance PROPERTIES TIMEOUT 150)

# The two crossing spoke families produce open SSI trims whose adaptive
# pullbacks follow the correct model-space curves with a nonuniform parameter
# speed.  Treat curve-locus agreement, rather than equal normalized
# parameters, as authoritative or the nine real overlaps become
# indeterminate.  The source tree also contains transformed spoke PIPEs with
# genuine but tolerance-coincident bends, so their omission is reported as a
# bounded approximation.
brlcad_add_test(
  NAME brep_corpus_bicycle_spokes_reparameterized_ssi
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/bicycle_wheel.g
    --component spokes.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_bicycle_spokes_reparameterized_ssi.csv
    --rays 4096
    --timeout-ms 120000
    --require-semantic-pass
    --require-fidelity approximate
)
set_tests_properties(brep_corpus_bicycle_spokes_reparameterized_ssi PROPERTIES TIMEOUT 150)

# The ETO bump meets the stepped wheel cylinder along a complete circle.
# Each selected face represents that circle as one closed edge, but the
# cylinder and revolution parameterizations place their topological seams a
# quarter turn apart.  The two boundaries must be split at both seam points
# and mated as ordinary arcs; endpoint-only stitching leaves a valid but open
# shell.
brlcad_add_test(
  NAME brep_corpus_pinewood_outer_wheel_offset_closed_seam
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/pinewood.g
    --component outer-wheel.c_01
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_pinewood_outer_wheel_offset_closed_seam.csv
    --rays 16384
    --timeout-ms 30000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_pinewood_outer_wheel_offset_closed_seam PROPERTIES TIMEOUT 45)

# These ellipsoid/TGC intersections produce full closed SSI events whose two
# parameter curves use different closed-surface seams.  Re-pulling the curves
# independently opens the split loops and silently preserves the full
# ellipsoid instead of the intersection.
foreach(star_component r4 r9)
  brlcad_add_test(
    NAME brep_corpus_star_${star_component}_closed_ssi
    COMMAND test_brep_corpus
      --database ${CMAKE_BINARY_DIR}/share/db/star.g
      --component ${star_component}
      --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_star_${star_component}_closed_ssi.csv
      --rays 16384
      --timeout-ms 15000
      --require-semantic-pass
      --require-fidelity exact
  )
  set_tests_properties(brep_corpus_star_${star_component}_closed_ssi PROPERTIES TIMEOUT 30)
endforeach()

# A TGC's height may point opposite its A/B frame normal.  Such a primitive
# used to produce a valid but inward-oriented B-Rep.  The two end cylinders in
# this union have opposite height directions; mixing their shell orientations
# caused the B-Rep ray path to merge separated partitions and lose material.
brlcad_add_test(
  NAME brep_corpus_havoc_bri5_tgc_orientation
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/havoc.g
    --component r.bri5
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_havoc_bri5_tgc_orientation.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_havoc_bri5_tgc_orientation PROPERTIES TIMEOUT 30)

# Oblique plane sections of closed ruled surfaces.  The thin subtraction
# has relatively few hits even at the larger sample count.
foreach(component ant4 fuse8a)
  brlcad_add_test(
    NAME brep_corpus_havoc_${component}_ruled_section
    COMMAND test_brep_corpus
      --database ${CMAKE_BINARY_DIR}/share/db/havoc.g
      --component r.${component}
      --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_havoc_${component}_ruled_section.csv
      --rays 65536
      --timeout-ms 30000
      --require-semantic-pass
      --require-fidelity exact
  )
  set_tests_properties(brep_corpus_havoc_${component}_ruled_section PROPERTIES TIMEOUT 45)
endforeach()

# General ellipsoids may use a left-handed A/B/C frame.  Its affine reflection
# reverses the NURBS sphere face and must be reflected in the B-Rep topology.
# This scene mixes both handednesses in disconnected unions, where the former
# inward shells caused distinct ray partitions to be paired across empty space.
brlcad_add_test(
  NAME brep_corpus_lgt_all_ell_orientation
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/lgt-test.g
    --component all.g
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_lgt_all_ell_orientation.csv
    --rays 16384
    --timeout-ms 30000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_lgt_all_ell_orientation PROPERTIES TIMEOUT 45)

# The TGC in this nested subtraction begins exactly on an inner planar wall.
# SSI reports the boundary circle twice: one matched model/parameter triplet
# and one lower-quality approximation of the same parameter-space locus.
# Consuming both creates tolerance-scale triangular trim loops and a nonsolid
# result.  Deduplication must retain the better triplet without erasing the
# nearby thin box-shell geometry.
brlcad_add_test(
  NAME brep_corpus_m35_r817_duplicate_closed_ssi
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/m35.g
    --component r817
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_m35_r817_duplicate_closed_ssi.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_m35_r817_duplicate_closed_ssi PROPERTIES TIMEOUT 30)

# The nonplanar s21 must be corrected before preparing either raytracer.
# Comparing the repaired B-Rep to the original ARB fails on endpoint distance.
brlcad_add_test(
  NAME brep_corpus_m35_r21_repaired_arb
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/m35.g
    --component r21
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_m35_r21_repaired_arb.csv
    --rays 16384
    --timeout-ms 30000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_m35_r21_repaired_arb PROPERTIES TIMEOUT 45)

function(add_brep_corpus_case database component case_name faces rays fidelity)
  cmake_parse_arguments(PARSE_ARGV 6 case "AGGREGATE_RAY_CHECK" "TIMEOUT" "")
  set(face_check --require-faces ${faces})
  if(faces STREQUAL "ANY")
    set(face_check "")
  endif()
  set(material_check --require-material-match)
  if(case_AGGREGATE_RAY_CHECK)
    set(material_check "")
  endif()
  if(NOT case_TIMEOUT)
    set(case_TIMEOUT 30)
  endif()
  math(EXPR timeout_ms "${case_TIMEOUT} * 1000")
  math(EXPR test_timeout "${case_TIMEOUT} + 15")
  string(REPLACE "/" "_" test_name "brep_corpus_${database}_${component}_${case_name}")
  brlcad_add_test(
    NAME ${test_name}
    COMMAND test_brep_corpus
      --database ${CMAKE_BINARY_DIR}/share/db/${database}.g
      --component ${component}
      --output ${CMAKE_CURRENT_BINARY_DIR}/${test_name}.csv
      --rays ${rays}
      --timeout-ms ${timeout_ms}
      --require-semantic-pass
      ${material_check}
      --require-fidelity ${fidelity}
      ${face_check}
      ${case_UNPARSED_ARGUMENTS}
  )
  set_tests_properties(${test_name} PROPERTIES TIMEOUT ${test_timeout})
endfunction()

function(add_exact_corpus_test database component case_name faces rays)
  add_brep_corpus_case(${database} ${component} ${case_name} ${faces} ${rays} exact ${ARGN})
endfunction()

# An unmatched section can survive the first pair and fail only after
# another cut. Exercise the original trees as well as the short joints.
function(add_section_test database component faces fidelity)
  add_brep_corpus_case(${database} ${component} paired_sections ${faces} 262144 ${fidelity}
    TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
    --require-distinct-corners --require-connected-fans ${ARGN})
endfunction()

add_section_test(comgeom/ADA073408 r112 10 exact)
add_section_test(comgeom/ADA073408 r120 8 exact)
add_section_test(demo ant.p 10 exact)
add_section_test(photo_holder karton.r 18 exact)

# The taper changes the order of the two support radii along a bar.
# Require the original walls and the clear spaces between the three
# uprights and the two slightly inclined rails in each placement.
foreach(grille IN ITEMS portcullis port1 port2)
  add_section_test(castle ${grille} ANY exact
    --require-interval -100,0,1500,1,0,0,930.0000077,1069.9999923,1530.0000077,1669.9999923,2130.0000077,2269.9999923
    --require-interval 1200,0,-100,0,0,1,929.999955246,1069.999939846,2129.999955246,2269.999939846)
endforeach()

# The CLINE chains have few hits even at this density. Their nominal
# cylinders cross at short elbows and carry the cuts into later bends.
add_section_test(faa/Generic_Twin ELLNFROMHYD1PMPTOHYD3PMP 36 approximate)
add_section_test(faa/Generic_Twin ENG_1_Throtl_To_FADEC_LN 51 approximate)
# The second native throttle line misses one interval seen in both
# the cylinder control and the B-Rep. Keep the aggregate ray check.
add_section_test(faa/Generic_Twin ENG_2_Throtl_To_FADEC_LN 51 approximate AGGREGATE_RAY_CHECK)
add_section_test(faa/Generic_Twin Elec_Stab_Trim_line_Pil 12 approximate)
add_section_test(faa/Generic_Twin Horizontal_stabilator_cable_left 9 approximate)
add_section_test(faa/Generic_Twin Horizontal_stabilator_cable_right 9 approximate)
add_section_test(faa/Generic_Twin L__Elev__Control_Cable 39 approximate)
add_section_test(faa/Generic_Twin L__Elev__Control_Cable_0 30 approximate)
add_section_test(faa/Generic_Twin RMLG__Mechanical_Gear_Release_Cable 18 approximate)
add_section_test(faa/Generic_Twin R__Elev__Control_Cable 30 approximate)
add_section_test(faa/Generic_Twin R__Elev__Control_Cable_0 39 approximate)
add_section_test(faa/Generic_Twin Rght_Ail_Cable_0 24 approximate)
add_section_test(faa/Generic_Twin Rght_Ail_Cable_2 12 approximate)
add_section_test(faa/Generic_Twin Rght_Spoiler_Cable_0 12 approximate)

# Ray 154815 misses both ellipsoid trims. The singular boundaries
# collapse to poles far from either hit on the underlying surfaces.
add_exact_corpus_test(demo ant singular_boundary 10 262144 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# Each pipe end has two planar patches. The inner arc crosses the
# seam on just one side. A diagonal shot through each miter should
# see one continuous wall across the joint.
add_exact_corpus_test(toyjeep detail_ws.r1 mitered_pipes 62 262144 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 809.625,-289,493.95,0,1,-1,24.11338014465918,32.45516235026462
  --require-interval 809.625,289,493.95,0,-1,-1,24.11338014465918,32.45516235026462)

# A cut crosses eight sections between rim contacts. Removing the
# shorter arms at two interior junctions left the fill shell open.
add_exact_corpus_test(goliath FILL.r connected_sections 150 262144 TIMEOUT 600
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# Two chords end on the same closed section of the inner spheroid.
# Sewing across the space between them produced a six-face shell
# with a 0.03038 mm trim gap. Check both lobes in a single shot.
add_exact_corpus_test(star r61 section_chords 7 262144 TIMEOUT 120
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 5500,0,1780,1,0,0,81.30131419,129.50544131,427.49455869,475.69868581)

# The parabolic slot crosses several revolved faces. Retaining the
# entire cutter box on each child exhausted surface subdivision.
add_exact_corpus_test(chess/bishop bishop.r parabolic_slot 26 262144 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# The infinite cutting plane leaves a finite shell. The sampling
# sphere must enclose the evaluated region, including its flat rim.
add_exact_corpus_test(cube cloud.r.bak bounded_halfspace 3 16384
  --ray-tolerance 0.000005 --require-trim-closure)

# Five adjacent spokes leave the central hole tangent to their
# ends. Retain its rim while clipping the hub around the bosses.
add_section_test(pinewood wheel1.r 45 exact)
add_section_test(pinewood wheel2.r 45 approximate)
add_section_test(pinewood wheel4.r 45 approximate)
add_exact_corpus_test(pinewood wheel3.r hub_contacts 45 65536 TIMEOUT 150
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# The tilted pipe cap cuts a spheroid around one pole. The probe
# crosses a short material span between the annulus and the cavity.
add_exact_corpus_test(traffic_light overlight_base.r polar_section 8 65536 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 5100,2200,-78,0,1,0,116.543468344,215.622975136,234.025546807,234.242511561,745.757488439,863.456531656)

# The first union cuts the pipe rim into arcs. Its tangent contact
# with the ball must still use the common equator and seam.
add_exact_corpus_test(traffic_light post.r sphere_rim 26 65536 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 5150,30,-200,0,0,1,53.0541563560,57.6771074306,64.3890378535,135.6109621465,142.3228925694,146.9458436440)

# Named subassemblies hide the planar operands. Use a common subdivision
# through repeated unions, including the narrow cuts in the walkway.
add_exact_corpus_test(castle tower nested_polyhedra 206 16384
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)
add_exact_corpus_test(castle wall repeated_polyhedra 249 16384
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# Joining the taper to the tube first fragments a rim shared with
# the spheroid. Check the exact retry and a vertical chord halfway
# out from the taper axis, clear of the tube.
add_exact_corpus_test(annual_gift_man head.r1 polar_rim 34 262144 TIMEOUT 180
  --ray-tolerance 0.000005 --max-trim-gap 0.00005 --require-trim-closure
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval -8.255,10.16,500,0,0,1,40.600738685968814,83.35333333333332
)

# The long spheroids touch end to end. A section through the lower
# pair must retain two separate chords on opposite sides of the gap.
add_exact_corpus_test(woodsman limbs.r tangent_poles 9 65536 TIMEOUT 90
  --ray-tolerance 0.000005 --max-trim-gap 0.0001 --require-trim-closure
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval -2,-4.4,0,1,0,0,1.10000000684567,1.89999999315433,2.10000000684567,2.89999999315433
)

# Both the head and body share the side cuts across their parts.
# Check the neck where the two assemblies meet and the wider body.
add_exact_corpus_test(chess/knight knight.r shared_sides 52 65536 TIMEOUT 360
  --ray-tolerance 0.000005 --max-trim-gap 0.0001 --require-trim-closure
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval -50,4,80,1,0,0,44.19042266047427,55.80957733952573
  --require-interval -50,4,55,1,0,0,42.19979504347469,57.80020495652531
)

# Resolving crossings near the ends of the arch trims can subdivide
# the wall differently. Check both cap clearances, the flush pillars
# and the keystone independently of those partitions.
add_exact_corpus_test(castle gshaft flush_supports ANY 65536 TIMEOUT 150
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 1400,4400,-1,0,0,1,1,3001.000045,3001.00005542635,7001
  --require-interval 4200,5400,-1,0,0,1,1,3001.000045,3001.00005542635,7001
  --require-interval 1400,0,2900,0,1,0,3000,6800
  --require-interval 4200,0,2900,0,1,0,3000,6800
  --require-interval 2900,0,4900,0,1,0,3000,6800.00193655778)

# Joining the grilles before completing the masonry split the
# supports under the pillars. Check both pillars and both grilles.
brlcad_add_test(
  NAME brep_corpus_castle_gatehouse
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/castle.g
    --component gatehouse
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_castle_gatehouse.csv
    --rays 65536 --timeout-ms 300000 --ray-tolerance 0.000005
    --require-semantic-pass --require-material-match --require-fidelity exact
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-interval 1500,0,2200,0,1,0,3100,6700
    --require-interval 4350,0,2200,0,1,0,3100,6700
    --require-interval 2900,0,2200,0,1,0,3530.0000153,3669.9999847,6130.0000153,6269.9999847
)
set_tests_properties(brep_corpus_castle_gatehouse PROPERTIES TIMEOUT 315)

# Assemble the towers, walls and floor before joining the gatehouse.
# The nested gatehouse still needs its own planar group and local
# grille cuts. The back wall has a window whose sill is at 2200.
# Probe both grilles on either side of the sill, then both pillars,
# the cap and the step where the base meets the short wall.
brlcad_add_test(
  NAME brep_corpus_castle_assembly
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/castle.g
    --component castle
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_castle_assembly.csv
    --rays 65536 --timeout-ms 600000 --ray-tolerance 0.000005
    --require-semantic-pass --require-material-match --require-fidelity exact
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-interval 8900,-2000,2199,0,1,0,4430.0000153,4569.9999847,7030.0000153,7169.9999847,16449.9993796901,16849.9995016901
    --require-interval 8900,-2000,2201,0,1,0,4430.0000153,4569.9999847,7030.0000153,7169.9999847
    --require-interval 7500,-2000,2200,0,1,0,4000,7600,16449.9992572982,16849.9993792982
    --require-interval 10350,-2000,2200,0,1,0,4000,7600,16449.9995064532,16849.9996284532
    --require-interval 10500,-2000,2999,0,1,0,3900,7700,16449.9995195666,16849.9996415666
    --require-interval 10500,-2000,3001,0,1,0,4000.0001836315,7599.9966121663,16449.9995195666,16849.9996415666
    --require-interval 11100,-2000,799,0,1,0,1700,17649.9996940203
    --require-interval 11100,-2000,801,0,1,0,4550,17249.9996940203
)
set_tests_properties(brep_corpus_castle_assembly PROPERTIES TIMEOUT 615)

# A prior cut trims the cylinder at the opposite end. The first torus
# overlaps its wall by about 0.0000003 mm. The second fits inside the
# annulus with clearance on both sides.
foreach(component r.tank8 r.tank9)
  add_exact_corpus_test(tank_car ${component} rounded_lip 10 262144
    --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
    --require-distinct-corners --require-connected-fans)
endforeach()

# A bore crosses two walls with different private cuts. It is
# tangent to a third member. Probe the two drilled walls and
# require separate edge fans at the tangent point. The flush joint
# must not introduce an isolated pair of coincident planar faces.
# The transverse chords cross the shared patch at X = 790.575
# and the exposed wall beyond it. Triangulation can split the faces.
add_exact_corpus_test(toyjeep chassis_jeep.r shared_bore ANY 65536 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 0,270,360,1,0,0,466.725,490.973318508,688.975,793.75,835.025,838.2,1104.9,1108.075
  --require-interval 0,300,360,1,0,0,773.403992352,776.967378157,790.575,793.75,1104.9,1108.075
  --require-interval 836,88.9,0,0,0,1,152.4,377.825,390.525,457.2
  --require-interval 859,88.9,0,0,0,1,247.65,377.825,390.525,393.7)

# A tangent cylindrical cut shares the long bottom face with a
# separate cut at the rear. Probe one micron above the tangency
# and farther up the arc. Also check the transformed assembly.
add_exact_corpus_test(galileo body remote_cuts 55 65536 TIMEOUT 90
  --ray-tolerance 0.00000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 8800,8000,10000.001,0,1,0,1997.60000020833,6540.0005625
  --require-interval 8800,8000,10040,0,1,0,1521.66957027594,6562.5)
add_exact_corpus_test(galileo Shuttle remote_cuts 101 16384 TIMEOUT 120
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# The end sleeves project less than a millionth of a millimeter
# below the plate. Probe the blind bore, the side walls and all
# six intervals across the three projecting rims.
add_exact_corpus_test(tank_car r.frm1 bored_frame 68 65536 TIMEOUT 90
  --ray-tolerance 0.00000005 --max-trim-gap 0.00000005
  --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 0,0,13,0,0,1,5.01666259766,5.76666355133
  --require-interval 0,2.5,13,0,0,1,1.76666259766,5.76666259766
  --require-interval 41.5,-4,15,0,1,0,1,2.699999809265,5.300000190735,7
  --require-interval 41.5,-4,16,0,1,0,1.75,2.699999809265,5.300000190735,6.25
  --require-interval -50,0,14.76666307449,1,0,0,6.25,7.199999809265,9.800000190735,10.75,47.25,48,52,52.75,89.25,90.199999809265,92.800000190735,93.75)

# Both sleeves almost share the cap planes of the three plates
# pierced by their bores. Check the two openings and the strip
# between them in both orientations.
foreach(component IN ITEMS r.lad1 rt_r.lad1)
  if(component STREQUAL "r.lad1")
    set(section_y 13.61)
  else()
    set(section_y -13.61)
  endif()
  set(test_name brep_corpus_tank_car_${component}_flush_sleeves)
  brlcad_add_test(
    NAME ${test_name}
    COMMAND test_brep_corpus
      --database ${CMAKE_BINARY_DIR}/share/db/tank_car.g
      --component ${component}
      --output ${CMAKE_CURRENT_BINARY_DIR}/${test_name}.csv
      --rays 65536 --timeout-ms 90000 --ray-tolerance 0.000005
      --require-semantic-pass --require-material-match --require-fidelity approximate
      --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
      --max-trim-gap 0.00000005
      --require-interval -4,${section_y},37.52,1,0,0,1,1.35002359937,2.64997640063,5.35002359937,6.64997640063,7
  )
  set_tests_properties(${test_name} PROPERTIES TIMEOUT 105)
endforeach()

# Each spoke spans the width of the hub wall. The seven additional
# faces separate loops formerly touching both rims at 14 vertices.
# Check the thickness of the first spoke as well as the partition.
add_exact_corpus_test(tank_car r.val4 seam_return 25 65536 TIMEOUT 120
  --ray-tolerance 0.000005 --max-trim-gap 0.000005
  --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 70,-6.33582878113,30.9116549492,1,0,0,1.40400695801,1.90400695801)

# A long union of individually cut parts has no common tool.
add_exact_corpus_test(tank_car r.sys1 balanced_union 46 65536 TIMEOUT 120
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# The hub, spokes and pins all stop on one oblate spheroid.
# Probe the shared cut and the three different upper surfaces.
add_exact_corpus_test(tank_car r.tank10 common_tool 33 65536 TIMEOUT 120
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 0.2,0.1,50,0,0,1,2.74713217,4.76679993
  --require-interval 1,-1.75,50,0,0,1,2.70865234,4.51680946
  --require-interval 1.5,-2.55,50,0,0,1,2.66253526,5.76679993)

# Moving the entire assembly erases a short crossing between the
# lower ring and its first mask, even when the post joints close.
brlcad_add_test(
  NAME brep_corpus_photo_holder_keret_shared_masks
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/photo_holder.g
    --component keret.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_photo_holder_keret_shared_masks.csv
    --rays 262144 --timeout-ms 180000 --ray-tolerance 0.000005
    --require-semantic-pass --require-material-match --require-fidelity approximate
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-faces 13
    --require-interval -141.18721358660633,-61.89207798990919,21.8942027669282,-0.1726866855837592,0.854827928764694,-0.4893347737755402,1,1.000154895081721
)
set_tests_properties(brep_corpus_photo_holder_keret_shared_masks PROPERTIES TIMEOUT 195)

# Each ball bridges the gap from one rail to the curved tube. Shoot
# diagonally through the exposed sector so both endpoints stay on
# the original walls and the entire interval must remain continuous.
brlcad_add_test(
  NAME brep_corpus_tank_car_r.tank11_corner_spheres
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/tank_car.g
    --component r.tank11
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_tank_car_r.tank11_corner_spheres.csv
    --rays 262144 --timeout-ms 120000 --ray-tolerance 0.000005
    --require-semantic-pass --require-material-match --require-fidelity approximate
    --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
    --require-faces 22
    --require-interval -4.026831817627,-9.088794326782,50.04679992676,1,-1,0,0.14793131216,0.40902938902
    --require-interval -4.026831817627,9.088794326782,50.04679992676,1,1,0,0.14794067318,0.40902938902
    --require-interval 4.026831817627,-9.088794326782,50.04679992676,-1,-1,0,0.14793131216,0.40902938902
    --require-interval 4.026831817627,9.088794326782,50.04679992676,-1,1,0,0.14794067318,0.40902938902
)
set_tests_properties(brep_corpus_tank_car_r.tank11_corner_spheres PROPERTIES TIMEOUT 135)

# A plate and an elliptical lug share the first bore. The second
# bore only cuts the plate and its extension. Probe all three spans
# through the lug and the continuous bar across the planar joint.
add_exact_corpus_test(tank_car r.sus3 shared_bore 62 65536 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 40,0.75,12,1,0,0,8.04130138,10.20123655,12.25456605,15.95924793,17.79931276,21.00027466
  --require-interval 60,0.5,13,1,0,0,5.00027466,13.00027466)
add_exact_corpus_test(tank_car br.sus3 shared_bore 62 65536 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval -40,0.75,12,-1,0,0,8.04023327,10.20016844,12.25349793,15.95817982,17.79824465,20.99920654
  --require-interval -60,0.5,13,-1,0,0,4.99920654,12.99920654)

# Explicitly requested air regions have geometry on both sides of the
# comparison.  Default ray prep used to discard the CSG reference.
add_exact_corpus_test(m35 r11 air 6 16384 --require-trim-closure)

# The long cylinder's seam crosses two disjoint branches of the cut.
add_exact_corpus_test(m35 r86 separate_branches 6 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The companion tube wall has four slightly curved cuts across its end ring.
add_exact_corpus_test(m35 r85 curved_cap_intervals 13 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The first planar subtraction leaves a 0.000061 mm end wall. Keep it
# through the later cylinder cuts and test at a distance that resolves it.
add_exact_corpus_test(m35 r523 thin_end_wall 41 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Cutting s828 before s826 left a step only 0.000046 mm high. The
# fallback lost a thin end wall. The ray halfway between the caps
# also detects losing the step when combining the two cutters.
add_exact_corpus_test(m35 r175 shallow_cap_step 23 65536
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 1800,292,777.87497711185,1,0,0,97.532993312066,128.139404297
)

# The side plane cuts a small cap off a half ellipsoid. Its sample
# lies 0.000080 mm inside the surface, within the section tolerance.
add_exact_corpus_test(m35 r403 shallow_spheroid_cap 3 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The inner circular trim must agree with the rim between quadrant
# endpoints. Unit weights enlarged the hole and lost 76 intervals.
add_exact_corpus_test(m35 r266 spherical_shell_rim 3 16384 --ray-tolerance 0.000005 --require-trim-closure)

# The end planes cut shallow ovals across a torus seam. The old
# projection spanned the oval with a chord outside the tube.
add_exact_corpus_test(m35 r484 shallow_torus_cut 6 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r485 shallow_torus_cut 5 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Omitting a crescent between the end rim and the side cut leaves
# an unmatched pair of arcs with exactly the same endpoints.
add_exact_corpus_test(m35 r121 crescent_parity 11 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# On ray 4986 a distant polyline on the same face kept an unrelated
# near miss eligible for crack recovery, adding 3.31 mm of material.
add_exact_corpus_test(havoc r.side1 polyline_boundary 122 65536 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# Trim classification must keep the narrow sides in each orientation.
add_exact_corpus_test(havoc r.rot38 curved_trim_parity 24 65536 --ray-tolerance 0.000005 --require-trim-closure)
# Probe the thin exposed strips along the cutter rim. Each is over
# 108 mm long but less than 0.00018 mm wide.
add_exact_corpus_test(havoc r.rot138 curved_trim_parity 24 65536
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 11553.4557994911,-354.710267083893,3108.42489596585,-0.308829085565363,-0.951056406842796,0.0107845682403475,1,178.63200399
)
add_exact_corpus_test(havoc r.rot438 curved_trim_parity 23 65536
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 11860.4630447864,455.489327393747,3012.65207131057,-0.308828745977022,0.951056517300791,0.0107845518196578,1,178.63215734
)
# One of two cuts from rim to hole turns around the cutter's edge.
# At 0.000005 mm the comparison filters thin intervals on this model.
add_exact_corpus_test(havoc r.rot238 annular_turn 23 65536 --ray-tolerance 0.0000005 --require-trim-closure)
# The section runs within 0.000025 mm of an edge on one operand.
# The adjoining faces have no common corner to guide refinement.
add_exact_corpus_test(havoc r.rot338 narrow_planar_strip 24 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The shared circular section is open on the wall. The corresponding
# plane-plane cut has to close the exposed half of each cap.
foreach(component IN ITEMS r.rot148 r.rot448)
  add_exact_corpus_test(havoc ${component} crossing_caps 21 16384 --ray-tolerance 0.000005 --require-trim-closure)
endforeach()
add_exact_corpus_test(havoc r.rot248 crossing_caps 24 16384 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc r.rot348 crossing_caps 22 16384 --ray-tolerance 0.000005 --require-trim-closure)

# The seam on the inner wall is cut within a few billionths of
# its end parameter. Both caps must survive the subsequent cut.
foreach(component IN ITEMS l_r.lgear1 r_r.lgear1)
  add_exact_corpus_test(havoc ${component} crossing_caps 8 262144 --ray-tolerance 0.000005 --require-trim-closure)
endforeach()

# A closed section uses one vertex at both ends. The bore also
# leaves a narrow annular strip across the torus seam.
add_exact_corpus_test(m35 r828 closed_seam 7 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# The opposite rim of the cylinder is already attached to a shoulder.
# Later unions intersect both the shortened wall and the spheroid.
foreach(side l r)
  add_exact_corpus_test(havoc ${side}_r.lgear9 coaxial_cap 16 16384 TIMEOUT 120 --ray-tolerance 0.000005 --require-trim-closure)
endforeach()

# Repeated cuts reuse parts of the same torus and sphere with
# different profile intervals. The last union needs whole circular
# edges from the existing faces as well as the new intersections.
foreach(side l r)
  add_exact_corpus_test(havoc ${side}_r.lgear12 wheel_rim 14 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)
endforeach()
add_exact_corpus_test(havoc t_r.lgear12 wheel_rim 26 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# The final union rediscovers four offset torus sections from
# earlier cuts. The same splines occur in both orientations.
add_exact_corpus_test(havoc l_r.lgear14 repeated_sections 40 16384 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc r_r.lgear14 repeated_sections 41 16384 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc t_r.lgear14 repeated_sections 45 16384 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# The clipped cylinder and its parallel cutter meet along two
# straight rulings. Surface subdivision exhausted its work limit.
add_exact_corpus_test(m35 r1074 parallel_rulings 7 16384 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r1087 parallel_rulings 8 16384 --ray-tolerance 0.000005 --require-trim-closure)

# Nested, slightly offset tori previously exhausted the surface
# intersection budget after the outer wall was clipped.
add_exact_corpus_test(m35 r79 nested_tori 7 16384 --ray-tolerance 0.000005 --require-trim-closure)

# Three curved rims stop short of corners already located by the
# side trims and adjoining sections. The largest gap is 0.0186 mm.
add_exact_corpus_test(m35 r70 continued_rim 12 16384 TIMEOUT 240 --ray-tolerance 0.000005 --require-trim-closure)

# A grazing plane crosses the short cylinder wall twice. Continue
# both lines onto the shortened torus profiles on either side.
add_exact_corpus_test(m35 r452 clipped_tire 11 16384 TIMEOUT 120 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r463 clipped_tire 14 16384 TIMEOUT 120 --ray-tolerance 0.000005 --require-trim-closure)

# An earlier cut removed part of the profile. Intersect the remaining
# strip obliquely, then exercise a separate case with one full ruling
# at the new boundary and another inside the strip.
add_exact_corpus_test(m35 r468 oblique_strip 7 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r1070 boundary_ruling 12 65536
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval -1773.682035,227,904.5,0,-1,0,25.324005,49.940927
)

# Contact on a common planar mask keeps the exterior patches on each
# side of the cut. Check the additional seams at intersection precision.
function(add_havoc_rotor_contact component case_name faces rays)
  add_exact_corpus_test(havoc ${component} ${case_name} ${faces} ${rays}
    --ray-tolerance 0.000005 --max-trim-gap 0.0001 --require-trim-closure
    --check-trim-loops --require-distinct-corners --require-connected-fans
    ${ARGN}
  )
endfunction()

# An oblique section touches the rail at the join of two arcs.
# On both rotors the bore reaches the rim at two vertices. Its two
# neighboring patches must be separate faces to avoid a pinched hole.
# Offset the ray 6 mm from the bore centers for 16 mm chords,
# and 24 mm from the round end's axis for a 32 mm half chord.
add_havoc_rotor_contact(3_r.trot1 tangent_rail ANY 16384 TIMEOUT 180
  --require-interval 800,-824,3076,1,0,0,110,132,148,172,188,242)

# The supporting line must meet the curved trim at one endpoint.
# Enter through the flat wall and exit on the bore at x = 930.
add_havoc_rotor_contact(1_r.trot1 trim_endpoint ANY 16384 TIMEOUT 180
  --require-interval 800,-824,3716,1,0,0,78,132,148,172,188,210
  --require-interval 912,-880,3710,9,40,0,41,82)

# A boss tangent to opposite sides divides the base cap into two
# faces. Check both orders, a subsequent union and a clear rim.
add_brep_boolean_fixture(brep_boolean_tangent_boss)
foreach(layout boss flip pin inset)
  set(boss_faces 9)
  if(layout STREQUAL "pin")
    set(boss_faces 11)
  elseif(layout STREQUAL "inset")
    set(boss_faces 8)
  endif()
  add_brep_boolean_success_case(
    tangent_boss_${layout} brep_boolean_tangent_boss ${layout}.r
    --require-faces ${boss_faces} --require-material-match --require-trim-closure
    --check-trim-loops --require-distinct-corners --require-connected-fans
  )
endforeach()
unset(boss_faces)

# Cutting each branch of the joint independently produced hundreds
# of fragments along the same bore. The tilted joint needs one of
# the bores left on each branch until the pieces are joined.
foreach(component IN ITEMS 1_r.trot10 3_r.trot10)
  add_exact_corpus_test(havoc ${component} shared_bores 43 65536 TIMEOUT 120
    --ray-tolerance 0.000005 --max-trim-gap 0.000001
    --check-trim-loops --require-distinct-corners --require-connected-fans)
endforeach()
# A coarse split translated the sides of the cut and lost two narrow
# end faces on the bore. Even 262144 sampled rays missed both losses.
# On other builds check the two axial intervals before judging a
# different partition of the rim by face count alone.
add_exact_corpus_test(havoc 2_r.trot10 shared_bores 59 65536 TIMEOUT 300
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 1074.2593314112644,-586.75,3652.7638930950375,0.6052941089511946,0,-0.7960019105937997,100,180.000077574
  --require-interval 1074.2593240937838,-677.25,3652.7638875306934,0.6052941089511946,0,-0.7960019105937997,100,180.000076261)
# Four sections retrace sampled edges of the same bore. Clipping
# each sample separately generated hundreds of apparent crossings.
# The old 56-face result also lost a narrow return at each end.
# Probe both strips halfway across their 0.000099 mm width.
add_exact_corpus_test(havoc 4_r.trot10 shared_bores ANY 65536 TIMEOUT 300
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 864.8115329254995,-677.25,3267.3658820211585,-0.7960019804663945,0,-0.6052940170640859,100,192.360634093422
  --require-interval 864.8115329254995,-586.75,3267.3658820211585,-0.7960019804663945,0,-0.6052940170640859,100,192.360634093422)

# Several edges belong to the same pair of faces. Only one can
# join the two sections on each side of the cylindrical wall.
foreach(region r68 r72)
  add_exact_corpus_test(m35 ${region} shared_rim 12 16384 TIMEOUT 240 --ray-tolerance 0.000005 --require-trim-closure)
endforeach()
# Refinement used to leave 5,520 chords on one edge. Readers checking
# every span against the rest of the wire spent minutes on this solid.
add_exact_corpus_test(m35 r74 shared_rim 12 16384 TIMEOUT 240
  --ray-tolerance 0.000005 --require-trim-closure --max-edge-spans 1024)

# The cutter end plane crosses the center of the cap. Both the through
# bore and the short flared cut used to lose the surrounding face.
add_exact_corpus_test(m35 r481 tilted_bore 5 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r1010 tilted_flare 7 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Rotating the circular taper's seam away from the adjoining cylinder
# previously left the subtraction open at their common rim.
add_exact_corpus_test(m35 r1007 taper_seam 4 65536 --ray-tolerance 0.000005 --require-trim-closure)

# A coarser section leaves the endpoints of the bend 0.0374 mm apart.
add_exact_corpus_test(m35 r1008 trim_gap 6 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# These solids passed the interval comparison with endpoint gaps
# of 0.00134 and 0.00489 mm respectively. Absorbing the repeated
# operand before cutting r.rot228 removes a shared edge and reduces
# the worst gap from 0.000166 mm to within the ray tolerance.
add_exact_corpus_test(havoc r.rot228 trim_gap 27 16384 TIMEOUT 90 --ray-tolerance 0.000005 --max-trim-gap 0.000005)
# The clipping planes leave a 0.000216 mm slot. Its end wall was
# missing in the twelve-face result. Follow the slot to the wall
# at x = 11721.59375 and exit through the sheet at y = -2437.5.
add_exact_corpus_test(
  havoc rt_r.pyl5 trim_gap 13 16384 TIMEOUT 120 --ray-tolerance 0.000005 --max-trim-gap 0.00005
  --require-interval 11721.84375,-2437,1271.9201,-1,-1,-0.21383955,0.3575723138,0.7151446275
)

# The two wall planes cross at a shallow angle. The cap must
# close at the same junction as the walls after the final union.
add_exact_corpus_test(havoc lt_r.pyl5 wall_junction 12 65536 TIMEOUT 120
  --ray-tolerance 0.000005 --max-trim-gap 0.00005)

# Join the common wall only once before boring the two end sleeves.
# The second connector extends beyond a cap away from the bore.
add_exact_corpus_test(havoc r.trot46 joined_sleeves 9 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc r.trot49 joined_sleeves 9 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Each cap must retain the same line and arc partition. The first
# pair has a small three-edge hole that sparse rays alone can miss.
foreach(component IN ITEMS r.glass5 r.glass6)
  add_exact_corpus_test(havoc ${component} clipped_section 24 65536 --ray-tolerance 0.000005 --require-trim-closure)
endforeach()
foreach(component IN ITEMS r.glass7 r.glass8)
  add_exact_corpus_test(havoc ${component} clipped_section 22 65536 --ray-tolerance 0.000005 --require-trim-closure)
endforeach()

# The projected radii of two crossing extrusions differ by less
# than four millionths of a millimeter. Joining by proximity swaps
# the two branches at a turn and leaves unmatched edges.
add_exact_corpus_test(m35 r488 crossing_extrusions 11 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)
# Ray 43868 misses the cutter on both sides. The source and four
# successive tessellations agree. UV proximity alone used to turn
# the misses into a material interval nearly 17 mm long.
add_exact_corpus_test(m35 r489 crossing_extrusions 5 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)
# The projected turns are 0.000116 mm apart, within the overlap
# tolerance even though a point on one does not lie on the other.
add_exact_corpus_test(m35 r1022 crossing_extrusions 15 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)
# The projected turns are about 0.000029 mm apart. Refinement used
# to switch solvers and leave two edges without compatible mates.
add_exact_corpus_test(m35 r927 refined_extrusions 14 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# A nearly isoparametric lift shortens two connectors by a factor
# of ten. Both vertices must survive this cut and the following one.
add_exact_corpus_test(m35 r939 short_connectors 11 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# A geometrically straight quartic section joins two curved turns
# on the cap. Suppressing its short chord leaves both turns open.
add_exact_corpus_test(m35 r928 short_secants 9 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# Each final subtraction previously left an unpaired open section.
add_exact_corpus_test(m35 r1012 refined_subtraction 7 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r271 refined_subtraction 19 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r306 refined_subtraction 20 65536 --ray-tolerance 0.000005 --require-trim-closure)

add_exact_corpus_test(m35 r444 opposing_bores 6 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The approximate result of an intermediate intersection added
# 55 extraneous intervals on the standard 16,384-ray sample.
add_exact_corpus_test(m35 r443 refined_intersection 10 65536 TIMEOUT 60 --ray-tolerance 0.000005 --require-trim-closure)

# The intersection stops on the end of the ruled surface. Snapping
# the planar trace to a second trim moved it by 0.0023 mm.
add_exact_corpus_test(m35 r163 nearby_trim 4 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Fitted cuts close to two oblique cap rims need refinement when
# alignment leaves a section without a mate on the adjacent face.
add_exact_corpus_test(m35 r1099 oblique_cap_rims 3 262144 --ray-tolerance 0.000005 --require-trim-closure)

# Two transverse planes meet near the tip of a narrow crescent. Dropping
# it leaves a closed approximation that misses 13 of 287 ray intervals.
add_exact_corpus_test(m35 r147 transverse_crescent 10 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# Thin disconnected wall sections must retain both sides of the cut,
# including a rim shorter than the standard raytracing distance tolerance.
add_exact_corpus_test(havoc r.wind5 planar_sections 18 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The cutters s.wind1 and s.wind2 meet at Z = 1470 without sharing
# vertices. Grouping them by bounds alone exhausts the Boolean budget.
# The last union splits both sides of a seam at different points and
# leaves a narrow triangular opening. Check the fitted trim endpoints
# more tightly than the width of that opening. Two extra B-Rep ray
# intervals remain, with both midpoints outside the independent STEP
# solid, so check aggregate ray agreement here.
add_exact_corpus_test(havoc r.wind10 split_seam 54 1048576 TIMEOUT 240 AGGREGATE_RAY_CHECK --ray-tolerance 0.000005 --max-trim-gap 0.00005)

# Two cuts occur on every term, including one below an intersection.
# Join the adjacent polyhedra before cutting the curved body. The rotated
# blade retains two narrow end strips. Normal rays through those strips
# confirm the additional boundaries independently of the broad sample.
add_exact_corpus_test(havoc r.bld8 shared_cutters 15 1048576 TIMEOUT 180 --ray-tolerance 0.000005 --max-trim-gap 0.00005)
add_exact_corpus_test(havoc r.bld408 shared_cutters 19 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --max-trim-gap 0.0002 --check-trim-loops --require-connected-fans
)

# The sphere replaces one disk. Its inner pole just touches the base.
add_exact_corpus_test(havoc r.wipe3 tangent_cap 34 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --max-trim-gap 0.000001
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 16110,149.996975708,384.9,-1,0,0,8.35424869,15,33.703125,34.203125
)
# The cutters cross the bottom of each wall. The directed rays
# check the short first interval between the two supporting planes.
add_exact_corpus_test(havoc 2_r.wipe3 planar_group ANY 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --max-trim-gap 0.000001
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 15080,-251,1600,0,0,1,105.84595799,105.84596599,111.30879586,111.91709134
  --require-interval 15213,-300,1608,0,1,0,47.2469805842967,47.7470111017968,61.7470140151295,62.2469815990057
)
# The 40 planar faces must survive the unions with two cylinders
# and the offset ellipsoid, including the short edges at the taper.
add_exact_corpus_test(havoc 3_r.wipe3 rounded_end 45 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --max-trim-gap 0.000001
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 13800,-251,2216,1,0,-0.7,130.24905830,130.24908509,228.50120105,235.96463659
)

# Two ellipsoid shells close the sloped ends of a thin extrusion.
# Both joins must keep the shared rim and the distinct inner edges.
add_exact_corpus_test(havoc r.t_bum1 oblique_rims 25 1048576 TIMEOUT 360
  --ray-tolerance 0.000005 --require-trim-closure
)

# A clipped section ends beside a second one on a tapered wall.
# The final union must also retain the opposite closed rim and the
# narrow planar return beside it.
add_exact_corpus_test(havoc r.bld1 ruled_return 29 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure
)

# Both versions of the first wall union had nine faces. Losing the
# short section there unbalanced the next cut at the blade joint.
add_exact_corpus_test(havoc r.bld201 blade_joint 28 1048576 TIMEOUT 300
  --ray-tolerance 0.000005 --require-trim-closure
)

# A single face receives many short cuts. Testing every proposed
# connector against every trim dominated the final union.
add_exact_corpus_test(havoc r.bld301 segmented_rim 24 1048576 TIMEOUT 300
  --ray-tolerance 0.000005 --require-trim-closure
)

# The two elliptical cutters overlap at their ends by less than
# 0.001 mm. Sorting by extent leaves their relative order unchanged.
# Reversing the cuts keeps the thin wall without regularization.
add_exact_corpus_test(havoc r.sgt2 overlapping_cutters 19 1048576 TIMEOUT 240
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-distinct-corners --require-connected-fans
)

# A previous union projects part of a curved rim onto a tilted plane.
# Its wall still meets the next cap. Treating the projection as a gap
# splits 29 material intervals in the first 65,536 rays. The isolated
# short_chain inputs above have no inherited rim and retain their gap.
# On MSVC resolving the conic crossings changed 34 faces to 32 and
# cleared 4178 material mismatches. Recheck the full grid on Linux.
add_exact_corpus_test(havoc r.bld101 inherited_cap 32 1048576 TIMEOUT 300
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-distinct-corners --require-connected-fans
)

# The first two tapered walls share a dense section. Keep both sides
# of the cut through the last union. A separate native tracing miss
# in the dense ray comparison is covered by the aggregate check.
add_exact_corpus_test(havoc r.bld401 shallow_section 28 1048576 TIMEOUT 300
  AGGREGATE_RAY_CHECK --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-distinct-corners --require-connected-fans
)

# A mask diverges from the panel at a shared edge by less than
# 0.000030 mm. Treating the faces as coincident fills a wedge and
# produces a closed shell with missing material intervals.
# An offset split at the tip can also leave one hit in both models
# while replacing a 132 mm chord with a fraction of a millimeter.
add_exact_corpus_test(havoc r.bld108 tapered_gap 20 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 9890.8105980931,-6241.5716989665,3156.5001192249,0.33366124028563,-0.85096699556879,-0.40561724468232,10,141.84888601001
)

# Keeping the native short seam in havoc_short_seam also changes
# the partition of the coplanar end caps here. Check both supports
# on other builds if the former 26-face partition reappears.
add_exact_corpus_test(havoc r.bld208 coplanar_rim 25 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 19080.049756345295,-5100.614304691356,2809.116212519827,-0.8085277056965529,0.5877817801758893,0.028205106174782613,100,7317.877943122
  --require-interval 13001.348494657475,-746.4220705706637,3017.8389205024628,0.8085241567868834,-0.5877852604625249,-0.02823429607872721,100,7380.000296930
)

# Moving common cutters outside the union exposes a planar insert.
# Its mask and the adjacent panel must be evaluated together before
# joining the curved wall and reapplying the cutters.
# A regularized child also closes, but loses material. Even the exact
# regrouping can fold the end of the panel back along the same edge.
add_exact_corpus_test(havoc r.bld308 planar_insert 32 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops --require-distinct-corners
)

# Two disjoint edge cycles can share a vertex after the planar cut.
# Check both the first wall corner and the thin material on each
# side of the panel. Separating the cycles alone can displace a cut.
add_exact_corpus_test(havoc r.armor1 corner_lifts 26 1048576 TIMEOUT 180
  --ray-tolerance 0.000005 --max-trim-gap 0.000005 --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 12696,580.53,1200,0,0,1,110.000474,828.931851
  --require-interval 14165.039039062,526.00005,1300,0,0,1,10,10.001923145588
  --require-interval 14165.039039062,-526.00005,1300,0,0,1,10,10.001923145588
  --require-interval 14165.039039062,525.9,1300,0,0,1,10,10.000489388375
)

# Applying the same two cuts separately to each term fragments a
# thin second shell at both joins between the tapered wall and caps.
add_exact_corpus_test(havoc r.bum1 repeated_cuts 15 65536 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# Independent trims share only part of a curved boundary. Subdividing
# the common arc and disjoint diagonal cuts leaves too little of the
# intersection budget for subsequent cuts.
add_exact_corpus_test(havoc r.wind11i2 partial_arcs 28 1048576 TIMEOUT 240 --ray-tolerance 0.000005 --require-trim-closure)

# A 0.000033 mm strip lies between a plane and a curved wall. Start
# inside the gap before it so the ray sees just this interval. Even
# a million random rays did not detect the missing entry face.
function(add_window_strip_test component case_name faces y timeout)
  add_exact_corpus_test(havoc ${component} ${case_name} ${faces} 1048576
    TIMEOUT ${timeout} --ray-tolerance 0.000005 --require-trim-closure
    --require-interval 13014.54701096,${y},2408.81658351,0.3503947,0,0.936602132,0.000015,0.00004811
  )
endfunction()

# Two loops share a straight edge between distinct nodes. Splitting
# off an unrepresentable end used to drop the edge from both loops.
# Sample densely since few lines meet these narrow sections.
add_window_strip_test(r.wind12 shared_cut 66 434 240)

# A cut turns onto a rim at a joint. Retain the small coplanar
# triangle at the corner and check the fitted trims at the vertex.
add_window_strip_test(r.wind12i4 planar_corner 28 430 240)

# Coincident vertices belong to separate loops. A later cut hits a
# joint on a curved trim and leaves a two-edge corner on a plane.
add_window_strip_test(r.wind13 fitted_corner 62 -434 480)

# Successive cuts can split a single source face into several polygons.
# The last cuts must use the remaining contours, including their holes.
add_exact_corpus_test(m35 r669 planar_partition 39 65536 --require-trim-closure)
# Two opposite faces at x = 3230.88 were separated by roundoff.
# The material on this line begins at the inclined wall farther in.
add_exact_corpus_test(m35 r671 planar_partition 41 65536
  --require-trim-closure --check-trim-loops --ray-tolerance 0.000005
  --require-interval 0,-813.5,1590,1,0,0,3235.1058244871,3235.1545982681
)
add_exact_corpus_test(m35 r655 planar_partition 21 65536 --require-trim-closure)

# The inner rims of the annulus are coincident with sections of the
# cylinder. Fragmenting either circle leaves an unmatched edge.
# Joining the two curved bodies first can exhaust the section budget.
foreach(component r.rot118 r.rot218)
  add_exact_corpus_test(havoc ${component} coincident_rims 7 65536 --ray-tolerance 0.000005 --require-trim-closure)
endforeach()

# Both branches subtract the same solid. One cut is nested inside
# an intersection. Joining independently cut walls exhausts SSI work.
add_exact_corpus_test(havoc r.rot34 common_cut 21 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The repeated wall exhausts the section budget. After joining the
# bodies, the bore needs an accurate open arc on the planar face.
add_exact_corpus_test(havoc r.rot15 shared_wall 22 131072 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# The original cut order leaves unmatched trims where two oblique
# cutters meet. Forming the shell first preserves the thin wall.
add_exact_corpus_test(havoc r.sgt2 broad_cuts 19 262144 TIMEOUT 240 --ray-tolerance 0.000005 --require-trim-closure)

# Shallow cuts and their deeper counterparts share side planes.
# Recutting the thin shell in source order exceeded five minutes.
# Straddle the step at X = 14162.02 on both sides of the shell.
add_exact_corpus_test(havoc r.tur1 deeper_cuts ANY 262144 TIMEOUT 120
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 14161,700,45.4,0,-1,0,80.775484981,81.873799293,1318.126200707,1319.224515019
  --require-interval 14163,700,45.4,0,-1,0,81.686972481,81.973394128,1318.026605872,1318.313027519)

# Two other subtractions separate an enclosing cut from a covered
# one. The former 21-face result folded the exposed lip back
# across the opening at Y = -871.03247. Check both elevations.
add_exact_corpus_test(havoc r.s_box2 covered_cut ANY 65536
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 12693.819,-1000,354,0,1,0,128.1232910157,128.9675292969
  --require-interval 12693.819,-1000,540,0,1,0,9.3973999024,10.3973999024
)

# Factoring the first two of three directly cut bodies produces a
# closed intermediate whose rim no longer joins the third body.
add_exact_corpus_test(havoc l_r.lgear6 repeated_cuts 13 16384 --ray-tolerance 0.000005 --require-trim-closure)

# The clip and the subtractor share a supporting plane. Constructing
# the cut before clipping introduces a redundant coincident wall.
add_exact_corpus_test(havoc r.wipe17 adjacent_clip 12 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Two coaxial elliptical cylinders share a pair of generators. Cutting
# the narrow one first leaves a wall tangent to the second. Both cuts
# must still run, since the major axes are not precisely parallel.
add_exact_corpus_test(havoc r.tail38 tangent_cutters 7 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# A thin rational remnant misses a curved wall and crosses the next
# plane. Verify the full union including the closely spaced cap trims.
add_exact_corpus_test(havoc r.tail40 narrow_ruling 28 262144 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# The two clipped panels alone recover on retry. With the preceding
# wall cuts in place, treating both curved strips as exposed leaves
# one side of the section without a mate.
add_exact_corpus_test(havoc r.mid1 clipped_panels 304 4096 TIMEOUT 1800
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-connected-fans --require-distinct-corners
)

# The last two unions need the same section on both incident faces.
# Tightening the trim band during splitting loses the common section.
# Leaving it wide during classification selects a transverse wall.
add_exact_corpus_test(havoc r.fuse1 shared_wall_sections 358 65536 TIMEOUT 1800
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-connected-fans --require-distinct-corners
)

# Check the exposed corner and both tapers independently of the
# panel's planar subdivisions. The last ray crosses a 279 mm taper
# with a 0.00000674 mm short edge.
add_exact_corpus_test(havoc r.fuse8 taper_sections ANY 65536 TIMEOUT 720
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 8960.000239257814,129.9999607238197,2188.979028535578,0,-1,0,0.965717700022,8.71022131819,10,249.999959595,251.289700129,259.034203748
  --require-interval 8912.1751953125,-105.5649724251123,2171.578065603511,-1,0,0,10,12.7596582951
  --require-interval 8755.957031250002,71.55989334274533,1992.174475592025,1,0,0,10,10.0000103979
)

# Parallel oblique caps are separated by 0.0000758 mm.  At the default
# ray tolerance the lost gap can pass aggregate semantic validation.
add_exact_corpus_test(havoc r.rot453 oblique_gap 7 65536 --ray-tolerance 0.000005)

# The opposite configuration has a shallow penetration.  Losing the
# shared strip leaves an unmatched edge or a section without its mate.
# In r.rot53 the wall sections cross between rims about 0.000166 mm
# apart. The approximate fallback also has seven faces but loses material.
add_exact_corpus_test(havoc r.rot53 shallow_overlap 7 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc r.rot153 shallow_overlap 7 65536 --ray-tolerance 0.000005)
add_exact_corpus_test(havoc r.rot253 shallow_overlap 7 65536 --ray-tolerance 0.000005)

# The trimmed ends meet at distinct corners about 0.001 mm apart.
# Each union should retain the two small triangular faces at the joint.
add_exact_corpus_test(havoc lt_r.ecov8 close_corners 18 65536
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-distinct-corners --require-connected-fans
)
add_exact_corpus_test(havoc rt_r.ecov8 close_corners 18 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The side trim already stops at the shared vertices. The planar arc
# extended past them by 0.01755 mm despite a valid shell and clean rays.
add_exact_corpus_test(havoc lt_r.ecov15 crescent_ends 6 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# Four plane sections must form a closed loop on the torus in each
# handedness.  The cylindrical cut also needs the narrow side of a rim.
add_exact_corpus_test(havoc lt_r.ecov10 torus_loop 13 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc rt_r.ecov10 torus_loop 13 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc r.tgear1 curved_rim 7 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Both assemblies mix planar and curved cuts inside each union term.
foreach(side lt rt)
  add_exact_corpus_test(
    havoc ${side}_r.mis30 mixed_cuts 56 262144 TIMEOUT 90
    --ray-tolerance 0.000005 --max-trim-gap 0.00001
  )
endforeach()

# The shared cutters miss the lower shell. The planar joins leave
# small triangular faces which must survive the final curved cut.
add_exact_corpus_test(havoc lt_r.lnch1 shared_tools 63 262144 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc lt_r.lnch7 shared_tools 68 262144 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)
foreach(part 1 7)
  add_exact_corpus_test(
    havoc rt_r.lnch${part} shared_tools 57 262144 TIMEOUT 90
    --ray-tolerance 0.000005 --require-trim-closure
  )
endforeach()

# Successive unions reuse partial meridians and a previously split rim.
add_exact_corpus_test(havoc lt_r.mis51 split_caps 12 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# A spurious split left two opposing internal caps. The result was
# closed and valid, yet this line lost a 30 mm interval.
add_exact_corpus_test(
  havoc rt_r.mis33 tangent_knot 12 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 11545.25,-2800,430,-1,1,0,31.676491,61.629998
)
# The two charts used different points on the same tangent ruling.
add_exact_corpus_test(havoc r.s_box1 tangent_knot 12 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)
# Three shared cuts meet at a pole. Merging the first pair can
# retire the vertex at the end of the current loop.
add_exact_corpus_test(havoc rt_r.mis51 tangent_knot 12 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# The plane cuts a half-spheroid before the extrusion meets its
# meridian. Exercise both pole directions and a full spherical end.
add_exact_corpus_test(havoc lt_r.plite1 half_sphere 6 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc rt_r.plite2 half_spheroid 5 16384 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# Start inside the gap between the angled end and the annular sector.
# Fusing these faces gave a closed result with a hit behind the origin.
add_exact_corpus_test(
  havoc r.wipe9 isolated_shells 27 262144 --max-trim-gap 0.000001 --ray-tolerance 0.000005
  --require-interval 16092,115,214.09683,0,0,1,0.00005603565,10.4844939273
)

# The two tilted caps leave real strips along the side. Merging
# each arc with its chord required perturbing the original cutter.
add_exact_corpus_test(havoc 2_r.wipe9 crossing_rims 27 65536
  --ray-tolerance 0.000005 --require-trim-closure
)

# Require two natural spherical walls to join the matching cylinder
# rims.  The native B-Rep trace of r.rad1 misses a grazing interval even
# on the analytic hemisphere.  Keep the semantic and topology checks.
add_exact_corpus_test(havoc r.lite8 annular_cap 5 65536 --ray-tolerance 0.000005 --require-trim-closure)
brlcad_add_test(
  NAME brep_corpus_havoc_r.rad1_annular_cap
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/havoc.g
    --component r.rad1
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_havoc_r.rad1_annular_cap.csv
    --rays 65536
    --ray-tolerance 0.000005
    --timeout-ms 30000
    --require-semantic-pass
    --require-fidelity exact
    --require-trim-closure
    --require-faces 5
)
set_tests_properties(brep_corpus_havoc_r.rad1_annular_cap PROPERTIES TIMEOUT 45)

# Two chains follow the cap and wall of a cutter. Both run from
# the existing hole to the outer rim of the curved panel.
add_brep_boolean_fixture(brep_boolean_paired_cuts)
add_brep_boolean_success_case(
  brep_boolean_paired_cuts_hole brep_boolean_paired_cuts hole.r
  --require-faces 15 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)
add_brep_boolean_success_case(
  brep_boolean_paired_cuts_panel brep_boolean_paired_cuts panel.r
  --require-faces 21 --require-trim-closure --check-trim-loops
  --require-material-match --ray-tolerance 0.000005
)

# The coincident bore edges have different parameterizations. The
# surviving edge used to depend on which operand came first.
add_brep_boolean_fixture(brep_boolean_annular_joins)
add_brep_boolean_success_case(
  reversed_annular_cap brep_boolean_annular_joins reversed.r
  --require-faces 5 --require-material-match --require-trim-closure --ray-tolerance 0.000005
)

# The cut turns at the box corner and ends at the bore's seam vertex.
add_brep_boolean_fixture(brep_boolean_annular_cuts)
add_brep_boolean_success_case(
  annular_corner brep_boolean_annular_cuts corner.r
  --require-faces 7 --require-material-match --require-trim-closure --ray-tolerance 0.000005
)

# The cylinder wall crosses the cap four times. Its end adds a fifth
# cut with both ends on the outer rim.
add_brep_boolean_success_case(
  annular_crossings brep_boolean_annular_cuts offset.r
  --require-faces 9 --require-material-match --require-trim-closure --ray-tolerance 0.000005
)

# The shared bore spans consecutive arcs, one ending at the seam.
add_brep_boolean_success_case(
  annular_shared_bore brep_boolean_annular_cuts joined.r
  --require-faces 14 --require-trim-closure --require-material-match --ray-tolerance 0.000005
)

# A slot joins a bore to the two reflex corners of a flared notch.
# Both orders of the earlier cuts must leave the same through slot.
foreach(order bore_first notch_first)
  add_brep_boolean_success_case(
    annular_${order} brep_boolean_annular_cuts ${order}.r
    --require-faces 12 --require-material-match --require-trim-closure --check-trim-loops
    --require-distinct-corners --ray-tolerance 0.000005
  )
endforeach()

# Rounded C/D directions must not tilt the end of an oblique TGC.
# Probe the end plane and both radii halfway up the ruled surface.
add_brep_boolean_success_case(
  brep_boolean_tgc_caps_oblique brep_boolean_annular_cuts oblique.r
  --require-faces 3 --require-trim-closure --require-material-match
  --ray-tolerance 0.000005
  --require-interval 3,-1.5,1,0,0,-1,1,11
  --require-interval -10,-1.5,-5,1,0,0,5.4999999825,16.5000000175
  --require-interval 1,-10,-5,0,1,0,5.99999998,11.00000002
)
# Reduced from r.tail5. The hollow taper ends just short of the
# outer cap. Its thin end wall must survive the clipping prism.
set(taper_cap_ray 562,0,3428,0,0,1,3.29164983959,3.2916804276)
add_brep_boolean_success_case(
  brep_boolean_tgc_caps_skin brep_boolean_annular_cuts skin.r
  --rays 65536 --check-trim-loops --require-trim-closure
  --require-connected-fans --require-distinct-corners --require-material-match
  --ray-tolerance 0.000005 --require-interval ${taper_cap_ray}
)

# A cutter joins the opening on a tapered wall to a short notch.
# Refinement can lower the endpoint gap by doubling back on a plane.
add_brep_boolean_success_case(
  annular_tapered brep_boolean_annular_cuts tapered.r
  TIMEOUT_SECONDS 180
  --require-faces 31 --require-material-match --require-trim-closure --check-trim-loops
  --require-distinct-corners --ray-tolerance 0.000005 --require-interval ${taper_cap_ray}
)

# Both walls meet the cutting plane on either side of the existing
# notch. The second cut must also preserve the opposite end.
add_brep_boolean_success_case(
  annular_opposed brep_boolean_annular_cuts opposed.r
  TIMEOUT_SECONDS 240
  --require-faces 36 --require-material-match --require-trim-closure --check-trim-loops
  --require-distinct-corners --ray-tolerance 0.000005 --require-interval ${taper_cap_ray}
)

# The inner circular and elliptical rims meet at two poles. A ray
# through either exposed strip must enter at the common end plane.
foreach(part step swapped)
  add_brep_boolean_success_case(
    annular_${part} brep_boolean_annular_cuts ${part}.r
    --require-faces 8 --max-trim-gap 0.000001 --check-trim-loops
    --require-connected-fans --require-distinct-corners --require-material-match
    --ray-tolerance 0.000005
    --require-interval 700,198.94,3430,1,0,0,100,182.25583505138
    --require-interval 700,-198.94,3430,1,0,0,100,182.25583505138
  )
endforeach()

# Each strip carries two more cuts when the support is added.
add_brep_boolean_success_case(
  annular_leading brep_boolean_annular_cuts leading.r TIMEOUT_SECONDS 120
  --rays 65536 --check-trim-loops --require-trim-closure --require-connected-fans
  --require-distinct-corners --require-material-match --ray-tolerance 0.000005
  --require-interval ${taper_cap_ray}
)
unset(taper_cap_ray)

# Two opposed caps overlap at a fitted ruling. The intersection
# nearest the end is only 0.000032 mm away. Keeping both caps
# produces a closed solid that loses the next cut through the joint.
add_brep_boolean_success_case(
  annular_wall_taper brep_boolean_annular_cuts wall_taper.r TIMEOUT_SECONDS 120
  --require-faces 23 --rays 65536 --check-trim-loops --require-trim-closure
  --require-connected-fans --require-distinct-corners --require-material-match
  --ray-tolerance 0.000005
)

# The adjoining half cones exchange sides just below the top cap.
# A broad ray sample can miss both wedges. At z = 99 the radii are
# 6.06 and 6.0600394. Enter through each exposed side of the join.
add_brep_boolean_fixture(brep_boolean_crossed_rims)
foreach(order wall flip)
  add_brep_boolean_success_case(
    crossed_rims_${order} brep_boolean_crossed_rims ${order}.r
    --require-faces 9 --require-material-match --require-trim-closure
    --check-trim-loops --require-distinct-corners --ray-tolerance 0.000005
    --require-interval -1,7.060015,99,1,-1,0,1.414213562373,9.984403470299
    --require-interval -1,-7.060015,99,1,1,0,1.414213562373,9.984403470299
  )
endforeach()

# The two flat contacts leave narrow ledges. A later transverse cut
# must preserve the short sides of both ledges, in either operand order.
add_brep_boolean_fixture(brep_boolean_offset_caps)
foreach(order forward reverse)
  add_brep_boolean_success_case(
    offset_caps_${order} brep_boolean_offset_caps ${order}.r
    --require-faces 21 --require-material-match --require-trim-closure
    --ray-tolerance 0.000005 --require-interval 8,0.00008,-10,0,0,1,7,13
  )
endforeach()

# The 160 mm interval runs along a ledge less than 0.00016 mm wide.
# The ordinary ray set misses it even at a quarter million samples.
add_exact_corpus_test(havoc r.tgear4 shared_bore 65 262144 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 1867.73574,-240,428.94218,0,1,0,160,320
)

# A succession of subtractions leaves a narrow face beside a chain
# of short connectors. A folded intermediate forced a different cut
# order and 46 faces. Check the short material interval on the negative
# side, the continuous opposite wall and the end of the narrow face.
add_exact_corpus_test(havoc r.wind3 short_connector ANY 65536 TIMEOUT 120
  --ray-tolerance 0.000005 --max-trim-gap 0.00004
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 14130,-411.40637,1751.6,1,0,0,10.266356621915,16.600833333334,16.600983238557,16.601003298073
  --require-interval 14130,411.40637,1751.6,1,0,0,10.267331572544,16.600492558907
  --require-interval 14130,-362,1949.999,1,0,0,5.730193778066,8.316448006186
)

# A straight edge spans two uses of the same input rim. The final
# union must keep the short transition between shared curved walls
# and match their interiors even next to a transverse face.
# Sensitive to near-endpoint crossings on MSVC. If Linux also fails
# face classification, compare the section endpoints before sewing.
add_exact_corpus_test(havoc lt_r.pyl1_atch shared_transition 41 65536 TIMEOUT 420
  --ray-tolerance 0.000005 --require-trim-closure --max-trim-gap 0.0002
  --check-trim-loops --require-connected-fans --require-distinct-corners
)

# A curved cut precedes a recessed planar cutter. Intersecting the
# first split with its parent again loses one side of the thin wall.
add_exact_corpus_test(havoc rt_r.pyl1_atch recessed_wall 32 65536 TIMEOUT 420
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 11627,-1345,1600,0,0,-1,81.376187123,81.376231203
)

# The last shell meets the other three on a shared wall. The
# exposed strip is narrower than the original edge contact band.
# A folded patch can give the expected interval count but
# introduce an extra crossing before the true entry point.
add_exact_corpus_test(havoc lt_r.pyl1 shared_wall 48 65536 TIMEOUT 420
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 10849.156331629123,1310.912014041658,1458.022137043249,0.412232638095,0.262607341819,-0.872411391553,5,6.2537624
)

# Cutting the curved opening before hollowing the planar base can
# lose a wall. Sewing the two sides together after clipping leaves
# two planar loops doubled back on themselves. Preserve the strip
# and its end cuts. The middle interval is about 0.000031 mm long.
add_exact_corpus_test(havoc rt_r.pyl1 planar_base 54 65536 TIMEOUT 420
  --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-connected-fans --require-distinct-corners
  --require-interval 11400,-1400,1700,0,0,-1,146.35902924906,146.91316302083,161.48297773915,161.48300830941,266.08843701586,267.11083540098
)

# The equator and the start of the bore differ by 1/1024 mm.  Keep
# both stations even though the radial difference is much smaller.
add_exact_corpus_test(havoc lt_r.ecov6 tangent_lip 6 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(havoc rt_r.ecov6 tangent_lip 6 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Opposing faces overlap on only part of a cut.  The longer ray sequence
# also samples a narrow end strip lost by premature edge stitching.
# Ray agreement alone missed a planar corner 0.08865 mm off the rim.
add_exact_corpus_test(havoc r.rot28 partial_contact 25 131072 --ray-tolerance 0.000005 --require-trim-closure)

# A common outer cutter hides a chain of redundant subtractions.
# Perturbing the original tree gave valid topology but added material.
add_exact_corpus_test(havoc r.trot28 chained_absorption 21 65536 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# A contained curved outline left one selected edge at tangency.
# Probe the opposite side of the same bore, entering at y = -840
# and exiting at x = 950.
add_havoc_rotor_contact(1_r.trot1 covered_outline ANY 65536 TIMEOUT 180
  --require-interval 800,-776,3704,1,0,0,78,132,148,172,188,210
  --require-interval 968,-880,3710,-9,40,0,41,82)

# The last two pieces share a pair of cutters. Check both bores
# independently of how the outer planes are partitioned. The first
# ray must also retain the 0.000222 mm gap at the round end.
add_havoc_rotor_contact(2_r.trot1 shared_joint ANY 65536 TIMEOUT 180
  --require-interval 1203,-631,3400,0,0,1,149.544685793,189.621437706,209.606589638,281.711975390,281.712197050,287.231012505
  --require-interval 1227,-631,3400,0,0,1,130.217599129,157.775672620,177.772667224,300.597248585)

# A round end bridges two walls. Start inside the 0.00005865 mm
# gap so filling it would move the entry behind the ray origin.
add_havoc_rotor_contact(4_r.trot1 separated_walls ANY 65536 TIMEOUT 300
  --require-interval 639.65646,-632,3200,-1,0,0,0.000026,199.83553656
  --require-interval 717,-631,3000,0,0,1,92.769231635,170.393410362,190.378562294,230.455314207
  --require-interval 693,-631,3000,0,0,1,79.402995555,202.227337011,222.224323145,249.782400872)

# A 0.000105 mm section and a connector share vertices. Comparing
# endpoint distances alone would reverse the wrong curve. Check both
# material intervals through the small circular segment on the cap.
add_exact_corpus_test(havoc r.rot128 short_connector 27 131072 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 11484.1136525348,-317.066058328491,2961.75547256367,-0.0348994961675093,-1.75783299027898e-09,-0.999390827037778,1,61.00000559,121.00017574,441.00004285
)

# Keep the 0.000072 mm side on the cylindrical patch. The previous
# repair added a separate triangle here. Probe the strip at its
# midpoint and near both ends of the short side. The tighter ray
# tolerance also resolves the separate cap gap of about 0.000005 mm.
add_exact_corpus_test(havoc r.rot328 ruled_strip 27 131072 TIMEOUT 90
  --ray-tolerance 0.0000005 --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 12302.5279371743,3.95103359277817,2968.00472896902,-0.518917125981802,0.689522905974825,-0.505255557612996,10,64.7646853
  --require-interval 12295.3309382122,14.4572377884489,2980.62929866341,-0.322684539790375,0.402721750600565,-0.856556991316684,10,59.37261294
  --require-interval 12295.3309845892,14.4572715038165,2980.62929704389,-0.322684539790343,0.40272175060052,-0.856556991316717,10,59.37261294
)

# Two planar pieces share a bore and a countersink. Cutting them
# separately leaves unmatched copies of the bore wall. Keep the
# adjacent wall on the prefix and probe the ledge beside the joint.
add_exact_corpus_test(havoc r.rot40 shared_bores 58 131072 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 11598.73645,119.999994,3068,0,0,-1,1.180731585,1.180743592
)

# The preceding plate is clear of the sleeve. Later pieces overlap
# and still require surface intersections to retain the joint.
add_exact_corpus_test(havoc r.rot240 planar_contact 55 131072 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 12799.023,-555,2935,0,1,0,1.274044060,65.443135396
)

# The first trim of a cylindrical face spans the seam. A later union
# must preserve the gap between two rims about 0.00008 mm apart.
# Joining the two unmatched edges loses 226 intervals in 65536 rays.
add_exact_corpus_test(havoc r.rot340 separated_rims 58 131072 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# A scaled union left a short section 0.00087 mm from its corner.
# Preserve the four-sided strip beside it and close both trims.
add_exact_corpus_test(havoc r.rot140 scaled_corner 59 131072 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# Joining the sleeve first merged three pairs of nearly coplanar
# surfaces. Keep the separate planes and check the wall away from
# the joint, where the old endpoints were off by 0.000025 mm.
# Each curved bore wall now spans its periodic domain in one face.
# Probe both sides of each bore as well as the original planar wall.
add_exact_corpus_test(havoc r.rot440 shared_wall 53 131072 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 11540,850,3020,0,0,-1,36.181584604,46.187621516
  --require-interval 11784,158,2900,0,0,1,78.642720731,100.323795224,220.168106091,260.410641765
  --require-interval 11775,194,2900,0,0,1,40.044493578,95.583215903,225.966059814,260.724928740
)

# A polyline and a spline represent the same curved rim on two caps.
# The common mask leaves the exterior wall in two adjacent faces.
# Probe the thin return, the clear side and the opposite wall.
add_havoc_rotor_contact(r.trot58 curved_rim 42 65536 TIMEOUT 240
  --require-interval 926,-300,3529.68,0,1,0,129.26149011537,129.49590151554
  --require-interval 928.6,-170,3600,0,0,-1,69.645868870931,69.668661426252,348.7378864047,350.35413112907
  --require-interval 929,-169.9,3600,0,0,-1,348.90359498016,350.45205688344
  --require-interval 931.7,-169.42,3600,0,0,-1,68.935424526243,68.941561584398,350.03997739309,351.06408333696)

# Keep the short sides at the branched junction and the narrow
# returns along the upper plate. Check both plate heights, the far
# end of the lower strip and an oblique path through the cap joint.
add_exact_corpus_test(havoc r.bel_arm shared_partitions 44 65536 TIMEOUT 180
  --ray-tolerance 0.000005 --max-trim-gap 0.0001
  --require-interval 11000,0,-100,0,0,1,99.99995422363,130
  --require-interval 12000,0,-100,0,0,1,99.99995136261,129.99995136261
  --require-interval 12339.95,-2000,-0.000038,0,1,0,1414.9815855763,2585.0182060218
  --require-interval 11820,-900,600,0.23076923076923078,-0.3076923076923077,-0.9230769230769231,36.887552897141,114.15261521301
  --require-connected-fans --check-trim-loops --require-distinct-corners)

# The two coplanar caps must clip the same rim after shortening the
# torus. Refitting it independently moved the crossing by 0.0066 mm.
# The B-Rep tracer misses one gap on the inner ring. Both CSG
# endpoints lie on the torus and inside the retained face trims.
add_exact_corpus_test(havoc r.rot1 shortened_profile 16 131072 TIMEOUT 240
  AGGREGATE_RAY_CHECK --ray-tolerance 0.000005 --max-trim-gap 0.0001 --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# One plate cap clears the torus by about 0.000025 mm. The other
# intersects it twice. Keep the strip between the wall cut and cap.
# Two complete turns of the same taper also overlap near the joint.
add_exact_corpus_test(havoc r.rot4 torus_latitudes 18 131072 TIMEOUT 180
  --ray-tolerance 0.000005 --max-trim-gap 0.0001 --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# A short triangular face needs all three trims at the same corner.
# Reclipping pairs the section but leaves the corner unmatched.
# A subsequent union adds back a tool subtracted inside the prefix.
add_exact_corpus_test(havoc r.rot8 planar_corner 52 131072 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# Two reflected inner walls meet near a stationary end of the profile.
# Marching the two short strips exhausted the intersection budget.
add_exact_corpus_test(havoc r.nos1 reflected_strips 25 65536 TIMEOUT 240 --ray-tolerance 0.000005 --require-trim-closure)

# Six unmatched edges form a single cycle in an intermediate union.
# A complete section across a tiny planar patch recovers the missing
# face. The cylinder seams fix the fitted ends on the caps. Probe both
# ends of the 20 mm by 0.000095 mm strip and the gap beside it midway along.
add_exact_corpus_test(havoc r.trot36 open_cycle 61 65536 TIMEOUT 300
  --ray-tolerance 0.000005 --max-trim-gap 0.000005
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 1030,-1009.9,3360.04821,-1,0,0,10.393678,103.584293797
  --require-interval 1030,-990.1,3360.04821,-1,0,0,10.393678,103.584293797
  --require-interval 1019.60632,-1000,3200,0,0,1,105.225262975,160.048152899,160.048207589,160.048335162
)

# A planar cutter loses its matching edge on a curved shell far from
# the origin. On three rays the native B-Rep tracer misses a crossing
# or an interval. Direct surface intersections agree with the CSG.
add_exact_corpus_test(havoc r.bum4 centered_cut 15 1048576 TIMEOUT 300
  AGGREGATE_RAY_CHECK --ray-tolerance 0.000005 --max-trim-gap 0.000001)

# The long wall has a short model gap on a compressed parameter span.
# Four corners need the curved rim continued to a neighboring trim.
# The final union touches along two edges without joining the shells.
add_exact_corpus_test(havoc r.tail1 curved_wall_corners 36 131072 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure)

# Joining hollow sections to the crossing wall one by one exhausts
# the intersection budget. The assembled joint must also preserve
# the two distinct outer loops at each pole of the dome. The initial
# shell cut still loses a thin cap and B-Rep rays report extra hits
# outside the trims. Check aggregate agreement and probe the joint.
add_exact_corpus_test(havoc r.tail5 hollow_sections 197 1048576 TIMEOUT 600
  AGGREGATE_RAY_CHECK --ray-tolerance 0.000005 --require-trim-closure
  --check-trim-loops --require-distinct-corners
  --require-interval 275,13.8,2900,0,0,1,120.141142091,124.200994902,403.249023672,404.311531257,655.688468743,656.750976328
)

# Fitting the untrimmed section changes which side of a spherical
# seam reaches the rim. Clip the sampled trace to both faces first.
add_exact_corpus_test(havoc lt_r.roc2 clipped_section ANY 65536 TIMEOUT 180
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 10270.805074,1486.982623,692.070811,0,-0.4,-0.92,10.03194861,197.608083038)

# Moving the common subtraction outside the two inlet walls changes
# their trim partitions. Only the full upstream assembly exposes the
# missing mate when the factored pair is joined back to the support.
# A later subtraction can double back on one straight edge. The
# resulting solid passes IsSolid but fails the distinct corner check.
# Both supports contain the duct division. Probe the strip between
# the two corner heights, reflected across Y on the right support.
add_exact_corpus_test(havoc rt_r.irsup1 clipped_walls ANY 65536 TIMEOUT 600
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-interval 10480.0001,-1700,2353.74206543,0,1,0,160,440
  --require-distinct-corners --require-connected-fans)

# The opposite support exposes cuts on three merged walls. Its
# approximate fallback closed a loop through the same vertex twice.
add_exact_corpus_test(havoc lt_r.irsup1 exposed_walls ANY 65536 TIMEOUT 600
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-interval 10480.0001,1200,2353.74206543,0,1,0,60,340
  --require-distinct-corners --require-connected-fans)

# Two narrow patches are exact restrictions of their neighbor. The
# spatial edges cross a rim even though both pairs of UV trims agree.
add_exact_corpus_test(havoc lt_4_r.mis1 redundant_cuts 85 65536 TIMEOUT 300
  --ray-tolerance 0.000005 --require-trim-closure)

# Filling a four-edge hole used to project its boundary onto
# distant curved faces, exhausting the conversion time limit.
add_exact_corpus_test(havoc rt_4_r.mis1 distant_cap_surfaces 103 65536 TIMEOUT 300
  --ray-tolerance 0.000005 --require-trim-closure)

# The ruled faces meet only at their trimmed ends. Three overlapping
# clips of the same solid must preserve the common cut on both sides.
foreach(component r.side1b r.side5b)
  add_exact_corpus_test(
    havoc ${component} shared_clips 26 131072 TIMEOUT 180 --ray-tolerance 0.000005 --require-trim-closure
  )
endforeach()

# Check all four subtractions in each tree.  The first cut in r259 lost
# a matching intersection trim.  The second cut in r46 left an edge
# split on only one side of a seam.
add_exact_corpus_test(m35 r259 intersection_mate 15 65536 --ray-tolerance 0.000005 --require-trim-closure)
# The cutter extends 0.0000135 mm beyond the outer plane. The
# 0.047 mm opening splits the cylindrical face in two. An unsplit
# face passed the broad sample but missed the interval on this ray.
add_exact_corpus_test(
  m35 r46 split_edge 19 65536 --ray-tolerance 0.000005 --require-trim-closure
  --require-interval 4122.5,-100,1590.8923,0,-1,0,85.420012,202.260010
)

# Both caps of the second cutter run along edges of an existing hole.
# A single chord through the hole used to lose the smaller cap fragment.
add_exact_corpus_test(m35 r397 hole_corners 18 65536 --ray-tolerance 0.000005)
add_exact_corpus_test(m35 r406 hole_corners 17 65536 --ray-tolerance 0.000005)

# Clipping on the planar cap must use the curve's parameter tolerance.
# A lost end interval leaves the opposite cylinder without its mate.
add_exact_corpus_test(m35 r318 cap_intervals 11 65536 --ray-tolerance 0.000005 --require-trim-closure)

# A coarse cut can partition just one side of a shared rim.
add_exact_corpus_test(m35 r830 rim_partition 9 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The second subtraction cuts a notch narrower than the original
# intersection tolerance through a pipe with a slightly tilted bore.
add_exact_corpus_test(
  m35 r832 pipe_notch 6 262144 --ray-tolerance 0.000005 --max-trim-gap 0.000001
  --require-interval 2738.120079041,160.339996338,1362.710551262,0,1,0,7.3,10.602
)

# A boundary arc linked to an interior cut can leave the annular
# end unsplit. The two pipes put their parameter seams on opposite
# sides of the cut.
add_exact_corpus_test(m35 r967 pipe_rim 11 262144 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
)
add_exact_corpus_test(m35 r969 pipe_rim 11 262144 TIMEOUT 90
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
)

# The two cylinders meet at the common center of their end caps.
add_exact_corpus_test(m35 r1029 tangent_caps 12 65536 --ray-tolerance 0.000005 --require-trim-closure)

# The first cut leaves a narrow wedge at the cylinder seam.  Closing
# across it instead of keeping its curved face breaks the next cut.
add_exact_corpus_test(m35 r995 curved_wedge 9 262144 --ray-tolerance 0.000005 --require-trim-closure)

# Near-tangent sections of the two end caps follow their circular rims.
add_exact_corpus_test(m35 r1094 cap_rims 7 65536
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 4010.145,240,1356.10591,0,-1,0,2.63700477,2.65527811
  --require-interval 4010.145,237.35,1357,0,0,-1,0.893997192,225.937988281
)

# A projected cut at the rim corner left two connectors to the same
# vertex. The approximate retry lost the first 0.00006345 mm wall.
add_exact_corpus_test(m35 r1113 projected_rim 5 65536
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 3575.7226291173,163.8479798085,1394.1080810697,-0.92653231527365,-0.33241906200729,-0.17616877126168,1,1.000063449,4.247713465,14.170988600
)

# Cutting twice on a coplanar face generated thousands of near
# crossings. The last case also has curved cuts before and after.
add_exact_corpus_test(m35 r1097 overlapping_cutters 4 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r1101 overlapping_cutters 4 65536 --ray-tolerance 0.000005 --require-trim-closure)
add_exact_corpus_test(m35 r1117 overlapping_cutters 6 65536 --ray-tolerance 0.000005 --require-trim-closure)

# Adjacent prisms cut the curved wall from opposite sides of one
# plane. Cutting separately required regularization and lost a short
# interval that the smaller sample missed.
add_exact_corpus_test(m35 r1030 adjacent_cutters 10 1048576 TIMEOUT 300
  --ray-tolerance 0.000005 --require-trim-closure)

# After a section retry, a fragmented cap on the rejected side of the
# first subtraction must still have a closed loop for classification.
add_exact_corpus_test(m35 r1106 refined_cap 7 262144 --ray-tolerance 0.000005 --require-trim-closure)

# Refining a closing chord on a short seam-to-rim arc retraced the
# intersection and left a missing trim in the subtraction.
add_exact_corpus_test(m35 r128 seam_to_rim 6 65536 --ray-tolerance 0.000005)

# Multiple near-tangent projections at the cylinder ends used to
# leave a seventh face with two trims retracing the same half circle.
add_exact_corpus_test(m35 r1111 grazing_rim 6 65536 --ray-tolerance 0.000005 --require-trim-closure)
# The cap keeps its rim where two short arcs meet it. Each arc
# must also have a mate on the outside of the hollow cylinder.
add_exact_corpus_test(m35 r139 grazing_rim 11 65536 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# A face stitched to itself along its only edge can pass both IsSolid
# and the ray comparison. Verify the three narrow planar sides and
# reject folded loops or disconnected fans around their vertices.
add_exact_corpus_test(m35 r206 collapsed_seam 11 16384
  --require-trim-closure --check-trim-loops --require-distinct-corners --require-connected-fans
)

# Recutting the pocket ends after boring lost a thin wall in r698.
# The 42-face result kept that wall but doubled back at Y = 395.73193.
# Cross the old fold and check where the inclined wall starts.
add_exact_corpus_test(
  m35 r698 mixed_cuts ANY 262144 --ray-tolerance 0.000005 --max-trim-gap 0.000001
  --check-trim-loops --require-distinct-corners --require-connected-fans
  --require-interval 3230,200,1818.4,1,0,0,0.879824638617,0.879882813
  --require-interval 3231.1,0,1818.65,0,1,0,397.126015291613,747.77595520022
)
# In r700 the former 24-face result included three planar faces
# whose two straight trims retraced each other. Keep the curved seam.
add_exact_corpus_test(m35 r700 collapsed_seam 21 262144 --ray-tolerance 0.000005 --max-trim-gap 0.000001)

# A previous cone cut leaves a partial shell. The final extrusion
# still covers the entire original sphere up to its end plane.
add_exact_corpus_test(m35 r52 finite_cap 5 262144 TIMEOUT 60 --ray-tolerance 0.000005 --require-trim-closure)

# Two successive bores have identical end planes. Only the larger
# one can contribute to the final boundary.
add_exact_corpus_test(m35 r107 nested_cuts 12 262144 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# A ray between the cap planes in r176 must enter on the remaining
# cylindrical strip. A 15-face result lost it but still closed.
add_exact_corpus_test(
  m35 r176 cap_step 16 262144 TIMEOUT 60 --ray-tolerance 0.000005 --max-trim-gap 0.000001
  --require-interval 1840,280,777.874977,1,0,0,27.163771312,82.602294922
)

# Sewing opposite rims to one another hid the cut through the thin
# end wall. Its caps still gave the right interval on the axial ray.
add_exact_corpus_test(m35 r496 blind_seam 15 262144 TIMEOUT 90
  --ray-tolerance 0.000005 --max-trim-gap 0.000001 --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 2496,143,680,1,0,0,1.073944092,1.073974609,12.148374557,43.398560583,43.4921875,264.305114030
)

# A sloping cut leaves a separate wedge at the top of the plate.
add_exact_corpus_test(m35 r639 wedge 11 65536
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 4120,0,1727.17,1,0,0,1.40234375,19.671355013,32.389768749,33.15234375
  --require-interval 4120,0,1726.99,1,0,0,1.40234375,21.473989369
)

# Two cuts join the outer rim to a hole on a trimmed spherical face.
add_exact_corpus_test(m35 r415 curved_cycle 59 262144 TIMEOUT 90 --ray-tolerance 0.000005 --require-trim-closure)

# Two samples at the same corner used to produce an invalid closed
# polyline, blocking the first cut before trim assembly.
add_exact_corpus_test(m35 r906 corner_contact 10 16384)

# A planar cut enters and leaves the side of a tapered strip across
# its seam.  The second case includes a nearly grazing closed section.
add_exact_corpus_test(m35 r491 partial_taper 9 16384)
add_exact_corpus_test(m35 r647 partial_cylinder 20 16384)

# Flattening the oblique cut into an isocurve loses a material interval
# on ray 52577 while still passing the aggregate comparison.
# Two equally ranked repairs of s17 have different ray planes.
# Only one keeps the fourth corner within tolerance on every plane.
add_exact_corpus_test(m35 r17 oblique_seam 15 65536
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans
  --require-interval 4400,0,925,-1,0,0,45.5587518,118.7302053
)
add_exact_corpus_test(m35 r28 oblique_seam 15 65536)

# Distinct cuts on the cylinder can lie closer in UV than the numerical
# value of the model tolerance.  Merging them drops a material boundary.
add_exact_corpus_test(m35 r573 close_cylinder_cuts 13 65536)

# The last subtraction has two separate closed sections.  Bridging
# them introduces a chord that cannot be projected onto either cylinder.
add_exact_corpus_test(m35 r130 disjoint_sections 8 65536)

# A plane cuts a complete ruling on a previously trimmed cylinder.
# The final subtraction crosses less than two intersection tolerances
# between corners on the cap. Shoot through the narrow part of the
# cap in both directions. Losing it hides over 24 mm of material.
add_exact_corpus_test(m35 r1065 corner_crossing 6 65536
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval -1773.682035,373,904.5,0,1,0,25.779984,50.396924
)
add_exact_corpus_test(m35 r1078 corner_crossing 7 65536
  --ray-tolerance 0.000005 --require-trim-closure
  --require-interval -1773.682035,-373,904.5,0,-1,0,25.780029,50.396926
)

# The first cutter stops 0.0000305 mm short of the exterior.  Losing
# the pocket floor produces a valid solid with 585 missing intervals.
add_exact_corpus_test(m35 r413 thin_wall 20 65536 --ray-tolerance 0.000005)

# The cutter in r914 crosses an outer edge of the wall.  The slot
# floor and the cut on the adjacent face must agree at the edge.
add_exact_corpus_test(m35 r914 edge_slot 12 65536 --ray-tolerance 0.000005)

# A box cuts two slots through a narrow band of a spheroid.  Before
# preserving the meridian, the result passed aggregate validation but
# kept material inside the box on four of these rays.
add_exact_corpus_test(m35 r417 spheroid_slots 27 65536)

# The distant final subtractor cannot affect the minuend, even after its
# nonplanar ARB has been repaired in the validation input.
brlcad_add_test(
  NAME brep_corpus_m35_r1047_disjoint_invalid_subtractor
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/m35.g
    --component r1047
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_m35_r1047_disjoint_invalid_subtractor.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_m35_r1047_disjoint_invalid_subtractor PROPERTIES TIMEOUT 30)

# The oversized subtractor makes every initial ray miss the cylinder.
# A strict material comparison must still observe matching intervals.
add_exact_corpus_test(m35 r1018 empty_sample_retry 3 4096 --ray-tolerance 0.000005)

# At 16K deterministic rays this exact cylinder has one endpoint sample just
# above the p99 threshold; the percentile settles well inside the unchanged
# threshold at 64K.  Exercise the bounded sampling retry independently of the
# full corpus target.
brlcad_add_test(
  NAME brep_corpus_m35_r134_adaptive_sampling
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/m35.g
    --component r134
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_m35_r134_adaptive_sampling.csv
    --rays 16384
    --max-rays 65536
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_m35_r134_adaptive_sampling PROPERTIES TIMEOUT 30)

# The Manifold shadow previously sent this valid planar split proxy through
# the general B-Rep CDT path, whose failure handling calls bu_bomb().  The
# certified polygon path must either classify it or abstain without invoking
# CDT and without terminating the isolated corpus child.
brlcad_add_test(
  NAME brep_corpus_m35_r608_manifold_shadow_no_crash
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/m35.g
    --component r608
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_m35_r608_manifold_shadow_no_crash.csv
    --rays 64
    --timeout-ms 15000
    --manifold-shadow
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_m35_r608_manifold_shadow_no_crash
  PROPERTIES TIMEOUT 30)

# Curved split faces in this shell used to reach in-process CDT proxy
# tessellation and trigger an access violation.  Unsupported curved proxies
# must now abstain before tessellation while exact evaluation continues.
brlcad_add_test(
  NAME brep_corpus_earth_crust_manifold_shadow_no_crash
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/earth.g
    --component crust-core-subtract.c
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_earth_crust_manifold_shadow_no_crash.csv
    --rays 64
    --timeout-ms 15000
    --manifold-shadow
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_earth_crust_manifold_shadow_no_crash
  PROPERTIES TIMEOUT 30)

# This union's two ARB8 operands meet exactly on a partial planar face.  Exact
# resolution is preferred; if a bounded regularization retry is still needed,
# it must preserve CSG semantics and will report approximate fidelity.
brlcad_add_test(
  NAME brep_corpus_bldg391_l1_regularized_semantics
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/bldg391.g
    --component l1
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_bldg391_l1_regularized_semantics.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
)
set_tests_properties(brep_corpus_bldg391_l1_regularized_semantics PROPERTIES TIMEOUT 30)

# Include the mast so that later joins check the repaired panel rims.
# The opposite orientation also exercises folded ends and staggered
# splits on an interior interval of the same input edge.
function(add_havoc_antenna_case panel_test antenna)
  brlcad_add_test(
    NAME ${panel_test}
    COMMAND test_brep_corpus
      --database ${CMAKE_BINARY_DIR}/share/db/havoc.g
      --component ${antenna}
      --output ${CMAKE_CURRENT_BINARY_DIR}/${panel_test}.csv
      --rays 1048576
      --ray-tolerance 0.000005
      --timeout-ms 360000
      --require-semantic-pass
      --require-fidelity exact
      --require-material-match
      --check-trim-loops
      --require-distinct-corners
      --require-connected-fans
      --require-trim-closure
      ${ARGN}
  )
  set_tests_properties(${panel_test} PROPERTIES TIMEOUT 375)
endfunction()
# The end shell and hollow beam share one support. A displaced seam
# splits this continuous material interval into two separate hits.
add_havoc_antenna_case(brep_corpus_havoc_r.ant5_panel r.ant5
  --require-interval 15633.686449092111,312.70336873179502,1360.4393375199718,0.76081793152664767,0.56302731006875728,0.32273258773209257,1,4.0981736882028681)
add_havoc_antenna_case(brep_corpus_havoc_r.ant13_union_retry r.ant13)

# HRT and metaball conversion samples implicit surfaces into closed faceted
# B-Reps.  Their declared sampling scales loosen only the endpoint-distance
# gate; topology, chord, area, and volume checks retain the corpus limits.
brlcad_add_test(
  NAME brep_corpus_hrt_approximate_semantics
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/primitives.g
    --component hrt.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_hrt_approximate_semantics.csv
    --rays 16384
    --timeout-ms 30000
    --require-semantic-pass
    --require-fidelity approximate
)
set_tests_properties(brep_corpus_hrt_approximate_semantics PROPERTIES TIMEOUT 45)

brlcad_add_test(
  NAME brep_corpus_metaball_approximate_semantics
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/primitives.g
    --component metaball.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_metaball_approximate_semantics.csv
    --rays 16384
    --timeout-ms 15000
    --require-semantic-pass
    --require-fidelity approximate
)
set_tests_properties(brep_corpus_metaball_approximate_semantics PROPERTIES TIMEOUT 30)

# The die pips are shallowly overlapping spheres.  Generic SSI historically
# returned interior approximation circles for those near-tangent pairs, after
# which whole-face classification silently discarded four of the six spheres.
# Require the exact analytic sphere/sphere intersection and preserve all six
# trimmed faces through the disjoint-union tree.
brlcad_add_test(
  NAME brep_corpus_die_shallow_sphere_union
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/die.g
    --component dots6.c
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_die_shallow_sphere_union.csv
    --rays 16384
    --timeout-ms 30000
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_die_shallow_sphere_union PROPERTIES TIMEOUT 45)

# The last subtraction in the ring assembly uses the same taper
# that is added back in the region. Recutting it exhausted the SSI.
add_exact_corpus_test(aet xyzring.r filled_cut 5 262144 TIMEOUT 120
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# One end of the taper lies inside the tube. Both intersections
# with the shortened meridian must survive the previous ring cut.
add_exact_corpus_test(aet xyzpanel.r entering_taper 18 262144 TIMEOUT 120
  --ray-tolerance 0.000005 --require-trim-closure --check-trim-loops
  --require-distinct-corners --require-connected-fans)

# Regularizing the 0.01 mm plate lost about a tenth of its occupied
# length even when the ray interval counts agreed.  The scaled retry must
# preserve the original thickness and the nonplanar cap.
brlcad_add_test(
  NAME brep_corpus_aet_xypanel_nonplanar_cap
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/aet.g
    --component xypanel.r
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_aet_xypanel.csv
    --rays 65536
    --ray-tolerance 0.000005
    --timeout-ms 90000
    --require-semantic-pass
    --require-material-match
    --require-faces 8
    --require-fidelity exact
)
set_tests_properties(brep_corpus_aet_xypanel_nonplanar_cap PROPERTIES TIMEOUT 120)

function(add_brep_corpus_arrangement_regression test_name database component)
  brlcad_add_test(
    NAME ${test_name}
    COMMAND test_brep_corpus
      --database ${CMAKE_BINARY_DIR}/share/db/${database}
      --component ${component}
      --output ${CMAKE_CURRENT_BINARY_DIR}/${test_name}.csv
      --rays 4096
      --timeout-ms 30000
      --require-semantic-pass
  )
  set_tests_properties(${test_name} PROPERTIES TIMEOUT 45)
endfunction()

# Reversed overlap intervals on closed trims must retain their parameter/UV
# endpoint pairing.  Losing that pairing over-selects a neighboring span and
# leaves the arrangement graph unbalanced.
add_brep_corpus_arrangement_regression(brep_corpus_arrangement_demo_r9m48 demo.g r9m48)
add_brep_corpus_arrangement_regression(brep_corpus_arrangement_galileo_cutouts galileo.g cutouts)
add_brep_corpus_arrangement_regression(brep_corpus_arrangement_galileo_frontcut galileo.g frontcut)
add_brep_corpus_arrangement_regression(brep_corpus_arrangement_m35_r394 m35.g r394)
add_brep_corpus_arrangement_regression(brep_corpus_arrangement_m35_r411 m35.g r411)
add_brep_corpus_arrangement_regression(brep_corpus_arrangement_star_cutouts star.g cutouts)
add_brep_corpus_arrangement_regression(brep_corpus_arrangement_star_frontcut star.g frontcut)
add_brep_corpus_arrangement_regression(brep_corpus_arrangement_star_r16 star.g r16)

add_custom_target(
  brep-corpus-matrix
  COMMAND test_brep_corpus
    --database-dir ${CMAKE_BINARY_DIR}/share/db
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_matrix.csv
    --rays 16384
    --max-rays 262144
    --timeout-ms 60000
    --manifold-shadow
  DEPENDS test_brep_corpus
  COMMENT "Evaluating the component-level share/db B-Rep corpus matrix"
  VERBATIM
)

brlcad_addexec(test_brep_boolean_box_cut brep_boolean_box_cut.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_box_cut COMMAND test_brep_boolean_box_cut)
set_tests_properties(brep_boolean_box_cut PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_shared_edge brep_boolean_shared_edge.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_shared_edge COMMAND test_brep_boolean_shared_edge)
set_tests_properties(brep_boolean_shared_edge PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_short_ssi brep_boolean_short_ssi.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_short_ssi COMMAND test_brep_boolean_short_ssi)
set_tests_properties(brep_boolean_short_ssi PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_native_contacts brep_boolean_native_contacts.cpp "libbrep;libbg;libbu" TEST)
brlcad_add_test(NAME brep_boolean_native_contacts COMMAND test_brep_boolean_native_contacts)
set_tests_properties(brep_boolean_native_contacts PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_coplanar_overlap brep_boolean_coplanar_overlap.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_coplanar_overlap COMMAND test_brep_boolean_coplanar_overlap)
set_tests_properties(brep_boolean_coplanar_overlap PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_coplanar_sliver brep_boolean_coplanar_sliver.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_coplanar_sliver COMMAND test_brep_boolean_coplanar_sliver)
set_tests_properties(brep_boolean_coplanar_sliver PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_ssi_events brep_ssi_events.cpp "libbrep;libbu" TEST)
if(BUILD_TESTING AND TARGET test_brep_ssi_events)
  target_include_directories(test_brep_ssi_events SYSTEM PRIVATE ${GTE_INCLUDE_DIR} ${EIGEN3_INCLUDE_DIR})
endif()
brlcad_add_test(NAME brep_ssi_events COMMAND test_brep_ssi_events)
# Includes four cylinder intersections with both operand orders and rim heights.
set_tests_properties(brep_ssi_events PROPERTIES TIMEOUT 45)

brlcad_addexec(test_brep_spheroid_bounds brep_spheroid_bounds.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_spheroid_bounds COMMAND test_brep_spheroid_bounds)
set_tests_properties(brep_spheroid_bounds PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_intersection_resource_limit brep_intersection_resource_limit.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_intersection_resource_limit COMMAND test_brep_intersection_resource_limit)
set_tests_properties(brep_intersection_resource_limit PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_surface_domain brep_surface_domain.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_surface_domain COMMAND test_brep_surface_domain)
set_tests_properties(brep_surface_domain PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_subsurface_split "brep_subsurface_split.cpp;../Subsurface.cpp" "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_subsurface_split COMMAND test_brep_subsurface_split)
set_tests_properties(brep_subsurface_split PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_curve_overlap_events brep_curve_overlap_events.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_curve_overlap_events COMMAND test_brep_curve_overlap_events)
set_tests_properties(brep_curve_overlap_events PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_curve_equivalence brep_curve_equivalence.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_curve_equivalence COMMAND test_brep_curve_equivalence)
set_tests_properties(brep_curve_equivalence PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_loop_degenerate brep_boolean_loop_degenerate.cpp "libbrep;libbg;libbu" TEST)
brlcad_add_test(NAME brep_boolean_loop_degenerate COMMAND test_brep_boolean_loop_degenerate)
set_tests_properties(brep_boolean_loop_degenerate PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_endpoint_pair brep_boolean_endpoint_pair.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_endpoint_pair COMMAND test_brep_boolean_endpoint_pair)
set_tests_properties(brep_boolean_endpoint_pair PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_manifold_provenance brep_boolean_manifold_provenance.cpp "manifold::manifold;libbu" TEST)
brlcad_add_test(NAME brep_boolean_manifold_provenance COMMAND test_brep_boolean_manifold_provenance)
set_tests_properties(brep_boolean_manifold_provenance PROPERTIES TIMEOUT 30)

brlcad_addexec(test_brep_boolean_manifold brep_boolean_manifold.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_boolean_manifold COMMAND test_brep_boolean_manifold)
set_tests_properties(brep_boolean_manifold PROPERTIES TIMEOUT 60)

brlcad_addexec(test_brep_shape_recognition_sphere brep_shape_recognition_sphere.cpp "libbrep-static;libbu-static" TEST)
brlcad_add_test(NAME brep_shape_recognition_sphere COMMAND test_brep_shape_recognition_sphere)

brlcad_add_test(
  NAME brep_boolean
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean/brep_boolean_tests.g
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_empty_intersection
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_empty/brep_boolean_tests.g
    -DCOMBINATION=00006_non-trivally_disjoint_intersection.c
    -DEXPECT_EMPTY=ON
    -DDIRECT_BOOLEAN=ON
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_empty_intersection PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_closed_ssi
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_closed_ssi/brep_boolean_tests.g
    -DCOMBINATION=00007_large_volume_union.c
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_closed_ssi PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_shared_edge_database
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_shared_edge/brep_boolean_tests.g
    -DSHARED_EDGE_CONTACT=ON
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_shared_edge_database PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_partial_shared_face_subtraction
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_partial_shared_face_subtraction/brep_boolean_tests.g
    -DCOMBINATION:STRING=00026_planar_partially_shared_face_no_shared_volume_subtraction.c
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_partial_shared_face_subtraction PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_partial_shared_face_intersection
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_partial_shared_face_intersection/brep_boolean_tests.g
    -DCOMBINATION:STRING=00027_planar_partially_shared_face_no_shared_volume_intersection.c
    -DEXPECT_EMPTY=ON
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_partial_shared_face_intersection PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_partial_shared_face_union
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_partial_shared_face_union/brep_boolean_tests.g
    -DCOMBINATION:STRING=00030_planar_1_shared_face_shared_volume_union.c
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_partial_shared_face_union PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_full_shared_face_union
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_full_shared_face_union/brep_boolean_tests.g
    -DCOMBINATION:STRING=00028_planar_fully_shared_face_no_shared_volume_union.c
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_full_shared_face_union PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_full_shared_face_subtraction
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/../../librt/tests/brep_boolean_tests.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_full_shared_face_subtraction/brep_boolean_tests.g
    -DCOMBINATION:STRING=00029_planar_fully_shared_face_no_shared_volume_subtraction.c
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_full_shared_face_subtraction PROPERTIES TIMEOUT 30)

function(add_m35_boolean_test component)
  set(test_name brep_boolean_m35_${component})
  brlcad_add_test(
    NAME ${test_name}
    COMMAND ${CMAKE_COMMAND}
      -DMGED=$<TARGET_FILE:mged>
      -DSOURCE_DB=${CMAKE_BINARY_DIR}/share/db/m35.g
      -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/${test_name}/m35.g
      -DCOMBINATION:STRING=${component}
      ${ARGN}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
  set_tests_properties(${test_name} PROPERTIES TIMEOUT 30)
endfunction()

add_m35_boolean_test(r614)
# A collapsed torus seam can pass IsSolid while its two diagonal
# trims occupy the same chart coordinates and prevent triangulation.
add_m35_boolean_test(r828 -DMESH_REL=0.01)
add_m35_boolean_test(r854)

brlcad_add_test(
  NAME brep_boolean_tree_retries
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DBREP_CORPUS=$<TARGET_FILE:test_brep_corpus>
    -DSOURCE_DB=${CMAKE_BINARY_DIR}/share/db/havoc.g
    -DTAPER_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_crossed_cylinders.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_tree_retries/havoc.g
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean_tree_retry.cmake)
set_tests_properties(brep_boolean_dplot brep_boolean_tree_retries
  PROPERTIES TIMEOUT ${brep_boolean_script_timeout})
unset(brep_boolean_script_timeout)

brlcad_add_test(
  NAME brep_boolean_cloud_r_bak
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_BINARY_DIR}/share/db/cube.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_cloud_r_bak/cube.g
    -DCOMBINATION:STRING=cloud.r.bak
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean.cmake)
set_tests_properties(brep_boolean_cloud_r_bak PROPERTIES TIMEOUT 30)

brlcad_add_test(
  NAME brep_boolean_bounded_halfspace
  COMMAND ${CMAKE_COMMAND}
    -DMGED=$<TARGET_FILE:mged>
    -DSOURCE_DB=${CMAKE_BINARY_DIR}/share/db/cube.g
    -DTEST_DB=${CMAKE_CURRENT_BINARY_DIR}/brep_boolean_bounded_halfspace/cube.g
    -P ${CMAKE_CURRENT_SOURCE_DIR}/brep_boolean_halfspace.cmake)
set_tests_properties(brep_boolean_bounded_halfspace PROPERTIES TIMEOUT 60)
set_tests_properties(
  brep_boolean_dplot brep_boolean_tree_retries
  brep_boolean_shared_edge_database brep_boolean_bounded_halfspace
  PROPERTIES RUN_SERIAL ${brep_boolean_script_serial})
unset(brep_boolean_script_serial)

# Even after absorption, the sphere and hyperboloid give thousands of
# patch pairs for a few dozen distinct points on a classification ray.
brlcad_add_test(
  NAME brep_corpus_operators_union_absorption
  COMMAND test_brep_corpus
    --database ${CMAKE_BINARY_DIR}/share/db/operators.g
    --component union
    --output ${CMAKE_CURRENT_BINARY_DIR}/brep_corpus_operators_union_absorption.csv
    --rays 4096
    --timeout-ms 180000
    --require-material-match
    --require-trim-closure
    --require-semantic-pass
    --require-fidelity exact
)
set_tests_properties(brep_corpus_operators_union_absorption PROPERTIES TIMEOUT 240)

# Replay serialized face-mesh failures without rerunning a complete BRep
# tessellation.  mesh.cpp emits this format at the exact repair failure site,
# making it useful both for diagnosis and for compact regression fixtures.
brlcad_addexec(test_brep_cdt_mesh brep_cdt_mesh.cpp "libbrep" TEST)
brlcad_add_test(
  NAME brep_cdt_mesh_single_bad_edge
  COMMAND test_brep_cdt_mesh "${CMAKE_CURRENT_SOURCE_DIR}/single_bad_edge.cdtmesh"
)

# A cyclic rotation of the same co-circular boundary must not change the CDT
# diagonal merely because its cpolyedge allocations have different addresses.
brlcad_addexec(test_brep_cdt_boundary_start brep_cdt_boundary_start.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_boundary_start COMMAND test_brep_cdt_boundary_start)

# An interior sample exactly on a constrained face boundary must not be passed
# to the triangulator a second time as a Steiner point.
brlcad_addexec(test_brep_cdt_boundary_steiner brep_cdt_boundary_steiner.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_boundary_steiner COMMAND test_brep_cdt_boundary_steiner)

# A closed source solid may not retain redundant open local-remesh islands
# after either retained-solid or same-source-face coverage validation.
brlcad_addexec(test_brep_cdt_spurious_components brep_cdt_spurious_components.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_spurious_components COMMAND test_brep_cdt_spurious_components)

brlcad_addexec(test_brep_cdt_local_defects brep_cdt_local_defects.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_local_defects COMMAND test_brep_cdt_local_defects)

brlcad_addexec(test_brep_cdt_healing brep_cdt_healing.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_healing COMMAND test_brep_cdt_healing)

# Explicit B-Rep edges wholly below min(BN_TOL_DIST, absmin) may be welded in
# derived mesh state.  Guard whole-curve selection, bounded non-transitive
# components, deterministic endpoint choice, adjacent edge propagation, and
# seam-copy provenance during zero-length constraint removal.
brlcad_addexec(test_brep_cdt_subtolerance brep_cdt_subtolerance.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_subtolerance COMMAND test_brep_cdt_subtolerance)

# A conical pole is one chart vertex even though its native rectangular UV
# domain has two periodic seam copies.  Exercise scale, rotation, translation,
# explicit pole identity, and chart/native evaluation round trips.
brlcad_addexec(test_brep_cdt_cone_chart brep_cdt_cone_chart.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_cone_chart COMMAND test_brep_cdt_cone_chart)

# A closed two-pole surface is a diamond after cutting its periodic seam.
# Verify explicit pole identities, chart/native round trips, constrained
# meridians, scale independence, six-direction geometric coverage, and
# certified solid assembly.
brlcad_addexec(test_brep_cdt_polar_chart brep_cdt_polar_chart.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_polar_chart COMMAND test_brep_cdt_polar_chart)

# A trimmed cylinder is unwrapped in physical angle-height coordinates.  Keep
# full periodic seams explicit despite fit offsets and equivalent-bound
# p-curves.
brlcad_addexec(test_brep_cdt_cylinder_chart brep_cdt_cylinder_chart.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_cdt_cylinder_chart COMMAND test_brep_cdt_cylinder_chart)

# Conversion-quality tessellation is a fail-closed transaction: status and
# diagnostics must describe every attempt, tolerance changes invalidate all
# derived state, and rebuilding the same input must produce identical arrays.
brlcad_addexec(test_brep_cdt_contract brep_cdt_contract.cpp "libbrep;librt" TEST)
brlcad_add_test(
  NAME brep_cdt_contract
  COMMAND test_brep_cdt_contract "${CMAKE_CURRENT_SOURCE_DIR}/cyl_hole.g" CUBE.s
)

# Fast display tessellation must be deterministic across worker counts, leave
# its const BRep input untouched, and stop cleanly at configured limits.
brlcad_addexec(test_brep_fast brep_fast.cpp "libbrep;librt" TEST)
brlcad_add_test(
  NAME brep_fast
  COMMAND test_brep_fast "${CMAKE_CURRENT_SOURCE_DIR}/cyl_hole.g" CUBE.s
)
brlcad_add_test(
  NAME brep_fast_closed
  COMMAND test_brep_fast "${CMAKE_CURRENT_SOURCE_DIR}/cyl_hole.g" PEG_ROT_LONG.s
)

# Display curve trees stop once a trim feature is below model-space display
# tolerance, before their independent working-memory guard is needed.
brlcad_addexec(test_brep_curvetree_display brep_curvetree_display.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_curvetree_display COMMAND test_brep_curvetree_display)

brlcad_addexec(test_brep_curvetree_extrema brep_curvetree_extrema.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_curvetree_extrema COMMAND test_brep_curvetree_extrema)

# Fast display recovery must retain thin nonlinear loops, reconstruct periodic
# caps and bands, repair malformed pcurves from their 3-D edges, and report
# exact zero-area imports separately from triangulation failures.
brlcad_addexec(test_brep_fast_repair brep_fast_repair.cpp "libbrep" TEST)
brlcad_add_test(NAME brep_fast_repair COMMAND test_brep_fast_repair)

# Standalone CDT hole-triangulation tests: verify that bg_nested_poly_triangulate
# produces no triangles whose centroid falls inside a hole polygon, for two
# faces from the NIST MBE PMI sample that are known to have multiple holes.
brlcad_addexec(test_brep_cdt_hole_face17 brep_cdt_hole_face17.c "libbg;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME brep_cdt_hole_face17 COMMAND test_brep_cdt_hole_face17)

brlcad_addexec(test_brep_cdt_hole_face27 brep_cdt_hole_face27.c "libbg;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME brep_cdt_hole_face27 COMMAND test_brep_cdt_hole_face27)

brlcad_addexec(test_brep_cdt_invalid brep_cdt_invalid.cpp "libbrep;libbu" TEST)
brlcad_add_test(NAME brep_cdt_invalid COMMAND test_brep_cdt_invalid)
if(BUILD_TESTING AND TARGET test_brep_cdt_invalid)
  set_tests_properties(brep_cdt_invalid PROPERTIES TIMEOUT 10)
endif()

brlcad_addexec(test_pullback_context pullback_context.cpp "libbrep;Threads::Threads" TEST)
brlcad_add_test(NAME brep_pullback_context COMMAND test_pullback_context)

cmakefiles(
  CMakeLists.txt
  brep_boolean_box_cut.cpp
  brep_boolean_armor2.asc
  brep_boolean_havoc_planar_bounds.asc
  brep_boolean_havoc_tangent_lines.asc
  brep_boolean_havoc_blade_joints.asc
  brep_boolean_havoc_pylon_joint.asc
  brep_boolean_havoc_narrow_strip.asc
  brep_boolean_havoc_parallel_cut.asc
  brep_boolean_annular_cuts.asc
  brep_boolean_chord_caps.asc
  brep_boolean_crease.asc
  brep_boolean_repeated_tools.asc
  brep_boolean_crossed_rims.asc
  brep_boolean_offset_caps.asc
  brep_boolean_annular_joins.asc
  brep_boolean_paired_cuts.asc
  brep_boolean_sphere_seam.asc
  brep_boolean_bore_clearance.asc
  brep_boolean_opposing_bores.asc
  brep_boolean_crossing_caps.asc
  brep_boolean_hole_cycle.asc
  brep_boolean_shallow_fillet.asc
  brep_boolean_shallow_tire.asc
  brep_boolean_tangent_bore.asc
  brep_boolean_tangent_boss.asc
  brep_boolean_eccentric_rim.asc
  brep_boolean_common_junctions.asc
  brep_boolean_crossed_rings.asc
  brep_boolean_torus_rim.asc
  brep_boolean_clipped_section.asc
  brep_boolean_clip_layer.asc
  brep_boolean_repeated_envelope.asc
  brep_boolean_ellipsoid_section.asc
  brep_boolean_ellipsoid_band.asc
  brep_boolean_ellipsoid_tip.asc
  brep_boolean_ruled_overlap.asc
  brep_boolean_touching_loops.asc
  brep_boolean_wall_trims.asc
  brep_boolean_shared_recess.asc
  brep_boolean_folded_return.asc
  brep_boolean_crossed_rulings.asc
  brep_boolean_havoc_crescent.asc
  brep_boolean_havoc_taper_cut.asc
  brep_boolean_oblique_wall.asc
  brep_boolean_shallow_taper.asc
  brep_boolean_shallow_cycle.asc
  brep_boolean_duct.asc
  brep_boolean_curved_crossing.asc
  brep_boolean_plate_strip.asc
  brep_boolean_hollow_joint.asc
  brep_boolean_common_rim.asc
  brep_boolean_overlap_cuts.asc
  brep_boolean_retained_corner.asc
  brep_boolean_rim_knot.asc
  brep_boolean_tangent_joint.asc
  brep_boolean_seam_return.asc
  brep_boolean_panel_joint.asc
  brep_boolean_round_elbow.asc
  brep_boolean_straight_return.asc
  brep_boolean_cone_axis.asc
  brep_boolean_conic_strips.asc
  brep_boolean_folded_cap.asc
  brep_boolean_partial_wall.asc
  brep_boolean_curved_roof.asc
  brep_boolean_crossing_tail.asc
  brep_boolean_cell_winding.asc
  brep_boolean_coplanar_ownership.asc
  brep_boolean_trim_carrier.asc
  brep_boolean_ruled_trim_carrier.asc
  brep_boolean_transverse_contact.asc
  brep_boolean_polyline_endpoint.asc
  brep_boolean_metric_winding.asc
  brep_boolean_paired_endpoints.asc
  brep_boolean_shared_trim_cuts.asc
  brep_boolean_section_corner.asc
  brep_boolean_native_contacts.asc
  brep_boolean_coplanar_recut.asc
  brep_boolean_split_sides.asc
  brep_boolean_sleeve.asc
  brep_boolean_interrupted_section.asc
  brep_boolean_tangent_rims.asc
  brep_boolean_taper_turn.asc
  brep_boolean_tapered_panels.asc
  brep_boolean_rail_clearance.asc
  brep_boolean_rail_contact.asc
  brep_boolean_strip_tip.asc
  brep_boolean_strip_winding.asc
  brep_boolean_windshield.asc
  brep_boolean_bore_seam.asc
  brep_boolean_bearing_ribs.asc
  brep_boolean_beaded_rim.asc
  brep_boolean_annular_rim_knot.asc
  brep_boolean_clip_return.asc
  brep_boolean_tapered_notch.asc
  brep_boolean_wall_junction.asc
  brep_boolean_panel_overlap.asc
  brep_boolean_floor_corner.asc
  brep_boolean_internal_caps.asc
  brep_boolean_input_edge.asc
  brep_boolean_skin_joint.asc
  brep_boolean_wall_cut.asc
  brep_boolean_cap_corner.asc
  brep_boolean_curved_attachment.asc
  brep_boolean_rim_section.asc
  brep_boolean_trim_clearance.asc
  brep_boolean_wedge_corners.asc
  brep_boolean_trim_ends.asc
  brep_boolean_arb_contact.asc
  brep_boolean_planar_joint.asc
  brep_boolean_planar_step.asc
  brep_boolean_offset_walls.asc
  brep_boolean_split_corner.asc
  brep_boolean_flush_parapet.asc
  brep_boolean_leaning_arch.asc
  brep_boolean_remote_cut.asc
  brep_boolean_return_clearance.asc
  brep_boolean_tapered_rib.asc
  brep_boolean_cover_rim.asc
  brep_boolean_profile_cuts.asc
  brep_boolean_inclined_spheroid.asc
  brep_boolean_rim_chain.asc
  brep_boolean_curved_cap_rim.asc
  brep_boolean_collapsed_strip.asc
  brep_boolean_fitted_rim.asc
  brep_boolean_ellipsoid_contact.asc
  brep_boolean_tangent_plane.asc
  brep_boolean_havoc_thin_union.asc
  brep_boolean_oblique_prism.asc
  brep_boolean_m35_open_profile.asc
  brep_boolean_m35_partial_cap.asc
  brep_boolean_annular_slot.asc
  brep_boolean_havoc_annular_rim.asc
  brep_boolean_polar_rim.asc
  brep_boolean_meridian_cap.asc
  brep_boolean_pipe_rim.asc
  brep_boolean_bored_plate.asc
  brep_boolean_offset_boss.asc
  brep_boolean_pipe_corner.asc
  brep_boolean_pipe_notch.asc
  brep_boolean_plate_pockets.asc
  brep_boolean_isolated_shells.asc
  brep_boolean_short_remainder.asc
  brep_boolean_tapered_wall.asc
  brep_boolean_wall_contact.asc
  brep_boolean_recessed_wall.asc
  brep_boolean_finite_cap.asc
  brep_boolean_nested_cuts.asc
  brep_boolean_overhang.asc
  brep_boolean_blind_seam.asc
  brep_boolean_stepped_notch.asc
  brep_boolean_split_caps.asc
  brep_boolean_common_support.asc
  brep_boolean_grazing_cylinders.asc
  brep_boolean_crossed_cylinders.asc
  brep_boolean_periodic_inner_loop.asc
  brep_boolean_periodic_chain.asc
  brep_boolean_coplanar_overlap.cpp
  brep_boolean_coplanar_sliver.cpp
  brep_corpus.cpp
  brep_corpus_thin_partition.cmake
  brep_boolean_dplot.cmake
  brep_boolean_snapshot.cpp
  brep_boolean_endpoint_pair.cpp
  brep_boolean_failures.cpp
  brep_boolean_loop_degenerate.cpp
  brep_boolean_manifold.cpp
  brep_boolean_manifold_provenance.cpp
  brep_boolean_resource_limit.cpp
  brep_boolean_shared_edge.cpp
  brep_boolean_short_ssi.cpp
  brep_boolean_native_contacts.cpp
  brep_boolean_trim_carrier.cpp
  brep_boolean_tolerances.cpp
  brep_boolean_tree_retry.cmake
  brep_boolean_xor.cpp
  brep_boolean_vertex_hits.cpp
  brep_comb_conversion_failures.cpp
  brep_curve_equivalence.cpp
  brep_curve_overlap_events.cpp
  brep_intersection_resource_limit.cpp
  brep_surface_domain.cpp
  brep_subsurface_split.cpp
  brep_shape_recognition_sphere.cpp
  brep_ssi_events.cpp
  brep_spheroid_bounds.cpp
  ayam_hyperbolid.3dm
  assembly.cpp
  brep_point_inside.cpp
  brep_boolean.cmake
  brep_boolean_halfspace.cmake
  brep_cdt_invalid.cpp
  brep_cdt_hole_face17.c
  brep_cdt_hole_face27.c
  brep_cdt_boundary_start.cpp
  brep_cdt_boundary_steiner.cpp
  brep_cdt_contract.cpp
  brep_cdt_cone_chart.cpp
  brep_cdt_cylinder_chart.cpp
  brep_cdt_polar_chart.cpp
  brep_cdt_local_defects.cpp
  brep_cdt_healing.cpp
  brep_cdt_spurious_components.cpp
  brep_cdt_subtolerance.cpp
  brep_fast.cpp
  brep_fast_budget.cpp
  brep_curvetree_display.cpp
  brep_curvetree_extrema.cpp
  brep_fast_repair.cpp
  brep_cdt_mesh.cpp
  cyl_hole.g
  cyls_holes.g
  freecad_surface.stp
  nurbs_csg.g
  brep_boolean_partition_vertex.g
  brep_boolean_retained_fit.g
  brep_boolean_rim_lens.g
  brep_boolean_parallel_profiles.g
  brep_boolean_precise_crossings.g
  brep_boolean_inherited_rims.g
  brep_boolean_clipped_shell.g
  brep_boolean_short_chain.g
  brep_boolean_nested_supports.g
  brep_boolean_dsp_window.asc.in
  brep_boolean_nested_spheroids.asc
  plate_mode_samples.g
  plate_mode_samples_creo.stp
  plate_mode_samples_rhino.stp
  pullback_context.cpp
  single_bad_edge.cdtmesh
  test_curve_intersect.cpp
  test_point_intersect.cpp
  vsp.stp
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

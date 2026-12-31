brlcad_addexec(blend_fixture blend_fixture.cpp "libbu;librt" NO_INSTALL)

set(BLEND_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/tetra.blend")
add_custom_command(
  OUTPUT "${BLEND_FIXTURE}"
  COMMAND $<TARGET_FILE:blend_fixture> "${BLEND_FIXTURE}"
  DEPENDS blend_fixture
  VERBATIM
)
add_custom_target(blend_fixture_file ALL DEPENDS "${BLEND_FIXTURE}")
set_target_properties(blend_fixture_file PROPERTIES FOLDER "BRL-CAD Regression Tests/gcv")

gcv_regress_util(
  "blend"
  "tetra.blend"
  DEPS "gcv;gcv-blend;blend_fixture_file"
  EXPECTED_FILE_SIZE "15136"
  EXPECTED_FILE_SIZE_DELTA "128"
)

if(BUILD_TESTING AND TARGET blend_fixture AND TARGET gcv AND TARGET gcv-blend)
  add_test(NAME regress-gcv-blend-legacy-faces COMMAND "${CMAKE_COMMAND}"
    -DFIXTURE=$<TARGET_FILE:blend_fixture> -DGCV=$<TARGET_FILE:gcv>
    -DWORK=${CMAKE_CURRENT_BINARY_DIR}/legacy-faces
    -P ${CMAKE_CURRENT_SOURCE_DIR}/legacy_faces.cmake)
  brlcad_regression_test(regress-gcv-blend-legacy-faces
    "blend_fixture;gcv;gcv-blend" TEST_DEFINED)
endif()

distclean("${BLEND_FIXTURE}" "${CMAKE_CURRENT_BINARY_DIR}/legacy-faces")

cmakefiles(
  CMakeLists.txt
  blend_fixture.cpp
  legacy_faces.cmake
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

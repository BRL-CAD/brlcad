brlcad_add_test(
  NAME util_bwcrop_single_axis
  COMMAND
    "${CMAKE_COMMAND}" "-DBWCROP=$<TARGET_FILE:bwcrop>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_bwcrop_single_axis.cmake"
)

brlcad_add_test(
  NAME util_pixdiff_bytes
  COMMAND
    "${CMAKE_COMMAND}" "-DPIXDIFF=$<TARGET_FILE:pixdiff>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_pixdiff_bytes.cmake"
)

brlcad_add_test(
  NAME util_pixdiff_pix
  COMMAND
    "${CMAKE_COMMAND}" "-DPIXDIFF=$<TARGET_FILE:pixdiff>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_pixdiff_pix.cmake"
)

brlcad_add_test(
  NAME util_pixembed_edge_replication
  COMMAND
    "${CMAKE_COMMAND}" "-DPIXEMBED=$<TARGET_FILE:pixembed>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_pixembed_edge_replication.cmake"
)

brlcad_add_test(
  NAME util_bwstat_statistics
  COMMAND
    "${CMAKE_COMMAND}" "-DBWSTAT=$<TARGET_FILE:bwstat>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_bwstat_statistics.cmake"
)

brlcad_add_test(
  NAME util_dpix_pix_byte_order
  COMMAND
    "${CMAKE_COMMAND}" "-DDPIX_PIX=$<TARGET_FILE:dpix-pix>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_dpix_pix_byte_order.cmake"
)

brlcad_add_test(
  NAME util_bwscale_endpoints
  COMMAND
    "${CMAKE_COMMAND}" "-DBWSCALE=$<TARGET_FILE:bwscale>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_bwscale_endpoints.cmake"
)

brlcad_add_test(
  NAME util_pix_sun_header
  COMMAND
    "${CMAKE_COMMAND}" "-DPIX_SUN=$<TARGET_FILE:pix-sun>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_pix_sun_header.cmake"
)
distclean("${CMAKE_CURRENT_BINARY_DIR}/pix-sun-header-input.pix"
  "${CMAKE_CURRENT_BINARY_DIR}/pix-sun-header-output.ras")

brlcad_add_test(
  NAME util_wavelet_lowpass
  COMMAND
    "${CMAKE_COMMAND}" "-DWAVELET=$<TARGET_FILE:wavelet>" "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_wavelet_lowpass.cmake"
)

cmakefiles(
  CMakeLists.txt
  test_bwcrop_single_axis.cmake
  test_bwscale_endpoints.cmake
  test_bwstat_statistics.cmake
  test_dpix_pix_byte_order.cmake
  test_pixdiff_bytes.cmake
  test_pixdiff_pix.cmake
  test_pixembed_edge_replication.cmake
  test_pix_sun_header.cmake
  test_wavelet_lowpass.cmake
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

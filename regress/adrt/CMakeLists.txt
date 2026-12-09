if(TARGET adrt AND TARGET adrt_master AND TARGET adrt_slave)
  brlcad_addexec(
    regress_adrt "regress_adrt.cpp;../../src/adrt/protocol.c"
    "libbu;libpkg;ZLIB::ZLIB;${WINSOCK_LIB}" TEST
  )
  if(TARGET regress_adrt)
    target_include_directories(
      regress_adrt BEFORE PRIVATE
      ${BRLCAD_SOURCE_DIR}/src/adrt
      ${BRLCAD_SOURCE_DIR}/src/adrt/librender
    )
    set_target_properties(regress_adrt PROPERTIES FOLDER "BRL-CAD Regression Tests/adrt")
  endif()

  set(ADRT_MOSSG_PATH "${PROJECT_BINARY_DIR}/${DATA_DIR}/db/moss.g")
  brlcad_add_test(
    NAME regress-adrt
    COMMAND regress_adrt
      --adrt $<TARGET_FILE:adrt>
      --master $<TARGET_FILE:adrt_master>
      --slave $<TARGET_FILE:adrt_slave>
      --db "${ADRT_MOSSG_PATH}"
  )
  if(TEST regress-adrt)
    set_tests_properties(regress-adrt PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  endif()
  brlcad_regression_test(
    regress-adrt "adrt;adrt_master;adrt_slave;moss.g;regress_adrt"
    TEST_DEFINED TIMEOUT 180
  )
  distclean("${CMAKE_CURRENT_BINARY_DIR}/adrt.pix")
endif()

cmakefiles(CMakeLists.txt regress_adrt.cpp)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

if(BUILD_TESTING AND TARGET mged AND TARGET rt AND TARGET icv AND TARGET imgdiff AND TARGET woodsman.g AND TARGET ktank.g)
  configure_file(regress-joint.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/regress-joint.cmake" @ONLY)
  brlcad_add_test(
    NAME regress-joint
    COMMAND "${CMAKE_COMMAND}" -DMGED=$<TARGET_FILE:mged> -DICV=$<TARGET_FILE:icv> -DIMGDIFF=$<TARGET_FILE:imgdiff>
      -P "${CMAKE_CURRENT_BINARY_DIR}/regress-joint.cmake"
  )
  brlcad_regression_test(regress-joint "mged;rt;icv;imgdiff;woodsman.g;ktank.g" TEST_DEFINED)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-joint.cmake" "${CMAKE_CURRENT_BINARY_DIR}/woodsman"
    "${CMAKE_CURRENT_BINARY_DIR}/ktank")
endif()

cmakefiles(CMakeLists.txt regress-joint.cmake.in)

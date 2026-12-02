if(BUILD_TESTING)
  brlcad_addexec(
    adrt_tienet_test
    "../tienet.c;tienet_test.c"
    "libbu;${WINSOCK_LIB}"
    TEST
  )
  target_include_directories(adrt_tienet_test BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
  brlcad_add_test(NAME adrt_tienet_resolver COMMAND adrt_tienet_test)
endif()

cmakefiles(CMakeLists.txt tienet_test.c)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

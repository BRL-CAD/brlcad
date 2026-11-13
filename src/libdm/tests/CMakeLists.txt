#  ************ libdm tests *************

brlcad_addexec(dm_test dm_test.c "libdm;libbu" TEST)

if(BUILD_TESTING)
  set(_dm_builtin_names)
  foreach(backend ${DM_BUILTIN_DISPLAYS})
    string(REGEX REPLACE "^dm_" "" backend_name "${backend}")
    list(APPEND _dm_builtin_names ${backend_name})
  endforeach()
  list(SORT _dm_builtin_names)
  set(_dm_loaded_names ${_dm_builtin_names} lazy-test)
  list(SORT _dm_loaded_names)
  # Null is always reported last, after the registered display backends.
  list(APPEND _dm_builtin_names nu)
  list(APPEND _dm_loaded_names nu)
  string(JOIN " " _dm_builtin_types ${_dm_builtin_names})
  string(JOIN " " _dm_loaded_types ${_dm_loaded_names})
  set(_dm_init_root "${CMAKE_CURRENT_BINARY_DIR}/backend_init")
  add_library(dm_init_plugin SHARED init_plugin.cpp)
  target_link_libraries(dm_init_plugin PRIVATE libdm)
  target_compile_definitions(dm_init_plugin PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  brlcad_set_output_directory(dm_init_plugin "${_dm_init_root}/${LIBEXEC_DIR}/dm")
  set_target_properties(dm_init_plugin PROPERTIES
    FOLDER "BRL-CAD Executables/Test Programs"
  )

  brlcad_addexec(test_dm_backend_init backend_init.cpp "libdm;Threads::Threads" TEST)
  add_dependencies(test_dm_backend_init dm_init_plugin)
  brlcad_add_test(NAME dm_backend_init COMMAND test_dm_backend_init enabled)
  brlcad_add_test(NAME dm_backend_init_blocked COMMAND test_dm_backend_init blocked)
  brlcad_add_test(NAME dm_backend_init_manual COMMAND test_dm_backend_init manual)
  brlcad_add_test(NAME dm_backend_init_common_blocked COMMAND test_dm_backend_init blocked)
  brlcad_add_test(NAME dm_backend_init_common_manual COMMAND test_dm_backend_init manual)
  set(_dm_init_tests dm_backend_init dm_backend_init_blocked dm_backend_init_manual
    dm_backend_init_common_blocked dm_backend_init_common_manual)
  set(_dm_common_tests dm_backend_init_common_blocked dm_backend_init_common_manual)
  if(TARGET libdm-static)
    brlcad_addexec(test_dm_static_backend_init backend_init.cpp "libdm-static;Threads::Threads" TEST)
    add_dependencies(test_dm_static_backend_init dm_init_plugin)
    brlcad_add_test(NAME dm_static_backend_init COMMAND test_dm_static_backend_init blocked)
    brlcad_add_test(NAME dm_static_backend_init_common COMMAND test_dm_static_backend_init blocked)
    list(APPEND _dm_init_tests dm_static_backend_init dm_static_backend_init_common)
    list(APPEND _dm_common_tests dm_static_backend_init_common)
  endif()
  set(_dm_init_environment "BRLCAD_ROOT=${_dm_init_root};DM_TEST_PLUGIN_STATE=unloaded;GED_NO_PLUGIN_SCAN=1")
  set_tests_properties(${_dm_init_tests} PROPERTIES
    TIMEOUT 15
    ENVIRONMENT "${_dm_init_environment};BRLCAD_NO_PLUGIN_SCAN=0;DM_NO_PLUGIN_SCAN=1"
  )
  set_property(TEST dm_backend_init PROPERTY ENVIRONMENT
    "${_dm_init_environment};BRLCAD_NO_PLUGIN_SCAN=0;DM_NO_PLUGIN_SCAN=0")
  set_property(TEST ${_dm_common_tests} PROPERTY ENVIRONMENT
    "${_dm_init_environment};BRLCAD_NO_PLUGIN_SCAN=1;DM_NO_PLUGIN_SCAN=0")

  foreach(test_target dm_init_plugin test_dm_backend_init test_dm_static_backend_init)
    if(TARGET ${test_target})
      target_compile_definitions(${test_target} PRIVATE
        "DM_TEST_BUILTIN_TYPES=\"${_dm_builtin_types}\""
        "DM_TEST_LOADED_TYPES=\"${_dm_loaded_types}\""
      )
      if(dm_txt IN_LIST DM_BUILTIN_DISPLAYS)
        target_compile_definitions(${test_target} PRIVATE DM_TEST_BUILTIN_TXT)
      endif()
      if(dm_X IN_LIST DM_BUILTIN_DISPLAYS)
        target_compile_definitions(${test_target} PRIVATE DM_TEST_BUILTIN_X)
      endif()
    endif()
  endforeach()
endif()

# dm_dlist_sensor register/fire/clear
brlcad_addexec(test_dm_dlist_sensor test_dlist_sensor.c "libdm;libbv;libbu" TEST)
brlcad_add_test(NAME dm_dlist_sensor COMMAND test_dm_dlist_sensor)

brlcad_addexec(test_dm_faceplate faceplate.c "libdm;libbu" TEST)
brlcad_add_test(NAME dm_faceplate COMMAND test_dm_faceplate)

brlcad_addexec(test_dm_status_text status_text.c "libdm;libbv;libbu" TEST)
brlcad_add_test(NAME dm_status_text COMMAND test_dm_status_text)

# Fontstash is a private libdm implementation detail.  Exercise it with a
# renderer mock so atlas, ownership, and UTF-8 behavior do not require OpenGL.
set_source_files_properties(fontstash_test.c PROPERTIES LANGUAGE CXX)
brlcad_addexec(test_fontstash fontstash_test.c "libbu;${M_LIBRARY}" TEST)
if(BUILD_TESTING AND TARGET test_fontstash)
  target_link_libraries(test_fontstash STRUETYPE::STRUETYPE)
  target_include_directories(
    test_fontstash
    PRIVATE
      ${CMAKE_SOURCE_DIR}/src/libdm/fontstash
  )
endif()

brlcad_add_test(
  NAME dm_fontstash
  COMMAND test_fontstash ${CMAKE_SOURCE_DIR}/misc/osifont/osifont-lgpl3fe.ttf
)

brlcad_addexec(test_fb_standard_stream test_fb_standard_stream.c "libdm;libbu" TEST)
brlcad_add_test(NAME dm_fb_standard_stream COMMAND test_fb_standard_stream)

brlcad_addexec(test_fb_disk_fd test_fb_disk_fd.c "libdm;libbu" TEST)
brlcad_add_test(NAME dm_fb_disk_fd COMMAND test_fb_disk_fd)

cmakefiles(CMakeLists.txt)
cmakefiles(
  dm_test.c
  backend_init.cpp
  init_plugin.cpp
  faceplate.c
  status_text.c
  fontstash_test.c
  test_dlist_sensor.c
  #test_fb_standard_stream.c
  test_fb_disk_fd.c
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

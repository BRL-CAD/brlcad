if(LIBDM_STATIC_CORE)
  set(static_icv_library libicv-static)
  foreach(variant shared static)
    if(variant STREQUAL "static")
      set(provider_library libdm-static)
      set(provider_icv_library ${static_icv_library})
    else()
      set(provider_library libdm)
      set(provider_icv_library libicv)
    endif()
    if(TARGET ${provider_library})
      brlcad_addexec(test_dm_${variant}_gl_provider gl_provider.cpp "${provider_library};${provider_icv_library}" TEST)
      brlcad_add_test(NAME dm_${variant}_gl_provider COMMAND test_dm_${variant}_gl_provider)
      set_tests_properties(dm_${variant}_gl_provider PROPERTIES
        ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}" TIMEOUT 30)
      brlcad_addexec(test_dm_${variant}_fb_store fb_store.cpp "${provider_library}" TEST)
      brlcad_add_test(NAME dm_${variant}_fb_store COMMAND test_dm_${variant}_fb_store)
    endif()
  endforeach()
  function(dm_add_aggregate_provider_test)
    if(TARGET libbrlcad)
      brlcad_addexec(test_dm_aggregate_gl_provider "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/gl_provider.cpp" "libbrlcad;libicv" TEST)
      brlcad_add_test(NAME dm_aggregate_gl_provider COMMAND test_dm_aggregate_gl_provider)
      set_tests_properties(dm_aggregate_gl_provider PROPERTIES
        ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}" TIMEOUT 30)
    endif()
  endfunction()
  cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL dm_add_aggregate_provider_test)
endif()

#  ************ libdm tests *************

brlcad_addexec(test_dm_window_provider window_provider.cpp "libdm;libbu" TEST)
brlcad_add_test(NAME dm_window_provider COMMAND test_dm_window_provider)
if(TARGET libdm-static)
  brlcad_addexec(test_dm_static_window_provider window_provider.cpp "libdm-static" TEST)
  brlcad_add_test(NAME dm_static_window_provider COMMAND test_dm_static_window_provider)
endif()

if(BUILD_TESTING AND
   (dm_wgl IN_LIST DM_BUILTIN_DISPLAYS OR TARGET dm-wgl))
  set(wgl_test_provider libdm)
  if(TARGET dm-wgl)
    set(wgl_test_provider dm-wgl)
  endif()
  # Compile the actual framebuffer implementation under both Windows
  # character sets, without creating a window or requiring an OpenGL context.
  foreach(charset ansi unicode)
    set(cursor_target test_dm_wgl_${charset})
    add_library(${cursor_target} OBJECT ../wgl/if_wgl.c)
    target_include_directories(${cursor_target} PRIVATE
      $<TARGET_PROPERTY:${wgl_test_provider},INCLUDE_DIRECTORIES>
      ${CMAKE_SOURCE_DIR}/src/libdm/wgl/wintk)
    target_compile_definitions(${cursor_target} PRIVATE
      $<TARGET_PROPERTY:${wgl_test_provider},COMPILE_DEFINITIONS>
      BRLCADBUILD HAVE_CONFIG_H FB_USE_INTERNAL_API)
    if(charset STREQUAL "unicode")
      target_compile_definitions(${cursor_target} PRIVATE UNICODE _UNICODE)
    else()
      target_compile_options(${cursor_target} PRIVATE -UUNICODE -U_UNICODE)
    endif()
    set_target_properties(${cursor_target} PROPERTIES
      FOLDER "BRL-CAD Executables/Test Programs")
  endforeach()
  add_test(NAME dm_wgl_character_sets COMMAND "${CMAKE_COMMAND}"
    --build "${CMAKE_BINARY_DIR}" --config $<CONFIG>
    --target test_dm_wgl_ansi test_dm_wgl_unicode)
  set_tests_properties(dm_wgl_character_sets PROPERTIES RUN_SERIAL TRUE)
endif()

brlcad_addexec(dm_test dm_test.c "libdm;libbu" TEST)

if(BUILD_TESTING)
  set(_dm_builtin_names)
  foreach(backend ${DM_BUILTIN_DISPLAYS})
    string(REGEX REPLACE "^dm_" "" backend_name "${backend}")
    list(APPEND _dm_builtin_names ${backend_name})
  endforeach()
  function(dm_test_backend_types result)
    set(names ${ARGN})
    list(SORT names)
    set(ordered)
    # Legacy Tk backends precede other registered interfaces in this order.
    foreach(backend wgl ogl tkswrast X)
      if(backend IN_LIST names)
        list(APPEND ordered ${backend})
        list(REMOVE_ITEM names ${backend})
      endif()
    endforeach()
    list(APPEND ordered ${names} nu)
    string(JOIN " " types ${ordered})
    set(${result} "${types}" PARENT_SCOPE)
  endfunction()
  list(REMOVE_ITEM _dm_builtin_names swrast)
  dm_test_backend_types(_dm_builtin_types ${_dm_builtin_names})
  dm_test_backend_types(_dm_loaded_types ${_dm_builtin_names} lazy-test)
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

if(BRLCAD_ENABLE_TK)
  set(TCL_ENABLE_TK ON)
  find_package_tcl(TCL)
endif()
if(BRLCAD_ENABLE_TK AND TCL_FOUND AND TK_FOUND)
  brlcad_addexec(test_dm_tk_gl tk_gl.cpp "libdm;libicv;${TCL_LIBRARY};${TK_LIBRARY}" TEST)
  if(TARGET test_dm_tk_gl)
    set(tk_gl_targets test_dm_tk_gl)
    if(LIBDM_STATIC_CORE AND TARGET libdm-static)
      brlcad_addexec(test_dm_static_tk_gl tk_gl.cpp
        "libdm-static;${static_icv_library};${TCL_LIBRARY};${TK_LIBRARY}" TEST)
      if(TARGET test_dm_static_tk_gl)
        target_compile_definitions(test_dm_static_tk_gl PRIVATE DM_TEST_STATIC_NATIVE)
        list(APPEND tk_gl_targets test_dm_static_tk_gl)
        foreach(backend ogl wgl tkswrast togl)
          if(dm_${backend} IN_LIST DM_BUILTIN_DISPLAYS)
            brlcad_add_test(NAME dm_tk_static_${backend} COMMAND test_dm_static_tk_gl ${backend})
            set_tests_properties(dm_tk_static_${backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30
              ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}")
          endif()
        endforeach()
      endif()
    endif()
    foreach(test_target ${tk_gl_targets})
      target_include_directories(${test_target} SYSTEM PRIVATE ${TCL_INCLUDE_PATH} ${TK_INCLUDE_PATH})
      # tk.h includes the X11 headers when Tk uses X11, which are not on
      # the default include path everywhere (e.g. XQuartz on macOS).
      if("${TK_WINDOWING_SYSTEM}" STREQUAL "x11")
	target_include_directories(${test_target} SYSTEM PRIVATE ${BRLCAD_X11_INCLUDE_DIRS})
      endif()
    endforeach()
    add_dependencies(test_dm_tk_gl dm_plugins_sentinel)
    set(tk_gl_backends tkswrast)
    if(dm_ogl IN_LIST DM_BUILTIN_DISPLAYS OR TARGET dm-ogl)
      list(APPEND tk_gl_backends ogl)
    endif()
    if(dm_wgl IN_LIST DM_BUILTIN_DISPLAYS OR TARGET dm-wgl)
      list(APPEND tk_gl_backends wgl)
    endif()
    if(dm_togl IN_LIST DM_BUILTIN_DISPLAYS OR TARGET dm-togl)
      list(APPEND tk_gl_backends togl)
    endif()
    foreach(backend ${tk_gl_backends})
      brlcad_add_test(NAME dm_tk_${backend} COMMAND test_dm_tk_gl ${backend})
      set_tests_properties(dm_tk_${backend} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30
        ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}")
    endforeach()
    # Togl captures read the X window, which other tests' windows can cover.
    foreach(togl_test dm_tk_togl dm_tk_static_togl)
      if(TEST ${togl_test})
        set_tests_properties(${togl_test} PROPERTIES RUN_SERIAL TRUE)
      endif()
    endforeach()
  endif()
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

if(BRLCAD_ENABLE_OPENGL AND OPENGL_TARGETS)
  brlcad_addexec(test_glfontstash_headers glfontstash_headers.cpp
    "libbu;${OPENGL_TARGETS};STRUETYPE::STRUETYPE;${M_LIBRARY}" TEST)
  if(TARGET test_glfontstash_headers)
    target_include_directories(test_glfontstash_headers PRIVATE
      ${CMAKE_SOURCE_DIR}/src/libdm/fontstash)
  endif()
  brlcad_add_test(NAME dm_glfontstash_legacy_headers COMMAND test_glfontstash_headers)
endif()

brlcad_addexec(test_fb_standard_stream test_fb_standard_stream.c "libdm;libbu" TEST)
brlcad_add_test(NAME dm_fb_standard_stream COMMAND test_fb_standard_stream)

brlcad_addexec(test_fb_disk_fd test_fb_disk_fd.c "libdm;libbu" TEST)
brlcad_add_test(NAME dm_fb_disk_fd COMMAND test_fb_disk_fd)

cmakefiles(CMakeLists.txt)
cmakefiles(
  dm_test.c
  fb_store.cpp
  framebuffer_contract.h
  gl_provider.cpp
  window_provider.cpp
  tk_gl.cpp
  backend_init.cpp
  init_plugin.cpp
  faceplate.c
  status_text.c
  fontstash_test.c
  glfontstash_headers.cpp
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

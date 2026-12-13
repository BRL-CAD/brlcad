if(BRLCAD_ENABLE_TCL)
  brlcad_addexec(tclcad_check_bindings check_bindings.cpp "libtclcad;libdm" TEST)
  if(TARGET m35.g)
    add_dependencies(tclcad_check_bindings m35.g)
  endif()
  brlcad_add_test(NAME tclcad_bindings COMMAND tclcad_check_bindings)
  if(TEST tclcad_bindings)
    set_tests_properties(tclcad_bindings PROPERTIES ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}")
  endif()
  brlcad_addexec(tclcad_check_ged_cmds check_tclcad_cmds.cpp "libtclcad;libged" TEST)
  if(TARGET tclcad_check_ged_cmds)
    add_dependencies(tclcad_check_ged_cmds libtclcad ged_plugins)
  endif(TARGET tclcad_check_ged_cmds)
  brlcad_add_test(NAME tclcad_test_ged_cmds_exist COMMAND tclcad_check_ged_cmds)
  brlcad_addexec(tclcad_check_itcl check_itcl.cpp "libtclcad" TEST)
  brlcad_addexec(tclcad_check_multi_interp check_multi_interp.cpp "libtclcad" TEST)
  brlcad_addexec(tclcad_check_namespace check_namespace.cpp "libtclcad" TEST)
  if(TARGET m35.g)
    add_dependencies(tclcad_check_multi_interp m35.g)
  endif()
  brlcad_add_test(NAME tclcad_test_itcl_version COMMAND tclcad_check_itcl)
  brlcad_add_test(NAME tclcad_test_namespace COMMAND tclcad_check_namespace)
  brlcad_add_test(NAME tclcad_test_multi_interp COMMAND tclcad_check_multi_interp)

  if(TKLITEHTML_SOURCES)
    set(widget_tests "${CMAKE_CURRENT_SOURCE_DIR}/../tklitehtml/tests")
    set(widget_test_command ${TCL_TCLSH} "${widget_tests}/embedded.tcl"
      $<TARGET_FILE:libtclcad> "${widget_tests}/all.tcl")
    if(BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
      brlcad_add_gui_test(NAME tclcad_test_tklitehtml COMMAND ${widget_test_command})
    else()
      brlcad_add_test(NAME tclcad_test_tklitehtml COMMAND ${widget_test_command})
    endif()
    if(TEST tclcad_test_tklitehtml)
      set_tests_properties(tclcad_test_tklitehtml PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
      if(BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
        set_property(TEST tclcad_test_tklitehtml APPEND PROPERTY ENVIRONMENT_MODIFICATION
          "LD_LIBRARY_PATH=path_list_prepend:$<TARGET_FILE_DIR:Xmin::ClientX11>")
      endif()
    endif()
  endif()

  if(BRLCAD_ENABLE_TK AND
     BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN" AND
     Xmin_RUN_EXECUTABLE)
    brlcad_add_gui_test(
      NAME tclcad_test_multi_interp_gui
      SCREEN 1280x960x24
      TIMEOUT 120
      COMMAND $<TARGET_FILE:tclcad_check_multi_interp> --gui
    )
  endif()
endif(BRLCAD_ENABLE_TCL)

cmakefiles(
  CMakeLists.txt
  check_tclcad_cmds.cpp
  check_itcl.cpp
  check_multi_interp.cpp
  check_namespace.cpp
  check_bindings.cpp
  itcl4_gui.tcl
  )

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

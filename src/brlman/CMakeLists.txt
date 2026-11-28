set(brlman_libs libbu ${IMM32_LIBRARY} ${COMCTL32_LIBRARY})

# Tcl/Tk version of brlman GUI
if(NOT BRLCAD_ENABLE_QT AND TARGET libtclcad AND TK_LIBRARY)
  brlcad_adddata(brlman.tcl tclscripts/brlman)

  set(brlman_libs libtclcad ${TCL_LIBRARY} ${TK_LIBRARY} ${brlman_libs})
endif(NOT BRLCAD_ENABLE_QT AND TARGET libtclcad AND TK_LIBRARY)

# Qt version of brlman GUI
if(BRLCAD_ENABLE_QT)
  find_package_qt(REQUIRED)

  if(Qt6Widgets_FOUND)
    set(brlman_libs libqtcad Qt6::Widgets Qt6::Gui ${brlman_libs})
  else()
    set(brlman_libs libqtcad Qt5::Widgets Qt5::Gui ${brlman_libs})
  endif(Qt6Widgets_FOUND)
endif(BRLCAD_ENABLE_QT)

# Building "GUI" doesn't matter except on Windows, but
# on Windows brlman works only in graphical mode - might
# as well behave "nicely" there.
brlcad_addexec(brlman brlman.cpp "${brlman_libs}" GUI)

if(NOT BRLCAD_ENABLE_QT AND TARGET libtclcad AND TK_LIBRARY)
  if(TARGET asciiquack)
    set(reflow_test_command ${TCL_TCLSH} "${CMAKE_CURRENT_SOURCE_DIR}/reflow_test.tcl"
      $<TARGET_FILE:libtclcad> $<TARGET_FILE:asciiquack>)
    if(BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
      brlcad_add_gui_test(NAME brlman-html-reflow SCREEN 2560x1200x24
        COMMAND ${reflow_test_command})
    else()
      brlcad_add_test(NAME brlman-html-reflow COMMAND ${reflow_test_command})
    endif()
    if(TEST brlman-html-reflow)
      set_tests_properties(brlman-html-reflow PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
    endif()
  endif()

  # A usable desktop is required; run this explicitly during viewer work.
  add_custom_target(brlman-navigation-test
    COMMAND ${TCL_TCLSH} "${CMAKE_CURRENT_SOURCE_DIR}/navigation_test.tcl"
      $<TARGET_FILE:libtclcad>
    DEPENDS libtclcad
    WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    USES_TERMINAL
    VERBATIM)
  set_target_properties(brlman-navigation-test PROPERTIES FOLDER "BRL-CAD Validation Testing")
endif()

if(BRLCAD_ENABLE_QT)
  target_compile_definitions(brlman PRIVATE USE_QT)
endif(BRLCAD_ENABLE_QT)
if(TK_LIBRARY)
  target_compile_definitions(brlman PRIVATE HAVE_TK)
endif(TK_LIBRARY)

if(NOT BRLCAD_ENABLE_QT AND TARGET brlman_tcl_cp)
  add_dependencies(brlman brlman_tcl_cp)
  add_dependencies(brlman TclIndexBld)
endif(NOT BRLCAD_ENABLE_QT AND TARGET brlman_tcl_cp)

if(TARGET TclIndexBld)
  add_dependencies(brlman TclIndexBld)
endif(TARGET TclIndexBld)

cmakefiles(
  CMakeLists.txt
  brlman.cpp
  brlman.tcl
  navigation_test.tcl
  reflow_test.tcl
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

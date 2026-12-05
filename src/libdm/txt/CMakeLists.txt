set(TXT_SRCS dm-txt.c)

if(BRLCAD_ENABLE_TCL)
  set(TCL_ENABLE_TK OFF)
  find_package_tcl(REQUIRED)

  dm_plugin_library(dm-txt
    ${TXT_SRCS}
    # The debug framebuffer is already compiled into libdm in built-in mode.
    PLUGIN_SOURCES if_debug.c
    BACKEND dm_txt
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/..
    SYSTEM_INCLUDES ${TCL_INCLUDE_PATH}
    LIBS libdm libbu ${TCL_LIBRARY}
  )
endif(BRLCAD_ENABLE_TCL)

cmakefiles(
  CMakeLists.txt
  ${TXT_SRCS}
  if_debug.c
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

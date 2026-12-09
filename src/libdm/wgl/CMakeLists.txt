set(WGL_SRCS dm-wgl.c if_wgl.c)

if(WIN32 AND BRLCAD_ENABLE_OPENGL AND OPENGL_TARGETS AND BRLCAD_ENABLE_TK)

  set(TCL_ENABLE_TK ON)
  find_package_tcl(TCL)

  if(TCL_FOUND AND TK_FOUND)
    include_directories(
      ${CMAKE_CURRENT_SOURCE_DIR}
      ${BRLCAD_BINARY_DIR}/include
      ${BRLCAD_SOURCE_DIR}/include
      ${TCL_INCLUDE_PATH}
      ${TK_INCLUDE_PATH}
      # Private Tk headers needed for the internal Tk function TkWinGetHWND
      ${CMAKE_CURRENT_SOURCE_DIR}/wintk
    )

    set_property(SOURCE dm-wgl.c APPEND PROPERTY COMPILE_DEFINITIONS FB_USE_INTERNAL_API)
    set_property(SOURCE if_wgl.c APPEND PROPERTY COMPILE_DEFINITIONS FB_USE_INTERNAL_API)

    dm_plugin_library(dm-wgl
      ${WGL_SRCS}
      BACKEND dm_wgl
      FRAMEBUFFER wgl_interface
      INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/wintk
      SYSTEM_INCLUDES ${TCL_INCLUDE_PATH} ${TK_INCLUDE_PATH}
      DEFINITIONS FB_USE_INTERNAL_API
      LIBS libdm libbu ${TCL_LIBRARY} ${TK_LIBRARY} ${OPENGL_TARGETS}
    )
  endif(TCL_FOUND AND TK_FOUND)
endif()

cmakefiles(
  CMakeLists.txt
  ${WGL_SRCS}
  dm-wgl.h
  fb_wgl.h
  wintk/tkWinPort.h
  wintk/tkIntDecls.h
  wintk/tkWinInt.h
  wintk/tkInt.h
  wintk/tkWin.h
  wintk/tkIntPlatDecls.h
  wintk/tkPort.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

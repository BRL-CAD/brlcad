# Togl widget backend: Togl owns the Tk window and OpenGL context on every
# Tk platform and extgl does the drawing.  Built when a Togl library
# exposing the Togl3d C API is found (bext, or TOGL_ROOT).

set(TOGL_SRCS dm-togl.cpp)

if(BRLCAD_ENABLE_TK AND BRLCAD_ENABLE_OPENGL AND OPENGL_TARGETS)

  set(TCL_ENABLE_TK ON)
  find_package_tcl(TCL)

  find_path(TOGL_INCLUDE_DIR togl/togl.h
    HINTS ${TOGL_ROOT}/include ${BRLCAD_EXT_INSTALL_DIR}/include)
  find_library(TOGL_LIBRARY NAMES togl
    HINTS ${TOGL_ROOT}/lib ${BRLCAD_EXT_INSTALL_DIR}/lib)

  if(TCL_FOUND AND TK_FOUND AND TOGL_INCLUDE_DIR AND TOGL_LIBRARY)

    set(TOGL_SYSTEM_INCLUDES ${TOGL_INCLUDE_DIR} ${TCL_INCLUDE_PATH} ${TK_INCLUDE_PATH})
    set(TOGL_DEFINITIONS)
    if("${TK_WINDOWING_SYSTEM}" STREQUAL "x11")
      list(APPEND TOGL_SYSTEM_INCLUDES ${BRLCAD_X11_INCLUDE_DIRS})
    elseif("${TK_WINDOWING_SYSTEM}" STREQUAL "aqua")
      # Tk's Xlib emulation needs this to declare its X types and calls.
      list(APPEND TOGL_DEFINITIONS MAC_OSX_TK GL_SILENCE_DEPRECATION)
    endif()

    dm_plugin_library(dm-togl
      ${TOGL_SRCS}
      BACKEND dm_togl
      INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} ${BRLCAD_SOURCE_DIR}/src/libbu
      SYSTEM_INCLUDES ${TOGL_SYSTEM_INCLUDES}
      LIBS libdm libbu ${TOGL_LIBRARY} ${TCL_LIBRARY} ${TK_LIBRARY} ${OPENGL_TARGETS}
      DEFINITIONS ${TOGL_DEFINITIONS}
    )
  endif()
endif()

cmakefiles(
  CMakeLists.txt
  ${TOGL_SRCS}
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

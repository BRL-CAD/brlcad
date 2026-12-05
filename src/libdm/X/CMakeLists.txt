set(X_SRCS dm-X.c color.c if_X24.c)

if(BRLCAD_ENABLE_X11 AND BRLCAD_ENABLE_TK)

  if(BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "SYSTEM")
    find_package(X11)
  endif()

  set(TCL_ENABLE_TK ON)
  find_package_tcl()

  if(TCL_FOUND AND TK_FOUND)
    dm_plugin_library(dm-X
      ${X_SRCS}
      BACKEND dm_X
      FRAMEBUFFER X24_interface
      INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
      SYSTEM_INCLUDES ${PNG_INCLUDE_DIRS} ${BRLCAD_X11_INCLUDE_DIRS} ${TCL_INCLUDE_PATH} ${TK_INCLUDE_PATH}
      LIBS libdm libbu PNG::PNG ${TCL_LIBRARY} ${TK_LIBRARY} ${BRLCAD_X11_LIBRARIES}
      DEFINITIONS FB_USE_INTERNAL_API HAVE_TK
    )
  endif(TCL_FOUND AND TK_FOUND)
endif()

cmakefiles(
  CMakeLists.txt
  ${X_SRCS}
  dm-X.h
  fb_X.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

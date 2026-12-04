set(PLUGIN_LIBS libged libdm libbu)

set(DM_SRCS
  dm.c
  ert.cpp
  fb2pix.c
  fbclear.c
  fbserv.cpp
  overlay.c
  pix2fb.c
  png2fb.c
  rtwizard.c
  screengrab.c
)

if(NOT TARGET libdm)
  cmakefiles(${DM_SRCS} CMakeLists.txt fbserv_private.h)
  return()
endif()

# These commands require a renderer; keep them outside the built-in core.
ged_plugin_library(ged-dm
  ${DM_SRCS}
  LIBS ${PLUGIN_LIBS}
  PLUGIN_ONLY
)

cmakefiles(
  CMakeLists.txt
  fbserv_private.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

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

ged_plugin_library(ged-dm
  ${DM_SRCS}
  LIBS ${PLUGIN_LIBS}
)

cmakefiles(
  CMakeLists.txt
  fbserv.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

set(PLUGIN_LIBS libged libanalyze libwdb libbu)

ged_plugin_library(ged-interior
  interior.cpp
  LIBS ${PLUGIN_LIBS}
)

cmakefiles(
  CMakeLists.txt
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

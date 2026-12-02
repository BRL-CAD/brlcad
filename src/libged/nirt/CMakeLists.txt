set(PLUGIN_LIBS libged librt libbu)

ged_plugin_library(ged-nirt
  nirt.cpp
  ../../nirt/options.cpp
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

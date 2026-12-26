set(THREEMF_SRCS 3mf_write.cpp)

brlcad_find_package(LIB3MF)

if(TARGET lib3mf::lib3mf)
  gcv_plugin_library(gcv-3mf SHARED ${THREEMF_SRCS})
  target_link_libraries(gcv-3mf libgcv libwdb librt lib3mf::lib3mf)
  set_property(TARGET gcv-3mf APPEND PROPERTY COMPILE_DEFINITIONS BRLCADBUILD HAVE_CONFIG_H)
  validate_style(gcv-3mf "${THREEMF_SRCS}")
  plugin_setup(gcv-3mf gcv)
else()
  message("Warning - lib3mf not found - disabling 3MF GCV plugin\n")
endif()

cmakefiles(
  ${THREEMF_SRCS}
  CMakeLists.txt
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

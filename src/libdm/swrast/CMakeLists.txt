brlcad_find_package(OSMESA REQUIRED)

# Distinct source paths let libdm compile native and OSMesa implementations
# with independent headers and definitions, including in static archives.
set(SWRAST_SRCS dm-swrast.cpp fb-swrast.cpp)
foreach(source ${DM_GL_IMPLEMENTATION_SRCS})
  get_filename_component(source_name "${source}" NAME)
  set(wrapper "${CMAKE_CURRENT_BINARY_DIR}/osmesa-${source_name}")
  file(CONFIGURE OUTPUT "${wrapper}" CONTENT "#include \"${source}\"\n" @ONLY)
  distclean("${wrapper}")
  list(APPEND SWRAST_SRCS "${wrapper}")
endforeach()

include_directories(
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${BRLCAD_BINARY_DIR}/include
  ${BRLCAD_SOURCE_DIR}/include
  ${BRLCAD_SOURCE_DIR}/src/libbu
  ${BU_INCLUDE_DIRS}
  ${OSMESA_INCLUDE_DIR}
)

# Use the Mesa mechanism for mangling names so we don't collide with any
# system OpenGL libs
add_definitions(-DUSE_MGL_NAMESPACE)

set(swrast_linklibs libdm libbu STRUETYPE::STRUETYPE OSMESA::OSMESA)

dm_plugin_library(dm-swrast
  ${SWRAST_SRCS}
  BACKEND dm_swrast
  FRAMEBUFFER swrast_interface
  INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/.. ${BRLCAD_SOURCE_DIR}/src/libbu
  SYSTEM_INCLUDES ${OSMESA_INCLUDE_DIR}
  LIBS ${swrast_linklibs}
  DEFINITIONS OSMESA USE_MGL_NAMESPACE DMGL_LOCAL_IMPLEMENTATION
)

cmakefiles(
  CMakeLists.txt
  dm-swrast.cpp
  fb-swrast.cpp
  dm-swrast.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

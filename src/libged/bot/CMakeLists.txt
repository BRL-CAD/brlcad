find_package_eigen(REQUIRED)
BRLCAD_Find_Package(TinyGLTF REQUIRED)

set(BOT_LIBS libged libbg libbu tinygltf::tinygltf OpenVDB::openvdb ${WINSOCK_LIB})

set(
  BOT_SRCS
  bot_condense.c
  bot.cpp
  bot_decimate.c
  bot_face_fuse.c
  bot_face_sort.c
  bot_flip.c
  bot_flood_exterior.cpp
  bot_flood_occupancy.cpp
  bot_fuse.c
  bot_merge.c
  bot_smooth.c
  bot_split.c
  bot_sync.c
  bot_vertex_fuse.c
  dump/bot_dump.cpp
  dump/dxf.c
  dump/gltf.cpp
  dump/obj.c
  dump/sat.c
  dump/stl.c
  edbot.c
  check.cpp
  decimate.cpp
  exterior.cpp
  extrude.cpp
  info.cpp
  pick.cpp
  plot.cpp
  remesh.cpp
  repair.cpp
  smooth.cpp
  subdivide.cpp
)

# Large template instantiations can exceed the standard COFF section limit.
check_cxx_flag(bigobj VARS BOT_BIGOBJ_FLAG)

set(bot_fit_sources brep_fit.cpp brep_loft.cpp brep_periodic.cpp brep_section.cpp)
if(BRLCAD_ENABLE_BOT_BREP)
  # Only bext's C++17 package provides the complete chart and loft API.
  find_package(Metriko CONFIG QUIET COMPONENTS NURBS
    PATHS "${BRLCAD_EXT_NOINSTALL_DIR}" NO_DEFAULT_PATH)
  if(NOT Metriko_FOUND OR NOT Metriko_NURBS_FOUND OR NOT TARGET Metriko::metriko)
    message(FATAL_ERROR
      "bot brep requires Metriko with NURBS support. Rebuild bext with "
      "ENABLE_METRIKO=ON and its noinstall tree, or configure BRL-CAD "
      "with -DBRLCAD_ENABLE_BOT_BREP=OFF to omit the command.")
  endif()

  # The plugin incorporates template code even when no Metriko files ship.
  cmake_path(IS_PREFIX BRLCAD_EXT_NOINSTALL_DIR "${Metriko_DIR}" NORMALIZE _metriko_from_bext)
  if(_metriko_from_bext)
    set_property(GLOBAL APPEND PROPERTY BRLCAD_BEXT_INCORPORATED_COMPONENTS metriko)
  endif()
  unset(_metriko_from_bext)

  list(APPEND BOT_LIBS libbrep librt)
  list(APPEND BOT_SRCS to_brep.cpp ${bot_fit_sources})
  set_property(SOURCE bot.cpp APPEND PROPERTY COMPILE_DEFINITIONS BOT_BREP)
  set_property(SOURCE ${bot_fit_sources} PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)
  set_property(SOURCE brep_loft.cpp brep_periodic.cpp brep_section.cpp APPEND PROPERTY COMPILE_OPTIONS ${BOT_BIGOBJ_FLAG})

  # Keep the Metriko template build flags local to the chart fitter.
  set_property(SOURCE brep_fit.cpp APPEND PROPERTY INCLUDE_DIRECTORIES
    "$<TARGET_PROPERTY:Metriko::metriko,INTERFACE_INCLUDE_DIRECTORIES>")
  set_property(SOURCE brep_fit.cpp APPEND PROPERTY COMPILE_OPTIONS
    "$<TARGET_PROPERTY:Metriko::metriko,INTERFACE_COMPILE_OPTIONS>")

  find_package_opencv()
  if(OpenCV_FOUND)
    list(APPEND BOT_LIBS ${OpenCV_LIBRARIES})
    list(APPEND BOT_SRCS brep_summary.cpp)
    set_property(SOURCE to_brep.cpp APPEND PROPERTY COMPILE_DEFINITIONS BOT_BREP_SUMMARY)
    set_property(SOURCE brep_summary.cpp PROPERTY SKIP_UNITY_BUILD_INCLUSION ON)
    set_property(SOURCE brep_summary.cpp APPEND PROPERTY INCLUDE_DIRECTORIES "${OpenCV_INCLUDE_DIRS}")
  else()
    cmakefiles(brep_summary.cpp)
  endif()
else()
  cmakefiles(to_brep.cpp brep_summary.cpp ${bot_fit_sources})
endif()

# The OpenVDB LeafManager sentinel can trigger a false positive under LTO.
check_cxx_flag(fno-lto VARS BOT_OPENVDB_NO_LTO_FLAG)
set_property(
  SOURCE bot_flood_exterior.cpp bot_flood_occupancy.cpp
  APPEND PROPERTY COMPILE_OPTIONS
    ${OPENVDB_NO_WARNINGS_FLAG} ${BOT_OPENVDB_NO_LTO_FLAG} ${BOT_BIGOBJ_FLAG}
)

# altivec vectorization is broken in our bundled version of eigen.
# looks like it was fixed in upstream long time ago, so just disable
# for now with EIGEN_DONT_VECTORIZE.
# TODO: remove this / retest after next Eigen upgrade.
#
# Keep the OpenVDB compile options scoped to the plugin, including when
# LIBGED_STATIC_CORE is enabled.
ged_plugin_library(ged-bot
  PLUGIN_ONLY
  ${BOT_SRCS}
  INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
  SYSTEM_INCLUDES ${EIGEN3_INCLUDE_DIR}
  LIBS ${BOT_LIBS}
  DEFINITIONS "EIGEN_DONT_VECTORIZE"
)

cmakefiles(
  CMakeLists.txt
  bot_flood_occupancy.h
  concurrentqueue.h
  dump/ged_bot_dump.h
  ged_bot.h
  brep_fit.h
  brep_local.h
  brep_loft.h
  brep_summary.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

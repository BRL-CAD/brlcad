# declare all files regardless of compilation
set(
  art_ignore_files
  CMakeLists.txt
  art.h
  art.cpp
  materials.h
  materials.cpp
  brlcadplugin.h
  brlcadplugin.cpp
  tile.h
  tile.cpp
  display_exposure.h
  display_exposure.cpp
  aov_output.h
  aov_output.cpp
  render_control.h
  render_control.cpp
  render_control_test.cpp
  intersections_test.cpp
)
cmakefiles(${art_ignore_files})

if(NOT Appleseed_ROOT)
  set(Appleseed_ROOT "${CMAKE_BINARY_DIR}")
endif()
find_package(Appleseed)
if(NOT Appleseed_FOUND)
  message("'art' appleseed ray tracing is DISABLED")
  return()
endif(NOT Appleseed_FOUND)
message("Found Appleseed: ${Appleseed_LIBRARIES}")

list(PREPEND CMAKE_PREFIX_PATH "${Appleseed_ROOT}")
find_package(OpenImageIO CONFIG REQUIRED)

string(REPLACE "\\" "/" APPLESEED_CONF_ROOT ${Appleseed_ROOT}) # use forward slashes

# Appleseed's inline parameter helpers call OpenImageIO utility symbols.
set(
  ART_LIBS
  Threads::Threads
  libged
  librt
  libnmg
  libdm
  liboptical
  libicv
  ${Appleseed_LIBRARIES}
  OpenImageIO::OpenImageIO_Util
  ${M_LIBRARY}
)

set(
  ART_SRCS
  ../rt/do.c
  ../rt/opt.c
  ../rt/grid.c
  ../rt/usage.cpp
  art.cpp
  materials.cpp
  brlcadplugin.cpp
  tile.cpp
  render_control.cpp
  aov_output.cpp
  display_exposure.cpp
)

brlcad_addexec(art "${ART_SRCS}" "${ART_LIBS}" FOLDER Rt)
# The shared rt sources rely on translation-unit isolation for C globals.
set_target_properties(art PROPERTIES
  UNITY_BUILD OFF
  ART_RENDERER_PREFIX "${Appleseed_ROOT}"
)
target_compile_definitions(art PRIVATE "APPLESEED_ROOT=\"${APPLESEED_CONF_ROOT}\"")
target_include_directories(art BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(art SYSTEM PRIVATE ${Appleseed_INCLUDE_DIRS})

if(BUILD_TESTING)
  brlcad_addexec(art_render_control_test "render_control_test.cpp;render_control.cpp;tile.cpp;display_exposure.cpp" "${ART_LIBS}" TEST)
  set_target_properties(art_render_control_test PROPERTIES UNITY_BUILD OFF)
  target_include_directories(art_render_control_test SYSTEM PRIVATE ${ART_INCLUDE_DIRS})
  brlcad_addexec(art_intersection_test "intersections_test.cpp;brlcadplugin.cpp" "${ART_LIBS};libwdb" TEST)
  set_target_properties(art_intersection_test PROPERTIES UNITY_BUILD OFF)
  target_include_directories(art_intersection_test SYSTEM PRIVATE ${ART_INCLUDE_DIRS})
  target_include_directories(art_intersection_test PRIVATE "${CMAKE_SOURCE_DIR}/regress/art")
endif()

# copy precompiled appleseed.dll into same dir as art.exe

if(CMAKE_SHARED_LIBRARY_SUFFIX STREQUAL ".dll")
  # Locate the runtime separately from MSVC and MinGW import library names.
  get_filename_component(appleseed_library_dir "${Appleseed_LIBRARY}" DIRECTORY)
  find_file(
    appleseed_runtime_dll
    NAMES "${CMAKE_SHARED_LIBRARY_PREFIX}appleseed${CMAKE_SHARED_LIBRARY_SUFFIX}"
    HINTS "${appleseed_library_dir}/../${BIN_DIR}" "${Appleseed_ROOT}/${BIN_DIR}"
    NO_DEFAULT_PATH
    NO_CACHE
    REQUIRED
  )
  add_custom_command(
    TARGET art
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${appleseed_runtime_dll}" "$<TARGET_FILE_DIR:art>"
    COMMENT "Copying the appleseed runtime for art"
    VERBATIM
  )
endif(CMAKE_SHARED_LIBRARY_SUFFIX STREQUAL ".dll")

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

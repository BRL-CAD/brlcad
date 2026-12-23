set(
  gist_ignore_files
  CMakeLists.txt
  CONTRIBUTING.md
  FactsHandler.h
  IFPainter.h
  InformationGatherer.h
  LICENSE
  Options.h
  PerspectiveGatherer.h
  Position.h
  README.md
  RenderHandler.h
  Timing.h
  TODO
  pch.h
  picohash.h
  assets/brlLogo-nobg.png
)

set(
  GIST_SRCS
  FactsHandler.cpp
  IFPainter.cpp
  InformationGatherer.cpp
  main.cpp
  Options.cpp
  PerspectiveGatherer.cpp
  Position.cpp
  RenderHandler.cpp
)

cmakefiles(
  ${gist_ignore_files}
  ${GIST_SRCS}
)

find_package_opencv()

# Process the test directory before the early return so its source files are
# tracked even when OpenCV is unavailable.
add_subdirectory(tests)

if(NOT OpenCV_FOUND)
  message("OpenCV is DISABLED")
  return()
endif(NOT OpenCV_FOUND)
message("Found OpenCV: ${OpenCV_LIBRARIES}")

brlcad_addexec(gist "${GIST_SRCS}" "libbu;librt;libged;${OpenCV_LIBRARIES}" ARG_SCHEMA)
target_include_directories(gist BEFORE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(gist SYSTEM PRIVATE ${OpenCV_INCLUDE_DIRS})

# use our bundled font
if(TARGET osifont_osifont-lgpl3fe_ttf_cp)
  add_dependencies(gist osifont_osifont-lgpl3fe_ttf_cp)
endif()

if(CMAKE_SHARED_LIBRARY_SUFFIX STREQUAL ".dll")
  add_custom_command(
    TARGET gist
    POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_RUNTIME_DLLS:gist> $<TARGET_FILE_DIR:gist>
    COMMAND_EXPAND_LISTS
  )
endif(CMAKE_SHARED_LIBRARY_SUFFIX STREQUAL ".dll")

brlcad_adddata(assets/brlLogo-nobg.png images)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

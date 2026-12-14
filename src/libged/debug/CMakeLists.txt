set(PLUGIN_LIBS libged libbu)



include_directories(
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}
  ${BRLCAD_BINARY_DIR}/include
  ${BRLCAD_SOURCE_DIR}/include
  ${BU_INCLUDE_DIRS}
  ${GED_INCLUDE_DIRS}
)

# debug2c - Scanner to generate a list of debug variables used by
# source code
add_subdirectory(debug2c)
settargetfolder(debug2c "Compilation Utilities")
distclean(${CMAKE_CURRENT_BINARY_DIR}/debug2c/Makefile)

set(DEBUG_CMD_CPP "${CMAKE_CURRENT_BINARY_DIR}/debug_cmd.cpp")
set(GED_DEBUG_HEADERS
  ${BRLCAD_SOURCE_DIR}/include/analyze/debug.h
  ${BRLCAD_SOURCE_DIR}/include/bu/debug.h
  ${BRLCAD_SOURCE_DIR}/include/nmg/debug.h
  ${BRLCAD_SOURCE_DIR}/include/optical/debug.h
  ${BRLCAD_SOURCE_DIR}/include/rt/debug.h
)
# Executable-private debug variables cannot be referenced by this plugin.
set(DEBUG_CMD_HDRS "${CMAKE_CURRENT_BINARY_DIR}/debug_headers.cmake")
string(REPLACE ";" "\n" GED_DEBUG_HEADER_LIST "${GED_DEBUG_HEADERS}")
file(GENERATE OUTPUT "${DEBUG_CMD_HDRS}" CONTENT "${GED_DEBUG_HEADER_LIST}\n")
add_custom_command(
  OUTPUT ${DEBUG_CMD_CPP}
  COMMAND ${BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER}
    $<TARGET_FILE:debug2c> ${DEBUG_CMD_HDRS} ${DEBUG_CMD_CPP}
  DEPENDS debug2c ${GED_DEBUG_HEADERS} ${DEBUG_CMD_HDRS}
  COMMENT "[DEBUG2C] Scanning for debugging variables"
)
distclean(${DEBUG_CMD_CPP})
distclean(${DEBUG_CMD_HDRS})
add_custom_target(ged_debug_cmd DEPENDS ${DEBUG_CMD_CPP})

ged_plugin_library(ged-debug
  debug.cpp
  DEPENDS ged_debug_cmd
  INCLUDES ${CMAKE_CURRENT_BINARY_DIR}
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

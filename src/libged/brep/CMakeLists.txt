brlcad_find_package(PERPLEX REQUIRED NOINSTALL)
brlcad_find_package(LEMON REQUIRED NOINSTALL)
brlcad_find_package(RE2C REQUIRED NOINSTALL)

perplex_target(
  dplot_scanner
  dplot_scanner.perplex
  OUT_SRC_FILE dplot_scanner.c
  OUT_HDR_FILE dplot_scanner.h
)
lemon_target(
  dplot_parser
  dplot_parser.lemon
  OUT_SRC_FILE dplot_parser.c
  OUT_HDR_FILE dplot_parser.h
  COMPILE_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/..
)
add_perplex_lemon_dependency(dplot_scanner dplot_parser)
distclean(${CMAKE_CURRENT_BINARY_DIR}/dplot_parser_dplot_parser/dplot_parser.lemon)

add_custom_target(ged_brep_generated
  DEPENDS
    ${PERPLEX_dplot_scanner_SRC}
    ${PERPLEX_dplot_scanner_HDR}
    ${LEMON_dplot_parser_SRC}
    ${LEMON_dplot_parser_HDR}
)

set(
  BREP_LIBS
  libged
  libbu
)

set(
  BREP_INCLUDE_DIRS
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/..
)

set(
  BREP_LOCAL_INCLUDE_DIRS
  ${PERPLEX_dplot_scanner_INCLUDE_DIR}
  ${LEMON_dplot_parser_INCLUDE_DIR}
)

set(
  BREP_SRCS
  ${PERPLEX_dplot_scanner_SRC}
  ${LEMON_dplot_parser_SRC}
  brep.cpp
  conversion.cpp
  csg.cpp
  dplot.c
  dplot_loops.cpp
  geometry.cpp
  info.cpp
  intersect.cpp
  pick.cpp
  plot.cpp
  repair.cpp
  tikz.cpp
  topology.cpp
  valid.cpp
)

ged_plugin_library(ged-brep
  ${BREP_SRCS}
  DEPENDS ged_brep_generated
  INCLUDES ${BREP_INCLUDE_DIRS}
  SYSTEM_INCLUDES ${BREP_LOCAL_INCLUDE_DIRS}
  LIBS ${BREP_LIBS}
  RUNTIME_DEPENDS brep_boolean_worker
  UNITY_BUILD_SKIP ${BREP_SRCS}
)

# Suppress generated parser warnings in both plugin and static core builds.
check_c_compiler_flag("-w"   HAVE_C_FLAG_W)
if (HAVE_C_FLAG_W)
  set_property(SOURCE ${LEMON_dplot_parser_SRC}
    DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR}/..
    APPEND PROPERTY COMPILE_OPTIONS "-w"
  )
endif()

cmakefiles(
  CMakeLists.txt
  dplot_parser.lemon
  dplot_reader.c
  dplot_reader.h
  dplot_scanner.perplex
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

brlcad_find_package(Adaptagrams REQUIRED COMPONENTS avoid vpsc cola dialect topology)
set(ADAPT_DEF HAVE_ADAPTAGRAMS)
set(GRAPH_LIBS libged libbu ${Adaptagrams_LIBRARIES})

# The graph plugin uses Adaptagrams, which is an LGPL library, so we
# always build it as a plugin by specifying the PLUGIN_ONLY option.
#
# This also makes sure the plugin version of the libged command loading
# mechanism is always tested.
ged_plugin_library(ged-graph
  graph.cpp
  INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
  LIBS ${GRAPH_LIBS}
  DEFINITIONS "${ADAPT_DEF}"
  PLUGIN_ONLY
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

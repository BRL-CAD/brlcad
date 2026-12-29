brlcad_find_package(manifold REQUIRED)

set(FACETIZE_LIBS libged libbu manifold::manifold)

if(TARGET ged-plate-clip)
  set(FACETIZE_TRIM_OBJECTS $<TARGET_OBJECTS:ged-plate-clip>)
endif()

add_subdirectory(subprocess)
if(TARGET ged-plate-clip)
  # The evaluator is built in the plugin or static core, and in the worker.
  set_property(SOURCE tri.cpp DIRECTORY . .. subprocess APPEND PROPERTY COMPILE_DEFINITIONS HAVE_KIGUMI)
endif()
add_subdirectory(tests)

set(
  FACETIZE_SRCS
  brep.cpp
  facetize.cpp
  nmg.cpp
  orchestrator.cpp
  plan.cpp
  process.cpp
  regions.cpp
  transfer.cpp
  tri.cpp
  util.cpp
  validation.cpp
  worker.cpp
)

ged_plugin_library(ged-facetize
  ${FACETIZE_SRCS} ${FACETIZE_TRIM_OBJECTS}
  INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
  LIBS ${FACETIZE_LIBS}
  RUNTIME_DEPENDS ged_exec facetize_process
  UNITY_BUILD_SKIP ${FACETIZE_SRCS}
)

cmakefiles(
  CMakeLists.txt
  tess_opts.h
  ged_facetize.h
  orchestrator.h
  facetize_process.h
  transfer.h
  validation.h
  worker.h
  TODO
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

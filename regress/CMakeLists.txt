# Define the toplevel regression target - unless specifically excluded
# via a macro argument, this should collect all regression targets.
include(ProcessorCount)
processorcount(N)
if(NOT N EQUAL 0 AND NOT BRLCAD_SERIAL_TESTING)
  set(JFLAG "-j${N}")
else()
  set(JFLAG)
endif()
add_custom_target(
  regress
  COMMAND
    ${CMAKE_CTEST_COMMAND} -C "$<CONFIG>" -L Regression --output-on-failure --output-log "${CMAKE_BINARY_DIR}/regress_output.log"
    ${JFLAG}
)
distclean(${CMAKE_BINARY_DIR}/regress_output.log)
set_target_properties(regress PROPERTIES EXCLUDE_FROM_DEFAULT_BUILD 1)
set_target_properties(regress PROPERTIES FOLDER "BRL-CAD Regression Tests")

# ASC file Conversion Tests
add_subdirectory(asc)

# Bag of Triangles Tests
add_subdirectory(bots)

# Procedural building shape generator Regression Tests
add_subdirectory(building)

# comgeom Conversion Tests
add_subdirectory(comgeom)

# Coverage Tests
add_subdirectory(coverage)

# DSP Regression Tests
add_subdirectory(dsp)

# DXF importer face index tests
add_subdirectory(dxf)

# Fuzz tests (if supported by the compiler)
add_subdirectory(fuzz)

# Geometry difference reporting
add_subdirectory(gdiff)

# Image Conversion Regression Tests
add_subdirectory(icv)

# gchecker tests
add_subdirectory(gchecker)

# Geometry Editing Library Regression Tests
add_subdirectory(ged)

# Geometry Conversion Regression Tests
add_subdirectory(gcv)

# GQA Regression Tests
add_subdirectory(gqa)

# IGES Regression Tests
add_subdirectory(iges)

# License check
add_subdirectory(licenses)

# light tests
add_subdirectory(lights)

# Mesh importer tests
add_subdirectory(mesh_import)

# MGED command tests
add_subdirectory(mged)

# Legacy joint articulation
add_subdirectory(joint)

# moss.g Regression Tests
add_subdirectory(moss)

# NACA 4/5/6 wing generator Regression Tests
add_subdirectory(naca456)

# NASTRAN converter regression tests
add_subdirectory(nastran)

# NIRT Regression Tests
add_subdirectory(nirt)

# NURBS Regression Tests
add_subdirectory(nurbs)

# OFF converter regression tests
add_subdirectory(off)

# fbserv Token-Isolation Stress Tests
add_subdirectory(fbserv)

# fbs_open_ipc / libtclcad IPC Data-Path Regression Tests
add_subdirectory(ipc)

# libpkg Regression Tests
add_subdirectory(pkg)

# Region EDit (red) Regression Tests
add_subdirectory(red)

# Repository check
add_subdirectory(repository)

# Appleseed integration
add_subdirectory(art)
add_subdirectory(art_display)

# ADRT standalone and distributed rendering
add_subdirectory(adrt)

# remrt Network Distributed RT Regression Tests
add_subdirectory(remrt)

# rtedge Regression Tests
add_subdirectory(rtedge)

# RtWizard Image Generation Regression Tests
add_subdirectory(rtwizard)

# Shared GUI test support and Xmin fixtures
add_subdirectory(gui)
add_subdirectory(xmin)

# per-primitive validity
add_subdirectory(rt_primitives)

# Simulation of a 3rd party BRL-CAD library client code
add_subdirectory(user)

# Procedural tree shape generator Regression Tests
add_subdirectory(tree)

# solids Regression Tests
add_subdirectory(solids)

# spdi Regression Tests
add_subdirectory(spdi)

# shaders Regression Tests
add_subdirectory(shaders)

# rtweight command tests
add_subdirectory(weight)

# ttcp tests
add_subdirectory(ttcp)

if(SH_EXEC)
  brlcad_add_test(NAME regress-usage COMMAND ${SH_EXEC} "${CMAKE_SOURCE_DIR}/regress/usage.sh" ${CMAKE_SOURCE_DIR})
  brlcad_regression_test(regress-usage "rt" STAND_ALONE TEST_DEFINED TIMEOUT 900)

  # TODO - test for Python before adding this one
  brlcad_add_test(NAME regress-flawfinder COMMAND ${SH_EXEC} "${CMAKE_SOURCE_DIR}/regress/flawfinder.sh" ${CMAKE_SOURCE_DIR})
  brlcad_regression_test(regress-flawfinder "" STAND_ALONE TEST_DEFINED)
endif(SH_EXEC)

cmakefiles(
  art.sh
  flawfinder.sh
  g-dot.sh
  g-nff.sh
  library.sh
  rtweight.sh
  usage.sh
)

cmakefiles(CMakeLists.txt)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

brlcad_addexec(ged_test_bot_dump "bot_dump.cpp" "libged" TEST)
brlcad_add_test(NAME ged_test_bot_dumping COMMAND ged_test_bot_dump "${CMAKE_CURRENT_SOURCE_DIR}")
distclean(${CMAKE_CURRENT_BINARY_DIR}/arb4_norm_out.mtl)

brlcad_addexec(ged_test_bot_split "bot_split.cpp" "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_bot_split)
  add_dependencies(ged_test_bot_split ged_plugins)
endif(TARGET ged_test_bot_split)
brlcad_add_test(NAME ged_test_bot_split COMMAND ged_test_bot_split "${CMAKE_CURRENT_BINARY_DIR}/bot_split.g")
if(TARGET ged_test_bot_split)
  set_property(TEST ged_test_bot_split APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_bot_split)
distclean(${CMAKE_CURRENT_BINARY_DIR}/bot_split.g)

brlcad_addexec(ged_test_bot_vdb bot_vdb.cpp "libged;libwdb;librt;libbg;libbu" TEST)
brlcad_add_test(NAME ged_test_bot_vdb COMMAND ged_test_bot_vdb "${CMAKE_CURRENT_BINARY_DIR}/bot_vdb.g")
if(TARGET ged_test_bot_vdb)
  add_dependencies(ged_test_bot_vdb ged-bot)
  set_property(TEST ged_test_bot_vdb APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif()
distclean(${CMAKE_CURRENT_BINARY_DIR}/bot_vdb.g)

brlcad_addexec(ged_test_bot_plot bot_plot.cpp "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_bot_plot)
  add_dependencies(ged_test_bot_plot ged-bot)
endif()
brlcad_add_test(NAME ged_test_bot_plot COMMAND ged_test_bot_plot "${CMAKE_CURRENT_BINARY_DIR}/bot_plot.g")
if(TARGET ged_test_bot_plot)
  set_property(TEST ged_test_bot_plot APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif()
distclean(${CMAKE_CURRENT_BINARY_DIR}/bot_plot.g)

brlcad_addexec(ged_test_bot_check bot_check.cpp "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_bot_check)
  add_dependencies(ged_test_bot_check ged-bot)
endif()
brlcad_add_test(NAME ged_test_bot_check COMMAND ged_test_bot_check "${CMAKE_CURRENT_BINARY_DIR}/bot_check.g")
if(TARGET ged_test_bot_check)
  set_property(TEST ged_test_bot_check APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif()
distclean(${CMAKE_CURRENT_BINARY_DIR}/bot_check.g)

if(TARGET kigumi::kigumi)
  brlcad_addexec(ged_test_bot_trim "bot_trim.cpp" "libged;libwdb;librt;libbu" TEST)
  if(TARGET ged_test_bot_trim)
    add_dependencies(ged_test_bot_trim ged-bot ged_exec facetize_process)
    if(NOT LIBGED_STATIC_CORE)
      add_dependencies(ged_test_bot_trim ged-facetize)
    endif()
    brlcad_add_test(NAME ged_test_bot_trim COMMAND ged_test_bot_trim "${CMAKE_CURRENT_BINARY_DIR}/bot_trim.g")
    set_property(TEST ged_test_bot_trim APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
    distclean(${CMAKE_CURRENT_BINARY_DIR}/bot_trim.g)
  endif()
endif()

cmakefiles(
  bot_trim.cpp
  CMakeLists.txt
  bot_check.cpp
  bot_plot.cpp
  bot_split.cpp
  bot_vdb.cpp
  arb4.dxf
  arb4.g
  arb4.obj
  arb4_color.mtl
  arb4_color.obj
  arb4.sat
  arb4.stl
  arb4_binary.stl
  arb4_color.mtl
  arb4_color.obj
  arb4_norm.obj
  arb4_units.stl
  arbs_stl/arb4_bot.stl
  arbs_stl/arb4_bot_01.stl
  arbs_stl/arb4_bot_02.stl
  arbs_stl/arb4_bot_03.stl
  half_subtracts.g
  manifold_fixable.g
  tgc.g
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

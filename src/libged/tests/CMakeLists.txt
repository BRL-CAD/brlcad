if(BUILD_TESTING)
  set(_ged_init_root "${CMAKE_CURRENT_BINARY_DIR}/plugin_init")
  add_library(ged_init_plugin SHARED init_plugin.cpp)
  target_link_libraries(ged_init_plugin PRIVATE libged)
  target_compile_definitions(ged_init_plugin PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  brlcad_set_output_directory(ged_init_plugin "${_ged_init_root}/${LIBEXEC_DIR}/ged")
  set_target_properties(ged_init_plugin PROPERTIES
    FOLDER "BRL-CAD Executables/Test Programs"
  )
  brlcad_addexec(test_ged_plugin_init plugin_init.cpp "libged;Threads::Threads" TEST)
  add_dependencies(test_ged_plugin_init ged_init_plugin)
  brlcad_add_test(NAME ged_plugin_init COMMAND test_ged_plugin_init automatic)
  brlcad_add_test(NAME ged_plugin_init_blocked COMMAND test_ged_plugin_init blocked)
  brlcad_add_test(NAME ged_plugin_init_manual COMMAND test_ged_plugin_init manual)
  brlcad_add_test(NAME ged_plugin_init_invalid COMMAND test_ged_plugin_init invalid)
  brlcad_add_test(NAME ged_plugin_init_common_blocked COMMAND test_ged_plugin_init blocked)
  brlcad_add_test(NAME ged_plugin_init_common_manual COMMAND test_ged_plugin_init manual)
  set(_ged_init_tests ged_plugin_init ged_plugin_init_blocked ged_plugin_init_manual
    ged_plugin_init_invalid ged_plugin_init_common_blocked ged_plugin_init_common_manual)
  set(_ged_init_environment "BRLCAD_ROOT=${_ged_init_root};GED_TEST_PLUGIN_STATE=unloaded;DM_NO_PLUGIN_SCAN=1")
  set_tests_properties(${_ged_init_tests} PROPERTIES
    TIMEOUT 15
    ENVIRONMENT "${_ged_init_environment};BRLCAD_NO_PLUGIN_SCAN=0;GED_NO_PLUGIN_SCAN=1"
  )
  set_property(TEST ged_plugin_init PROPERTY ENVIRONMENT
    "${_ged_init_environment};BRLCAD_NO_PLUGIN_SCAN=0;GED_NO_PLUGIN_SCAN=0")
  set_property(TEST ged_plugin_init_common_blocked ged_plugin_init_common_manual PROPERTY ENVIRONMENT
    "${_ged_init_environment};BRLCAD_NO_PLUGIN_SCAN=1;GED_NO_PLUGIN_SCAN=0")
endif()

if(BUILD_TESTING)
  brlcad_addexec(ged_test_view_rect view_rect.cpp libged TEST)
  add_dependencies(ged_test_view_rect ged_plugins)
  brlcad_add_test(NAME ged_view_rect COMMAND ged_test_view_rect)
  set_property(TEST ged_view_rect APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif()

if(BUILD_TESTING AND TARGET libdm)
  set(_ged_dm_test_root "${CMAKE_CURRENT_BINARY_DIR}/dm_plugins")
  add_custom_target(ged_dm_test_plugins
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_ged_dm_test_root}/${LIBEXEC_DIR}/ged"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:ged-dm> "${_ged_dm_test_root}/${LIBEXEC_DIR}/ged/"
    DEPENDS ged-dm
    VERBATIM
  )
  brlcad_addexec(ged_test_dm_plugin dm_plugin.cpp "libged;libdm" TEST)
  add_dependencies(ged_test_dm_plugin ged_dm_test_plugins)
  brlcad_add_test(NAME ged_dm_plugin COMMAND ged_test_dm_plugin automatic)
  brlcad_add_test(NAME ged_dm_plugin_blocked COMMAND ged_test_dm_plugin blocked)
  brlcad_add_test(NAME ged_dm_plugin_manual COMMAND ged_test_dm_plugin manual)
  brlcad_add_test(NAME ged_dm_plugin_common_manual COMMAND ged_test_dm_plugin manual)
  set(_ged_dm_environment "BRLCAD_ROOT=${_ged_dm_test_root};DM_NO_PLUGIN_SCAN=1")
  set_tests_properties(ged_dm_plugin ged_dm_plugin_blocked ged_dm_plugin_manual ged_dm_plugin_common_manual PROPERTIES
    TIMEOUT 15
    ENVIRONMENT "${_ged_dm_environment};BRLCAD_NO_PLUGIN_SCAN=0;GED_NO_PLUGIN_SCAN=0"
  )
  set_property(TEST ged_dm_plugin_blocked ged_dm_plugin_manual PROPERTY ENVIRONMENT
    "${_ged_dm_environment};BRLCAD_NO_PLUGIN_SCAN=0;GED_NO_PLUGIN_SCAN=1")
  set_property(TEST ged_dm_plugin_common_manual PROPERTY ENVIRONMENT
    "${_ged_dm_environment};BRLCAD_NO_PLUGIN_SCAN=1;GED_NO_PLUGIN_SCAN=0")
endif()

if(LIBGED_STATIC_CORE)
  brlcad_addexec(ged_test_labels labels.cpp "libged;libwdb;libnmg" TEST)
  brlcad_add_test(NAME ged_labels COMMAND ged_test_labels)
  if(TARGET ged_test_labels)
    set_tests_properties(ged_labels PROPERTIES TIMEOUT 15 ENVIRONMENT "GED_NO_PLUGIN_SCAN=1")
  endif()
endif()
cmakefiles(dm_plugin.cpp labels.cpp init_plugin.cpp plugin_init.cpp view_rect.cpp)

brlcad_addexec(ged_test_terminal_columns terminal_columns.cpp libged TEST)
if(TARGET ged_test_terminal_columns)
  add_dependencies(ged_test_terminal_columns ged_plugins)
endif()
brlcad_add_test(NAME ged_terminal_columns COMMAND ged_test_terminal_columns)

brlcad_addexec(ged_test_event test_event.cpp libged TEST)
brlcad_add_test(NAME ged_test_event COMMAND ged_test_event)
if(TARGET ged_test_event)
  add_dependencies(ged_test_event ged_plugins)
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/ged_event_cache")
  distclean("${CMAKE_CURRENT_BINARY_DIR}/ged_event_cache")
  set_property(TEST ged_test_event APPEND PROPERTY ENVIRONMENT
    BRLCAD_ROOT=${CMAKE_BINARY_DIR}
    BU_DIR_CACHE=${CMAKE_CURRENT_BINARY_DIR}/ged_event_cache
  )
endif()

brlcad_addexec(ged_test_scene test_scene.cpp
  "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_scene)
  add_dependencies(ged_test_scene ged_plugins)
endif(TARGET ged_test_scene)
brlcad_add_test(NAME ged_test_scene COMMAND ged_test_scene)
if(TARGET ged_test_scene)
  set_property(TEST ged_test_scene APPEND PROPERTY
    ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_scene)

# The test points BU_DIR_CACHE at its own temporary directory.
brlcad_addexec(ged_test_dbi_cache test_dbi_cache.cpp
  "libged;libwdb;librt;libbu" TEST)
brlcad_add_test(NAME ged_test_dbi_cache COMMAND ged_test_dbi_cache)

brlcad_addexec(ged_test_tops test_tops.c libged TEST)
if(TARGET ged_test_tops)
  add_dependencies(ged_test_tops ged_plugins)
endif(TARGET ged_test_tops)
brlcad_add_test(NAME ged_test_tops_moss COMMAND ged_test_tops "${CMAKE_CURRENT_SOURCE_DIR}/ged_tests.g")

brlcad_addexec(ged_test_canonicalize canonicalize.cpp libged TEST)
brlcad_add_test(NAME ged_canonicalize COMMAND ged_test_canonicalize)

brlcad_addexec(ged_test_rm ged_test_rm.c "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_rm)
  add_dependencies(ged_test_rm ged_plugins)
endif(TARGET ged_test_rm)
brlcad_add_test(NAME ged_test_rm COMMAND ged_test_rm)
if(TARGET ged_test_rm)
  set_property(TEST ged_test_rm APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_rm)
distclean(${CMAKE_CURRENT_BINARY_DIR}/ged_test_rm.g)

brlcad_addexec(ged_test_repair test_repair.c "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_repair)
  add_dependencies(ged_test_repair ged_plugins)
endif(TARGET ged_test_repair)
brlcad_add_test(NAME ged_test_repair COMMAND ged_test_repair)
if(TARGET ged_test_repair)
  set_property(TEST ged_test_repair APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_repair)

brlcad_addexec(ged_test_arb_create test_arb_create.c "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_arb_create)
  add_dependencies(ged_test_arb_create ged_plugins)
endif(TARGET ged_test_arb_create)
brlcad_add_test(NAME ged_test_arb_create COMMAND ged_test_arb_create)
if(TARGET ged_test_arb_create)
  set_property(TEST ged_test_arb_create APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_arb_create)

brlcad_addexec(ged_test_tree test_tree.c "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_tree)
  add_dependencies(ged_test_tree ged_plugins)
endif(TARGET ged_test_tree)
brlcad_add_test(NAME ged_test_tree COMMAND ged_test_tree)
if(TARGET ged_test_tree)
  set_property(TEST ged_test_tree APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_tree)
distclean(${CMAKE_CURRENT_BINARY_DIR}/ged_test_tree.g)

brlcad_addexec(ged_test_overlay test_overlay.c "libged;libdm;libwdb;librt;libbu" TEST)
if(TARGET ged_test_overlay)
  add_dependencies(ged_test_overlay ged_plugins)
endif(TARGET ged_test_overlay)
brlcad_add_test(NAME ged_test_overlay COMMAND ged_test_overlay)
if(TARGET ged_test_overlay)
  set_property(TEST ged_test_overlay APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_overlay)
distclean(
  ${CMAKE_CURRENT_BINARY_DIR}/ged_test_overlay.g
  ${CMAKE_CURRENT_BINARY_DIR}/ged_test_overlay_first.plot3
  ${CMAKE_CURRENT_BINARY_DIR}/ged_test_overlay_second.plot3
)

brlcad_addexec(ged_test_bo test_bo.c "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_bo)
  add_dependencies(ged_test_bo ged_plugins)
endif(TARGET ged_test_bo)
brlcad_add_test(NAME ged_test_bo COMMAND ged_test_bo)
if(TARGET ged_test_bo)
  set_property(TEST ged_test_bo APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_bo)

brlcad_addexec(ged_test_bb_tight test_bb_tight.c "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_bb_tight)
  add_dependencies(ged_test_bb_tight ged_plugins)
endif(TARGET ged_test_bb_tight)
brlcad_add_test(NAME ged_test_bb_tight COMMAND ged_test_bb_tight)
if(TARGET ged_test_bb_tight)
  set_property(TEST ged_test_bb_tight APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_bb_tight)

brlcad_addexec(ged_test_tire ged_test_tire.cpp "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_tire)
  add_dependencies(ged_test_tire ged_plugins)
endif(TARGET ged_test_tire)
brlcad_add_test(NAME ged_test_tire COMMAND ged_test_tire)
if(TARGET ged_test_tire)
  set_property(TEST ged_test_tire APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_tire)

brlcad_addexec(ged_test_list test_list.c libged TEST)
if(TARGET ged_test_list)
  add_dependencies(ged_test_list ged_plugins)
endif(TARGET ged_test_list)
brlcad_add_test(NAME ged_test_list COMMAND ged_test_list 2)

brlcad_addexec(ged_test_db test_db.c libged TEST)
if(TARGET ged_test_db)
  add_dependencies(ged_test_db ged_plugins)
endif(TARGET ged_test_db)

brlcad_addexec(ged_test_db_index test_db_index.cpp "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_db_index)
  add_dependencies(ged_test_db_index ged_plugins)
endif(TARGET ged_test_db_index)
brlcad_add_test(NAME ged_test_db_index COMMAND ged_test_db_index)
if(TARGET ged_test_db_index)
  set_property(TEST ged_test_db_index APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_db_index)
brlcad_add_test(NAME ged_test_db COMMAND ged_test_db "${CMAKE_CURRENT_SOURCE_DIR}/ged_tests.g")
if(TARGET ged_test_db)
  set_property(TEST ged_test_db APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_db)

brlcad_addexec(ged_test_view_dir test_view_dir.c libged TEST)
brlcad_add_test(NAME ged_test_view_dir COMMAND ged_test_view_dir)
if(TARGET ged_test_view_dir)
  set_property(TEST ged_test_view_dir APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_view_dir)

brlcad_addexec(ged_test_option_prefix test_option_prefix.c "libged;libwdb;librt;libbu" TEST)
if(TARGET ged_test_option_prefix)
  add_dependencies(ged_test_option_prefix ged_plugins)
endif()
brlcad_add_test(NAME ged_test_option_prefix COMMAND ged_test_option_prefix)
if(TARGET ged_test_option_prefix)
  set_property(TEST ged_test_option_prefix APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif()

brlcad_addexec(ged_test_gqa test_gqa.c libged TEST)
if(TARGET ged_test_gqa)
  add_dependencies(ged_test_gqa ged_plugins)
endif(TARGET ged_test_gqa)
brlcad_add_test(NAME ged_test_gqa COMMAND ged_test_gqa "${CMAKE_CURRENT_SOURCE_DIR}/ged_tests.g")
if(TARGET ged_test_gqa)
  set_property(TEST ged_test_gqa APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_gqa)
distclean(${CMAKE_CURRENT_BINARY_DIR}/gqa_ovlps.plot3)

brlcad_addexec(ged_test_cmd_analysis test_cmd_analysis.cpp libged TEST)
if(TARGET ged_test_cmd_analysis)
  add_dependencies(ged_test_cmd_analysis ged_plugins)
  if(TARGET m35.g)
    add_dependencies(ged_test_cmd_analysis m35.g)
  endif(TARGET m35.g)
endif(TARGET ged_test_cmd_analysis)
set(GED_CMD_ANALYSIS_RUNNER "${CMAKE_CURRENT_SOURCE_DIR}/run_cmd_analysis.cmake")
brlcad_add_test(
  NAME ged_test_cmd_analysis
  COMMAND ${CMAKE_COMMAND}
  "-DTEST_EXECUTABLE=$<TARGET_FILE:ged_test_cmd_analysis>"
  "-DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/draw/moss.g"
  "-DWORK_DB=${CMAKE_CURRENT_BINARY_DIR}/cmd_analysis_data/moss.g"
  -P "${GED_CMD_ANALYSIS_RUNNER}"
)
brlcad_add_test(
  NAME ged_test_cmd_analysis_m35
  COMMAND ${CMAKE_COMMAND}
  "-DTEST_EXECUTABLE=$<TARGET_FILE:ged_test_cmd_analysis>"
  "-DSOURCE_DB=${CMAKE_CURRENT_SOURCE_DIR}/draw/moss.g"
  "-DWORK_DB=${CMAKE_CURRENT_BINARY_DIR}/cmd_analysis_m35_data/moss.g"
  "-DEXTRA_DB=${CMAKE_BINARY_DIR}/share/db/m35.g"
  -P "${GED_CMD_ANALYSIS_RUNNER}"
)
if(TARGET ged_test_cmd_analysis)
  set_property(TEST ged_test_cmd_analysis APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
  set_property(TEST ged_test_cmd_analysis_m35 APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_cmd_analysis)
distclean(
  ${CMAKE_CURRENT_BINARY_DIR}/cmd_analysis_data/moss.g
  ${CMAKE_CURRENT_BINARY_DIR}/cmd_analysis_m35_data/moss.g
)

set(GED_REGISTRY_FIXTURE_ROOT "${CMAKE_CURRENT_BINARY_DIR}/registry_fixture_root")
add_library(ged_invalid_manifest_fixture MODULE invalid_manifest_plugin.cpp)
target_include_directories(ged_invalid_manifest_fixture PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(ged_invalid_manifest_fixture PRIVATE libged)
target_compile_definitions(ged_invalid_manifest_fixture PRIVATE BRLCADBUILD HAVE_CONFIG_H)
set_target_properties(
  ged_invalid_manifest_fixture
  PROPERTIES
    FOLDER "BRL-CAD Tests/libged"
    PREFIX "libged-"
    OUTPUT_NAME "invalid-manifest-fixture"
    LIBRARY_OUTPUT_DIRECTORY "${GED_REGISTRY_FIXTURE_ROOT}/libexec/ged"
)

brlcad_addexec(ged_test_registry_lifecycle test_registry_lifecycle.cpp "libged;Threads::Threads" TEST)
if(TARGET ged_test_registry_lifecycle)
  add_dependencies(ged_test_registry_lifecycle ged_plugins ged_invalid_manifest_fixture)
endif(TARGET ged_test_registry_lifecycle)
brlcad_add_test(NAME ged_test_registry_lifecycle COMMAND ged_test_registry_lifecycle)
if(TARGET ged_test_registry_lifecycle)
  set_property(TEST ged_test_registry_lifecycle APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${GED_REGISTRY_FIXTURE_ROOT})
endif(TARGET ged_test_registry_lifecycle)
distclean(${GED_REGISTRY_FIXTURE_ROOT})

brlcad_addexec(ged_test_completion_scale test_completion_scale.cpp libged TEST)
if(TARGET ged_test_completion_scale)
  add_dependencies(ged_test_completion_scale ged_plugins)
endif(TARGET ged_test_completion_scale)
brlcad_add_test(
  NAME ged_test_completion_scale
  COMMAND ged_test_completion_scale "${CMAKE_CURRENT_BINARY_DIR}/ged_completion_scale.g"
)
if(TARGET ged_test_completion_scale)
  set_property(TEST ged_test_completion_scale APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_completion_scale)
distclean(${CMAKE_CURRENT_BINARY_DIR}/ged_completion_scale.g)

brlcad_addexec(ged_test_completion_corpus test_completion_corpus.cpp libged TEST)
if(TARGET ged_test_completion_corpus)
  add_dependencies(ged_test_completion_corpus ged_plugins)
endif(TARGET ged_test_completion_corpus)
brlcad_add_test(
  NAME ged_test_completion_corpus
  COMMAND ged_test_completion_corpus "${CMAKE_SOURCE_DIR}/doc/asciidoc" "${CMAKE_CURRENT_SOURCE_DIR}/draw/moss.g"
)
if(TARGET ged_test_completion_corpus)
  set_property(TEST ged_test_completion_corpus APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_completion_corpus)

brlcad_addexec(ged_test_plugins plugins.cpp libged TEST)
if(TARGET ged_test_plugins)
  add_dependencies(ged_test_plugins ged_plugins)
endif(TARGET ged_test_plugins)

brlcad_addexec(ged_test_material test_material.c libged TEST)
if(TARGET ged_test_material)
  add_dependencies(ged_test_material ged_plugins)
endif(TARGET ged_test_material)
brlcad_add_test(NAME ged_test_material COMMAND ged_test_material "${CMAKE_CURRENT_BINARY_DIR}/ged_test_material.g")
if(TARGET ged_test_material)
  set_property(TEST ged_test_material APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif(TARGET ged_test_material)
distclean(${CMAKE_CURRENT_BINARY_DIR}/ged_test_material.g)

brlcad_addexec(ged_test_select test_select.cpp libged TEST)
if(TARGET ged_test_select)
  add_dependencies(ged_test_select ged_plugins)
endif(TARGET ged_test_select)

brlcad_addexec(ged_test_search test_search.c libged TEST)
if(TARGET ged_test_search)
  add_dependencies(ged_test_search ged_plugins)
endif(TARGET ged_test_search)
brlcad_add_test(NAME ged_test_search COMMAND ged_test_search "${CMAKE_CURRENT_SOURCE_DIR}/search_tests.g")

# db_search testing
# TODO - tests the C api, but uses libged - either need to limit our dependencies
# to librt, or rename test.
brlcad_addexec(rt_search_test search_tests.cpp "librt;libbu;libged" TEST)
brlcad_add_test(NAME rt_search_tests COMMAND rt_search_test "${CMAKE_CURRENT_SOURCE_DIR}/rt_search_tests.g")

brlcad_addexec(ged_check_prim_cmds check_prim_cmds.cpp libged TEST)
if(TARGET ged_check_prim_cmds)
  add_dependencies(ged_check_prim_cmds ged_plugins)
endif(TARGET ged_check_prim_cmds)
brlcad_add_test(NAME ged_test_prim_cmds_exist COMMAND ged_check_prim_cmds)

brlcad_addexec(ged_test_mann_docs check_mann_docs.cpp "" TEST)
brlcad_add_test(NAME ged_test_mann_docs COMMAND ged_test_mann_docs "${CMAKE_SOURCE_DIR}")
brlcad_add_test(
  NAME ged_test_native_schema_sources
  COMMAND ${CMAKE_COMMAND}
  "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/check_native_schema_sources.cmake"
)

add_subdirectory(bot)
add_subdirectory(create)
add_subdirectory(draw)
add_subdirectory(edit)
add_subdirectory(pipe)

# Note: it is particularly important that the lint tests in particular are kept
# in a separate file, since its bad input examples stand an excellent chance of
# breaking commands.
cmakefiles(
  canonicalize.cpp
  lint_tests.g
  rt_search_tests.g
  search_tests.g
  obb_tests.g
  ged_tests.g
  pnts_in_out.g
  test_arb_create.c
  test_bo.c
  test_nirt_session.cpp
  test_nirt_io.cpp
  test_db_index.cpp
  test_dbi_cache.cpp
  test_scene.cpp
  check_native_schema_sources.cmake
  run_cmd_analysis.cmake
)

cmakefiles(CMakeLists.txt)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

set(
  NIRT_DBG_HDRS
  ${BRLCAD_SOURCE_DIR}/include/bu/debug.h
  ${BRLCAD_SOURCE_DIR}/include/nmg/debug.h
  ${BRLCAD_SOURCE_DIR}/include/rt/debug.h
  ${CMAKE_CURRENT_SOURCE_DIR}/debug.h
)
set(DEBUG_CMD_CPP "${CMAKE_CURRENT_BINARY_DIR}/debug_cmd.cpp")
set(DEBUG_CMD_HDRS "${CMAKE_CURRENT_BINARY_DIR}/nirt_dbg_hdrs.cmake")

file(REMOVE "${DEBUG_CMD_HDRS}")
foreach(hdr ${NIRT_DBG_HDRS})
  file(APPEND "${DEBUG_CMD_HDRS}" "${hdr}\n")
endforeach()

add_custom_command(
  OUTPUT ${DEBUG_CMD_CPP}
  COMMAND ${BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER}
    $<TARGET_FILE:debug2c> ${DEBUG_CMD_HDRS} ${DEBUG_CMD_CPP}
  DEPENDS debug2c
  COMMENT "[DEBUG2C] Scanning for NIRT debugging variables"
)
add_custom_target(nirt_debug_cmd DEPENDS ${DEBUG_CMD_CPP})
set_source_files_properties(core.cpp PROPERTIES OBJECT_DEPENDS ${DEBUG_CMD_CPP})
distclean(${DEBUG_CMD_CPP})
distclean(${DEBUG_CMD_HDRS})

set(
  NIRT_CORE_SOURCES
  core.cpp
  diff.cpp
)
add_library(nirt-core OBJECT ${NIRT_CORE_SOURCES})
target_compile_definitions(nirt-core PRIVATE BRLCADBUILD HAVE_CONFIG_H)
target_link_libraries(nirt-core PRIVATE librt libbu ${M_LIBRARY})
target_include_directories(
  nirt-core BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}
)
add_dependencies(nirt-core nirt_debug_cmd)

brlcad_addexec(nirt "main.cpp;options.cpp" "nirt-core;librt;libbu;${LINENOISE_LIBRARIES};${M_LIBRARY}" ARG_SCHEMA)
if(TARGET nirt)
  add_dependencies(nirt nirt_debug_cmd)
endif()
target_include_directories(
  nirt BEFORE PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_BINARY_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/../libtermio
)
set_property(TARGET nirt APPEND PROPERTY COMPILE_DEFINITIONS "LINENOISE_DLL_IMPORTS")

brlcad_addexec(ged_test_nirt_session ../libged/tests/test_nirt_session.cpp "nirt-core;libged;libwdb" TEST)
if(TARGET ged_test_nirt_session)
  add_dependencies(ged_test_nirt_session ged_plugins m35.g nirt)
  target_compile_definitions(
    ged_test_nirt_session PRIVATE
    NIRT_DIFF_M35_FILE="${CMAKE_BINARY_DIR}/${DATA_DIR}/db/m35.g"
    NIRT_DIFF_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests"
  )
endif()
brlcad_add_test(NAME ged_nirt_session COMMAND ged_test_nirt_session)
if(TARGET ged_test_nirt_session)
  file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/nirt_cache")
  distclean("${CMAKE_CURRENT_BINARY_DIR}/nirt_cache")
  set_property(TEST ged_nirt_session APPEND PROPERTY
    ENVIRONMENT
      BRLCAD_ROOT=${CMAKE_BINARY_DIR}
      BU_DIR_CACHE=${CMAKE_CURRENT_BINARY_DIR}/nirt_cache
      LIBRT_CACHE=${CMAKE_CURRENT_BINARY_DIR}/nirt_cache)
endif()

if(TARGET libtclcad)
  set(nirt_io_root "${CMAKE_CURRENT_BINARY_DIR}/nirt_io_root")
  brlcad_addexec(ged_test_nirt_io ../libged/tests/test_nirt_io.cpp "libged;libwdb;libtclcad;${TCL_LIBRARY}" TEST)
  if(TARGET ged_test_nirt_io)
    add_dependencies(ged_test_nirt_io ged_plugins)
    file(MAKE_DIRECTORY "${nirt_io_root}/bin")
    target_compile_definitions(ged_test_nirt_io PRIVATE NIRT_IO_TEST_ROOT="${nirt_io_root}")
    add_custom_command(TARGET ged_test_nirt_io POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:ged_test_nirt_io> "${nirt_io_root}/bin/nirt${CMAKE_EXECUTABLE_SUFFIX}")
    brlcad_add_test(NAME ged_nirt_io COMMAND ged_test_nirt_io)
    set_tests_properties(ged_nirt_io PROPERTIES TIMEOUT 60
      ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR};BU_DIR_CACHE=${CMAKE_CURRENT_BINARY_DIR}/nirt_io_cache;LIBRT_CACHE=${CMAKE_CURRENT_BINARY_DIR}/nirt_io_cache")
    set_property(TEST ged_nirt_io APPEND PROPERTY ENVIRONMENT_MODIFICATION
      "PATH=path_list_prepend:$<TARGET_FILE_DIR:ged_test_nirt_io>")
    distclean("${nirt_io_root}" "${CMAKE_CURRENT_BINARY_DIR}/nirt_io_cache")
  endif()
endif()

brlcad_addexec(showshot showshot.c "libbn;${M_LIBRARY}" ARG_SCHEMA)

cmakefiles(
  CMakeLists.txt
  ${NIRT_CORE_SOURCES}
  debug.h
  nirt_impl.h
  nirt_private.h
  tests/diff_duplicate_ray.json
  tests/diff_mixed_schema.json
  tests/diff_nonfinite.json
  tests/diff_synthetic_left.json
  tests/diff_synthetic_right.json
  tests/m35_hash.rays
  tests/m35_hash_baseline.json
  tests/m35_hash_current.json
  tests/m35_suspension_hash.rays
  tests/m35_suspension_hash_baseline.json
  tests/m35_suspension_hash_current.json
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

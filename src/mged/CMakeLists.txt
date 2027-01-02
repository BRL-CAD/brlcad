if(BRLCAD_ENABLE_TK)
  set(TCL_ENABLE_TK ON)
endif(BRLCAD_ENABLE_TK)

find_package_tcl()

set(
  MGED_SOURCES
  adc.c
  attach.c
  axes.c
  buttons.c
  chgmodel.c
  chgtree.c
  chgview.c
  clone.c
  cmd.cpp
  color_scheme.c
  columns.c
  dm-generic.c
  dodraw.c
  doevent.c
  dozoom.c
  edsol.c
  f_db.c
  facedef.c
  fbserv.c
  grid.c
  history.c
  mater.c
  mcp.c
  menu.c
  mged.c
  mged_impl.cpp
  mged_startup.c
  mover.c
  overlay.c
  plot.c
  predictor.c
  rect.c
  rtif.c
  scroll.c
  set.c
  setup.c
  share.c
  tclsync.c
  tedit.c
  titles.c
  track.c
  update.c
  usepen.c
  utility1.c
  vparse.c
  wdb_obj.c
)

if(HAVE_WINDOWS_H)
  # Windows applications require an rc file to embed their icons.
  enable_language(RC)
  set(MGED_SOURCES ${MGED_SOURCES} mged.rc)
endif(HAVE_WINDOWS_H)

set(
  mged_libs
  libtclcad
  libmcpcad
  libged
  libwdb
  libdm
  libnmg
  Threads::Threads
  ${WS2_32_LIBRARY}
  ${OPENGL32_LIBRARY}
)

# Ideally we'd build as GUI for Windows to avoid the command window popping up,
# but I'm not sure if that would be a problem for scripting with mged.exe on
# Windows so leave it for now...
if(BRLCAD_ENABLE_TCL)
  set(MGED_INCLUDE_DIRS
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../libtermio
    ${TK_INCLUDE_PATH}
    ${BRLCAD_X11_INCLUDE_DIRS}
  )
  brlcad_addexec(mged "${MGED_SOURCES}" "${mged_libs}")
  if(TK_LIBRARY)
    target_compile_definitions(mged PRIVATE HAVE_TK=1)
  endif(TK_LIBRARY)
  brlcad_include_dirs(mged MGED_INCLUDE_DIRS PRIVATE)
  add_target_deps(mged Tktable itcl_pkgIndex itk_pkgIndex TclIndexBld dm_plugins)

  # MGED needs the tclIndex and pkgIndex files set up correctly
  add_dependencies(mged TclIndexBld)

  brlcad_add_test(
    NAME mged_gqa_separate_prefix
    COMMAND
      "${CMAKE_COMMAND}"
      "-DMGED=$<TARGET_FILE:mged>"
      "-DDB=${CMAKE_SOURCE_DIR}/src/libged/tests/draw/moss.g"
      "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/test_gqa_prefix.cmake"
  )

  brlcad_addexec(mged_startup_test "tests/mged_startup_test.c;mged_startup.c" libbu TEST)
  set(MGED_STARTUP_TEST_INCLUDE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}")
  if(TARGET mged_startup_test)
    brlcad_include_dirs(mged_startup_test MGED_STARTUP_TEST_INCLUDE_DIRS PRIVATE)
  endif()
  brlcad_add_test(NAME mged_startup_modes COMMAND mged_startup_test)

  brlcad_add_test(
    NAME mged_command_options
    COMMAND
      "${CMAKE_COMMAND}"
      "-DMGED=$<TARGET_FILE:mged>"
      "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/test_command_options.cmake"
  )

  brlcad_add_test(
    NAME mged_get_regions_leading_dash
    COMMAND
      "${CMAKE_COMMAND}"
      "-DMGED=$<TARGET_FILE:mged>"
      "-DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/test_get_regions.cmake"
  )

  # MGED is one of the programs that gets a start menu entry
  set_property(
    INSTALL "${BIN_DIR}/$<TARGET_FILE_NAME:mged>"
    PROPERTY CPACK_START_MENU_SHORTCUTS "MGED ${BRLCAD_VERSION}"
  )
  set_property(INSTALL "${BIN_DIR}/$<TARGET_FILE_NAME:mged>" PROPERTY CPACK_DESKTOP_SHORTCUTS "MGED ${BRLCAD_VERSION}")
else(BRLCAD_ENABLE_TCL)
  cmakefiles(${MGED_SOURCES} tests/mged_startup_test.c)
endif(BRLCAD_ENABLE_TCL)

brlcad_addexec(cad_boundp cad_boundp.c "libbu;${M_LIBRARY}")

brlcad_addexec(cad_parea cad_parea.c libbu)

set(
  mged_ignore_files
  CMakeLists.txt
  LIBGED_COMMAND_COVERAGE.md
  cmd.h
  f_cmd.h
  menu.h
  mged.h
  mged.ico
  mged.rc
  mged_dm.h
  mged_impl.h
  mged_startup.h
  mged_wdb.h
  sedit.h
  test_command_options.cmake
  test_gqa_prefix.cmake
  test_get_regions.cmake
)
cmakefiles(${mged_ignore_files})

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

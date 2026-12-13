# Exercise the adapter without requiring a window or a graphics context.
if(TARGET libqtcad)
  if(TARGET Qt6::Widgets)
    set(binding_qt_library Qt6::Widgets)
    set(binding_qt_test_library Qt6::Test)
  else()
    set(binding_qt_library Qt5::Widgets)
    set(binding_qt_test_library Qt5::Test)
  endif()
  brlcad_addexec(test_qtcad_bindings "test_bindings.cpp;../bindings.cpp" "libdm;libbv;${binding_qt_library}" TEST)
  brlcad_add_test(NAME qtcad_bindings COMMAND test_qtcad_bindings)
  brlcad_addexec(test_qtcad_binding_widgets test_binding_widgets.cpp "libqtcad;${binding_qt_test_library}" TEST)
  if(BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
    brlcad_add_gui_test(NAME qtcad_binding_widgets COMMAND test_qtcad_binding_widgets)
  else()
    brlcad_add_test(NAME qtcad_binding_widgets COMMAND test_qtcad_binding_widgets)
  endif()
  if(TEST qtcad_binding_widgets)
    set_tests_properties(qtcad_binding_widgets PROPERTIES ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}" TIMEOUT 30 SKIP_RETURN_CODE 77)
  endif()
  if(TEST qtcad_bindings)
    set_tests_properties(qtcad_bindings PROPERTIES ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}")
  endif()
endif()
cmakefiles(test_bindings.cpp test_binding_widgets.cpp)

if(TARGET libqtcad AND BRLCAD_ENABLE_OPENGL AND OPENGL_TARGETS)
  brlcad_addexec(test_dm_gl_adapters test_dm_gl_adapters.cpp "libqtcad;libdm;${OPENGL_TARGETS}" TEST)
  if(TARGET test_dm_gl_adapters)
    add_dependencies(test_dm_gl_adapters dm-qt-windows)
    if(TARGET dm-swrast)
      add_dependencies(test_dm_gl_adapters dm-swrast)
    endif()
    if(TARGET dm-qtgl)
      add_dependencies(test_dm_gl_adapters dm-qtgl)
    endif()
    foreach(mode host native software autoload standalone mixed recreate providers)
      brlcad_add_test(NAME dm_gl_${mode} COMMAND test_dm_gl_adapters ${mode})
      set_tests_properties(dm_gl_${mode} PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}" TIMEOUT 30)
    endforeach()
  endif()
  if(LIBDM_STATIC_CORE AND TARGET libdm-static)
    if(TARGET Qt6::OpenGLWidgets)
      set(dm_host_qt_library Qt6::OpenGLWidgets)
    else()
      set(dm_host_qt_library Qt5::OpenGL)
    endif()
    brlcad_addexec(test_dm_static_gl_host test_dm_gl_adapters.cpp "libdm-static;${OPENGL_TARGETS};${dm_host_qt_library}" TEST)
    if(TARGET test_dm_static_gl_host)
      target_compile_definitions(test_dm_static_gl_host PRIVATE DM_TEST_HOST_ONLY)
      foreach(mode host providers)
        brlcad_add_test(NAME dm_gl_static_${mode} COMMAND test_dm_static_gl_host ${mode})
        set_tests_properties(dm_gl_static_${mode} PROPERTIES SKIP_RETURN_CODE 77
          ENVIRONMENT "BRLCAD_ROOT=${CMAKE_BINARY_DIR}" TIMEOUT 30)
      endforeach()
    endif()
  endif()
endif()
cmakefiles(test_dm_gl_adapters.cpp)

include_directories(${CMAKE_CURRENT_BINARY_DIR} ${CMAKE_CURRENT_SOURCE_DIR})

set(QGMODEL_SRCS qgmodel.cpp)
set(QGVIEW_SRCS qgview.cpp)
set(QSKETCH_SRCS qsketch.cpp)
set(TEST_QTCAD_SESSION_SRCS test_qtcad_session.cpp)
set(TEST_QTCAD_MODEL_INVARIANTS_SRCS test_qtcad_model_invariants.cpp)
set(TEST_QTCAD_CONSOLE_SRCS test_qtcad_console.cpp)
set(TEST_QTCAD_WIDGETS_SRCS test_qtcad_widgets.cpp)
set(TEST_QTCAD_PLUGIN_MANAGER_SRCS test_qtcad_plugin_manager.cpp)
set(TEST_QTCAD_PLUGIN_CONTEXT_SRCS test_qtcad_plugin_context.cpp)
set(TEST_QTCAD_PLUGIN_BASE_HDRS test_qtcad_plugin_base.h)
set(TEST_QTCAD_PLUGIN_VALID_SRCS test_qtcad_plugin_valid.cpp)
set(TEST_QTCAD_PLUGIN_MISSING_API_SRCS test_qtcad_plugin_missing_api.cpp)
set(TEST_QTCAD_PLUGIN_PANEL_SRCS test_qtcad_plugin_panel.cpp)
set(TEST_QTCAD_PLUGIN_DIALOG_SRCS test_qtcad_plugin_dialog.cpp)
set(TEST_QTCAD_EVENT_PLAYER_SRCS test_qtcad_event_player.cpp)
set(TEST_QTCAD_PLUGIN_METADATA
  test_qtcad_plugin_valid.json
  test_qtcad_plugin_missing_api.json
  test_qtcad_plugin_panel.json
  test_qtcad_plugin_dialog.json
)

set(QTCAD_TEST_PLUGIN_DIR ${CMAKE_CURRENT_BINARY_DIR}/plugins)
if(TARGET Qt6::Test)
  set(QTCAD_TEST_QT_CORE Qt6::Core)
  set(QTCAD_TEST_QT_TEST Qt6::Test)
  set(QTCAD_TEST_QT_WIDGETS Qt6::Widgets)
elseif(TARGET Qt5::Test)
  set(QTCAD_TEST_QT_CORE Qt5::Core)
  set(QTCAD_TEST_QT_TEST Qt5::Test)
  set(QTCAD_TEST_QT_WIDGETS Qt5::Widgets)
endif()

if(QTCAD_TEST_QT_TEST)
  add_executable(test_qtcad_model_invariants ${TEST_QTCAD_MODEL_INVARIANTS_SRCS})
  set_target_properties(test_qtcad_model_invariants PROPERTIES AUTOMOC ON)
  target_compile_definitions(test_qtcad_model_invariants PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  target_link_libraries(test_qtcad_model_invariants
    libqtcad
    libged
    libwdb
    librt
    libbu
    ${QTCAD_TEST_QT_TEST}
    ${QTCAD_TEST_QT_WIDGETS}
  )
  add_dependencies(test_qtcad_model_invariants ged_plugins)
  brlcad_add_test(NAME test_qtcad_model_invariants COMMAND test_qtcad_model_invariants)
  if(TEST test_qtcad_model_invariants)
    set_property(TEST test_qtcad_model_invariants APPEND PROPERTY ENVIRONMENT
      BRLCAD_ROOT=${CMAKE_BINARY_DIR}
      QT_QPA_PLATFORM=offscreen
    )
  endif()

  add_executable(test_qtcad_plugin_context ${TEST_QTCAD_PLUGIN_CONTEXT_SRCS})
  set_target_properties(test_qtcad_plugin_context PROPERTIES AUTOMOC ON)
  target_compile_definitions(test_qtcad_plugin_context PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  target_link_libraries(test_qtcad_plugin_context
    libqtcad
    ${QTCAD_TEST_QT_CORE}
    ${QTCAD_TEST_QT_TEST}
  )
  brlcad_add_test(NAME test_qtcad_plugin_context COMMAND test_qtcad_plugin_context)

  add_library(qtcad_test_plugin_valid MODULE
    ${TEST_QTCAD_PLUGIN_VALID_SRCS}
    ${TEST_QTCAD_PLUGIN_BASE_HDRS}
  )
  add_library(qtcad_test_plugin_missing_api MODULE
    ${TEST_QTCAD_PLUGIN_MISSING_API_SRCS}
    ${TEST_QTCAD_PLUGIN_BASE_HDRS}
  )
  add_library(qtcad_test_plugin_panel MODULE
    ${TEST_QTCAD_PLUGIN_PANEL_SRCS}
  )
  add_library(qtcad_test_plugin_dialog MODULE
    ${TEST_QTCAD_PLUGIN_DIALOG_SRCS}
  )
  foreach(plugin_target
      qtcad_test_plugin_valid
      qtcad_test_plugin_missing_api
      qtcad_test_plugin_panel
      qtcad_test_plugin_dialog)
    set_target_properties(${plugin_target} PROPERTIES
      AUTOMOC ON
      PREFIX ""
      LIBRARY_OUTPUT_DIRECTORY ${QTCAD_TEST_PLUGIN_DIR}
      RUNTIME_OUTPUT_DIRECTORY ${QTCAD_TEST_PLUGIN_DIR}
    )
    target_compile_definitions(${plugin_target} PRIVATE BRLCADBUILD HAVE_CONFIG_H)
    target_link_libraries(${plugin_target}
      libqtcad
      ${QTCAD_TEST_QT_CORE}
      ${QTCAD_TEST_QT_WIDGETS}
    )
  endforeach()

  add_executable(test_qtcad_plugin_manager ${TEST_QTCAD_PLUGIN_MANAGER_SRCS})
  set_target_properties(test_qtcad_plugin_manager PROPERTIES AUTOMOC ON)
  target_compile_definitions(test_qtcad_plugin_manager PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  target_link_libraries(test_qtcad_plugin_manager
    libqtcad
    ${QTCAD_TEST_QT_CORE}
    ${QTCAD_TEST_QT_TEST}
    ${QTCAD_TEST_QT_WIDGETS}
  )
  add_dependencies(test_qtcad_plugin_manager
    qtcad_test_plugin_valid
    qtcad_test_plugin_missing_api
    qtcad_test_plugin_panel
    qtcad_test_plugin_dialog
  )
  brlcad_add_test(NAME test_qtcad_plugin_manager COMMAND ${CMAKE_COMMAND}
    "-DTEST_EXECUTABLE=$<TARGET_FILE:test_qtcad_plugin_manager>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/test_qtcad_plugin_manager.cmake"
  )
  if(TEST test_qtcad_plugin_manager)
    set_property(TEST test_qtcad_plugin_manager APPEND PROPERTY ENVIRONMENT
      "QTCAD_TEST_PLUGIN_DIR=$<TARGET_FILE_DIR:qtcad_test_plugin_valid>"
      BRLCAD_ROOT=${CMAKE_BINARY_DIR}
      QT_QPA_PLATFORM=offscreen
      QT_DEBUG_PLUGINS=1
      QT_FORCE_STDERR_LOGGING=1
    )
  endif()
endif()

if(TARGET Qt6::Test)
  add_executable(test_qtcad_console ${TEST_QTCAD_CONSOLE_SRCS})
  target_link_libraries(test_qtcad_console libqtcad Qt6::Test Qt6::Widgets)
elseif(TARGET Qt5::Test)
  add_executable(test_qtcad_console ${TEST_QTCAD_CONSOLE_SRCS})
  target_link_libraries(test_qtcad_console libqtcad Qt5::Test Qt5::Widgets)
endif()
if(TARGET test_qtcad_console)
  set_target_properties(test_qtcad_console PROPERTIES AUTOMOC ON)
  target_compile_definitions(test_qtcad_console PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  add_dependencies(test_qtcad_console ged_plugins)
  brlcad_add_test(NAME test_qtcad_console COMMAND test_qtcad_console)
endif()

if(TARGET Qt6::Test)
  add_executable(test_qtcad_widgets ${TEST_QTCAD_WIDGETS_SRCS})
  target_link_libraries(test_qtcad_widgets libqtcad libwdb Qt6::Test Qt6::Widgets)
elseif(TARGET Qt5::Test)
  add_executable(test_qtcad_widgets ${TEST_QTCAD_WIDGETS_SRCS})
  target_link_libraries(test_qtcad_widgets libqtcad libwdb Qt5::Test Qt5::Widgets)
endif()
if(TARGET test_qtcad_widgets)
  set_target_properties(test_qtcad_widgets PROPERTIES AUTOMOC ON)
  target_compile_definitions(test_qtcad_widgets PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  brlcad_add_test(NAME test_qtcad_widgets COMMAND test_qtcad_widgets)
  if(TEST test_qtcad_widgets)
    set_property(TEST test_qtcad_widgets APPEND PROPERTY ENVIRONMENT
      QT_QPA_PLATFORM=offscreen
    )
  endif()
endif()

if(TARGET Qt6::Test)
  add_executable(test_qtcad_session ${TEST_QTCAD_SESSION_SRCS})
  target_link_libraries(test_qtcad_session libqtcad Qt6::Test)
elseif(TARGET Qt5::Test)
  add_executable(test_qtcad_session ${TEST_QTCAD_SESSION_SRCS})
  target_link_libraries(test_qtcad_session libqtcad Qt5::Test)
endif()
if(TARGET test_qtcad_session)
  set_target_properties(test_qtcad_session PROPERTIES AUTOMOC ON)
  target_compile_definitions(test_qtcad_session PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  add_dependencies(test_qtcad_session ged_plugins)
  brlcad_add_test(NAME test_qtcad_session COMMAND test_qtcad_session)
endif()

if(TARGET Qt6::Widgets)
  add_executable(test_qtcad_event_player ${TEST_QTCAD_EVENT_PLAYER_SRCS})
  target_link_libraries(test_qtcad_event_player libqtcad Qt6::Widgets)
elseif(TARGET Qt5::Widgets)
  add_executable(test_qtcad_event_player ${TEST_QTCAD_EVENT_PLAYER_SRCS})
  target_link_libraries(test_qtcad_event_player libqtcad Qt5::Widgets)
endif()
if(TARGET test_qtcad_event_player)
  target_compile_definitions(test_qtcad_event_player PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  brlcad_add_test(NAME test_qtcad_event_player COMMAND test_qtcad_event_player)
  if(TEST test_qtcad_event_player)
    set_property(TEST test_qtcad_event_player APPEND PROPERTY ENVIRONMENT
      BRLCAD_ROOT=${CMAKE_BINARY_DIR}
      QT_QPA_PLATFORM=offscreen
    )
  endif()
endif()
set(QTCAD_API_CONTRACTS_SRCS api_contracts.cpp)

if(TARGET Qt6::Widgets)
  add_executable(qtcad_api_contracts ${QTCAD_API_CONTRACTS_SRCS})
  target_link_libraries(
    qtcad_api_contracts
    libqtcad
    libbv
    libbu
    Qt6::Widgets
  )
  if(TARGET Qt6::OpenGL AND TARGET Qt6::OpenGLWidgets)
    target_link_libraries(qtcad_api_contracts Qt6::OpenGL Qt6::OpenGLWidgets)
    target_compile_definitions(qtcad_api_contracts PRIVATE QTCAD_API_CONTRACTS_OPENGL)
  endif()
endif(TARGET Qt6::Widgets)
if(TARGET Qt5::Widgets AND NOT TARGET Qt6::Widgets)
  add_executable(qtcad_api_contracts ${QTCAD_API_CONTRACTS_SRCS})
  target_link_libraries(
    qtcad_api_contracts
    libqtcad
    libbv
    libbu
    Qt5::Widgets
  )
  if(TARGET Qt5::OpenGL)
    target_link_libraries(qtcad_api_contracts Qt5::OpenGL)
    target_compile_definitions(qtcad_api_contracts PRIVATE QTCAD_API_CONTRACTS_OPENGL)
  endif()
endif(TARGET Qt5::Widgets AND NOT TARGET Qt6::Widgets)
if(TARGET qtcad_api_contracts)
  target_compile_definitions(qtcad_api_contracts PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  brlcad_add_test(NAME qtcad_api_contracts COMMAND qtcad_api_contracts)
endif(TARGET qtcad_api_contracts)

if(TARGET Qt6::Test)
  add_executable(qgmodel qgmodel.cpp)
  target_link_libraries(
    qgmodel
    libqtcad
    libged
    librt
    libbu
    Qt6::Widgets
    Qt6::Test
  )
endif(TARGET Qt6::Test)
if(TARGET Qt5::Test)
  add_executable(qgmodel ${QGMODEL_SRCS})
  target_link_libraries(
    qgmodel
    libqtcad
    libged
    librt
    libbu
    Qt5::Widgets
    Qt5::Test
  )
endif(TARGET Qt5::Test)
if(TARGET qgmodel)
  target_compile_definitions(qgmodel PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  install(TARGETS qgmodel RUNTIME DESTINATION ${BIN_DIR} LIBRARY DESTINATION ${LIB_DIR} ARCHIVE DESTINATION ${LIB_DIR})
endif(TARGET qgmodel)

if(TARGET Qt6::Widgets)
  add_executable(qgview ${QGVIEW_SRCS})
  target_link_libraries(
    qgview
    libqtcad
    libged
    librt
    libbu
    Qt6::Widgets
  )
endif(TARGET Qt6::Widgets)
if(TARGET Qt5::Widgets)
  add_executable(qgview ${QGVIEW_SRCS})
  target_link_libraries(
    qgview
    libqtcad
    libged
    librt
    libbu
    Qt5::Widgets
  )
endif(TARGET Qt5::Widgets)
if(TARGET qgview)
  target_compile_definitions(qgview PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  install(TARGETS qgview RUNTIME DESTINATION ${BIN_DIR} LIBRARY DESTINATION ${LIB_DIR} ARCHIVE DESTINATION ${LIB_DIR})
endif(TARGET qgview)

# qsketch - standalone .g sketch editing demo
# qsketch.cpp defines QSketchEditWindow inline and uses #include "qsketch.moc"
# at the bottom, so we need AUTOMOC ON rather than qt6_wrap_cpp.
if(TARGET Qt6::Widgets)
  add_executable(qsketch ${QSKETCH_SRCS})
  set_target_properties(qsketch PROPERTIES AUTOMOC ON)
  target_link_libraries(
    qsketch
    libqtcad
    librt
    libbu
    Qt6::Widgets
  )
endif(TARGET Qt6::Widgets)
if(TARGET Qt5::Widgets AND NOT TARGET Qt6::Widgets)
  add_executable(qsketch ${QSKETCH_SRCS})
  set_target_properties(qsketch PROPERTIES AUTOMOC ON)
  target_link_libraries(
    qsketch
    libqtcad
    librt
    libbu
    Qt5::Widgets
  )
endif(TARGET Qt5::Widgets AND NOT TARGET Qt6::Widgets)
if(TARGET qsketch)
  target_compile_definitions(qsketch PRIVATE BRLCADBUILD HAVE_CONFIG_H)
  install(TARGETS qsketch RUNTIME DESTINATION ${BIN_DIR} LIBRARY DESTINATION ${LIB_DIR} ARCHIVE DESTINATION ${LIB_DIR})
endif(TARGET qsketch)

if(TARGET libqtcad)
  brlcad_addexec(qgmodel_db_update qgmodel_db_update.cpp "libqtcad" TEST)
  if(TARGET qgmodel_db_update)
    add_dependencies(qgmodel_db_update ged_plugins)
  endif()
  brlcad_add_test(NAME qgmodel_db_update COMMAND qgmodel_db_update)
endif()

# On some platforms distclean has additional cleanup to do
distclean("${CMAKE_BINARY_DIR}/${BIN_DIR}/qgmodel.pdb")
distclean("${CMAKE_BINARY_DIR}/${BIN_DIR}/qgview.pdb")
distclean("${CMAKE_BINARY_DIR}/${BIN_DIR}/qsketch.pdb")

cmakefiles(
  CMakeLists.txt
  qgmodel_db_update.cpp
  ${QTCAD_API_CONTRACTS_SRCS}
  ${QGMODEL_SRCS}
  ${QGVIEW_SRCS}
  ${QSKETCH_SRCS}
  ${TEST_QTCAD_SESSION_SRCS}
  ${TEST_QTCAD_MODEL_INVARIANTS_SRCS}
  ${TEST_QTCAD_CONSOLE_SRCS}
  ${TEST_QTCAD_WIDGETS_SRCS}
  ${TEST_QTCAD_PLUGIN_MANAGER_SRCS}
  test_qtcad_plugin_manager.cmake
  ${TEST_QTCAD_PLUGIN_CONTEXT_SRCS}
  ${TEST_QTCAD_PLUGIN_BASE_HDRS}
  ${TEST_QTCAD_PLUGIN_VALID_SRCS}
  ${TEST_QTCAD_PLUGIN_MISSING_API_SRCS}
  ${TEST_QTCAD_PLUGIN_PANEL_SRCS}
  ${TEST_QTCAD_PLUGIN_DIALOG_SRCS}
  ${TEST_QTCAD_EVENT_PLAYER_SRCS}
  ${TEST_QTCAD_PLUGIN_METADATA}
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8


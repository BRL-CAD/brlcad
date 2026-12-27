# BRL-CAD
#
# Copyright (c) 2026 United States Government as represented by
# the U.S. Army Research Laboratory.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions
# are met:
#
# 1. Redistributions of source code must retain the above copyright
# notice, this list of conditions and the following disclaimer.
#
# 2. Redistributions in binary form must reproduce the above copyright
# notice, this list of conditions and the following disclaimer in the
# documentation and/or other materials provided with the distribution.
#
# 3. The name of the author may not be used to endorse or promote
# products derived from this software without specific prior written
# permission.
#
# THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
# OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
# WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
# ARE DISCLAIMED. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
# DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
# DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
# GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
# INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
# WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
# NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
# SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

cmake_minimum_required(VERSION 3.22)
foreach(required IN ITEMS TEST_ROOT TEST_GENERATOR TEST_C_COMPILER MODULE_DIR)
  if(NOT DEFINED ${required})
    message(FATAL_ERROR "${required} is required")
  endif()
endforeach()

function(run_checked)
  execute_process(COMMAND ${ARGV} RESULT_VARIABLE result
    OUTPUT_VARIABLE output ERROR_VARIABLE output)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "Command failed (${result}): ${ARGV}\n${output}")
  endif()
endfunction()

set(sdk "${TEST_ROOT}/system SDK")
set(sdk_source "${TEST_ROOT}/sdk-source")
file(MAKE_DIRECTORY "${sdk_source}" "${sdk}/lib/cmake/RuntimeDep")
file(WRITE "${sdk_source}/fixture.h" "enum { RUNTIME_EXPECTED_VALUE = 42 };\n")
file(WRITE "${sdk_source}/leaf.c" [=[
#include "fixture.h"
__declspec(dllexport) int runtime_leaf(void) { return RUNTIME_EXPECTED_VALUE; }
]=])
file(WRITE "${sdk_source}/middle.c" [=[
__declspec(dllimport) int runtime_leaf(void);
__declspec(dllexport) int runtime_middle(void) { return runtime_leaf(); }
]=])
file(WRITE "${sdk_source}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.22)
project(RuntimeSDK C)
add_library(runtime_leaf SHARED leaf.c)
add_library(runtime_middle SHARED middle.c)
set_target_properties(runtime_leaf runtime_middle PROPERTIES PREFIX "" IMPORT_PREFIX "" IMPORT_SUFFIX ".lib")
target_link_libraries(runtime_middle PRIVATE runtime_leaf)
install(TARGETS runtime_leaf runtime_middle RUNTIME DESTINATION bin ARCHIVE DESTINATION lib)
install(FILES fixture.h DESTINATION include)
]=])
run_checked("${CMAKE_COMMAND}" -G "${TEST_GENERATOR}"
  -S "${sdk_source}" -B "${TEST_ROOT}/sdk-build"
  "-DCMAKE_C_COMPILER=${TEST_C_COMPILER}" -DCMAKE_BUILD_TYPE=Release)
run_checked("${CMAKE_COMMAND}" --build "${TEST_ROOT}/sdk-build" --config Release)
run_checked("${CMAKE_COMMAND}" --install "${TEST_ROOT}/sdk-build" --config Release --prefix "${sdk}")

set(package [=[
get_filename_component(prefix "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
add_library(RuntimeDep::Middle SHARED IMPORTED)
set_target_properties(RuntimeDep::Middle PROPERTIES
  IMPORTED_LOCATION "${prefix}/bin/runtime_middle.dll"
  IMPORTED_IMPLIB "${prefix}/lib/runtime_middle.lib"
  INTERFACE_INCLUDE_DIRECTORIES "${prefix}/include")
]=])
file(WRITE "${sdk}/lib/cmake/RuntimeDep/RuntimeDepConfig.cmake" "${package}")
set(config_sdk "${TEST_ROOT}/configuration SDK")
foreach(configuration IN ITEMS Release Debug)
  foreach(library IN ITEMS runtime_leaf runtime_middle)
    configure_file("${sdk}/bin/${library}.dll" "${config_sdk}/bin/${configuration}/${library}.dll" COPYONLY)
    configure_file("${sdk}/lib/${library}.lib" "${config_sdk}/lib/${configuration}/${library}.lib" COPYONLY)
    if(configuration STREQUAL "Debug")
      file(APPEND "${config_sdk}/bin/${configuration}/${library}.dll" "debug runtime fixture\n")
    endif()
  endforeach()
endforeach()
configure_file("${sdk}/include/fixture.h" "${config_sdk}/include/fixture.h" COPYONLY)
file(WRITE "${config_sdk}/lib/cmake/RuntimeDep/RuntimeDepConfig.cmake" [=[
get_filename_component(prefix "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
add_library(RuntimeDep::Middle SHARED IMPORTED)
set_target_properties(RuntimeDep::Middle PROPERTIES
  IMPORTED_CONFIGURATIONS "DEBUG;RELEASE"
  IMPORTED_LOCATION_DEBUG "${prefix}/bin/Debug/runtime_middle.dll"
  IMPORTED_IMPLIB_DEBUG "${prefix}/lib/Debug/runtime_middle.lib"
  IMPORTED_LOCATION_RELEASE "${prefix}/bin/Release/runtime_middle.dll"
  IMPORTED_IMPLIB_RELEASE "${prefix}/lib/Release/runtime_middle.lib"
  INTERFACE_INCLUDE_DIRECTORIES "${prefix}/include")
]=])
file(WRITE "${sdk}/license.txt" "System SDK fixture notice\n")
file(WRITE "${config_sdk}/license.txt" "Configuration SDK fixture notice\n")
set(redistribution "{\"schema\":1,\"runtimes\":[")
set(separator "")
foreach(directory IN ITEMS "${sdk}/bin" "${config_sdk}/bin/Release" "${config_sdk}/bin/Debug")
  if(directory STREQUAL "${sdk}/bin")
    set(notice "${sdk}/license.txt")
    set(package_id RuntimeFixture-system-1.0)
  else()
    set(notice "${config_sdk}/license.txt")
    set(package_id RuntimeFixture-config-1.0)
  endif()
  file(SHA256 "${notice}" notice_hash)
  foreach(library IN ITEMS runtime_leaf.dll runtime_middle.dll)
    file(SHA256 "${directory}/${library}" runtime_hash)
    string(APPEND redistribution
      "${separator}{\"file\":\"${directory}/${library}\",\"sha256\":\"${runtime_hash}\","
      "\"package\":\"${package_id}\",\"notices\":[{\"file\":\"${notice}\",\"sha256\":\"${notice_hash}\"}]}")
    set(separator ",")
  endforeach()
endforeach()
string(APPEND redistribution "]}")
file(WRITE "${TEST_ROOT}/redistribution.json" "${redistribution}")
string(JSON invalid_runtime SET "${redistribution}" runtimes 0 sha256 "\"invalid\"")
file(WRITE "${TEST_ROOT}/invalid-runtime.json" "${invalid_runtime}")
string(JSON invalid_notice SET "${redistribution}" runtimes 0 notices 0 sha256 "\"invalid\"")
file(WRITE "${TEST_ROOT}/invalid-notice.json" "${invalid_notice}")
set(broken_sdk "${TEST_ROOT}/missing SDK")
foreach(relative IN ITEMS bin/runtime_middle.dll lib/runtime_middle.lib include/fixture.h
    lib/cmake/RuntimeDep/RuntimeDepConfig.cmake)
  configure_file("${sdk}/${relative}" "${broken_sdk}/${relative}" COPYONLY)
endforeach()
configure_file("${sdk}/bin/runtime_leaf.dll" "${TEST_ROOT}/conflicting/runtime_leaf.dll" COPYONLY)
# A valid PE image with different bytes exercises collision handling.
file(APPEND "${TEST_ROOT}/conflicting/runtime_leaf.dll" "different runtime\n")

set(client_source "${TEST_ROOT}/client-source")
file(MAKE_DIRECTORY "${client_source}/client")
file(WRITE "${client_source}/client/client.c" [=[
#include "fixture.h"
__declspec(dllimport) int runtime_middle(void);
int main(void) { return runtime_middle() != RUNTIME_EXPECTED_VALUE; }
]=])
file(WRITE "${client_source}/client/plugin.c" [=[
__declspec(dllimport) int runtime_middle(void);
__declspec(dllexport) int runtime_plugin(void) { return runtime_middle(); }
]=])
file(WRITE "${client_source}/client/FindRuntimeDep.cmake" [=[
find_library(RuntimeDep_LIBRARY NAMES runtime_middle
  PATHS "${SDK_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
if(NOT MODE STREQUAL "legacy-variable")
  add_library(RuntimeDep::Middle UNKNOWN IMPORTED)
  set_target_properties(RuntimeDep::Middle PROPERTIES
    IMPORTED_LOCATION "${RuntimeDep_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${SDK_ROOT}/include")
endif()
set(RuntimeDep_FOUND TRUE)
]=])
file(WRITE "${client_source}/client/CMakeLists.txt" [=[
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}")
if(MODE STREQUAL "legacy-variable")
  include(BRLCAD_Find_Package)
  # Isolate the package wrapper's path capture from the full build setup.
  function(is_subpath prefix path result)
    cmake_path(IS_PREFIX prefix "${path}" NORMALIZE matches)
    set(${result} "${matches}" PARENT_SCOPE)
  endfunction()
  brlcad_find_package(RuntimeDep MODULE REQUIRED)
  if(DEFINED CACHE{RuntimeDep_LIBRARY})
    message(FATAL_ERROR "Package wrapper retained its discovery cache")
  endif()
elseif(MODE STREQUAL "legacy")
  find_package(RuntimeDep MODULE REQUIRED)
else()
  find_package(RuntimeDep CONFIG REQUIRED)
endif()
# This imported target is deliberately private to the child directory.
if(NOT MODE STREQUAL "legacy-variable")
  add_library(RuntimeDep::Headers UNKNOWN IMPORTED)
  set_target_properties(RuntimeDep::Headers PROPERTIES INTERFACE_INCLUDE_DIRECTORIES "${SDK_ROOT}/include")
endif()
brlcad_register_imported_runtimes()
if(MODE STREQUAL "plugin")
  add_library(client MODULE plugin.c)
else()
  add_executable(client client.c)
endif()
if(MODE STREQUAL "legacy-variable")
  target_link_libraries(client PRIVATE "${RuntimeDep_LIBRARY}")
  target_include_directories(client PRIVATE "${SDK_ROOT}/include")
else()
  target_link_libraries(client PRIVATE RuntimeDep::Middle)
endif()
install(TARGETS client RUNTIME DESTINATION bin LIBRARY DESTINATION libexec/plugins)
if(MODE STREQUAL "bundled")
  install(FILES "${SDK_ROOT}/bin/runtime_middle.dll" "${SDK_ROOT}/bin/runtime_leaf.dll"
    DESTINATION bin)
elseif(MODE STREQUAL "conflicting" OR MODE STREQUAL "identical")
  foreach(directory IN ITEMS one two)
    install(FILES "${SDK_ROOT}/bin/runtime_middle.dll" DESTINATION "libexec/${directory}")
  endforeach()
  install(FILES "${SDK_ROOT}/bin/runtime_leaf.dll" DESTINATION libexec/one)
  if(MODE STREQUAL "conflicting")
    install(FILES "${CONFLICTING_LEAF}" DESTINATION libexec/two)
  else()
    install(FILES "${SDK_ROOT}/bin/runtime_leaf.dll" DESTINATION libexec/two)
  endif()
endif()
if(MODE STREQUAL "bundled" OR MODE STREQUAL "identical" OR MODE STREQUAL "conflicting")
  install(FILES "${SDK_ROOT}/license.txt" DESTINATION share/doc/legal/other/bundled)
endif()
]=])
file(WRITE "${client_source}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.22)
project(RuntimeClient C)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(BIN_DIR bin)
set(DOC_DIR share/doc)
if(MODE STREQUAL "legacy-variable")
  # Neither imported targets nor cache fallbacks may supply this SDK path.
  set(SDK_ROOT "${SDK_ROOT}")
  unset(SDK_ROOT CACHE)
  set(CMAKE_PREFIX_PATH "")
endif()
list(APPEND CMAKE_MODULE_PATH "${MODULE_DIR}")
include(BRLCAD_Windows_Runtime)
add_subdirectory(client)
brlcad_install_windows_runtimes()
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME runtime-client)
include(CPack)
]=])

get_filename_component(cmake_directory "${CMAKE_COMMAND}" DIRECTORY)
find_program(cpack_command NAMES cpack HINTS "${cmake_directory}" REQUIRED)
foreach(mode IN ITEMS config legacy legacy-variable bundled plugin missing conflicting identical config-layout config-layout-debug
    no-notices wrong-runtime-hash wrong-notice-hash)
  set(build "${TEST_ROOT}/client-${mode}")
  set(prefix "${TEST_ROOT}/install-${mode}")
  get_filename_component(test_root_absolute "${TEST_ROOT}" ABSOLUTE)
  get_filename_component(prefix "${prefix}" ABSOLUTE)
  cmake_path(IS_PREFIX test_root_absolute "${prefix}" NORMALIZE private_prefix)
  if(NOT private_prefix OR prefix STREQUAL test_root_absolute)
    message(FATAL_ERROR "Invalid fixture install prefix: ${prefix}")
  endif()
  file(REMOVE_RECURSE "${prefix}")
  set(configuration Release)
  set(manifest "${TEST_ROOT}/redistribution.json")
  if(mode STREQUAL "no-notices")
    set(manifest "")
  elseif(mode STREQUAL "wrong-runtime-hash")
    set(manifest "${TEST_ROOT}/invalid-runtime.json")
  elseif(mode STREQUAL "wrong-notice-hash")
    set(manifest "${TEST_ROOT}/invalid-notice.json")
  endif()
  if(mode STREQUAL "missing")
    set(selected_sdk "${broken_sdk}")
  elseif(mode MATCHES "^config-layout")
    set(selected_sdk "${config_sdk}")
    if(mode STREQUAL "config-layout-debug")
      set(configuration Debug)
    endif()
  else()
    set(selected_sdk "${sdk}")
  endif()
  if(mode MATCHES "^config-layout")
    set(expected_runtime_directory "${config_sdk}/bin/${configuration}")
  else()
    set(expected_runtime_directory "${sdk}/bin")
  endif()
  foreach(pass IN ITEMS first repeat)
    run_checked("${CMAKE_COMMAND}" -G "${TEST_GENERATOR}" -S "${client_source}" -B "${build}"
      "-DCMAKE_C_COMPILER=${TEST_C_COMPILER}" "-DCMAKE_CXX_COMPILER=${TEST_C_COMPILER}"
      "-DCMAKE_BUILD_TYPE=${configuration}" "-DMODULE_DIR=${MODULE_DIR}" "-DSDK_ROOT=${selected_sdk}"
      "-DCMAKE_PREFIX_PATH=${selected_sdk}" "-DMODE=${mode}"
      "-DBRLCAD_RUNTIME_REDISTRIBUTION_MANIFESTS=${manifest}"
      "-DCONFLICTING_LEAF=${TEST_ROOT}/conflicting/runtime_leaf.dll")
  endforeach()
  run_checked("${CMAKE_COMMAND}" --build "${build}" --config "${configuration}")
  execute_process(COMMAND "${CMAKE_COMMAND}" --install "${build}" --config "${configuration}" --prefix "${prefix}"
    RESULT_VARIABLE install_result OUTPUT_VARIABLE install_output ERROR_VARIABLE install_output)
  if(mode STREQUAL "missing" OR mode STREQUAL "conflicting" OR mode STREQUAL "no-notices"
      OR mode MATCHES "^wrong-.*-hash$")
    if(mode STREQUAL "missing")
      set(expected_error "Unresolved Windows runtime DLLs.*runtime_leaf")
    elseif(mode STREQUAL "conflicting")
      set(expected_error "Conflicting Windows runtime DLL runtime_leaf")
    elseif(mode STREQUAL "no-notices")
      set(expected_error "No redistribution metadata for Windows runtime DLL")
    elseif(mode STREQUAL "wrong-runtime-hash")
      set(expected_error "Runtime DLL hash mismatch")
    else()
      set(expected_error "Runtime notice hash mismatch")
    endif()
    if(install_result EQUAL 0 OR NOT install_output MATCHES "${expected_error}")
      message(FATAL_ERROR "${mode} install did not reject the invalid dependency tree:\n${install_output}")
    endif()
    continue()
  endif()
  if(NOT install_result EQUAL 0)
    message(FATAL_ERROR "${mode} install failed:\n${install_output}")
  endif()
  foreach(library IN ITEMS runtime_leaf.dll runtime_middle.dll)
    file(SHA256 "${expected_runtime_directory}/${library}" source_hash)
    file(SHA256 "${prefix}/bin/${library}" installed_hash)
    if(NOT source_hash STREQUAL installed_hash)
      message(FATAL_ERROR "${mode} installed a different ${library}")
    endif()
  endforeach()
  if(mode STREQUAL "bundled" OR mode STREQUAL "identical")
    set(installed_notice "share/doc/legal/other/bundled/license.txt")
  elseif(mode MATCHES "^config-layout")
    set(installed_notice "share/doc/legal/other/system-runtime/RuntimeFixture-config-1.0/license.txt")
  else()
    set(installed_notice "share/doc/legal/other/system-runtime/RuntimeFixture-system-1.0/license.txt")
  endif()
  file(SHA256 "${selected_sdk}/license.txt" expected_notice_hash)
  file(SHA256 "${prefix}/${installed_notice}" installed_notice_hash)
  if(NOT expected_notice_hash STREQUAL installed_notice_hash)
    message(FATAL_ERROR "${mode} installed a different SDK notice")
  endif()
  if(NOT mode STREQUAL "plugin")
    run_checked("${CMAKE_COMMAND}" -E env "PATH=$ENV{SystemRoot}/System32" "${prefix}/bin/client.exe")
  endif()
  run_checked("${cpack_command}" --config "${build}/CPackConfig.cmake"
    -C "${configuration}" -B "${build}/packages")
  execute_process(COMMAND "${CMAKE_COMMAND}" -E tar tf "${build}/packages/runtime-client.zip"
    RESULT_VARIABLE archive_result OUTPUT_VARIABLE archive_contents)
  foreach(library IN ITEMS runtime_leaf.dll runtime_middle.dll)
    if(NOT archive_result EQUAL 0 OR NOT archive_contents MATCHES "bin/${library}")
      message(FATAL_ERROR "${mode} package omitted ${library}:\n${archive_contents}")
    endif()
  endforeach()
  if(NOT archive_contents MATCHES "${installed_notice}")
    message(FATAL_ERROR "${mode} package omitted its runtime notice")
  endif()
endforeach()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

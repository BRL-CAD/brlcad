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
foreach(required IN ITEMS TEST_ROOT TEST_GENERATOR MODULE_DIR)
  if(NOT DEFINED ${required})
    message(FATAL_ERROR "${required} is required")
  endif()
endforeach()

get_filename_component(cmake_directory "${CMAKE_COMMAND}" DIRECTORY)
find_program(cpack_command NAMES cpack HINTS "${cmake_directory}" REQUIRED)

function(run_checked)
  execute_process(COMMAND ${ARGV} RESULT_VARIABLE result
    OUTPUT_VARIABLE output ERROR_VARIABLE output)
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "Command failed (${result}): ${ARGV}\n${output}")
  endif()
endfunction()

function(check_runtime library_type configuration layout)
  set(case_root "${TEST_ROOT}/${library_type}-${configuration}-${layout}")
  if(layout STREQUAL "bundled")
    set(sdk "${case_root}/build")
    set(license_directory "${sdk}/share/doc/legal/other")
    set(license_name oneTBB.txt)
  elseif(layout STREQUAL "upstream")
    set(sdk "${case_root}/system SDK")
    set(license_directory "${sdk}/share/doc/tbb")
    set(license_name LICENSE.txt)
  elseif(layout STREQUAL "unrecognized")
    set(sdk "${case_root}/system SDK")
    set(license_directory "${sdk}")
    set(license_name LICENSE.txt)
  else()
    set(sdk "${case_root}/system SDK")
    set(license_directory "${sdk}/share/doc/tbb/licensing")
    set(license_name license.txt)
  endif()
  set(prefix "${case_root}/install")
  file(MAKE_DIRECTORY "${sdk}/include" "${sdk}/bin" "${sdk}/lib"
    "${sdk}/lib/cmake/TBB" "${sdk}/lib/cmake/OpenVDB" "${license_directory}")
  foreach(runtime IN ITEMS tbb12.dll tbb12_debug.dll)
    file(WRITE "${sdk}/bin/${runtime}" "${runtime}\n")
  endforeach()
  foreach(import_library IN ITEMS tbb12.lib tbb12_debug.lib)
    file(WRITE "${sdk}/lib/${import_library}" "import library\n")
  endforeach()
  file(WRITE "${license_directory}/${license_name}" "TBB license fixture\n")
  set(expected_notices "${license_name}")
  if(layout STREQUAL "intel")
    file(WRITE "${license_directory}/third-party-programs.txt" "TBB notices fixture\n")
    list(APPEND expected_notices third-party-programs.txt)
  endif()
  set(package [=[
get_filename_component(prefix "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
add_library(TBB::tbb @library_type@ IMPORTED)
set_target_properties(TBB::tbb PROPERTIES
  IMPORTED_CONFIGURATIONS "DEBUG;RELEASE"
  MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
  INTERFACE_INCLUDE_DIRECTORIES "${prefix}/include")
if("@library_type@" STREQUAL "SHARED")
  set_target_properties(TBB::tbb PROPERTIES
    IMPORTED_LOCATION_RELEASE "${prefix}/bin/tbb12.dll"
    IMPORTED_LOCATION_DEBUG "${prefix}/bin/tbb12_debug.dll"
    IMPORTED_IMPLIB_RELEASE "${prefix}/lib/tbb12.lib"
    IMPORTED_IMPLIB_DEBUG "${prefix}/lib/tbb12_debug.lib")
else()
  set_target_properties(TBB::tbb PROPERTIES
    IMPORTED_LOCATION_RELEASE "${prefix}/lib/tbb12.lib"
    IMPORTED_LOCATION_DEBUG "${prefix}/lib/tbb12_debug.lib")
endif()
set(TBB_FOUND TRUE)
]=])
  string(CONFIGURE "${package}" package @ONLY)
  if(layout STREQUAL "mismatched")
    foreach(runtime IN ITEMS tbb12.dll tbb12_debug.dll)
      configure_file("${sdk}/bin/${runtime}" "${case_root}/foreignSDK/bin/${runtime}" COPYONLY)
    endforeach()
    string(REPLACE "\${prefix}/bin/" "\${prefix}/../foreignSDK/bin/" package "${package}")
  endif()
  file(WRITE "${sdk}/lib/cmake/TBB/TBBConfig.cmake" "${package}")
  file(WRITE "${sdk}/lib/cmake/OpenVDB/OpenVDBConfig.cmake" [=[
include(CMakeFindDependencyMacro)
find_dependency(TBB CONFIG)
set(OpenVDB_FOUND TRUE)
]=])
  file(WRITE "${case_root}/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.22)
set(CMAKE_SYSTEM_NAME Windows)
project(TbbRuntime NONE)
set(BIN_DIR bin)
set(DOC_DIR share/doc)
list(APPEND CMAKE_MODULE_PATH "${MODULE_DIR}")
include(BRLCAD_Find_Package)
include(BRLCAD_ExternalDeps)
# This fixture exercises deployment; the main build checks DLL staging.
function(brlcad_stage_runtime_libraries)
endfunction()
find_package_openvdb()
get_target_property(tbb_includes TBB::tbb INTERFACE_INCLUDE_DIRECTORIES)
if(NOT tbb_includes STREQUAL "${EXPECTED_SDK}/include")
  message(FATAL_ERROR "The test selected a host SDK: ${tbb_includes}")
endif()
set(CPACK_GENERATOR ZIP)
set(CPACK_PACKAGE_FILE_NAME runtime-test)
include(CPack)
]=])
  foreach(pass IN ITEMS first repeat)
    run_checked("${CMAKE_COMMAND}" -G "${TEST_GENERATOR}"
      -S "${case_root}" -B "${case_root}/build"
      "-DCMAKE_BUILD_TYPE=${configuration}" "-DMODULE_DIR=${MODULE_DIR}"
      "-DCMAKE_PREFIX_PATH=${sdk}" "-DEXPECTED_SDK=${sdk}")
  endforeach()
  run_checked("${CMAKE_COMMAND}" --install "${case_root}/build"
    --config "${configuration}" --prefix "${prefix}")
  file(GLOB installed_libraries "${prefix}/bin/*")
  if(library_type STREQUAL "STATIC" OR layout STREQUAL "unrecognized" OR layout STREQUAL "mismatched")
    if(installed_libraries)
      message(FATAL_ERROR "Unexpected TBB runtime files: ${installed_libraries}")
    endif()
    return()
  endif()
  if(configuration STREQUAL "Debug")
    set(expected_runtime tbb12_debug.dll)
  else()
    set(expected_runtime tbb12.dll)
  endif()
  if(NOT installed_libraries STREQUAL "${prefix}/bin/${expected_runtime}")
    message(FATAL_ERROR "${configuration} installed unexpected runtime files: ${installed_libraries}")
  endif()
  foreach(notice IN LISTS expected_notices)
    if(NOT EXISTS "${prefix}/share/doc/legal/other/TBB/${notice}")
      message(FATAL_ERROR "TBB notice was not installed: ${notice}")
    endif()
  endforeach()
  run_checked("${cpack_command}" --config "${case_root}/build/CPackConfig.cmake"
    -C "${configuration}" -B "${case_root}/packages")
  execute_process(COMMAND "${CMAKE_COMMAND}" -E tar tf "${case_root}/packages/runtime-test.zip"
    RESULT_VARIABLE archive_result OUTPUT_VARIABLE archive_contents)
  if(NOT archive_result EQUAL 0 OR NOT archive_contents MATCHES "bin/${expected_runtime}"
      OR archive_contents MATCHES "[.]lib[\r\n]")
    message(FATAL_ERROR "Incomplete TBB runtime package:\n${archive_contents}")
  endif()
  foreach(notice IN LISTS expected_notices)
    string(TOLOWER "${archive_contents}" archive_names)
    string(TOLOWER "${notice}" notice_name)
    if(NOT archive_names MATCHES "legal/other/tbb/${notice_name}")
      message(FATAL_ERROR "TBB package omitted ${notice}:\n${archive_contents}")
    endif()
  endforeach()
endfunction()

foreach(configuration IN ITEMS Release Debug RelWithDebInfo)
  check_runtime(SHARED "${configuration}" intel)
  check_runtime(STATIC "${configuration}" intel)
endforeach()
check_runtime(SHARED Release upstream)
check_runtime(SHARED Release bundled)
check_runtime(SHARED Release unrecognized)
check_runtime(SHARED Release mismatched)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

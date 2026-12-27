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

include_guard(GLOBAL)

function(brlcad_runtime_json_field outvar expected_type json)
  string(JSON actual_type ERROR_VARIABLE error TYPE "${json}" ${ARGN})
  if(NOT error STREQUAL "NOTFOUND" OR NOT actual_type STREQUAL expected_type)
    message(FATAL_ERROR "Invalid Windows runtime redistribution field ${ARGN}: expected ${expected_type}")
  endif()
  string(JSON value GET "${json}" ${ARGN})
  set(${outvar} "${value}" PARENT_SCOPE)
endfunction()

function(brlcad_verify_runtime_file outvar base file expected_hash label)
  get_filename_component(path "${file}" ABSOLUTE BASE_DIR "${base}")
  if(NOT EXISTS "${path}" OR IS_DIRECTORY "${path}")
    message(FATAL_ERROR "${label} is missing: ${path}")
  endif()
  file(SHA256 "${path}" actual_hash)
  string(TOLOWER "${expected_hash}" expected_hash)
  if(NOT actual_hash STREQUAL expected_hash)
    message(FATAL_ERROR "${label} hash mismatch: ${path}. Refresh its redistribution metadata and matching notices.")
  endif()
  set(${outvar} "${path}" PARENT_SCOPE)
endfunction()

function(brlcad_lookup_runtime_redistribution dependency package_out notices_out)
  file(REAL_PATH "${dependency}" dependency_real)
  string(TOLOWER "${dependency_real}" dependency_lower)
  foreach(manifest IN LISTS redistribution_manifests)
    file(READ "${manifest}" json)
    brlcad_runtime_json_field(schema NUMBER "${json}" schema)
    if(NOT schema EQUAL 1)
      message(FATAL_ERROR "Unsupported Windows runtime redistribution schema: ${manifest}")
    endif()
    brlcad_runtime_json_field(entries ARRAY "${json}" runtimes)
    string(JSON count LENGTH "${entries}")
    get_filename_component(base "${manifest}" DIRECTORY)
    if(count EQUAL 0)
      continue()
    endif()
    math(EXPR last "${count} - 1")
    foreach(index RANGE ${last})
      brlcad_runtime_json_field(entry OBJECT "${entries}" ${index})
      brlcad_runtime_json_field(file STRING "${entry}" file)
      get_filename_component(path "${file}" ABSOLUTE BASE_DIR "${base}")
      file(REAL_PATH "${path}" path_real)
      string(TOLOWER "${path_real}" path_lower)
      if(NOT path_lower STREQUAL dependency_lower)
        continue()
      endif()
      brlcad_runtime_json_field(expected_hash STRING "${entry}" sha256)
      brlcad_verify_runtime_file(dependency "${base}" "${file}" "${expected_hash}" "Runtime DLL")
      brlcad_runtime_json_field(package STRING "${entry}" package)
      if(NOT package MATCHES "^[A-Za-z0-9][A-Za-z0-9_.+-]*$")
        message(FATAL_ERROR "Invalid runtime package identifier: ${package}")
      endif()
      brlcad_runtime_json_field(notice_entries ARRAY "${entry}" notices)
      string(JSON notice_count LENGTH "${notice_entries}")
      if(notice_count EQUAL 0)
        message(FATAL_ERROR "Runtime redistribution metadata has no notices: ${dependency}")
      endif()
      math(EXPR notice_last "${notice_count} - 1")
      set(notices)
      foreach(notice_index RANGE ${notice_last})
        brlcad_runtime_json_field(notice OBJECT "${notice_entries}" ${notice_index})
        brlcad_runtime_json_field(notice_file STRING "${notice}" file)
        brlcad_runtime_json_field(notice_hash STRING "${notice}" sha256)
        brlcad_verify_runtime_file(notice_path "${base}" "${notice_file}" "${notice_hash}" "Runtime notice")
        list(APPEND notices "${notice_path}")
      endforeach()
      set(${package_out} "${package}" PARENT_SCOPE)
      set(${notices_out} ${notices} PARENT_SCOPE)
      return()
    endforeach()
  endforeach()
  message(FATAL_ERROR "No redistribution metadata for Windows runtime DLL: ${dependency}. "
    "Build the dependency in bext or supply BRLCAD_RUNTIME_REDISTRIBUTION_MANIFESTS "
    "with the selected DLL and its matching notice hashes.")
endfunction()

function(brlcad_resolve_runtime_conflicts prefix outvar)
  set(dependencies)
  foreach(name IN LISTS ${prefix}_FILENAMES)
    set(paths ${${prefix}_${name}})
    list(GET paths 0 reference)
    file(SHA256 "${reference}" reference_hash)
    foreach(path IN LISTS paths)
      file(SHA256 "${path}" candidate_hash)
      if(NOT candidate_hash STREQUAL reference_hash)
        message(FATAL_ERROR "Conflicting Windows runtime DLL ${name}: ${paths}")
      endif()
    endforeach()
    list(APPEND dependencies "${reference}")
  endforeach()
  set(${outvar} ${dependencies} PARENT_SCOPE)
endfunction()

# Preserve selected SDK locations before package wrappers clear their caches.
function(brlcad_register_runtime_paths)
  set(directories)
  foreach(path IN LISTS ARGN)
    if(NOT IS_ABSOLUTE "${path}" OR NOT EXISTS "${path}")
      continue()
    endif()
    string(TOLOWER "${CMAKE_BINARY_DIR}" build_lower)
    string(TOLOWER "${path}" path_lower)
    cmake_path(IS_PREFIX build_lower "${path_lower}" NORMALIZE in_build)
    if(in_build)
      continue()
    endif()
    if(IS_DIRECTORY "${path}")
      set(directory "${path}")
    else()
      get_filename_component(directory "${path}" DIRECTORY)
    endif()
    # Older find modules identify only an import library in lib or lib/arch.
    foreach(candidate IN ITEMS "${directory}" "${directory}/bin"
        "${directory}/../bin" "${directory}/../../bin")
      if(IS_DIRECTORY "${candidate}")
        get_filename_component(candidate "${candidate}" ABSOLUTE)
        list(APPEND directories "${candidate}")
      endif()
    endforeach()
  endforeach()
  if(directories)
    list(REMOVE_DUPLICATES directories)
    set_property(GLOBAL APPEND PROPERTY BRLCAD_WINDOWS_RUNTIME_DIRECTORIES ${directories})
  endif()
endfunction()

# Non-global imported targets must be inspected in their declaring scope.
function(brlcad_register_imported_runtimes)
  get_property(scheduled DIRECTORY PROPERTY BRLCAD_RUNTIME_HINTS_SCHEDULED)
  if(NOT scheduled)
    cmake_language(DEFER CALL brlcad_emit_runtime_directory_hints)
    set_property(DIRECTORY PROPERTY BRLCAD_RUNTIME_HINTS_SCHEDULED TRUE)
  endif()
  get_property(targets DIRECTORY PROPERTY IMPORTED_TARGETS)
  get_property(seen DIRECTORY PROPERTY BRLCAD_RUNTIME_TARGETS_SEEN)
  get_property(hint_targets DIRECTORY PROPERTY BRLCAD_RUNTIME_HINT_TARGETS)
  foreach(target IN LISTS targets)
    if(target IN_LIST seen)
      continue()
    endif()
    list(APPEND seen "${target}")
    get_target_property(configurations "${target}" IMPORTED_CONFIGURATIONS)
    set(properties IMPORTED_LOCATION IMPORTED_IMPLIB INTERFACE_INCLUDE_DIRECTORIES)
    if(configurations)
      foreach(configuration IN LISTS configurations)
        string(TOUPPER "${configuration}" configuration)
        list(APPEND properties "IMPORTED_LOCATION_${configuration}" "IMPORTED_IMPLIB_${configuration}")
      endforeach()
    endif()
    set(has_location FALSE)
    foreach(property IN LISTS properties)
      get_target_property(paths "${target}" "${property}")
      brlcad_register_runtime_paths(${paths})
      if(property MATCHES "^IMPORTED_LOCATION" AND paths)
        set(has_location TRUE)
      endif()
    endforeach()
    get_target_property(type "${target}" TYPE)
    if(has_location AND (type STREQUAL "SHARED_LIBRARY" OR type STREQUAL "MODULE_LIBRARY" OR type STREQUAL "UNKNOWN_LIBRARY"))
      list(APPEND hint_targets "${target}")
    endif()
  endforeach()
  set_property(DIRECTORY PROPERTY BRLCAD_RUNTIME_TARGETS_SEEN ${seen})
  set_property(DIRECTORY PROPERTY BRLCAD_RUNTIME_HINT_TARGETS ${hint_targets})
endfunction()

function(brlcad_emit_runtime_directory_hints)
  get_property(emitted DIRECTORY PROPERTY BRLCAD_RUNTIME_HINTS_EMITTED)
  if(emitted)
    return()
  endif()
  brlcad_register_imported_runtimes()
  set_property(DIRECTORY PROPERTY BRLCAD_RUNTIME_HINTS_EMITTED TRUE)
  get_property(targets DIRECTORY PROPERTY BRLCAD_RUNTIME_HINT_TARGETS)
  set(hints)
  foreach(target IN LISTS targets)
    string(APPEND hints "$<TARGET_FILE_DIR:${target}>\n")
  endforeach()
  if(hints)
    string(SHA256 directory_id "${CMAKE_CURRENT_SOURCE_DIR}")
    set(hint_file "${CMAKE_BINARY_DIR}/CMakeFiles/runtime-hints-${directory_id}-$<CONFIG>.txt")
    file(GENERATE OUTPUT "${hint_file}" CONTENT "${hints}")
    set_property(GLOBAL APPEND PROPERTY BRLCAD_WINDOWS_RUNTIME_HINT_FILES "${hint_file}")
  endif()
endfunction()

function(brlcad_install_windows_runtimes)
  brlcad_register_imported_runtimes()
  brlcad_emit_runtime_directory_hints()
  get_cmake_property(cache_variables CACHE_VARIABLES)
  foreach(variable IN LISTS cache_variables)
    if(variable MATCHES "(LIBRARY|LIBRARIES|INCLUDE_DIR|_ROOT|_DIR|PREFIX_PATH)")
      brlcad_register_runtime_paths("${${variable}}")
    endif()
  endforeach()
  brlcad_register_runtime_paths(${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
  get_property(runtime_directories GLOBAL PROPERTY BRLCAD_WINDOWS_RUNTIME_DIRECTORIES)
  get_property(runtime_hint_files GLOBAL PROPERTY BRLCAD_WINDOWS_RUNTIME_HINT_FILES)
  set(BRLCAD_RUNTIME_SEARCH_DIRECTORIES "" CACHE STRING
    "Additional directories for Windows dependency runtime DLLs")
  set(BRLCAD_RUNTIME_REDISTRIBUTION_MANIFESTS "" CACHE STRING
    "Manifests pairing selected system DLLs with matching redistribution notices")
  set(redistribution_manifests)
  foreach(manifest IN LISTS BRLCAD_RUNTIME_REDISTRIBUTION_MANIFESTS)
    get_filename_component(manifest "${manifest}" ABSOLUTE BASE_DIR "${CMAKE_SOURCE_DIR}")
    file(TO_CMAKE_PATH "${manifest}" manifest)
    if(NOT EXISTS "${manifest}")
      message(FATAL_ERROR "Runtime redistribution manifest is missing: ${manifest}")
    endif()
    list(APPEND redistribution_manifests "${manifest}")
  endforeach()
  file(TO_CMAKE_PATH "$ENV{PATH}" environment_directories)
  # Producer paths remain valid across reconfigures; stale build-tree copies
  # must not override a newly selected system SDK.
  set(runtime_directories ${BRLCAD_RUNTIME_SEARCH_DIRECTORIES} ${runtime_directories})
  if(BRLCAD_EXT_INSTALL_DIR)
    list(APPEND runtime_directories "${BRLCAD_EXT_INSTALL_DIR}/bin")
  endif()
  list(APPEND runtime_directories ${environment_directories})
  list(REMOVE_DUPLICATES runtime_directories)
  if(CMAKE_OBJDUMP)
    set(runtime_tool objdump)
    set(runtime_command "${CMAKE_OBJDUMP}")
  else()
    get_filename_component(compiler_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
    find_program(runtime_command NAMES dumpbin HINTS "${compiler_directory}" NO_CACHE REQUIRED)
    set(runtime_tool dumpbin)
  endif()
  set(script_input "${CMAKE_BINARY_DIR}/CMakeFiles/InstallWindowsRuntime.cmake.in")
  set(script "${CMAKE_BINARY_DIR}/CMakeFiles/InstallWindowsRuntime-$<CONFIG>.cmake")
  configure_file("${CMAKE_CURRENT_FUNCTION_LIST_DIR}/InstallWindowsRuntime.cmake.in" "${script_input}" @ONLY)
  file(GENERATE OUTPUT "${script}" INPUT "${script_input}")
  install(SCRIPT "${script}")
endfunction()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

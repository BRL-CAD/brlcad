#               B R L C A D _ M I N G W _ R U N T I M E . C M A K E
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
# 2. Redistributions in binary form must reproduce the above
# copyright notice, this list of conditions and the following
# disclaimer in the documentation and/or other materials provided
# with the distribution.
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

cmake_minimum_required(VERSION 3.20)

foreach(required IN ITEMS CMAKE_CXX_COMPILER CMAKE_OBJDUMP
    BRLCAD_RUNTIME_BUNDLE_DIRECTORY BRLCAD_RUNTIME_INVENTORY BRLCAD_RUNTIME_MANIFEST)
  if(NOT DEFINED ${required} OR "${${required}}" STREQUAL "")
    message(FATAL_ERROR "${required} is required")
  endif()
endforeach()

get_filename_component(compiler_directory "${CMAKE_CXX_COMPILER}" DIRECTORY)
set(runtime_libraries)
set(bundled_libraries)
set(bundle_directories)
file(STRINGS "${BRLCAD_RUNTIME_INVENTORY}" bundled_files)
foreach(relative IN LISTS bundled_files)
  if(NOT relative MATCHES "[.][dD][lL][lL]$")
    continue()
  endif()
  set(library "${BRLCAD_RUNTIME_BUNDLE_DIRECTORY}/${relative}")
  if(NOT EXISTS "${library}")
    message(FATAL_ERROR "Bundled runtime library is missing: ${library}")
  endif()
  list(APPEND bundled_libraries "${library}")
  get_filename_component(directory "${library}" DIRECTORY)
  list(APPEND bundle_directories "${directory}")
endforeach()
list(REMOVE_DUPLICATES bundle_directories)

if(bundled_libraries)
  if(POLICY CMP0207)
    cmake_policy(SET CMP0207 NEW)
  endif()
  # Scan the producer files so previously staged system DLLs cannot hide
  # dependencies or make their install rules disappear on later configures.
  set(CMAKE_GET_RUNTIME_DEPENDENCIES_PLATFORM windows+pe)
  set(CMAKE_GET_RUNTIME_DEPENDENCIES_TOOL objdump)
  set(CMAKE_GET_RUNTIME_DEPENDENCIES_COMMAND "${CMAKE_OBJDUMP}")
  file(GET_RUNTIME_DEPENDENCIES
    LIBRARIES ${bundled_libraries}
    DIRECTORIES ${bundle_directories} "${compiler_directory}"
    RESOLVED_DEPENDENCIES_VAR dependencies
    UNRESOLVED_DEPENDENCIES_VAR missing_dependencies
    CONFLICTING_DEPENDENCIES_PREFIX conflicting_dependencies
    PRE_EXCLUDE_REGEXES "^[Aa][Pp][Ii]-[Mm][Ss]-" "^[Ee][Xx][Tt]-[Mm][Ss]-"
    POST_EXCLUDE_REGEXES "^[A-Za-z]:[/\\][Ww][Ii][Nn][Dd][Oo][Ww][Ss][/\\]")
  if(missing_dependencies)
    message(FATAL_ERROR "Unresolved MinGW runtime dependencies: ${missing_dependencies}")
  endif()
  foreach(name IN LISTS conflicting_dependencies_FILENAMES)
    set(paths ${conflicting_dependencies_${name}})
    list(GET paths 0 reference)
    file(SHA256 "${reference}" reference_hash)
    foreach(path IN LISTS paths)
      file(SHA256 "${path}" candidate_hash)
      if(NOT candidate_hash STREQUAL reference_hash)
        message(FATAL_ERROR "Conflicting MinGW runtime dependency ${name}: ${paths}")
      endif()
    endforeach()
    list(APPEND dependencies "${reference}")
  endforeach()
  file(REAL_PATH "${BRLCAD_RUNTIME_BUNDLE_DIRECTORY}" bundle_directory)
  string(TOLOWER "${bundle_directory}" bundle_directory_lower)
  foreach(dependency IN LISTS dependencies)
    string(TOLOWER "${dependency}" dependency_lower)
    cmake_path(IS_PREFIX bundle_directory_lower "${dependency_lower}"
      NORMALIZE in_bundle)
    if(NOT in_bundle)
      list(APPEND runtime_libraries "${dependency}")
    endif()
  endforeach()
endif()
list(REMOVE_DUPLICATES runtime_libraries)
list(JOIN runtime_libraries "\n" runtime_manifest_content)
file(WRITE "${BRLCAD_RUNTIME_MANIFEST}" "${runtime_manifest_content}\n")

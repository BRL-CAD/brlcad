#       B R L C A D _ E X T E R N A L D E P S . C M A K E
# BRL-CAD
#
# Copyright (c) 2023-2026 United States Government as represented by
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
#
###
#
# Logic to set up external 3rd-party dependences, either system
# installed or locally prebuilt for bundling with BRL-CAD.
#
# BRLCAD_EXT_DIR is a successor method for managing increasingly
# large, complex, and numerous 3rd-party dependencies in BRL-CAD.
# Dependencies are in separate "bext" repository:
# https://github.com/BRL-CAD/bext.git
#
# BRL-CAD's build will automatically download, compile, and use the
# "bext" repository by default, but building separately is recommended
# for devs who compile BRL-CAD frequently.  Once installed, specify
# BRLCAD_EXT_DIR to specify the prebuilt "bext" install directory:
#
#  cmake path/to/brlcad -DBRLCAD_EXT_DIR=path/to/bext_output
#
# Alternatively, devs can manually create a CMakeUserPresets.json file
# in BRL-CAD's source dir containing:
#
# {
#   "version": 6,
#   "configurePresets": [
#     {
#       "name": "my_bext",
#       "cacheVariables": {
#         "BRLCAD_EXT_DIR": {
#           "type": "PATH",
#           "value": "path/to/bext_output"
#         }
#       }
#     }
#   ]
# }
#
# Copied into BRL-CAD's source root, cmake can be shortened to:
#
# cmake ../brlcad --preset=my_bext
#
# Multiple presets can be defined to allow selection of different
# build configurations.  For example, we could define a second preset
# that enables Qt (e.g., cmake ../brlcad --preset=bext_qt):
#
# {
#   "version": 6,
#   "configurePresets": [
#     {
#       "name": "my_bext",
#       "cacheVariables": {
#         "BRLCAD_EXT_DIR": {
#           "type": "PATH",
#           "value": "path/to/bext_output"
#         }
#       }
#     },
#     {
#       "name": "bext_qt",
#       "inherits": "my_bext",
#       "cacheVariables": {
#         "BRLCAD_ENABLE_QT": "ON"
#       }
#     }
#   ]
# }
#
###

# FIXME: File defines globals used outside this file.

include(CMakePushCheckState)
include("${CMAKE_CURRENT_LIST_DIR}/BRLCAD_MacOS.cmake")

# When we need to have CMake treat includes as system paths to avoid
# warnings, we add those patterns to the SYS_INCLUDE_PATTERNS list.
#
# TODO - with the modern target-based approach to dependencies, we should
# be able to dispense with this global variable all together...
mark_as_advanced(SYS_INCLUDE_PATTERNS)


#####################################################################
# Utility functions for use when processing ${BRLCAD_EXT_DIR}/install files
#####################################################################

# In multiconfig we need to scrub excluded files out of multiple
# ${BRLCAD_EXT_DIR}/install copies, so wrap logic to do so into a
# function.
function(strip_excluded RDIR EXPATTERNS)
  file(GLOB_RECURSE staged_files LIST_DIRECTORIES false RELATIVE "${RDIR}" "${RDIR}/*")
  foreach(ep ${${EXPATTERNS}})
    set(matching_files ${staged_files})
    list(FILTER matching_files INCLUDE REGEX "${ep}")
    foreach(rf ${matching_files})
      file(REMOVE "${RDIR}/${rf}")
      if(EXISTS "${RDIR}/${rf}")
        message(FATAL_ERROR "Removing ${RDIR}/${rf} failed")
      endif(EXISTS "${RDIR}/${rf}")
    endforeach(rf ${matching_files})
  endforeach(ep ${${EXPATTERNS}})
endfunction(strip_excluded)

# See if a file matches a pattern to skip its processing.
# Sets the variable held in SVAR in the parent scope.
function(skip_processing tf SVAR)
  if(IS_SYMLINK ${tf})
    set(${SVAR} 1 PARENT_SCOPE)
    return()
  endif(IS_SYMLINK ${tf})
  foreach(skp ${NOPROCESS_PATTERNS})
    if("${tf}" MATCHES "${skp}")
      set(${SVAR} 1 PARENT_SCOPE)
      return()
    endif("${tf}" MATCHES "${skp}")
  endforeach(skp ${NOPROCESS_PATTERNS})
  set(${SVAR} 0 PARENT_SCOPE)
endfunction(skip_processing)

function(brlcad_ext_write_file_list outfile)
  file(WRITE "${outfile}" "")
  foreach(_brlcad_ext_file ${ARGN})
    file(APPEND "${outfile}" "${_brlcad_ext_file}\n")
  endforeach(_brlcad_ext_file ${ARGN})
endfunction(brlcad_ext_write_file_list)

function(brlcad_ext_path_forms outvar)
  set(_brlcad_ext_path_forms)
  foreach(_brlcad_ext_path ${ARGN})
    if("${_brlcad_ext_path}" STREQUAL "")
      continue()
    endif("${_brlcad_ext_path}" STREQUAL "")
    list(APPEND _brlcad_ext_path_forms "${_brlcad_ext_path}")
    get_filename_component(_brlcad_ext_abs_path "${_brlcad_ext_path}" ABSOLUTE)
    list(APPEND _brlcad_ext_path_forms "${_brlcad_ext_abs_path}")
    if(EXISTS "${_brlcad_ext_path}")
      file(REAL_PATH "${_brlcad_ext_path}" _brlcad_ext_real_path)
      list(APPEND _brlcad_ext_path_forms "${_brlcad_ext_real_path}")
    endif()
  endforeach(_brlcad_ext_path ${ARGN})
  if(_brlcad_ext_path_forms)
    list(REMOVE_DUPLICATES _brlcad_ext_path_forms)
  endif(_brlcad_ext_path_forms)
  set(${outvar} ${_brlcad_ext_path_forms} PARENT_SCOPE)
endfunction(brlcad_ext_path_forms)

function(brlcad_ext_path_clear_targets outvar)
  brlcad_ext_path_forms(_brlcad_ext_path_forms ${ARGN})
  set(_brlcad_ext_path_targets ${_brlcad_ext_path_forms})
  foreach(_brlcad_ext_path ${_brlcad_ext_path_forms})
    list(APPEND _brlcad_ext_path_targets "${_brlcad_ext_path}/")
  endforeach(_brlcad_ext_path ${_brlcad_ext_path_forms})
  if(_brlcad_ext_path_targets)
    list(REMOVE_DUPLICATES _brlcad_ext_path_targets)
  endif(_brlcad_ext_path_targets)
  set(${outvar} ${_brlcad_ext_path_targets} PARENT_SCOPE)
endfunction(brlcad_ext_path_clear_targets)

function(brlcad_ext_count_strclear_updates outvar output)
  string(REGEX MATCHALL "[^\n\r]+: +(cleared|replaced) [0-9]+ instances" _brlcad_ext_strclear_matches "${output}")
  list(LENGTH _brlcad_ext_strclear_matches _brlcad_ext_strclear_count)
  set(${outvar} "${_brlcad_ext_strclear_count}" PARENT_SCOPE)
endfunction(brlcad_ext_count_strclear_updates)

function(brlcad_ext_append_strclear_log logfile label output)
  brlcad_ext_count_strclear_updates(_brlcad_ext_strclear_count "${output}")
  if(_brlcad_ext_strclear_count GREATER 0)
    file(APPEND "${logfile}" "\n==== ${label} ====\n${output}")
    if(NOT "${output}" MATCHES "\n$")
      file(APPEND "${logfile}" "\n")
    endif(NOT "${output}" MATCHES "\n$")
  endif(_brlcad_ext_strclear_count GREATER 0)
endfunction(brlcad_ext_append_strclear_log)

# Process all spellings of the producer prefix, keeping text usable in the
# build tree until the install helper replaces that root with its final prefix.
function(brlcad_ext_replace_text outvar files replacement)
  set(_brlcad_ext_updated 0)
  if(NOT files)
    set(${outvar} 0 PARENT_SCOPE)
    return()
  endif()
  if(STRCLEAR_SUPPORTS_FILE_LIST)
    set(_brlcad_ext_text_list "${CMAKE_BINARY_DIR}/CMakeFiles/brlcad_ext_text_strclear.txt")
    brlcad_ext_write_file_list("${_brlcad_ext_text_list}" ${files})
    set(_brlcad_ext_inputs "--files")
  else()
    set(_brlcad_ext_inputs ${files})
  endif()
  foreach(_brlcad_ext_input IN LISTS _brlcad_ext_inputs)
    if(STRCLEAR_SUPPORTS_FILE_LIST)
      set(_brlcad_ext_input_args --files "${_brlcad_ext_text_list}")
    else()
      set(_brlcad_ext_input_args "${_brlcad_ext_input}")
    endif()
    foreach(_brlcad_ext_prefix IN LISTS _brlcad_ext_install_path_forms)
      execute_process(
        COMMAND "${STRCLEAR_EXECUTABLE}" -v -p ${_brlcad_ext_input_args} "${_brlcad_ext_prefix}" "${replacement}"
        RESULT_VARIABLE _brlcad_ext_result
        OUTPUT_VARIABLE _brlcad_ext_output
        ${_brlcad_ext_strclear_echo_arg}
      )
      if(NOT _brlcad_ext_result EQUAL 0)
        message(FATAL_ERROR "Third party text path replacement failed: ${_brlcad_ext_output}")
      endif()
      brlcad_ext_count_strclear_updates(_brlcad_ext_count "${_brlcad_ext_output}")
      math(EXPR _brlcad_ext_updated "${_brlcad_ext_updated} + ${_brlcad_ext_count}")
      brlcad_ext_append_strclear_log("${_brlcad_ext_strclear_log}" "Build-tree text path replacement" "${_brlcad_ext_output}")
      brlcad_ext_append_strclear_log("${_brlcad_ext_strclear_history_log}" "Build-tree text path replacement" "${_brlcad_ext_output}")
    endforeach()
  endforeach()
  set(${outvar} "${_brlcad_ext_updated}" PARENT_SCOPE)
endfunction()

function(brlcad_ext_append_file_list_log logfile label)
  if(ARGN)
    list(LENGTH ARGN _brlcad_ext_file_count)
    file(APPEND "${logfile}" "\n==== ${label} (${_brlcad_ext_file_count} files) ====\n")
    foreach(_brlcad_ext_file ${ARGN})
      file(APPEND "${logfile}" "${_brlcad_ext_file}\n")
    endforeach(_brlcad_ext_file ${ARGN})
  endif(ARGN)
endfunction(brlcad_ext_append_file_list_log)

function(brlcad_ext_rpath_output_to_properties prefix output)
  string(REPLACE ";" "@BRLCAD_EXT_SEMICOLON@" _brlcad_ext_rpath_output "${output}")
  string(REPLACE "\r\n" "\n" _brlcad_ext_rpath_output "${_brlcad_ext_rpath_output}")
  string(REPLACE "\n" ";" _brlcad_ext_rpath_lines "${_brlcad_ext_rpath_output}")
  foreach(_brlcad_ext_rpath_line ${_brlcad_ext_rpath_lines})
    if("${_brlcad_ext_rpath_line}" MATCHES "^([^:]+):(.*)$")
      set(_brlcad_ext_rpath_file "${CMAKE_MATCH_1}")
      set(_brlcad_ext_rpath_value "${CMAKE_MATCH_2}")
      string(REPLACE "@BRLCAD_EXT_SEMICOLON@" ";" _brlcad_ext_rpath_value "${_brlcad_ext_rpath_value}")
      string(SHA256 _brlcad_ext_rpath_key "${_brlcad_ext_rpath_file}")
      set_property(GLOBAL PROPERTY "BRLCAD_EXT_RPATH_${prefix}_${_brlcad_ext_rpath_key}" "${_brlcad_ext_rpath_value}")
    endif("${_brlcad_ext_rpath_line}" MATCHES "^([^:]+):(.*)$")
  endforeach(_brlcad_ext_rpath_line ${_brlcad_ext_rpath_lines})
endfunction(brlcad_ext_rpath_output_to_properties)

function(brlcad_ext_log_plief_rpath_changes outvar logfile label before_prefix after_prefix)
  set(_brlcad_ext_rpath_change_count 0)
  set(_brlcad_ext_rpath_change_log)
  foreach(_brlcad_ext_rpath_file ${ARGN})
    string(SHA256 _brlcad_ext_rpath_key "${_brlcad_ext_rpath_file}")
    get_property(_brlcad_ext_before GLOBAL PROPERTY "BRLCAD_EXT_RPATH_${before_prefix}_${_brlcad_ext_rpath_key}")
    get_property(_brlcad_ext_after GLOBAL PROPERTY "BRLCAD_EXT_RPATH_${after_prefix}_${_brlcad_ext_rpath_key}")
    if("${_brlcad_ext_before}" STREQUAL "")
      set(_brlcad_ext_before "<none>")
    endif("${_brlcad_ext_before}" STREQUAL "")
    if("${_brlcad_ext_after}" STREQUAL "")
      set(_brlcad_ext_after "<none>")
    endif("${_brlcad_ext_after}" STREQUAL "")
    if(NOT "${_brlcad_ext_before}" STREQUAL "${_brlcad_ext_after}")
      math(EXPR _brlcad_ext_rpath_change_count "${_brlcad_ext_rpath_change_count} + 1")
      string(APPEND _brlcad_ext_rpath_change_log "${_brlcad_ext_rpath_file}\n  before: ${_brlcad_ext_before}\n  after:  ${_brlcad_ext_after}\n")
    endif(NOT "${_brlcad_ext_before}" STREQUAL "${_brlcad_ext_after}")
  endforeach(_brlcad_ext_rpath_file ${ARGN})

  if(_brlcad_ext_rpath_change_count GREATER 0)
    file(APPEND "${logfile}" "\n==== ${label} (${_brlcad_ext_rpath_change_count} files) ====\n")
    file(APPEND "${logfile}" "${_brlcad_ext_rpath_change_log}")
  endif(_brlcad_ext_rpath_change_count GREATER 0)
  set(${outvar} "${_brlcad_ext_rpath_change_count}" PARENT_SCOPE)
endfunction(brlcad_ext_log_plief_rpath_changes)

function(brlcad_ext_append_plief_report_log outvar logfile label output)
  set(_brlcad_ext_rpath_change_count 0)
  set(_brlcad_ext_rpath_change_log)
  string(REPLACE ";" "@BRLCAD_EXT_SEMICOLON@" _brlcad_ext_plief_output "${output}")
  string(REPLACE "\r\n" "\n" _brlcad_ext_plief_output "${_brlcad_ext_plief_output}")
  string(REPLACE "\n" ";" _brlcad_ext_plief_lines "${_brlcad_ext_plief_output}")
  foreach(_brlcad_ext_plief_line ${_brlcad_ext_plief_lines})
    if("${_brlcad_ext_plief_line}" MATCHES "^([^\t]*)\t([^\t]*)\t(.*)$")
      set(_brlcad_ext_rpath_file "${CMAKE_MATCH_1}")
      set(_brlcad_ext_before "${CMAKE_MATCH_2}")
      set(_brlcad_ext_after "${CMAKE_MATCH_3}")
      string(REPLACE "@BRLCAD_EXT_SEMICOLON@" ";" _brlcad_ext_before "${_brlcad_ext_before}")
      string(REPLACE "@BRLCAD_EXT_SEMICOLON@" ";" _brlcad_ext_after "${_brlcad_ext_after}")
      if("${_brlcad_ext_before}" STREQUAL "")
        set(_brlcad_ext_before "<none>")
      endif("${_brlcad_ext_before}" STREQUAL "")
      if("${_brlcad_ext_after}" STREQUAL "")
        set(_brlcad_ext_after "<none>")
      endif("${_brlcad_ext_after}" STREQUAL "")
      math(EXPR _brlcad_ext_rpath_change_count "${_brlcad_ext_rpath_change_count} + 1")
      string(APPEND _brlcad_ext_rpath_change_log "${_brlcad_ext_rpath_file}\n  before: ${_brlcad_ext_before}\n  after:  ${_brlcad_ext_after}\n")
    endif("${_brlcad_ext_plief_line}" MATCHES "^([^\t]*)\t([^\t]*)\t(.*)$")
  endforeach(_brlcad_ext_plief_line ${_brlcad_ext_plief_lines})

  if(_brlcad_ext_rpath_change_count GREATER 0)
    file(APPEND "${logfile}" "\n==== ${label} (${_brlcad_ext_rpath_change_count} files) ====\n")
    file(APPEND "${logfile}" "${_brlcad_ext_rpath_change_log}")
  endif(_brlcad_ext_rpath_change_count GREATER 0)
  set(${outvar} "${_brlcad_ext_rpath_change_count}" PARENT_SCOPE)
endfunction(brlcad_ext_append_plief_report_log)


# Since the checking process can be long, we want some sort of
# feedback indicating we're progressing.
function(bfile_type_msg ALL_CNT ALL_PROCESSED BINARY_LIST)
  list(LENGTH ${BINARY_LIST} BCNT)
  if(BCNT)
    math(EXPR skip_msg "${BCNT} % 100")
    if(${skip_msg} EQUAL 0)
      message("Found ${BCNT} shared object or executable files (characterized ${ALL_PROCESSED} of ${ALL_CNT} files.")
      return()
    endif(${skip_msg} EQUAL 0)
  endif(BCNT)
endfunction(bfile_type_msg)

function(nfile_type_msg ALL_CNT ALL_PROCESSED NOEXEC_LIST)
  list(LENGTH ${NOEXEC_LIST} NCNT)
  if(NCNT)
    math(EXPR skip_msg "${NCNT} % 100")
    if(${skip_msg} EQUAL 0)
      message("Found ${NCNT} binary files (characterized ${ALL_PROCESSED} of ${ALL_CNT} files.")
      return()
    endif(${skip_msg} EQUAL 0)
  endif(NCNT)
endfunction(nfile_type_msg)

function(tfile_type_msg ALL_CNT ALL_PROCESSED TEXT_LIST)
  list(LENGTH ${TEXT_LIST} TCNT)
  if(TCNT)
    math(EXPR skip_msg "${TCNT} % 500")
    if(${skip_msg} EQUAL 0)
      message("Found ${TCNT} text files (characterized ${ALL_PROCESSED} of ${ALL_CNT} files.")
      return()
    endif(${skip_msg} EQUAL 0)
  endif(TCNT)
endfunction(tfile_type_msg)

function(brlcad_ext_record_file_type out_prop count_prop label interval all_cnt fname)
  set_property(GLOBAL APPEND PROPERTY ${out_prop} "${fname}")

  get_property(_brlcad_ext_count GLOBAL PROPERTY ${count_prop})
  if(NOT _brlcad_ext_count)
    set(_brlcad_ext_count 0)
  endif(NOT _brlcad_ext_count)
  math(EXPR _brlcad_ext_count "${_brlcad_ext_count} + 1")
  set_property(GLOBAL PROPERTY ${count_prop} "${_brlcad_ext_count}")

  get_property(_brlcad_ext_processed GLOBAL PROPERTY BRLCAD_EXT_PROCESSED_FILE_COUNT)
  if(NOT _brlcad_ext_processed)
    set(_brlcad_ext_processed 0)
  endif(NOT _brlcad_ext_processed)
  math(EXPR _brlcad_ext_processed "${_brlcad_ext_processed} + 1")
  set_property(GLOBAL PROPERTY BRLCAD_EXT_PROCESSED_FILE_COUNT "${_brlcad_ext_processed}")

  math(EXPR _brlcad_ext_skip_msg "${_brlcad_ext_count} % ${interval}")
  if(_brlcad_ext_count AND ${_brlcad_ext_skip_msg} EQUAL 0)
    message("Found ${_brlcad_ext_count} ${label} files (characterized ${_brlcad_ext_processed} of ${all_cnt} files.")
  endif(_brlcad_ext_count AND ${_brlcad_ext_skip_msg} EQUAL 0)
endfunction(brlcad_ext_record_file_type)

function(brlcad_ext_record_file_type_list out_prop count_prop label interval all_cnt)
  foreach(_brlcad_ext_fname ${ARGN})
    brlcad_ext_record_file_type(${out_prop} ${count_prop} "${label}" ${interval} ${all_cnt} "${_brlcad_ext_fname}")
  endforeach(_brlcad_ext_fname ${ARGN})
endfunction(brlcad_ext_record_file_type_list)

# For processing purposes, there are three categories of
# ${BRLCAD_EXT_DIR}/install file:
#
# 1.  exe or shared library files needing RPATH adjustment (which also
#     need to be installed with executable permissions)
# 2.  binary files which are NOT executable files (images, etc.)
# 3.  text files
#
# If we don't want to hard-code information about specific files we
# expect to find in ${BRLCAD_EXT_DIR}/install, we need a way to detect
# "on the fly" what we are dealing with.
function(
  file_type
  fname
  ALL_CNT
)
  if(IS_SYMLINK ${CMAKE_BINARY_DIR}/${fname})
    return()
  endif(IS_SYMLINK ${CMAKE_BINARY_DIR}/${fname})

  foreach(skp ${NOPROCESS_PATTERNS})
    if("${fname}" MATCHES "${skp}")
      brlcad_ext_record_file_type(BRLCAD_EXT_NTEXT_FILES BRLCAD_EXT_NTEXT_COUNT "text" 500 ${ALL_CNT} "${fname}")
      return()
    endif("${fname}" MATCHES "${skp}")
  endforeach(skp ${NOPROCESS_PATTERNS})
  execute_process(COMMAND ${STRCLEAR_EXECUTABLE} -B ${CMAKE_BINARY_DIR}/${fname} RESULT_VARIABLE TXT_FILE)
  if("${TXT_FILE}" GREATER 0)
    brlcad_ext_record_file_type(BRLCAD_EXT_NTEXT_FILES BRLCAD_EXT_NTEXT_COUNT "text" 500 ${ALL_CNT} "${fname}")
    return()
  endif("${TXT_FILE}" GREATER 0)

  # Some kind of binary file, can we set an RPATH?
  if(P_RPATH_EXECUTABLE AND NOT APPLE)
    execute_process(
      COMMAND ${P_RPATH_EXECUTABLE} ${CMAKE_BINARY_DIR}/${fname}
      RESULT_VARIABLE NOT_BIN_OBJ
      OUTPUT_VARIABLE NB_OUT
      ERROR_VARIABLE NB_ERR
    )
    if(NOT_BIN_OBJ)
      brlcad_ext_record_file_type(BRLCAD_EXT_NNOEXEC_FILES BRLCAD_EXT_NNOEXEC_COUNT "binary" 100 ${ALL_CNT} "${fname}")
      return()
    else(NOT_BIN_OBJ)
      #message("File needing RPATH setting: ${fname}")
      brlcad_ext_record_file_type(BRLCAD_EXT_NBINARY_FILES BRLCAD_EXT_NBINARY_COUNT "shared object or executable" 100 ${ALL_CNT} "${fname}")
      return()
    endif(NOT_BIN_OBJ)
  endif()
  if(APPLE)
    execute_process(
      COMMAND otool -hv -l "${CMAKE_BINARY_DIR}/${fname}"
      RESULT_VARIABLE ORESULT
      OUTPUT_VARIABLE OTOOL_OUT
      ERROR_VARIABLE NB_ERR
    )
    brlcad_macho_is_runtime("${OTOOL_OUT}" IS_RUNTIME)
    if(NOT ORESULT EQUAL 0 OR NOT IS_RUNTIME)
      brlcad_ext_record_file_type(BRLCAD_EXT_NNOEXEC_FILES BRLCAD_EXT_NNOEXEC_COUNT "binary" 100 ${ALL_CNT} "${fname}")
      return()
    endif()
    brlcad_ext_record_file_type(BRLCAD_EXT_NBINARY_FILES BRLCAD_EXT_NBINARY_COUNT "shared object or executable" 100 ${ALL_CNT} "${fname}")
    return()
  endif(APPLE)

  # If we haven't figured it out, treat as noexec binary
  brlcad_ext_record_file_type(BRLCAD_EXT_NNOEXEC_FILES BRLCAD_EXT_NNOEXEC_COUNT "binary" 100 ${ALL_CNT} "${fname}")
endfunction(file_type)

function(brlcad_ext_batch_file_type ALL_CNT)
  set(_brlcad_ext_text_files)
  set(_brlcad_ext_binary_probe_files)

  foreach(fname ${ARGN})
    if(IS_SYMLINK ${CMAKE_BINARY_DIR}/${fname})
      continue()
    endif(IS_SYMLINK ${CMAKE_BINARY_DIR}/${fname})

    set(_brlcad_ext_skip FALSE)
    foreach(skp ${NOPROCESS_PATTERNS})
      if("${fname}" MATCHES "${skp}")
        set(_brlcad_ext_skip TRUE)
        break()
      endif("${fname}" MATCHES "${skp}")
    endforeach(skp ${NOPROCESS_PATTERNS})

    if(_brlcad_ext_skip)
      list(APPEND _brlcad_ext_text_files "${fname}")
    else(_brlcad_ext_skip)
      list(APPEND _brlcad_ext_binary_probe_files "${fname}")
    endif(_brlcad_ext_skip)
  endforeach(fname ${ARGN})

  set(_brlcad_ext_binary_files)
  if(_brlcad_ext_binary_probe_files)
    set(_brlcad_ext_classify_list "${CMAKE_BINARY_DIR}/CMakeFiles/brlcad_ext_classify_strclear.txt")
    brlcad_ext_write_file_list("${_brlcad_ext_classify_list}" ${_brlcad_ext_binary_probe_files})
    execute_process(
      COMMAND ${STRCLEAR_EXECUTABLE} --classify --files "${_brlcad_ext_classify_list}"
      WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      RESULT_VARIABLE _brlcad_ext_strclear_classify_result
      OUTPUT_VARIABLE _brlcad_ext_strclear_classify_output
      ERROR_VARIABLE _brlcad_ext_strclear_classify_error
    )
    if(NOT _brlcad_ext_strclear_classify_result EQUAL 0)
      message(WARNING "Batch strclear classification failed, falling back to per-file characterization: ${_brlcad_ext_strclear_classify_error}")
      foreach(fname ${ARGN})
        file_type("${fname}" ${ALL_CNT})
      endforeach(fname ${ARGN})
      return()
    endif(NOT _brlcad_ext_strclear_classify_result EQUAL 0)

    string(REPLACE "\n" ";" _brlcad_ext_strclear_records "${_brlcad_ext_strclear_classify_output}")
    foreach(_brlcad_ext_record ${_brlcad_ext_strclear_records})
      if(NOT _brlcad_ext_record)
        continue()
      endif(NOT _brlcad_ext_record)
      string(JSON _brlcad_ext_class_type ERROR_VARIABLE _brlcad_ext_class_type_error GET "${_brlcad_ext_record}" type)
      string(JSON _brlcad_ext_class_path ERROR_VARIABLE _brlcad_ext_class_path_error GET "${_brlcad_ext_record}" path)
      if(NOT _brlcad_ext_class_type_error STREQUAL "NOTFOUND" OR NOT _brlcad_ext_class_path_error STREQUAL "NOTFOUND")
        message(WARNING "Batch strclear classification returned invalid JSON, falling back to per-file characterization.")
        foreach(fname ${ARGN})
          file_type("${fname}" ${ALL_CNT})
        endforeach(fname ${ARGN})
        return()
      endif(NOT _brlcad_ext_class_type_error STREQUAL "NOTFOUND" OR NOT _brlcad_ext_class_path_error STREQUAL "NOTFOUND")
      if("${_brlcad_ext_class_type}" STREQUAL "TEXT")
        list(APPEND _brlcad_ext_text_files "${_brlcad_ext_class_path}")
      elseif("${_brlcad_ext_class_type}" STREQUAL "BINARY")
        list(APPEND _brlcad_ext_binary_files "${_brlcad_ext_class_path}")
      else("${_brlcad_ext_class_type}" STREQUAL "TEXT")
        message(WARNING "Batch strclear classification returned unknown type ${_brlcad_ext_class_type}, falling back to per-file characterization.")
        foreach(fname ${ARGN})
          file_type("${fname}" ${ALL_CNT})
        endforeach(fname ${ARGN})
        return()
      endif("${_brlcad_ext_class_type}" STREQUAL "TEXT")
    endforeach(_brlcad_ext_record ${_brlcad_ext_strclear_records})
  endif(_brlcad_ext_binary_probe_files)

  set(_brlcad_ext_rpath_files)
  set(_brlcad_ext_noexec_files)
  if(_brlcad_ext_binary_files AND NOT P_RPATH_SUPPORTS_CLASSIFY)
    # No RPATH-capable tool (e.g. plief) is available to sub-classify the
    # binaries.  This is the normal case on Windows, where PE files have no
    # RPATH concept - there is nothing to set, so every binary is treated as
    # a non-exec binary (matching the per-file file_type() fallback, which
    # drops through to the noexec bucket when P_RPATH_EXECUTABLE is unset).
    set(_brlcad_ext_noexec_files ${_brlcad_ext_binary_files})
  else()
    set(_brlcad_ext_plief_classify_list "${CMAKE_BINARY_DIR}/CMakeFiles/brlcad_ext_classify_plief.txt")
    brlcad_ext_write_file_list("${_brlcad_ext_plief_classify_list}" ${_brlcad_ext_binary_files})
    execute_process(
      COMMAND ${P_RPATH_EXECUTABLE} --classify --files "${_brlcad_ext_plief_classify_list}"
      WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      RESULT_VARIABLE _brlcad_ext_plief_classify_result
      OUTPUT_VARIABLE _brlcad_ext_plief_classify_output
      ERROR_VARIABLE _brlcad_ext_plief_classify_error
    )
    if(NOT _brlcad_ext_plief_classify_result EQUAL 0)
      message(WARNING "Batch plief classification failed, falling back to per-file characterization: ${_brlcad_ext_plief_classify_error}")
      foreach(fname ${ARGN})
	file_type("${fname}" ${ALL_CNT})
      endforeach(fname ${ARGN})
      return()
    endif(NOT _brlcad_ext_plief_classify_result EQUAL 0)

    string(REPLACE "\n" ";" _brlcad_ext_plief_records "${_brlcad_ext_plief_classify_output}")
    foreach(_brlcad_ext_record ${_brlcad_ext_plief_records})
      if(NOT _brlcad_ext_record)
	continue()
      endif(NOT _brlcad_ext_record)
      string(JSON _brlcad_ext_class_type ERROR_VARIABLE _brlcad_ext_class_type_error GET "${_brlcad_ext_record}" type)
      string(JSON _brlcad_ext_class_path ERROR_VARIABLE _brlcad_ext_class_path_error GET "${_brlcad_ext_record}" path)
      if(NOT _brlcad_ext_class_type_error STREQUAL "NOTFOUND" OR NOT _brlcad_ext_class_path_error STREQUAL "NOTFOUND")
	message(WARNING "Batch plief classification returned invalid JSON, falling back to per-file characterization.")
	foreach(fname ${ARGN})
	  file_type("${fname}" ${ALL_CNT})
	endforeach(fname ${ARGN})
	return()
      endif(NOT _brlcad_ext_class_type_error STREQUAL "NOTFOUND" OR NOT _brlcad_ext_class_path_error STREQUAL "NOTFOUND")
      if("${_brlcad_ext_class_type}" STREQUAL "ELF")
	list(APPEND _brlcad_ext_rpath_files "${_brlcad_ext_class_path}")
      elseif("${_brlcad_ext_class_type}" STREQUAL "OTHER")
	list(APPEND _brlcad_ext_noexec_files "${_brlcad_ext_class_path}")
      else("${_brlcad_ext_class_type}" STREQUAL "ELF")
	message(WARNING "Batch plief classification returned unknown type ${_brlcad_ext_class_type}, falling back to per-file characterization.")
	foreach(fname ${ARGN})
	  file_type("${fname}" ${ALL_CNT})
	endforeach(fname ${ARGN})
	return()
      endif("${_brlcad_ext_class_type}" STREQUAL "ELF")
    endforeach(_brlcad_ext_record ${_brlcad_ext_plief_records})
  endif()

  brlcad_ext_record_file_type_list(BRLCAD_EXT_NTEXT_FILES BRLCAD_EXT_NTEXT_COUNT "text" 500 ${ALL_CNT} ${_brlcad_ext_text_files})
  brlcad_ext_record_file_type_list(BRLCAD_EXT_NNOEXEC_FILES BRLCAD_EXT_NNOEXEC_COUNT "binary" 100 ${ALL_CNT} ${_brlcad_ext_noexec_files})
  brlcad_ext_record_file_type_list(BRLCAD_EXT_NBINARY_FILES BRLCAD_EXT_NBINARY_COUNT "shared object or executable" 100 ${ALL_CNT} ${_brlcad_ext_rpath_files})
endfunction(brlcad_ext_batch_file_type)

# Copy everything in ${BRLCAD_EXT_DIR}/install into the build
# directory
function(initialize_tp_files)
  # Rather than complicate matters trying to pick and choose what to
  # move, just stage everything.  Depending on what the dependencies
  # write into their install directories we may have to be more
  # selective about this in the future, but for now let's try
  # simplicity - the less we can couple this logic to the specific
  # contents of ${BRLCAD_EXT_DIR}/install, the better.
  #
  # Unfortuately, as implemented this is currently quite slow, but
  # cmake's -E copy_directory command follows symlinks rather than
  # duplicating them:
  # https://cmake.org/cmake/help/latest/manual/cmake.1.html
  if("${BRLCAD_EXT_DIR}/install" STREQUAL "${BRLCAD_EXT_INSTALL_DIR}")
    set(EXT_DIR_STR "${BRLCAD_EXT_INSTALL_DIR}")
  else("${BRLCAD_EXT_DIR}/install" STREQUAL "${BRLCAD_EXT_INSTALL_DIR}")
    set(EXT_DIR_STR "${BRLCAD_EXT_INSTALL_DIR} (via symlink ${BRLCAD_EXT_DIR}/install)")
  endif("${BRLCAD_EXT_DIR}/install" STREQUAL "${BRLCAD_EXT_INSTALL_DIR}")
  message("Staging third party files from ${EXT_DIR_STR} in build directory...")
  file(GLOB SDIRS LIST_DIRECTORIES true RELATIVE "${BRLCAD_EXT_INSTALL_DIR}" "${BRLCAD_EXT_INSTALL_DIR}/*")
  foreach(sd ${SDIRS})
    # Bundle up the sub-directory's contents so that the archive will expand with
    # paths relative to the ${BRLCAD_EXT_DIR}/install root
    message("Packing ${sd} subdirectory...")
    execute_process(
      COMMAND ${CMAKE_COMMAND} -E tar cf ${CMAKE_BINARY_DIR}/${sd}.tar "${sd}"
      WORKING_DIRECTORY "${BRLCAD_EXT_INSTALL_DIR}"
    )
    message("Packing ${sd} subdirectory... done.")

    # Make sure build directory has the target directory to write to
    file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/${sd})

    # Whether we're single or multi config, do a top level
    # decompression to give the install targets a uniform source for
    # all configurations.
    message("Expanding ${sd}.tar in build directory...")
    if("${CMAKE_VERSION}" VERSION_LESS "3.24")
      execute_process(
        COMMAND ${CMAKE_COMMAND} -E tar xf ${CMAKE_BINARY_DIR}/${sd}.tar
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      )
    else("${CMAKE_VERSION}" VERSION_LESS "3.24")
      # If we have it, use --touch instead of the (very slow) per file
      # -E touch update
      # https://cmake.org/cmake/help/latest/manual/cmake.1.html#cmdoption-cmake-E_tar-touch
      execute_process(
        COMMAND ${CMAKE_COMMAND} -E tar xf ${CMAKE_BINARY_DIR}/${sd}.tar --touch
        WORKING_DIRECTORY "${CMAKE_BINARY_DIR}"
      )
    endif("${CMAKE_VERSION}" VERSION_LESS "3.24")
    # A published dependency prefix may be read-only. The build owns
    # this copy and must be able to remove exclusions and rewrite paths.
    if(UNIX)
      execute_process(
        COMMAND chmod -R u+w "${CMAKE_BINARY_DIR}/${sd}"
        COMMAND_ERROR_IS_FATAL ANY
      )
    endif()
    message("Expanding ${sd}.tar in build directory... done.")
    # Copying complete - remove the archive file
    execute_process(COMMAND ${CMAKE_COMMAND} -E remove ${CMAKE_BINARY_DIR}/${sd}.tar)
  endforeach(sd ${SDIRS})

  # The above copy is indiscriminate, so we follow behind it and strip
  # out the files we don't wish to include
  message("Removing files indicated by exclude patterns...")
  strip_excluded("${CMAKE_BINARY_DIR}" EXCLUDED_PATTERNS)
  message("Removing files indicated by exclude patterns... done.")

  # In older CMake, unpacking the files didn't come with the option to
  # update their timestamps - see
  # https://cmake.org/cmake/help/latest/manual/cmake.1.html#cmdoption-cmake-E_tar-touch
  # If we want to be able to check if ${BRLCAD_EXT_DIR}/install has
  # changed, we need to make sure the build dir copies are newer than
  # the ${BRLCAD_EXT_DIR}/install copies for IS_NEWER_THAN testing.
  if("${CMAKE_VERSION}" VERSION_LESS "3.24")
    message("Updating copied file timestamps...")
    foreach(tf ${TP_FILES})
      execute_process(COMMAND ${CMAKE_COMMAND} -E touch_nocreate "${CMAKE_BINARY_DIR}/${tf}")
    endforeach(tf ${TP_FILES})
    message("Updating copied file timestamps... done.")
  endif("${CMAKE_VERSION}" VERSION_LESS "3.24")

  message("Staging third party files from ${EXT_DIR_STR} in build directory... done.")

  # NOTE - we may need to find and redo symlinks, if we get any that
  # are full paths - we expect .so and .so.* style symlinks on some
  # platforms, and there may be others.  If those paths are absolute
  # in BRLCAD_EXT_INSTALL_DIR they will be wrong when copied into the
  # BRL-CAD build - they will work on the build machine since full
  # path links will resolve, but will fail when installed on another
  # machine.  A quick tests suggests we don't have any like that right
  # now, but it's not clear we can count on that...
endfunction(initialize_tp_files)

# If we have a pre-existing list of files, we need to determine the
# status of the current directories vs the list.  Sets three lists at
# the parent scope: TP_NEW - files in ${BRLCAD_EXT_DIR}/install that
# are new since the previous list was generated TP_STALE - files in
# the old list that are no longer in ${BRLCAD_EXT_DIR}/install
# TP_CHANGED - files present in both lists but newer in
# ${BRLCAD_EXT_DIR}/install
#
# Note that TP_NEW will be empty if there is no previous state.  The
# main logic uses a different variable - TP_INIT - to notify the
# appropriate processing steps that there are files to work on, since
# we don't want to do the copying step with configure_file when the
# initialize routines have already done the work.
function(tp_compare_state TP_NEW_LIST TP_PREV_LIST)
  # See if any new files have appeared compared to the previous state
  set(LTP_NEW "${${TP_NEW_LIST}}")
  set(LTP_PREVIOUS "${${TP_PREV_LIST}}")
  if(LTP_PREVIOUS)
    list(REMOVE_ITEM LTP_NEW ${LTP_PREVIOUS})
  else(LTP_PREVIOUS)
    # If everything is new, we're initializing
    set(LTP_NEW)
  endif(LTP_PREVIOUS)

  # See if any files previously copied into build dir were removed
  set(LTP_STALE ${LTP_PREVIOUS})
  if(${TP_NEW_LIST})
    list(REMOVE_ITEM LTP_STALE ${${TP_NEW_LIST}})
  endif(${TP_NEW_LIST})

  # We also need to see if any files are new based on timestamps.
  set(LTP_CHANGED)
  set(LTP_EXISTING ${${TP_NEW_LIST}})
  if(LTP_NEW)
    list(REMOVE_ITEM LTP_EXISTING ${LTP_NEW})
  endif(LTP_NEW)
  foreach(ef ${LTP_EXISTING})
    if(${BRLCAD_EXT_INSTALL_DIR}/${ef} IS_NEWER_THAN ${CMAKE_BINARY_DIR}/${ef})
      set(LTP_CHANGED ${LTP_CHANGED} ${ef})
    endif(${BRLCAD_EXT_INSTALL_DIR}/${ef} IS_NEWER_THAN ${CMAKE_BINARY_DIR}/${ef})
  endforeach(ef ${LTP_EXISTING})

  set(TP_NEW "${LTP_NEW}" PARENT_SCOPE)
  set(TP_STALE "${LTP_STALE}" PARENT_SCOPE)
  set(TP_CHANGED "${LTP_CHANGED}" PARENT_SCOPE)
endfunction(tp_compare_state)

# The relative RPATH is specific to the location and platform
function(find_relative_rpath fp rp)
  # We don't want the filename to count, so offset our directory count
  # down by 1
  set(dcnt -1)
  set(fp_cpy ${fp})
  while(NOT "${fp_cpy}" STREQUAL "")
    get_filename_component(pdir "${fp_cpy}" DIRECTORY)
    set(fp_cpy ${pdir})
    math(EXPR dcnt "${dcnt} + 1")
  endwhile(NOT "${fp_cpy}" STREQUAL "")
  if(APPLE)
    set(RELATIVE_RPATH "@executable_path")
  else(APPLE)
    set(RELATIVE_RPATH ":\\$ORIGIN")
  endif(APPLE)
  set(acnt 0)
  while(acnt LESS dcnt)
    set(RELATIVE_RPATH "${RELATIVE_RPATH}/..")
    math(EXPR acnt "${acnt} + 1")
  endwhile(acnt LESS dcnt)
  set(RELATIVE_RPATH "${RELATIVE_RPATH}/${LIB_DIR}")
  set(${rp} "${RELATIVE_RPATH}" PARENT_SCOPE)
endfunction(find_relative_rpath)

# Apply the RPATH settings to be used in the build directory.  This is
# a bit different from what is done for the final install - the goal
# here is not to produce relocatable files, but just have things work
# in place in the build locations.
function(rpath_build_dir_process ROOT_DIR lf logfile history_log updated_var)

  # Bext install trees may deliberately make runtime libraries read-only.
  # The build tree is our private staged copy, and plief must be able to
  # replace that file when updating ELF metadata.  Do not alter the bext
  # source/install file itself.
  if(UNIX AND EXISTS "${ROOT_DIR}/${lf}")
    file(CHMOD "${ROOT_DIR}/${lf}"
      PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                  GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
  endif()

  if(P_RPATH_EXECUTABLE AND NOT APPLE)
    execute_process(
      COMMAND ${P_RPATH_EXECUTABLE} --set-rpath "${ROOT_DIR}/${LIB_DIR}" ${lf}
      WORKING_DIRECTORY ${ROOT_DIR}
      RESULT_VARIABLE _brlcad_ext_rpath_result
      ERROR_VARIABLE _brlcad_ext_rpath_error
    )
    if(NOT "${_brlcad_ext_rpath_result}" STREQUAL "0")
      message(WARNING "RPATH update failed for ${ROOT_DIR}/${lf} (${_brlcad_ext_rpath_result}): ${_brlcad_ext_rpath_error}")
    endif(NOT "${_brlcad_ext_rpath_result}" STREQUAL "0")
  elseif(APPLE)
    brlcad_macho_update_rpath(
      "${ROOT_DIR}/${lf}" "${BRLCAD_EXT_INSTALL_DIR}/${LIB_DIR}"
      "${ROOT_DIR}/${LIB_DIR}" _brlcad_macho_runtime
    )
  endif()

  # RPATH updates are complete - now clear out any other stale paths
  # in the file
  execute_process(
    COMMAND
      ${STRCLEAR_EXECUTABLE} -v -p -b -c ${ROOT_DIR}/${lf} ${_brlcad_ext_binary_clear_targets}
    OUTPUT_VARIABLE _brlcad_ext_strclear_output
    ECHO_OUTPUT_VARIABLE
  )
  brlcad_ext_count_strclear_updates(_brlcad_ext_updated "${_brlcad_ext_strclear_output}")
  if(logfile)
    brlcad_ext_append_strclear_log("${logfile}" "Residual stale path cleanup by strclear: ${ROOT_DIR}/${lf}" "${_brlcad_ext_strclear_output}")
  endif(logfile)
  if(history_log)
    brlcad_ext_append_strclear_log("${history_log}" "Residual stale path cleanup by strclear: ${ROOT_DIR}/${lf}" "${_brlcad_ext_strclear_output}")
  endif(history_log)
  set(${updated_var} "${_brlcad_ext_updated}" PARENT_SCOPE)

  # Modern Apple security features (particularly on ARM64) complicate
  # our post-processing of these files with strclear.  For more info,
  # see:
  # https://developer.apple.com/documentation/security/updating_mac_software
  # https://developer.apple.com/documentation/xcode/embedding-nonstandard-code-structures-in-a-bundle
  # https://stackoverflow.com/questions/71744856/install-name-tool-errors-on-arm64
  if(APPLE AND _brlcad_macho_runtime)
    execute_process(
      COMMAND codesign --force -s - "${ROOT_DIR}/${lf}"
      RESULT_VARIABLE _brlcad_codesign_result
      ERROR_VARIABLE _brlcad_codesign_error
    )
    if(NOT _brlcad_codesign_result EQUAL 0)
      message(FATAL_ERROR "Ad-hoc signing failed for ${ROOT_DIR}/${lf}: ${_brlcad_codesign_error}")
    endif()
  endif()
endfunction(rpath_build_dir_process)

# bext repository management
include(BRLCAD_EXT_Setup)

# Decode each string separately so CMake does not reparse the full manifest
# once per file. The enclosing array is still validated by CMake's JSON parser.
function(_brlcad_manifest_strings json key values_var valid_var)
  set(${values_var} "" PARENT_SCOPE)
  set(${valid_var} FALSE PARENT_SCOPE)
  string(JSON array_type ERROR_VARIABLE json_error TYPE "${json}" "${key}")
  if(NOT "${json_error}" STREQUAL "NOTFOUND" OR NOT "${array_type}" STREQUAL "ARRAY")
    return()
  endif()
  string(JSON array_json GET "${json}" "${key}")
  set(json_string_pattern [=["([^"\\]|\\.)*"]=])
  string(REGEX MATCHALL "${json_string_pattern}" string_tokens "${array_json}")
  string(REGEX REPLACE "${json_string_pattern}" "" array_syntax "${array_json}")
  if(NOT "${array_syntax}" MATCHES "^\\[[ \t\r\n,]*\\]$")
    return()
  endif()
  set(values)
  foreach(token IN LISTS string_tokens)
    string(JSON value ERROR_VARIABLE json_error GET "[${token}]" 0)
    if(NOT "${json_error}" STREQUAL "NOTFOUND")
      return()
    endif()
    list(APPEND values "${value}")
  endforeach()
  set(${values_var} "${values}" PARENT_SCOPE)
  set(${valid_var} TRUE PARENT_SCOPE)
endfunction()

# Extract flat JSON objects before decoding them individually.  Calling
# string(JSON) against the full manifest for every file reparses the complete
# document each time and makes large dependency manifests prohibitively slow.
function(_brlcad_manifest_objects json key objects_var valid_var)
  set(${objects_var} "" PARENT_SCOPE)
  set(${valid_var} FALSE PARENT_SCOPE)
  string(JSON array_type ERROR_VARIABLE json_error TYPE "${json}" "${key}")
  if(NOT "${json_error}" STREQUAL "NOTFOUND" OR NOT "${array_type}" STREQUAL "ARRAY")
    return()
  endif()
  string(JSON array_json GET "${json}" "${key}")
  string(REPLACE ";" [=[\u003b]=] array_json "${array_json}")
  set(json_string_pattern [=["([^"\\]|\\.)*"]=])
  set(json_member_pattern
    "[ \t\r\n]*${json_string_pattern}[ \t\r\n]*:[ \t\r\n]*${json_string_pattern}[ \t\r\n]*")
  set(json_object_pattern "[{]${json_member_pattern}(,${json_member_pattern})*[}]")
  string(REGEX MATCHALL "${json_object_pattern}" object_tokens "${array_json}")
  string(REGEX REPLACE "${json_object_pattern}" "" array_syntax "${array_json}")
  if(NOT "${array_syntax}" MATCHES "^\\[[ \t\r\n,]*\\]$")
    return()
  endif()
  set(${objects_var} "${object_tokens}" PARENT_SCOPE)
  set(${valid_var} TRUE PARENT_SCOPE)
endfunction()

function(brlcad_load_bext_manifest manifest install_root valid_var reason_var)
  set(${valid_var} FALSE PARENT_SCOPE)
  set(${reason_var} "unknown manifest error" PARENT_SCOPE)

  if(NOT EXISTS "${manifest}")
    set(${reason_var} "manifest is absent" PARENT_SCOPE)
    return()
  endif()

  file(READ "${manifest}" _brlcad_manifest_json)
  string(JSON _brlcad_schema ERROR_VARIABLE _brlcad_schema_error GET "${_brlcad_manifest_json}" schema)
  if(NOT "${_brlcad_schema_error}" STREQUAL "NOTFOUND" OR NOT "${_brlcad_schema}" STREQUAL "1")
    set(${reason_var} "unsupported or invalid schema" PARENT_SCOPE)
    return()
  endif()

  string(JSON _brlcad_platform ERROR_VARIABLE _brlcad_platform_error GET "${_brlcad_manifest_json}" platform)
  if(NOT "${_brlcad_platform_error}" STREQUAL "NOTFOUND" OR
     NOT "${_brlcad_platform}" STREQUAL "${CMAKE_SYSTEM_NAME}")
    set(${reason_var} "platform does not match the BRL-CAD build" PARENT_SCOPE)
    return()
  endif()

  # Older manifests did not record producer paths.  New manifests retain
  # them so a moved bundle or a different symlink alias can still be scrubbed.
  set(_brlcad_install_prefixes)
  string(JSON _brlcad_prefix_count ERROR_VARIABLE _brlcad_prefix_error LENGTH
    "${_brlcad_manifest_json}" install_prefixes)
  if("${_brlcad_prefix_error}" STREQUAL "NOTFOUND" AND _brlcad_prefix_count GREATER 0)
    math(EXPR _brlcad_prefix_last "${_brlcad_prefix_count} - 1")
    foreach(_brlcad_prefix_index RANGE 0 ${_brlcad_prefix_last})
      string(JSON _brlcad_prefix ERROR_VARIABLE _brlcad_prefix_error GET
        "${_brlcad_manifest_json}" install_prefixes ${_brlcad_prefix_index})
      if(NOT "${_brlcad_prefix_error}" STREQUAL "NOTFOUND" OR NOT IS_ABSOLUTE "${_brlcad_prefix}")
        set(${reason_var} "invalid install prefix in manifest" PARENT_SCOPE)
        return()
      endif()
      list(APPEND _brlcad_install_prefixes "${_brlcad_prefix}")
    endforeach()
  endif()
  set(BEXT_MANIFEST_INSTALL_PREFIXES "${_brlcad_install_prefixes}" PARENT_SCOPE)

  foreach(_brlcad_manifest_category RPATH BINARY CMAKE TEXT)
    string(TOLOWER "${_brlcad_manifest_category}" _brlcad_manifest_key)
    _brlcad_manifest_strings("${_brlcad_manifest_json}" "${_brlcad_manifest_key}"
      _brlcad_category_files _brlcad_category_valid)
    if(NOT _brlcad_category_valid)
      set(${reason_var} "manifest has a missing or invalid ${_brlcad_manifest_key} category" PARENT_SCOPE)
      return()
    endif()

    foreach(_brlcad_relative IN LISTS _brlcad_category_files)
      if(IS_ABSOLUTE "${_brlcad_relative}" OR
         "${_brlcad_relative}" MATCHES "(^|/)\\.\\.(/|$)")
        set(${reason_var} "invalid path in the ${_brlcad_manifest_key} category" PARENT_SCOPE)
        return()
      endif()
      if(NOT EXISTS "${install_root}/${_brlcad_relative}")
        set(${reason_var} "manifest references a missing file: ${_brlcad_relative}" PARENT_SCOPE)
        return()
      endif()
    endforeach()
    list(REMOVE_DUPLICATES _brlcad_category_files)
    set(BEXT_MANIFEST_${_brlcad_manifest_category}_FILES
      "${_brlcad_category_files}" PARENT_SCOPE)
  endforeach()

  set(${valid_var} TRUE PARENT_SCOPE)
  set(${reason_var} "" PARENT_SCOPE)
endfunction(brlcad_load_bext_manifest)

function(brlcad_load_bext_install_exclude_manifest manifest valid_var reason_var)
  set(${valid_var} FALSE PARENT_SCOPE)
  set(${reason_var} "unknown manifest error" PARENT_SCOPE)

  file(READ "${manifest}" _brlcad_manifest_json)
  string(JSON _brlcad_schema ERROR_VARIABLE _brlcad_schema_error GET "${_brlcad_manifest_json}" schema)
  if(NOT "${_brlcad_schema_error}" STREQUAL "NOTFOUND" OR NOT "${_brlcad_schema}" STREQUAL "2")
    set(${reason_var} "unsupported or invalid schema" PARENT_SCOPE)
    return()
  endif()

  string(JSON _brlcad_platform ERROR_VARIABLE _brlcad_platform_error GET "${_brlcad_manifest_json}" platform)
  if(NOT "${_brlcad_platform_error}" STREQUAL "NOTFOUND" OR
     NOT "${_brlcad_platform}" STREQUAL "${CMAKE_SYSTEM_NAME}")
    set(${reason_var} "platform does not match the BRL-CAD build" PARENT_SCOPE)
    return()
  endif()

  _brlcad_manifest_strings("${_brlcad_manifest_json}" files
    _brlcad_excluded_files _brlcad_excluded_files_valid)
  if(NOT _brlcad_excluded_files_valid)
    set(${reason_var} "manifest is missing the files category" PARENT_SCOPE)
    return()
  endif()

  # Bext archives can omit excluded tools, so exclusions need not exist.
  foreach(_brlcad_relative IN LISTS _brlcad_excluded_files)
    if(IS_ABSOLUTE "${_brlcad_relative}" OR
       "${_brlcad_relative}" MATCHES "(^|/)\\.\\.(/|$)")
      set(${reason_var} "invalid install exclusion path: ${_brlcad_relative}" PARENT_SCOPE)
      return()
    endif()
  endforeach()
  list(REMOVE_DUPLICATES _brlcad_excluded_files)
  set(BEXT_INSTALL_EXCLUDED_FILES "${_brlcad_excluded_files}" PARENT_SCOPE)
  set(${valid_var} TRUE PARENT_SCOPE)
  set(${reason_var} "" PARENT_SCOPE)
endfunction(brlcad_load_bext_install_exclude_manifest)

function(brlcad_load_bext_component_manifest manifest install_root valid_var reason_var)
  set(${valid_var} FALSE PARENT_SCOPE)
  set(${reason_var} "unknown manifest error" PARENT_SCOPE)

  file(READ "${manifest}" _brlcad_manifest_json)
  string(JSON _brlcad_root_type ERROR_VARIABLE _brlcad_root_error TYPE "${_brlcad_manifest_json}")
  string(JSON _brlcad_root_size ERROR_VARIABLE _brlcad_root_size_error LENGTH "${_brlcad_manifest_json}")
  string(JSON _brlcad_schema ERROR_VARIABLE _brlcad_schema_error GET "${_brlcad_manifest_json}" schema)
  string(JSON _brlcad_install_root ERROR_VARIABLE _brlcad_install_root_error GET "${_brlcad_manifest_json}" install_root)
  string(JSON _brlcad_generated_by ERROR_VARIABLE _brlcad_generated_by_error GET "${_brlcad_manifest_json}" generated_by)
  if(NOT "${_brlcad_root_error}" STREQUAL "NOTFOUND" OR NOT _brlcad_root_type STREQUAL "OBJECT" OR
     NOT "${_brlcad_root_size_error}" STREQUAL "NOTFOUND" OR
     NOT _brlcad_root_size EQUAL 6 OR
     NOT "${_brlcad_schema_error}" STREQUAL "NOTFOUND" OR
     NOT "${_brlcad_install_root_error}" STREQUAL "NOTFOUND" OR
     NOT "${_brlcad_generated_by_error}" STREQUAL "NOTFOUND" OR
     NOT "${_brlcad_install_root}" STREQUAL "install" OR
     NOT "${_brlcad_generated_by}" STREQUAL "bext" OR
     NOT "${_brlcad_schema}" STREQUAL "https://brlcad.org/schema/bext-component-manifest-v2")
    set(${reason_var} "unsupported or invalid schema" PARENT_SCOPE)
    return()
  endif()

  string(JSON _brlcad_packages_type ERROR_VARIABLE _brlcad_packages_error TYPE
    "${_brlcad_manifest_json}" packages)
  if(NOT "${_brlcad_packages_error}" STREQUAL "NOTFOUND" OR
     NOT _brlcad_packages_type STREQUAL "ARRAY")
    set(${reason_var} "manifest has an invalid package list" PARENT_SCOPE)
    return()
  endif()

  string(JSON _brlcad_platform ERROR_VARIABLE _brlcad_platform_error GET "${_brlcad_manifest_json}" platform)
  if(NOT "${_brlcad_platform_error}" STREQUAL "NOTFOUND" OR
     NOT "${_brlcad_platform}" STREQUAL "${CMAKE_SYSTEM_NAME}")
    set(${reason_var} "platform does not match the BRL-CAD build" PARENT_SCOPE)
    return()
  endif()

  _brlcad_manifest_objects("${_brlcad_manifest_json}" files
    _brlcad_component_entries _brlcad_component_entries_valid)
  if(NOT _brlcad_component_entries_valid)
    set(${reason_var} "manifest is missing the files category" PARENT_SCOPE)
    return()
  endif()

  set(_brlcad_component_paths)
  foreach(_brlcad_entry IN LISTS _brlcad_component_entries)
    string(JSON _brlcad_entry_type ERROR_VARIABLE _brlcad_entry_type_error TYPE "${_brlcad_entry}")
    string(JSON _brlcad_entry_size ERROR_VARIABLE _brlcad_entry_size_error LENGTH "${_brlcad_entry}")
    string(JSON _brlcad_relative ERROR_VARIABLE _brlcad_path_error GET "${_brlcad_entry}" path)
    string(JSON _brlcad_component ERROR_VARIABLE _brlcad_component_error GET "${_brlcad_entry}" component)
    if(NOT "${_brlcad_entry_type_error}" STREQUAL "NOTFOUND" OR NOT _brlcad_entry_type STREQUAL "OBJECT" OR
       NOT "${_brlcad_entry_size_error}" STREQUAL "NOTFOUND" OR NOT _brlcad_entry_size EQUAL 2 OR
       NOT "${_brlcad_path_error}" STREQUAL "NOTFOUND" OR
       NOT "${_brlcad_component_error}" STREQUAL "NOTFOUND" OR
       "${_brlcad_component}" STREQUAL "")
      set(${reason_var} "malformed component ownership entry" PARENT_SCOPE)
      return()
    endif()
    if(IS_ABSOLUTE "${_brlcad_relative}" OR
       "${_brlcad_relative}" MATCHES "(^|/)\\.\\.(/|$)" OR
       NOT EXISTS "${install_root}/${_brlcad_relative}")
      set(${reason_var} "invalid component ownership entry: ${_brlcad_relative}" PARENT_SCOPE)
      return()
    endif()
    list(APPEND _brlcad_component_paths "${_brlcad_relative}")
  endforeach()
  list(LENGTH _brlcad_component_paths _brlcad_component_count)
  list(REMOVE_DUPLICATES _brlcad_component_paths)
  list(LENGTH _brlcad_component_paths _brlcad_unique_component_count)
  if(NOT _brlcad_component_count EQUAL _brlcad_unique_component_count)
    set(${reason_var} "duplicate component ownership path" PARENT_SCOPE)
    return()
  endif()
  set(${valid_var} TRUE PARENT_SCOPE)
  set(${reason_var} "" PARENT_SCOPE)
endfunction(brlcad_load_bext_component_manifest)

#####################################################################
# Processing for BRLCAD_EXT_INSTALL_DIR contents. We need to
# keep the build directory copies of ${BRLCAD_EXT_DIR}/install files
# in sync with the BRLCAD_EXT_DIR originals, if they change.
#####################################################################
function(brlcad_bext_process)

  if(BRLCAD_DISABLE_RELOCATION)
    return()
  endif(BRLCAD_DISABLE_RELOCATION)

  # For repeat configure passes, we need to check any existing files
  # copied against the ${BRLCAD_EXT_DIR}/install dir's contents, to
  # detect if the latter has changed and we need to redo the process.
  set(TP_INVENTORY "${CMAKE_BINARY_DIR}/CMakeFiles/thirdparty.txt")
  set(TP_INVENTORY_BINARIES "${CMAKE_BINARY_DIR}/CMakeFiles/thirdparty_binaries.txt")
  set(TP_INVENTORY_TEXT "${CMAKE_BINARY_DIR}/CMakeFiles/thirdparty_text.txt")
  set(TP_PENDING "${CMAKE_BINARY_DIR}/CMakeFiles/thirdparty_pending.txt")
  set(TP_PROCESSING_STAMP "${CMAKE_BINARY_DIR}/CMakeFiles/thirdparty_processing.sha256")
  set(BRLCAD_EXT_BUILD_CACHE "${CMAKE_CURRENT_BINARY_DIR}/bext_build/CMakeCache.txt")

  # If we are using git, do some checks
  bext_sha1_checks()

  set(BEXT_REFRESH_NEEDED FALSE)
  if(
    "${BRLCAD_BUNDLED_LIBS}" STREQUAL "BUNDLED"
    AND EXISTS "${BRLCAD_EXT_BUILD_CACHE}"
  )
    file(STRINGS "${BRLCAD_EXT_BUILD_CACHE}" BEXT_EIGEN_ENABLED REGEX "^ENABLE_EIGEN:BOOL=ON$")
    file(STRINGS "${BRLCAD_EXT_BUILD_CACHE}" BEXT_OPENCV_ENABLED REGEX "^ENABLE_OPENCV:BOOL=ON$")
    file(STRINGS "${BRLCAD_EXT_BUILD_CACHE}" BEXT_ZLIB_ENABLED REGEX "^ENABLE_ZLIB:BOOL=ON$")
    if(NOT BEXT_EIGEN_ENABLED OR NOT BEXT_OPENCV_ENABLED OR NOT BEXT_ZLIB_ENABLED)
      set(BEXT_REFRESH_NEEDED TRUE)
    endif(NOT BEXT_EIGEN_ENABLED OR NOT BEXT_OPENCV_ENABLED OR NOT BEXT_ZLIB_ENABLED)
  endif()

  # A bext that BRL-CAD built itself must follow later changes to the
  # BRLCAD_ENABLE_<pkg> options, or e.g. enabling Qt in an existing build
  # never builds Qt.  An externally provided bext is the developer's to
  # manage, so it is never reconfigured here.
  set(BEXT_RECONFIGURE_NEEDED FALSE)
  if(
    BRLCAD_EXT_DIR STREQUAL "${CMAKE_CURRENT_BINARY_DIR}/bext_output"
    AND EXISTS "${BRLCAD_EXT_BUILD_CACHE}"
  )
    brlcad_bext_use_options()
    foreach(_bext_pkg ${BRLCAD_BEXT_USE_PACKAGES})
      file(STRINGS "${BRLCAD_EXT_BUILD_CACHE}" _bext_use_entry REGEX "^USE_${_bext_pkg}:BOOL=")
      string(REGEX REPLACE "^USE_${_bext_pkg}:BOOL=" "" _bext_use_cached "${_bext_use_entry}")
      if(_bext_use_cached AND NOT BEXT_USE_${_bext_pkg})
        set(BEXT_RECONFIGURE_NEEDED TRUE)
      elseif(NOT _bext_use_cached AND BEXT_USE_${_bext_pkg})
        set(BEXT_RECONFIGURE_NEEDED TRUE)
      endif()
    endforeach()
  endif()

  # Refresh managed output from before OpenVDB became a regular dependency.
  if(NOT EXISTS "${BRLCAD_EXT_INSTALL_DIR}" OR NOT EXISTS "${BRLCAD_EXT_NOINSTALL_DIR}"
      OR BEXT_REFRESH_NEEDED OR BEXT_RECONFIGURE_NEEDED
      OR (DEFINED BRLCAD_BEXT_OPENVDB AND NOT BRLCAD_BEXT_OPENVDB
          AND BRLCAD_EXT_DIR STREQUAL "${CMAKE_CURRENT_BINARY_DIR}/bext_output"))
    message("Attempting to prepare our own version of the bext dependencies\n")
    if(BEXT_REFRESH_NEEDED)
      message("Refreshing bext configuration to enforce bundled Eigen, OpenCV, and Zlib.\n")
      file(REMOVE_RECURSE "${CMAKE_CURRENT_BINARY_DIR}/bext_build" "${CMAKE_CURRENT_BINARY_DIR}/bext_output")
    elseif(BEXT_RECONFIGURE_NEEDED)
      message("Reconfiguring bext to match the enabled BRL-CAD features.\n")
    endif(BEXT_REFRESH_NEEDED)
    brlcad_ext_setup()
  endif()
  unset(BRLCAD_BEXT_OPENVDB CACHE)

  # Never allow an unset or incomplete dependency path to reach the recursive
  # inventory logic below.  An empty root would make its glob scan "/".
  if(NOT IS_DIRECTORY "${BRLCAD_EXT_INSTALL_DIR}" OR NOT IS_DIRECTORY "${BRLCAD_EXT_NOINSTALL_DIR}")
    message(
      FATAL_ERROR
      "External dependency setup did not produce usable install and noinstall directories:\n"
      "  install: ${BRLCAD_EXT_INSTALL_DIR}\n"
      "  noinstall: ${BRLCAD_EXT_NOINSTALL_DIR}"
    )
  endif()

  set(BEXT_MANIFEST_PATH "${BRLCAD_EXT_DIR}/bext-install-manifest.json")
  brlcad_load_bext_manifest(
    "${BEXT_MANIFEST_PATH}"
    "${BRLCAD_EXT_INSTALL_DIR}"
    BEXT_MANIFEST_VALID
    BEXT_MANIFEST_ERROR
  )
  if(BEXT_MANIFEST_VALID)
    message("Using bext install manifest: ${BEXT_MANIFEST_PATH}")
  else()
    message("Bext install manifest unavailable (${BEXT_MANIFEST_ERROR}); using compatibility characterization")
  endif()
  if(EXISTS "${BEXT_MANIFEST_PATH}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BEXT_MANIFEST_PATH}")
  endif()
  set(BEXT_INSTALL_EXCLUDE_MANIFEST_PATH "${BRLCAD_EXT_DIR}/bext-install-exclude-manifest.json")
  set(BEXT_INSTALL_EXCLUDED_FILES)
  if(EXISTS "${BEXT_INSTALL_EXCLUDE_MANIFEST_PATH}")
    brlcad_load_bext_install_exclude_manifest(
      "${BEXT_INSTALL_EXCLUDE_MANIFEST_PATH}"
      BEXT_INSTALL_EXCLUDE_MANIFEST_VALID
      BEXT_INSTALL_EXCLUDE_MANIFEST_ERROR
    )
    if(NOT BEXT_INSTALL_EXCLUDE_MANIFEST_VALID)
      message(FATAL_ERROR "Invalid bext install exclusion manifest: ${BEXT_INSTALL_EXCLUDE_MANIFEST_ERROR}")
    endif()
    message("Using bext install exclusion manifest: ${BEXT_INSTALL_EXCLUDE_MANIFEST_PATH}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BEXT_INSTALL_EXCLUDE_MANIFEST_PATH}")
  endif()
  # Qt builds its PostgreSQL driver when the build machine has PostgreSQL, but
  # bext does not supply the libpq.dll it needs.  BRL-CAD does not use Qt SQL.
  list(APPEND BEXT_INSTALL_EXCLUDED_FILES "plugins/sqldrivers/qsqlpsql.dll")
  set(BEXT_COMPONENT_MANIFEST_PATH "${BRLCAD_EXT_DIR}/bext-component-manifest.json")
  if(EXISTS "${BEXT_COMPONENT_MANIFEST_PATH}")
    brlcad_load_bext_component_manifest(
      "${BEXT_COMPONENT_MANIFEST_PATH}"
      "${BRLCAD_EXT_INSTALL_DIR}"
      BEXT_COMPONENT_MANIFEST_VALID
      BEXT_COMPONENT_MANIFEST_ERROR
    )
    if(NOT BEXT_COMPONENT_MANIFEST_VALID)
      message(FATAL_ERROR "Invalid bext component manifest: ${BEXT_COMPONENT_MANIFEST_ERROR}")
    endif()
    message("Using bext component manifest: ${BEXT_COMPONENT_MANIFEST_PATH}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BEXT_COMPONENT_MANIFEST_PATH}")
    set_property(GLOBAL PROPERTY BRLCAD_BEXT_COMPONENT_MANIFEST "${BEXT_COMPONENT_MANIFEST_PATH}")
  else()
    message("Bext component manifest unavailable; installed SBOM will omit bext package records")
  endif()
  set(BEXT_SBOM_PATH "${BRLCAD_EXT_DIR}/bext.spdx.json")
  if(EXISTS "${BEXT_SBOM_PATH}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BEXT_SBOM_PATH}")
    set_property(GLOBAL PROPERTY BRLCAD_BEXT_SBOM "${BEXT_SBOM_PATH}")
  elseif(EXISTS "${BEXT_COMPONENT_MANIFEST_PATH}")
    message(WARNING "Bext component ownership is available but bext.spdx.json is absent; installed SBOM will omit bext package records")
  endif()
  set(BEXT_CONTENT_STAMP_PATH "${BRLCAD_EXT_DIR}/bext-content-stamp")
  if(EXISTS "${BEXT_CONTENT_STAMP_PATH}")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${BEXT_CONTENT_STAMP_PATH}")
  endif()

  # If we have a bext directories in the build directory, we need to clear them for distcheck
  distclean("${CMAKE_BINARY_DIR}/bext")
  distclean("${CMAKE_BINARY_DIR}/bext_build")
  distclean("${CMAKE_BINARY_DIR}/bext_output")

  # See if we have plief available for rpath manipulation.  If it is
  # available, we will be using it to manage the RPATH settings for
  # third party exe/lib files.  If not, see if patchelf is available
  # instead.
  find_program(P_RPATH_EXECUTABLE NAMES plief HINTS ${BRLCAD_EXT_NOINSTALL_DIR}/${BIN_DIR})
  if(NOT P_RPATH_EXECUTABLE)
    find_program(P_RPATH_EXECUTABLE NAMES patchelf HINTS ${BRLCAD_EXT_NOINSTALL_DIR}/${BIN_DIR})
  endif(NOT P_RPATH_EXECUTABLE)
  set(P_RPATH_SUPPORTS_FILE_LIST FALSE)
  set(P_RPATH_SUPPORTS_CLASSIFY FALSE)
  set(P_RPATH_SUPPORTS_CHANGE_REPORT FALSE)
  set(P_RPATH_SUPPORTS_SET_IF_NEEDED FALSE)
  set(P_RPATH_SUPPORTS_SET_IF_NEEDED_PREPEND FALSE)
  if(P_RPATH_EXECUTABLE)
    execute_process(
      COMMAND ${P_RPATH_EXECUTABLE} --help
      RESULT_VARIABLE P_RPATH_HELP_RESULT
      OUTPUT_VARIABLE P_RPATH_HELP_OUTPUT
      ERROR_QUIET
    )
    if(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--files")
      set(P_RPATH_SUPPORTS_FILE_LIST TRUE)
    endif(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--files")
    if(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--classify")
      set(P_RPATH_SUPPORTS_CLASSIFY TRUE)
    endif(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--classify")
    if(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--report-rpath-changes")
      set(P_RPATH_SUPPORTS_CHANGE_REPORT TRUE)
    endif(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--report-rpath-changes")
    if(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--set-rpath-if-needed")
      set(P_RPATH_SUPPORTS_SET_IF_NEEDED TRUE)
    endif(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--set-rpath-if-needed")
    if(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--set-rpath-if-needed-prepend")
      set(P_RPATH_SUPPORTS_SET_IF_NEEDED_PREPEND TRUE)
    endif(P_RPATH_HELP_RESULT EQUAL 0 AND "${P_RPATH_HELP_OUTPUT}" MATCHES "--set-rpath-if-needed-prepend")
  endif(P_RPATH_EXECUTABLE)

  # Find the tool we use to scrub EXT paths from files
  find_program(STRCLEAR_EXECUTABLE strclear HINTS ${BRLCAD_EXT_NOINSTALL_DIR}/${BIN_DIR} REQUIRED)
  execute_process(
    COMMAND ${STRCLEAR_EXECUTABLE} --help
    RESULT_VARIABLE STRCLEAR_HELP_RESULT
    OUTPUT_VARIABLE STRCLEAR_HELP_OUTPUT
    ERROR_QUIET
  )
  set(STRCLEAR_SUPPORTS_FILE_LIST FALSE)
  set(STRCLEAR_SUPPORTS_CLASSIFY FALSE)
  if(STRCLEAR_HELP_RESULT EQUAL 0 AND "${STRCLEAR_HELP_OUTPUT}" MATCHES "--files")
    set(STRCLEAR_SUPPORTS_FILE_LIST TRUE)
  endif(STRCLEAR_HELP_RESULT EQUAL 0 AND "${STRCLEAR_HELP_OUTPUT}" MATCHES "--files")
  if(STRCLEAR_HELP_RESULT EQUAL 0 AND "${STRCLEAR_HELP_OUTPUT}" MATCHES "--classify")
    set(STRCLEAR_SUPPORTS_CLASSIFY TRUE)
  endif(STRCLEAR_HELP_RESULT EQUAL 0 AND "${STRCLEAR_HELP_OUTPUT}" MATCHES "--classify")
  set(_brlcad_ext_strclear_verbose_arg)
  set(_brlcad_ext_strclear_echo_arg)
  if(BRLCAD_VERBOSE)
    set(_brlcad_ext_strclear_verbose_arg "-v")
    set(_brlcad_ext_strclear_echo_arg ECHO_OUTPUT_VARIABLE)
  endif(BRLCAD_VERBOSE)

  set(BRLCAD_EXT_INSTALL_POSTPROCESS_SCRIPT "${CMAKE_BINARY_DIR}/CMakeFiles/BRLCADInstallPostprocess.cmake")
  set(BRLCAD_EXT_INSTALL_POSTPROCESS_STAMP_DIR "${CMAKE_BINARY_DIR}/CMakeFiles/install-postprocess")
  file(MAKE_DIRECTORY "${BRLCAD_EXT_INSTALL_POSTPROCESS_STAMP_DIR}")
  file(READ "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/BRLCAD_MacOS.cmake" _brlcad_macos_helpers)
  file(WRITE "${BRLCAD_EXT_INSTALL_POSTPROCESS_SCRIPT}" "${_brlcad_macos_helpers}\n")
  file(APPEND "${BRLCAD_EXT_INSTALL_POSTPROCESS_SCRIPT}" [=[
function(_brlcad_postprocess_stamp_path outvar stamp_dir source file signature)
  file(MAKE_DIRECTORY "${stamp_dir}")
  string(SHA256 _brlcad_stamp_key "${source}|${file}|${signature}")
  set(${outvar} "${stamp_dir}/${_brlcad_stamp_key}.sha256" PARENT_SCOPE)
endfunction()

function(_brlcad_postprocess_needed outvar stamp_dir source file signature)
  if(NOT EXISTS "${source}")
    set(${outvar} FALSE PARENT_SCOPE)
    return()
  endif()

  file(SHA256 "${source}" _brlcad_source_hash)
  _brlcad_postprocess_stamp_path(_brlcad_stamp_file "${stamp_dir}" "${source}" "${file}" "${signature}")
  if(EXISTS "${file}" AND EXISTS "${_brlcad_stamp_file}")
    file(SHA256 "${file}" _brlcad_current_hash)
    file(READ "${_brlcad_stamp_file}" _brlcad_stamp_contents)
    string(REGEX MATCH "^([0-9a-fA-F]+)\n([0-9a-fA-F]+)" _brlcad_stamp_match "${_brlcad_stamp_contents}")
    if(_brlcad_stamp_match)
      set(_brlcad_stamped_source_hash "${CMAKE_MATCH_1}")
      set(_brlcad_stamped_clean_hash "${CMAKE_MATCH_2}")
      if("${_brlcad_source_hash}" STREQUAL "${_brlcad_stamped_source_hash}" AND "${_brlcad_current_hash}" STREQUAL "${_brlcad_stamped_clean_hash}")
        set(${outvar} FALSE PARENT_SCOPE)
        return()
      endif()
    endif()
  endif()

  set(${outvar} TRUE PARENT_SCOPE)
endfunction()

function(_brlcad_postprocess_finish stamp_dir source file signature)
  if(NOT EXISTS "${source}" OR NOT EXISTS "${file}")
    return()
  endif()

  file(SHA256 "${source}" _brlcad_source_hash)
  file(SHA256 "${file}" _brlcad_clean_hash)
  _brlcad_postprocess_stamp_path(_brlcad_stamp_file "${stamp_dir}" "${source}" "${file}" "${signature}")
  file(WRITE "${_brlcad_stamp_file}" "${_brlcad_source_hash}\n${_brlcad_clean_hash}\n")
endfunction()

function(_brlcad_install_copy source install_file install_type)
  get_filename_component(_brlcad_dest_dir "${install_file}" DIRECTORY)
  file(INSTALL DESTINATION "${_brlcad_dest_dir}" TYPE ${install_type} FILES "${source}")
endfunction()

function(_brlcad_path_forms outvar)
  set(_brlcad_forms)
  foreach(_brlcad_path ${ARGN})
    if("${_brlcad_path}" STREQUAL "")
      continue()
    endif()
    list(APPEND _brlcad_forms "${_brlcad_path}")
    get_filename_component(_brlcad_abs_path "${_brlcad_path}" ABSOLUTE)
    list(APPEND _brlcad_forms "${_brlcad_abs_path}")
    if(EXISTS "${_brlcad_path}")
      file(REAL_PATH "${_brlcad_path}" _brlcad_real_path)
      list(APPEND _brlcad_forms "${_brlcad_real_path}")
    endif()
  endforeach()
  if(_brlcad_forms)
    list(REMOVE_DUPLICATES _brlcad_forms)
  endif()
  set(${outvar} ${_brlcad_forms} PARENT_SCOPE)
endfunction()

function(brlcad_install_strclear_replace stamp_dir strclear source install_file install_type from_path to_path verbose)
  set(_brlcad_physical_file "$ENV{DESTDIR}${install_file}")
  set(_brlcad_signature "strclear-replace|${strclear}|${install_type}|${from_path}|${to_path}")
  _brlcad_postprocess_needed(_brlcad_needed "${stamp_dir}" "${source}" "${_brlcad_physical_file}" "${_brlcad_signature}")
  if(NOT _brlcad_needed)
    return()
  endif()

  _brlcad_install_copy("${source}" "${install_file}" "${install_type}")
  if(NOT EXISTS "${_brlcad_physical_file}")
    message(FATAL_ERROR "Post-install copy did not create ${_brlcad_physical_file}")
  endif()
  set(_brlcad_strclear_verbose_arg)
  if(verbose)
    set(_brlcad_strclear_verbose_arg "-v")
  endif()
  execute_process(
    COMMAND "${strclear}" ${_brlcad_strclear_verbose_arg} -p -r "${_brlcad_physical_file}" "${from_path}" "${to_path}"
    RESULT_VARIABLE _brlcad_result
  )
  if(_brlcad_result EQUAL 0)
    _brlcad_postprocess_finish("${stamp_dir}" "${source}" "${_brlcad_physical_file}" "${_brlcad_signature}")
  else()
    message(FATAL_ERROR "Post-install path replacement failed for ${_brlcad_physical_file}")
  endif()
endfunction()

function(_brlcad_install_binary_clear strclear file build_lib_path verbose)
  set(_brlcad_strclear_verbose_arg)
  if(verbose)
    set(_brlcad_strclear_verbose_arg "-v")
  endif()
  _brlcad_path_forms(_brlcad_build_lib_paths "${build_lib_path}")
  set(_brlcad_binary_clear_paths ${_brlcad_build_lib_paths})
  foreach(_brlcad_build_lib_path ${_brlcad_build_lib_paths})
    list(APPEND _brlcad_binary_clear_paths "${_brlcad_build_lib_path}/")
  endforeach()
  if(_brlcad_binary_clear_paths)
    list(REMOVE_DUPLICATES _brlcad_binary_clear_paths)
  endif()
  execute_process(
    COMMAND "${strclear}" ${_brlcad_strclear_verbose_arg} -p -b -c "${file}" ${_brlcad_binary_clear_paths}
    RESULT_VARIABLE _brlcad_result
  )
  if(NOT _brlcad_result EQUAL 0)
    message(FATAL_ERROR "Post-install binary path cleanup failed for ${file}")
  endif()
endfunction()

function(brlcad_install_binary_postprocess stamp_dir strclear source install_file install_type mode rpath_tool install_rpath build_lib_path rel_rpath verbose)
  set(_brlcad_physical_file "$ENV{DESTDIR}${install_file}")
  set(_brlcad_signature "binary-postprocess|${install_type}|${mode}|${rpath_tool}|${install_rpath}|${build_lib_path}|${rel_rpath}|${strclear}")
  _brlcad_postprocess_needed(_brlcad_needed "${stamp_dir}" "${source}" "${_brlcad_physical_file}" "${_brlcad_signature}")
  if(NOT _brlcad_needed)
    return()
  endif()

  _brlcad_install_copy("${source}" "${install_file}" "${install_type}")
  if(NOT EXISTS "${_brlcad_physical_file}")
    message(FATAL_ERROR "Post-install copy did not create ${_brlcad_physical_file}")
  endif()
  set(_brlcad_result 0)
  set(_brlcad_rpath_output)
  set(_brlcad_rpath_error)
  if("${mode}" STREQUAL "RPATH_TOOL")
    # Clear the old build path before writing the new RPATH: an install
    # prefix may itself be below the build library directory.
    _brlcad_install_binary_clear("${strclear}" "${_brlcad_physical_file}" "${build_lib_path}" "${verbose}")
    # Install the exact project-defined search order.  A selective update can
    # leave an existing relative-only RPATH without the canonical install path.
    execute_process(
      COMMAND "${rpath_tool}" --set-rpath "${install_rpath}" "${_brlcad_physical_file}"
      RESULT_VARIABLE _brlcad_result
      OUTPUT_VARIABLE _brlcad_rpath_output
      ERROR_VARIABLE _brlcad_rpath_error
    )
  elseif("${mode}" STREQUAL "APPLE")
    brlcad_macho_update_rpath(
      "${_brlcad_physical_file}" "${build_lib_path}" "${rel_rpath}" _brlcad_macho_runtime
    )
  endif()

  if(NOT _brlcad_result EQUAL 0)
    message(
      FATAL_ERROR
        "Post-install RPATH update failed for ${_brlcad_physical_file}\n"
        "stdout: ${_brlcad_rpath_output}\n"
        "stderr: ${_brlcad_rpath_error}"
    )
  endif()

  if(NOT "${mode}" STREQUAL "RPATH_TOOL")
    _brlcad_install_binary_clear("${strclear}" "${_brlcad_physical_file}" "${build_lib_path}" "${verbose}")
  endif()

  if("${mode}" STREQUAL "APPLE" AND _brlcad_macho_runtime)
    execute_process(
      COMMAND codesign --force -s - "${_brlcad_physical_file}"
      RESULT_VARIABLE _brlcad_result
    )
    if(NOT _brlcad_result EQUAL 0)
      message(WARNING "Post-install codesign failed for ${_brlcad_physical_file}")
      return()
    endif()
  endif()

  _brlcad_postprocess_finish("${stamp_dir}" "${source}" "${_brlcad_physical_file}" "${_brlcad_signature}")
endfunction()
]=])

  # If we got to ${BRLCAD_EXT_DIR}/install through a symlink, we need to
  # expand it so we can spot the path that would have been used in
  # ${BRLCAD_EXT_DIR}/install files
  # TODO - once we can require CMake 3.21 minimum, add EXPAND_TILDE to
  # the arguments list
  file(REAL_PATH "${BRLCAD_EXT_INSTALL_DIR}" BRLCAD_EXT_DIR_REAL)
  set(_brlcad_ext_install_scrub_path "${BRLCAD_EXT_INSTALL_DIR}")
  if(DEFINED BRLCAD_EXT_DIR AND EXISTS "${BRLCAD_EXT_DIR}/install")
    set(_brlcad_ext_install_scrub_path "${BRLCAD_EXT_DIR}/install")
  endif(DEFINED BRLCAD_EXT_DIR AND EXISTS "${BRLCAD_EXT_DIR}/install")
  brlcad_ext_path_forms(_brlcad_ext_install_path_forms "${_brlcad_ext_install_scrub_path}" "${BRLCAD_EXT_INSTALL_DIR}" "${BRLCAD_EXT_DIR_REAL}" ${BEXT_MANIFEST_INSTALL_PREFIXES})
  brlcad_ext_path_clear_targets(_brlcad_ext_install_clear_targets ${_brlcad_ext_install_path_forms})
  brlcad_ext_path_clear_targets(
    _brlcad_ext_binary_clear_targets
    "${_brlcad_ext_install_scrub_path}/${LIB_DIR}"
    "${BRLCAD_EXT_INSTALL_DIR}/${LIB_DIR}"
    "${BRLCAD_EXT_DIR_REAL}/${LIB_DIR}"
    "${_brlcad_ext_install_scrub_path}/${BIN_DIR}"
    "${BRLCAD_EXT_INSTALL_DIR}/${BIN_DIR}"
    "${BRLCAD_EXT_DIR_REAL}/${BIN_DIR}"
    "${_brlcad_ext_install_scrub_path}/${INCLUDE_DIR}"
    "${BRLCAD_EXT_INSTALL_DIR}/${INCLUDE_DIR}"
    "${BRLCAD_EXT_DIR_REAL}/${INCLUDE_DIR}"
    "${_brlcad_ext_install_scrub_path}"
    "${BRLCAD_EXT_INSTALL_DIR}"
    "${BRLCAD_EXT_DIR_REAL}"
    ${_brlcad_ext_install_path_forms}
  )

  # Timestamps alone cannot detect changes to the relocation code, tools,
  # or producer path spellings.  Restage existing copies when those inputs
  # change, including builds staged before this signature was introduced.
  file(SHA256 "${CMAKE_CURRENT_FUNCTION_LIST_FILE}" _brlcad_ext_script_hash)
  file(SHA256 "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/BRLCAD_MacOS.cmake" _brlcad_ext_macos_hash)
  file(SHA256 "${STRCLEAR_EXECUTABLE}" _brlcad_ext_strclear_hash)
  set(_brlcad_ext_rpath_hash "")
  if(P_RPATH_EXECUTABLE)
    file(SHA256 "${P_RPATH_EXECUTABLE}" _brlcad_ext_rpath_hash)
  endif()
  string(SHA256 TP_PROCESSING_SIGNATURE
    "${_brlcad_ext_script_hash}|${_brlcad_ext_macos_hash}|${_brlcad_ext_strclear_hash}|${_brlcad_ext_rpath_hash}|${_brlcad_ext_install_path_forms}|${CMAKE_BINARY_DIR}")
  set(TP_PREVIOUS_SIGNATURE "")
  if(EXISTS "${TP_PROCESSING_STAMP}")
    file(STRINGS "${TP_PROCESSING_STAMP}" TP_PREVIOUS_SIGNATURE)
  endif()

  # These patterns are used to identify sets of files where we are
  # assuming we don't need to do post-processing to correct file paths
  # from the external install.
  set(NOPROCESS_PATTERNS ".*/encodings/.*" ".*/include/.*" ".*/man/.*" ".*/msgs/.*")

  # These patterns are to be excluded from ${BRLCAD_EXT_DIR}/install
  # bundling - i.e., even if present in the specified
  # ${BRLCAD_EXT_DIR}/install directory, BRL-CAD will not incorporate
  # them.  Generally speaking this is used to avoid files needed for
  # external building but counterproductive in the BRL-CAD install.
  set(
    EXCLUDED_PATTERNS
    ${LIB_DIR}/itcl[^/]*/itclConfig[.]sh$
    ${LIB_DIR}/tclConfig.sh
    ${LIB_DIR}/tdbc1.1.5/tdbcConfig.sh
    ${LIB_DIR}/tkConfig.sh
    )


  # Ascertain the current state of ${BRLCAD_EXT_DIR}/install
  file(GLOB_RECURSE TP_FILES LIST_DIRECTORIES false RELATIVE "${BRLCAD_EXT_INSTALL_DIR}" "${BRLCAD_EXT_INSTALL_DIR}/*")
  # Filter out the files removed via STRIP_EXCLUDED
  foreach(ep ${EXCLUDED_PATTERNS})
    list(FILTER TP_FILES EXCLUDE REGEX ${ep})
  endforeach(ep ${EXCLUDED_PATTERNS})

  # For the very first pass we bulk copy the contents of the
  # BRLCAD_EXT_INSTALL_DIR tree into our own directory.  For some of the
  # external dependencies (like Tcl) library elements must be in sane relative
  # locations to binaries being executed, and leaving them in
  # BRLCAD_EXT_INSTALL_DIR won't work.  On Windows, the dlls for all the
  # dependencies will need to be located correctly relative to the bin build
  # directory.
  set(TP_INIT)
  if(NOT EXISTS "${TP_INVENTORY}")

    initialize_tp_files()

    # Special variable for when we need to know about first time
    # initialization
    set(TP_INIT "${TP_FILES}")

    # With a clean copy, there aren't any previous files to check
    set(TP_PREVIOUS)

  else(NOT EXISTS "${TP_INVENTORY}")

    # If we are repeating a configure process, we need to see what (if
    # anything) has changed.  Read in the previous list.
    file(READ "${TP_INVENTORY}" TP_P)
    string(REPLACE "\n" ";" TP_PREVIOUS "${TP_P}")

  endif(NOT EXISTS "${TP_INVENTORY}")

  # Make sure both lists are sorted
  list(SORT TP_FILES)
  list(SORT TP_PREVIOUS)

  # See what the delta looks like between the previous
  # ${BRLCAD_EXT_DIR}/install state (if any) and the current
  message("Comparing previous and current states...")
  tp_compare_state(TP_FILES TP_PREVIOUS)
  message("Comparing previous and current states... done.")

  if(NOT "${TP_PROCESSING_SIGNATURE}" STREQUAL "${TP_PREVIOUS_SIGNATURE}")
    set(_brlcad_reprocess_files ${TP_FILES})
    if(TP_INIT OR TP_NEW)
      list(REMOVE_ITEM _brlcad_reprocess_files ${TP_INIT} ${TP_NEW})
    endif()
    list(APPEND TP_CHANGED ${_brlcad_reprocess_files})
    list(REMOVE_DUPLICATES TP_CHANGED)
  endif()

  # A failed post-processing pass must be retried even though its staged files
  # are now newer than their bext originals.  Retain the pending set until all
  # path and RPATH processing has completed successfully.
  if(EXISTS "${TP_PENDING}")
    file(READ "${TP_PENDING}" TP_RETRY_CONTENTS)
    string(REPLACE "\n" ";" TP_RETRY "${TP_RETRY_CONTENTS}")
    list(FILTER TP_RETRY EXCLUDE REGEX "^$")
    foreach(tf ${TP_RETRY})
      if(tf IN_LIST TP_FILES AND NOT tf IN_LIST TP_NEW)
        list(APPEND TP_CHANGED "${tf}")
      endif()
    endforeach()
    list(REMOVE_DUPLICATES TP_CHANGED)
  endif()

  # If we do have changes in a repeat configure process, we're going
  # to have to redo the find_package tests.  However, we don't want to
  # repeat them if we don't have to, so key the reset process on what
  # we find.
  set(RESET_TP FALSE CACHE BOOL "resetting flag")

  if(BRLCAD_TP_FULL_RESET)
    if(TP_NEW OR TP_CHANGED OR TP_STALE)
      # If the user has requested it, if anything has changed we do a
      # full flush and re-copy of the ${BRLCAD_EXT_DIR}/install
      # contents.  This is useful if one is changing the
      # ${BRLCAD_EXT_DIR}/install directory to a completely different
      # directory rather than incrementally updating the same
      # directory.  In the former case, timestamps aren't a reliable
      # indicator of what to update in the build tree.
      #
      # The tradeoff is a full re-initialization is usually slower,
      # since it is doing more work.  On platforms where configure is
      # slow, this can be significant.  Hence the user setting to
      # control behavior.

      # Clear old files
      foreach(ef ${TP_PREVIOUS})
        file(REMOVE ${CMAKE_BINARY_DIR}/${ef})
      endforeach(ef ${TP_PREVIOUS})

      # Redo full copy
      initialize_tp_files()

      # Reset all the find_package results
      set(RESET_TP TRUE CACHE BOOL "resetting flag")
    endif(TP_NEW OR TP_CHANGED OR TP_STALE)
  else(BRLCAD_TP_FULL_RESET)
    # Clear copies of anything found to be stale
    if(TP_STALE)
      list(LENGTH TP_STALE _brlcad_ext_stale_count)
      message("Removing stale 3rd party files in build directory...")
      foreach(ef ${TP_STALE})
        file(REMOVE ${CMAKE_BINARY_DIR}/${ef})
      endforeach(ef ${TP_STALE})
      message("Removing stale 3rd party files in build directory... done (${_brlcad_ext_stale_count} files).")
    endif(TP_STALE)

    # Stage new files - we don't have the bulk tar mechanism going
    # after the first configure pass, so we have to do the copies
    # needed explicitly.  TP_COMPARE_STATE shouldn't populate TP_NEW
    # unless we have a previous state to compare to.
    #
    # configure_file follows symlinks rather than copying them, so we
    # can't use that for this application and have to fall back on
    # file(COPY):
    # https://gitlab.kitware.com/cmake/cmake/-/issues/14609
    if(TP_NEW)
      list(LENGTH TP_NEW _brlcad_ext_new_count)
      message("Staging new 3rd party files from ${BRLCAD_EXT_DIR}/install...")
      foreach(ef ${TP_NEW})
        file(REMOVE ${CMAKE_BINARY_DIR}/${ef})
        get_filename_component(EF_DIR ${ef} DIRECTORY)
        get_filename_component(EF_NAME ${ef} NAME)
        file(COPY ${BRLCAD_EXT_INSTALL_DIR}/${ef} DESTINATION ${CMAKE_BINARY_DIR}/${EF_DIR})
      endforeach(ef ${TP_NEW})
      message("Staging new 3rd party files from ${BRLCAD_EXT_DIR}/install... done (${_brlcad_ext_new_count} files).")
    endif(TP_NEW)

    # Stage changed files
    if(TP_CHANGED)
      list(LENGTH TP_CHANGED _brlcad_ext_changed_count)
      message("Staging changed 3rd party files from ${BRLCAD_EXT_DIR}/install...")
      foreach(ef ${TP_CHANGED})
        file(REMOVE ${CMAKE_BINARY_DIR}/${ef})
        get_filename_component(EF_DIR ${ef} DIRECTORY)
        get_filename_component(EF_NAME ${ef} NAME)
        file(COPY ${BRLCAD_EXT_INSTALL_DIR}/${ef} DESTINATION ${CMAKE_BINARY_DIR}/${EF_DIR})
        file(TOUCH_NOCREATE "${CMAKE_BINARY_DIR}/${ef}")
      endforeach(ef ${TP_CHANGED})
      message("Staging changed 3rd party files from ${BRLCAD_EXT_DIR}/install... done (${_brlcad_ext_changed_count} files).")
    endif(TP_CHANGED)

    # If the directory file lists differ, we have to reset find package
    if(TP_NEW OR TP_STALE OR TP_CHANGED)
      set(RESET_TP TRUE CACHE BOOL "resetting flag")
    endif(TP_NEW OR TP_STALE OR TP_CHANGED)
  endif(BRLCAD_TP_FULL_RESET)

  # We'll either have TP_INIT (on the first pass) or (possibly) one or
  # both of the others.  Regardless, the processing from here on out
  # is the same.
  set(TP_PROCESS ${TP_CHANGED} ${TP_NEW} ${TP_INIT})
  list(REMOVE_DUPLICATES TP_PROCESS)
  if(TP_PROCESS)
    string(REPLACE ";" "\n" TP_PENDING_CONTENTS "${TP_PROCESS}")
    file(WRITE "${TP_PENDING}" "${TP_PENDING_CONTENTS}\n")
  endif()

  # We're only going to characterize new files, but even on repeat
  # configures we need to know about ALL binary files, old and new,
  # for defining the install rules.  Read the cached list, if any, and
  # scrub out any entries that are in one of the processing or
  # clean-up lists
  set(BINARY_FILES)
  set(TEXT_FILES)
  set(NOEXEC_FILES)
  if(BEXT_MANIFEST_VALID)
    set(BINARY_FILES ${BEXT_MANIFEST_RPATH_FILES})
    set(NOEXEC_FILES ${BEXT_MANIFEST_BINARY_FILES})
    set(TEXT_FILES ${BEXT_MANIFEST_TEXT_FILES} ${BEXT_MANIFEST_CMAKE_FILES})
    foreach(_brlcad_manifest_stale ${TP_STALE})
      list(REMOVE_ITEM BINARY_FILES ${_brlcad_manifest_stale})
      list(REMOVE_ITEM NOEXEC_FILES ${_brlcad_manifest_stale})
      list(REMOVE_ITEM TEXT_FILES ${_brlcad_manifest_stale})
    endforeach()
  elseif(EXISTS ${TP_INVENTORY_BINARIES})
    file(READ "${TP_INVENTORY_BINARIES}" TP_B)
    string(REPLACE "\n" ";" BINARY_FILES "${TP_B}")
    if(TP_STALE)
      list(REMOVE_ITEM BINARY_FILES ${TP_STALE})
    endif(TP_STALE)
    if(TP_NEW)
      list(REMOVE_ITEM BINARY_FILES ${TP_NEW})
    endif(TP_NEW)
    if(TP_CHANGED)
      list(REMOVE_ITEM BINARY_FILES ${TP_CHANGED})
    endif(TP_CHANGED)
  endif()

  if(NOT BEXT_MANIFEST_VALID AND EXISTS "${TP_INVENTORY_TEXT}")
    file(STRINGS "${TP_INVENTORY_TEXT}" TEXT_FILES)
    if(TP_STALE OR TP_NEW OR TP_CHANGED)
      list(REMOVE_ITEM TEXT_FILES ${TP_STALE} ${TP_NEW} ${TP_CHANGED})
    endif()
  endif()

  # Use various tools to sort out which files are exec/lib files,
  # targeting only the files we've determined need processing (for an
  # initialization this is everything, but for subsequent passes there
  # is likely to be much less work to do.)
  if(BEXT_MANIFEST_VALID)
    set(NBINARY_FILES)
    set(NNOEXEC_FILES)
    set(NTEXT_FILES)
    foreach(lf ${TP_PROCESS})
      if(lf IN_LIST BEXT_MANIFEST_RPATH_FILES)
        list(APPEND NBINARY_FILES "${lf}")
      elseif(lf IN_LIST BEXT_MANIFEST_BINARY_FILES)
        list(APPEND NNOEXEC_FILES "${lf}")
      elseif(lf IN_LIST BEXT_MANIFEST_TEXT_FILES OR lf IN_LIST BEXT_MANIFEST_CMAKE_FILES)
        list(APPEND NTEXT_FILES "${lf}")
      endif()
  endforeach()
  message("Using bext manifest classifications for new or changed bundled third party files")
  else()
    message("Characterizing new or changed bundled third party files...")
    set_property(GLOBAL PROPERTY BRLCAD_EXT_NBINARY_FILES "")
    set_property(GLOBAL PROPERTY BRLCAD_EXT_NTEXT_FILES "")
    set_property(GLOBAL PROPERTY BRLCAD_EXT_NNOEXEC_FILES "")
    set_property(GLOBAL PROPERTY BRLCAD_EXT_NBINARY_COUNT 0)
    set_property(GLOBAL PROPERTY BRLCAD_EXT_NTEXT_COUNT 0)
    set_property(GLOBAL PROPERTY BRLCAD_EXT_NNOEXEC_COUNT 0)
    set_property(GLOBAL PROPERTY BRLCAD_EXT_PROCESSED_FILE_COUNT 0)
    list(LENGTH TP_PROCESS ALL_PCNT)
    # Batch classification only requires strclear's --classify support to split
    # text vs. binary.  The RPATH sub-classification (plief) is optional:
    #
    #   * If an RPATH tool can batch-classify (P_RPATH_SUPPORTS_CLASSIFY), the
    #     binaries are further split inside brlcad_ext_batch_file_type.
    #   * If no RPATH tool exists at all (NOT P_RPATH_EXECUTABLE, the normal
    #     Windows case - PE files have no RPATH), there is nothing to
    #     sub-classify and every binary is a non-exec binary.
    #
    # Only when an RPATH tool is present but cannot batch-classify (e.g. a
    # patchelf without --classify) do we still need the per-file path, so that
    # the tool is invoked per binary to set RPATH correctly.  This lets Windows
    # avoid the per-file execute_process() storm, which is the dominant
    # configure cost, without regressing that edge case.
    if(STRCLEAR_SUPPORTS_CLASSIFY AND NOT APPLE AND (P_RPATH_SUPPORTS_CLASSIFY OR NOT P_RPATH_EXECUTABLE))
      brlcad_ext_batch_file_type(${ALL_PCNT} ${TP_PROCESS})
    else()
      foreach(lf ${TP_PROCESS})
        file_type("${lf}" ${ALL_PCNT})
      endforeach(lf ${TP_PROCESS})
    endif()
    get_property(NBINARY_FILES GLOBAL PROPERTY BRLCAD_EXT_NBINARY_FILES)
    get_property(NTEXT_FILES GLOBAL PROPERTY BRLCAD_EXT_NTEXT_FILES)
    get_property(NNOEXEC_FILES GLOBAL PROPERTY BRLCAD_EXT_NNOEXEC_FILES)
    message("Characterizing new or changed bundled third party files... done.")
  endif()

  # Combine the previous lists and the new determinations.  The inventories
  # are committed only after post-processing succeeds.
  set(ALL_BINARY_FILES ${BINARY_FILES} ${NBINARY_FILES})
  set(ALL_TEXT_FILES ${TEXT_FILES} ${NTEXT_FILES})

  set(_brlcad_ext_strclear_log "${CMAKE_BINARY_DIR}/CMakeFiles/brlcad_ext_strclear_updates.log")
  set(_brlcad_ext_strclear_history_log "${CMAKE_BINARY_DIR}/CMakeFiles/brlcad_ext_strclear_updates_history.log")
  if(NBINARY_FILES OR NNOEXEC_FILES OR NTEXT_FILES)
    string(TIMESTAMP _brlcad_ext_strclear_log_time "%Y-%m-%d %H:%M:%S %z")
    file(WRITE "${_brlcad_ext_strclear_log}" "BRL-CAD bundled third party path update log for latest configure pass\n")
    file(APPEND "${_brlcad_ext_strclear_log}" "Timestamp: ${_brlcad_ext_strclear_log_time}\n")
    file(APPEND "${_brlcad_ext_strclear_log}" "Build directory: ${CMAKE_BINARY_DIR}\n")
    file(APPEND "${_brlcad_ext_strclear_log}" "External install directory: ${BRLCAD_EXT_DIR_REAL}\n")

    file(APPEND "${_brlcad_ext_strclear_history_log}" "\n########################################################################\n")
    file(APPEND "${_brlcad_ext_strclear_history_log}" "BRL-CAD bundled third party path update log entry\n")
    file(APPEND "${_brlcad_ext_strclear_history_log}" "Timestamp: ${_brlcad_ext_strclear_log_time}\n")
    file(APPEND "${_brlcad_ext_strclear_history_log}" "Build directory: ${CMAKE_BINARY_DIR}\n")
    file(APPEND "${_brlcad_ext_strclear_history_log}" "External install directory: ${BRLCAD_EXT_DIR_REAL}\n")
  endif(NBINARY_FILES OR NNOEXEC_FILES OR NTEXT_FILES)

  if(NBINARY_FILES)
    set(_brlcad_ext_plief_updated 0)
    set(_brlcad_ext_binary_updated 0)
    list(LENGTH NBINARY_FILES _brlcad_ext_binary_processed)
    message("Setting rpath on new 3rd party lib and exe files...")

    # The external install tree may contain shared libraries and executables
    # without an owner-write bit (Tcl is one example).  The RPATH and string
    # cleanup tools rewrite files in place, so make each staged copy writable
    # before either processing path sees it.  In particular, the SONAME pass
    # below runs later during configure and is too late to protect this pass.
    foreach(lf ${NBINARY_FILES})
      file(
        CHMOD "${CMAKE_BINARY_DIR}/${lf}"
        PERMISSIONS
          OWNER_READ OWNER_WRITE OWNER_EXECUTE
          GROUP_READ GROUP_EXECUTE
          WORLD_READ WORLD_EXECUTE
      )
    endforeach(lf ${NBINARY_FILES})

    if(P_RPATH_SUPPORTS_FILE_LIST AND STRCLEAR_SUPPORTS_FILE_LIST AND NOT APPLE)
      set(_brlcad_ext_binary_files)
      foreach(lf ${NBINARY_FILES})
        set(_brlcad_ext_binary_file "${CMAKE_BINARY_DIR}/${lf}")
        list(APPEND _brlcad_ext_binary_files "${_brlcad_ext_binary_file}")
      endforeach(lf ${NBINARY_FILES})
      if(_brlcad_ext_binary_files)
        set(_brlcad_ext_binary_list "${CMAKE_BINARY_DIR}/CMakeFiles/brlcad_ext_binary_postprocess.txt")
        brlcad_ext_write_file_list("${_brlcad_ext_binary_list}" ${_brlcad_ext_binary_files})
        brlcad_ext_append_file_list_log("${_brlcad_ext_strclear_log}" "RPATH tool input files" ${_brlcad_ext_binary_files})
        brlcad_ext_append_file_list_log("${_brlcad_ext_strclear_history_log}" "RPATH tool input files" ${_brlcad_ext_binary_files})
        if(P_RPATH_SUPPORTS_CHANGE_REPORT)
          set(_brlcad_ext_rpath_set_if_needed_args)
          if(P_RPATH_SUPPORTS_SET_IF_NEEDED AND P_RPATH_SUPPORTS_SET_IF_NEEDED_PREPEND)
            set(_brlcad_ext_rpath_set_if_needed_args --set-rpath-if-needed --set-rpath-if-needed-prepend)
            foreach(_brlcad_ext_install_prefix IN LISTS _brlcad_ext_install_path_forms)
              list(APPEND _brlcad_ext_rpath_set_if_needed_args --stale-rpath-prefix "${_brlcad_ext_install_prefix}")
            endforeach()
          endif(P_RPATH_SUPPORTS_SET_IF_NEEDED AND P_RPATH_SUPPORTS_SET_IF_NEEDED_PREPEND)
          execute_process(
            COMMAND ${P_RPATH_EXECUTABLE} --set-rpath "${CMAKE_BINARY_DIR}/${LIB_DIR}" ${_brlcad_ext_rpath_set_if_needed_args} --report-rpath-changes --files "${_brlcad_ext_binary_list}"
            RESULT_VARIABLE _brlcad_ext_set_rpath_result
            OUTPUT_VARIABLE _brlcad_ext_plief_report
            ERROR_VARIABLE _brlcad_ext_set_rpath_error
          )
          if(_brlcad_ext_set_rpath_result EQUAL 0)
            brlcad_ext_append_plief_report_log(
              _brlcad_ext_plief_updated
              "${_brlcad_ext_strclear_log}"
              "RPATH changes made by plief"
              "${_brlcad_ext_plief_report}"
            )
            brlcad_ext_append_plief_report_log(
              _brlcad_ext_plief_updated
              "${_brlcad_ext_strclear_history_log}"
              "RPATH changes made by plief"
              "${_brlcad_ext_plief_report}"
            )
          else(_brlcad_ext_set_rpath_result EQUAL 0)
            message(FATAL_ERROR "Batch RPATH update failed: ${_brlcad_ext_set_rpath_error}")
          endif(_brlcad_ext_set_rpath_result EQUAL 0)
        else(P_RPATH_SUPPORTS_CHANGE_REPORT)
          string(SHA256 _brlcad_ext_rpath_log_key "${CMAKE_BINARY_DIR}|${_brlcad_ext_strclear_log_time}|${_brlcad_ext_binary_list}")
          set(_brlcad_ext_rpath_before_prefix "PLIEF_BEFORE_${_brlcad_ext_rpath_log_key}")
          set(_brlcad_ext_rpath_after_prefix "PLIEF_AFTER_${_brlcad_ext_rpath_log_key}")
          execute_process(
            COMMAND ${P_RPATH_EXECUTABLE} --print-rpath --files "${_brlcad_ext_binary_list}"
            RESULT_VARIABLE _brlcad_ext_rpath_before_result
            OUTPUT_VARIABLE _brlcad_ext_rpath_before_output
            ERROR_VARIABLE _brlcad_ext_rpath_before_error
          )
          if(_brlcad_ext_rpath_before_result EQUAL 0)
            brlcad_ext_rpath_output_to_properties("${_brlcad_ext_rpath_before_prefix}" "${_brlcad_ext_rpath_before_output}")
          else(_brlcad_ext_rpath_before_result EQUAL 0)
            message(WARNING "Unable to inspect pre-update RPATH values: ${_brlcad_ext_rpath_before_error}")
          endif(_brlcad_ext_rpath_before_result EQUAL 0)

          execute_process(
            COMMAND ${P_RPATH_EXECUTABLE} --set-rpath "${CMAKE_BINARY_DIR}/${LIB_DIR}" --files "${_brlcad_ext_binary_list}"
            RESULT_VARIABLE _brlcad_ext_set_rpath_result
            ERROR_VARIABLE _brlcad_ext_set_rpath_error
          )
          if(NOT _brlcad_ext_set_rpath_result EQUAL 0)
            message(WARNING "Batch RPATH update failed: ${_brlcad_ext_set_rpath_error}")
          endif(NOT _brlcad_ext_set_rpath_result EQUAL 0)
          execute_process(
            COMMAND ${P_RPATH_EXECUTABLE} --print-rpath --files "${_brlcad_ext_binary_list}"
            RESULT_VARIABLE _brlcad_ext_rpath_after_result
            OUTPUT_VARIABLE _brlcad_ext_rpath_after_output
            ERROR_VARIABLE _brlcad_ext_rpath_after_error
          )
          if(_brlcad_ext_rpath_after_result EQUAL 0)
            brlcad_ext_rpath_output_to_properties("${_brlcad_ext_rpath_after_prefix}" "${_brlcad_ext_rpath_after_output}")
            if(_brlcad_ext_rpath_before_result EQUAL 0)
              brlcad_ext_log_plief_rpath_changes(
                _brlcad_ext_plief_updated
                "${_brlcad_ext_strclear_log}"
                "RPATH changes made by plief"
                "${_brlcad_ext_rpath_before_prefix}"
                "${_brlcad_ext_rpath_after_prefix}"
                ${_brlcad_ext_binary_files}
              )
              brlcad_ext_log_plief_rpath_changes(
                _brlcad_ext_plief_updated
                "${_brlcad_ext_strclear_history_log}"
                "RPATH changes made by plief"
                "${_brlcad_ext_rpath_before_prefix}"
                "${_brlcad_ext_rpath_after_prefix}"
                ${_brlcad_ext_binary_files}
              )
            endif(_brlcad_ext_rpath_before_result EQUAL 0)
          else(_brlcad_ext_rpath_after_result EQUAL 0)
            message(WARNING "Unable to inspect post-update RPATH values: ${_brlcad_ext_rpath_after_error}")
          endif(_brlcad_ext_rpath_after_result EQUAL 0)
        endif(P_RPATH_SUPPORTS_CHANGE_REPORT)
        message("Clearing residual stale path strings from 3rd party binaries with strclear...")
        execute_process(
          COMMAND
            ${STRCLEAR_EXECUTABLE} -v -p -b --files "${_brlcad_ext_binary_list}" ${_brlcad_ext_binary_clear_targets}
          OUTPUT_VARIABLE _brlcad_ext_binary_strclear_output
          ECHO_OUTPUT_VARIABLE
        )
        brlcad_ext_count_strclear_updates(_brlcad_ext_binary_count "${_brlcad_ext_binary_strclear_output}")
        math(EXPR _brlcad_ext_binary_updated "${_brlcad_ext_binary_updated} + ${_brlcad_ext_binary_count}")
        brlcad_ext_append_strclear_log("${_brlcad_ext_strclear_log}" "Residual stale path cleanup by strclear for shared objects and executables" "${_brlcad_ext_binary_strclear_output}")
        brlcad_ext_append_strclear_log("${_brlcad_ext_strclear_history_log}" "Residual stale path cleanup by strclear for shared objects and executables" "${_brlcad_ext_binary_strclear_output}")
      endif(_brlcad_ext_binary_files)
      list(LENGTH _brlcad_ext_binary_files _brlcad_ext_binary_processed)
    else(P_RPATH_SUPPORTS_FILE_LIST AND STRCLEAR_SUPPORTS_FILE_LIST AND NOT APPLE)
      # Set local RPATH so the files will work during build
      message("Clearing residual stale path strings from 3rd party binaries with strclear...")
      foreach(lf ${NBINARY_FILES})
        brlcad_ext_append_file_list_log("${_brlcad_ext_strclear_log}" "RPATH tool input files" "${CMAKE_BINARY_DIR}/${lf}")
        brlcad_ext_append_file_list_log("${_brlcad_ext_strclear_history_log}" "RPATH tool input files" "${CMAKE_BINARY_DIR}/${lf}")
        rpath_build_dir_process("${CMAKE_BINARY_DIR}" "${lf}" "${_brlcad_ext_strclear_log}" "${_brlcad_ext_strclear_history_log}" _brlcad_ext_binary_count)
        math(EXPR _brlcad_ext_binary_updated "${_brlcad_ext_binary_updated} + ${_brlcad_ext_binary_count}")
      endforeach(lf ${NBINARY_FILES})
    endif(P_RPATH_SUPPORTS_FILE_LIST AND STRCLEAR_SUPPORTS_FILE_LIST AND NOT APPLE)
    message("Setting rpath on new 3rd party lib and exe files... done (${_brlcad_ext_binary_processed} files checked, ${_brlcad_ext_plief_updated} files updated by plief, ${_brlcad_ext_binary_updated} files updated by strclear).")
  endif(NBINARY_FILES)

  if(NNOEXEC_FILES)
    set(_brlcad_ext_noexec_updated 0)
    message("Scrubbing paths from new 3rd party data files...")
    if(STRCLEAR_SUPPORTS_FILE_LIST)
      set(_brlcad_ext_noexec_files)
      foreach(tf ${NNOEXEC_FILES})
        skip_processing(${tf} SKIP_FILE)
        if(SKIP_FILE)
          continue()
        endif(SKIP_FILE)
        list(APPEND _brlcad_ext_noexec_files "${CMAKE_BINARY_DIR}/${tf}")
      endforeach(tf ${NNOEXEC_FILES})
      if(_brlcad_ext_noexec_files)
        set(_brlcad_ext_noexec_list "${CMAKE_BINARY_DIR}/CMakeFiles/brlcad_ext_noexec_strclear.txt")
        brlcad_ext_write_file_list("${_brlcad_ext_noexec_list}" ${_brlcad_ext_noexec_files})
        execute_process(
          COMMAND ${STRCLEAR_EXECUTABLE} -v -p --binary-only --files "${_brlcad_ext_noexec_list}" ${_brlcad_ext_install_clear_targets}
          OUTPUT_VARIABLE _brlcad_ext_noexec_strclear_output
          ${_brlcad_ext_strclear_echo_arg}
        )
        brlcad_ext_count_strclear_updates(_brlcad_ext_noexec_count "${_brlcad_ext_noexec_strclear_output}")
        math(EXPR _brlcad_ext_noexec_updated "${_brlcad_ext_noexec_updated} + ${_brlcad_ext_noexec_count}")
        brlcad_ext_append_strclear_log("${_brlcad_ext_strclear_log}" "Data file path scrubbing" "${_brlcad_ext_noexec_strclear_output}")
        brlcad_ext_append_strclear_log("${_brlcad_ext_strclear_history_log}" "Data file path scrubbing" "${_brlcad_ext_noexec_strclear_output}")
      endif(_brlcad_ext_noexec_files)
    else(STRCLEAR_SUPPORTS_FILE_LIST)
      foreach(tf ${NNOEXEC_FILES})
        skip_processing(${tf} SKIP_FILE)
        if(SKIP_FILE)
          continue()
        endif(SKIP_FILE)

        # Replace any stale paths in the files
        #message("${STRCLEAR_EXECUTABLE} -v -b -c ${CMAKE_BINARY_DIR}/${tf} ${BRLCAD_EXT_DIR_REAL}")
        execute_process(
          COMMAND ${STRCLEAR_EXECUTABLE} -v -p -b -c "${CMAKE_BINARY_DIR}/${tf}" ${_brlcad_ext_install_clear_targets}
          OUTPUT_VARIABLE _brlcad_ext_noexec_strclear_output
          ${_brlcad_ext_strclear_echo_arg}
        )
        brlcad_ext_count_strclear_updates(_brlcad_ext_noexec_count "${_brlcad_ext_noexec_strclear_output}")
        math(EXPR _brlcad_ext_noexec_updated "${_brlcad_ext_noexec_updated} + ${_brlcad_ext_noexec_count}")
        brlcad_ext_append_strclear_log("${_brlcad_ext_strclear_log}" "Data file path scrubbing: ${CMAKE_BINARY_DIR}/${tf}" "${_brlcad_ext_noexec_strclear_output}")
        brlcad_ext_append_strclear_log("${_brlcad_ext_strclear_history_log}" "Data file path scrubbing: ${CMAKE_BINARY_DIR}/${tf}" "${_brlcad_ext_noexec_strclear_output}")
      endforeach(tf ${NNOEXEC_FILES})
    endif(STRCLEAR_SUPPORTS_FILE_LIST)
    message("Scrubbing paths from new 3rd party data files... done (${_brlcad_ext_noexec_updated} files updated).")
  endif(NNOEXEC_FILES)

  if(NTEXT_FILES)
    set(_brlcad_ext_text_files)
    foreach(tf IN LISTS NTEXT_FILES)
      skip_processing("${CMAKE_BINARY_DIR}/${tf}" SKIP_FILE)
      if(NOT SKIP_FILE)
        list(APPEND _brlcad_ext_text_files "${CMAKE_BINARY_DIR}/${tf}")
      endif()
    endforeach()
    message("Replacing paths in new 3rd party text files...")
    brlcad_ext_replace_text(_brlcad_ext_text_updated "${_brlcad_ext_text_files}" "${CMAKE_BINARY_DIR}")
    message("Replacing paths in new 3rd party text files... done (${_brlcad_ext_text_updated} file updates).")
  endif()

  if(NBINARY_FILES OR NNOEXEC_FILES OR NTEXT_FILES)
    message("Detailed 3rd party path update log for this configure pass: ${_brlcad_ext_strclear_log}")
    message("Cumulative 3rd party path update history log: ${_brlcad_ext_strclear_history_log}")
  endif(NBINARY_FILES OR NNOEXEC_FILES OR NTEXT_FILES)

  # Record the new state only after every staged file has been processed.  If
  # a fatal tool failure aborts configuration, TP_PENDING makes the next pass
  # restage and retry the complete affected set.
  string(REPLACE ";" "\n" TP_W "${TP_FILES}")
  file(WRITE "${TP_INVENTORY}" "${TP_W}")
  string(REPLACE ";" "\n" TP_B "${ALL_BINARY_FILES}")
  file(WRITE "${TP_INVENTORY_BINARIES}" "${TP_B}")
  string(REPLACE ";" "\n" TP_T "${ALL_TEXT_FILES}")
  file(WRITE "${TP_INVENTORY_TEXT}" "${TP_T}")
  file(WRITE "${TP_PROCESSING_STAMP}" "${TP_PROCESSING_SIGNATURE}\n")
  file(REMOVE "${TP_PENDING}")

  # Tell the build cleanup about all the copied-in files - otherwise
  # it won't the distcheck cleaning logic won't know to scrub them.
  distclean("${TP_FILES}")

  # Everything until now has been setting the stage in the build
  # directory. Now we set up the install rules.  It is for these
  # stages that we need complete knowledge of the third party files,
  # since configure re-defines all of these rules on every pass.
  set(TP_INSTALL_FILES ${TP_FILES})
  list(REMOVE_ITEM TP_INSTALL_FILES ${BEXT_INSTALL_EXCLUDED_FILES})
  if(TP_INSTALL_FILES)
    set_property(GLOBAL PROPERTY BRLCAD_BEXT_SBOM_REQUIRED TRUE)
  endif()
  set(_brlcad_ext_text_install_rules 0)
  foreach(tf ${TP_INSTALL_FILES})
    # Rather than doing the PROGRAMS install for all binary files, we
    # target just those in the bin directory - those are the ones we
    # would expect to want CMake's *_EXECUTE permissions during
    # install.
    get_filename_component(dir "${tf}" DIRECTORY)
    if(NOT dir)
      message("Error - unexpected toplevel ext file: ${tf} ")
      continue()
    endif(NOT dir)

    # If we know it's a binary file, install it through the guarded
    # postprocess helper.  The helper owns the copy step because the
    # postprocessed install result intentionally differs from the raw
    # build-tree source.
    if("${tf}" IN_LIST ALL_BINARY_FILES)
      set(REL_RPATH)
      find_relative_rpath("${tf}" REL_RPATH)
      set(_brlcad_install_postprocess_mode "STRCLEAR_ONLY")
      set(_brlcad_install_postprocess_tool "")
      set(_brlcad_install_postprocess_rpath "")
      if(P_RPATH_EXECUTABLE AND NOT APPLE)
        set(_brlcad_install_postprocess_mode "RPATH_TOOL")
        set(_brlcad_install_postprocess_tool "${P_RPATH_EXECUTABLE}")
        set(_brlcad_install_postprocess_rpath "\${CMAKE_INSTALL_PREFIX}/${LIB_DIR}${REL_RPATH}")
      elseif(APPLE)
        set(_brlcad_install_postprocess_mode "APPLE")
      endif()
      install(
        CODE
          "include(\"${BRLCAD_EXT_INSTALL_POSTPROCESS_SCRIPT}\")\nbrlcad_install_binary_postprocess(\"${BRLCAD_EXT_INSTALL_POSTPROCESS_STAMP_DIR}\" \"${STRCLEAR_EXECUTABLE}\" \"${CMAKE_BINARY_DIR}/${tf}\" \"\${CMAKE_INSTALL_PREFIX}/${tf}\" \"PROGRAM\" \"${_brlcad_install_postprocess_mode}\" \"${_brlcad_install_postprocess_tool}\" \"${_brlcad_install_postprocess_rpath}\" \"${CMAKE_BINARY_DIR}/${LIB_DIR}\" \"${REL_RPATH}\" \"${BRLCAD_VERBOSE}\")"
      )
      continue()
    endif("${tf}" IN_LIST ALL_BINARY_FILES)

    if(tf IN_LIST ALL_TEXT_FILES)
      set(_brlcad_ext_text_install_type "FILE")
      if("${dir}" MATCHES "${BIN_DIR}$")
        set(_brlcad_ext_text_install_type "PROGRAM")
      endif()
      math(EXPR _brlcad_ext_text_install_rules "${_brlcad_ext_text_install_rules} + 1")
      install(CODE
        "include(\"${BRLCAD_EXT_INSTALL_POSTPROCESS_SCRIPT}\")\nbrlcad_install_strclear_replace(\"${BRLCAD_EXT_INSTALL_POSTPROCESS_STAMP_DIR}\" \"${STRCLEAR_EXECUTABLE}\" \"${CMAKE_BINARY_DIR}/${tf}\" \"\${CMAKE_INSTALL_PREFIX}/${tf}\" \"${_brlcad_ext_text_install_type}\" \"${CMAKE_BINARY_DIR}\" \"\${CMAKE_INSTALL_PREFIX}\" \"${BRLCAD_VERBOSE}\")"
      )
    elseif("${dir}" MATCHES "${BIN_DIR}$")
      install(PROGRAMS "${CMAKE_BINARY_DIR}/${tf}" DESTINATION "${dir}")
    else()
      install(FILES "${CMAKE_BINARY_DIR}/${tf}" DESTINATION "${dir}")
    endif()
  endforeach(tf ${TP_INSTALL_FILES})
  if(_brlcad_ext_text_install_rules)
    message("Adding install rules for ${_brlcad_ext_text_install_rules} third party text files.")
  endif()

  # Older bext outputs have no content stamp, so continue watching their
  # individual files.  Newer bext builds update the stamp only when finalized
  # content or the output inventory changes.
  if(NOT EXISTS "${BEXT_CONTENT_STAMP_PATH}")
    foreach(ef ${TP_FILES})
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${BRLCAD_EXT_INSTALL_DIR}/${ef})
    endforeach(ef ${TP_FILES})

    file(
      GLOB_RECURSE TP_NOINST_FILES
      LIST_DIRECTORIES false
      RELATIVE "${BRLCAD_EXT_NOINSTALL_DIR}"
      "${BRLCAD_EXT_NOINSTALL_DIR}/*"
    )
    # For consistency, ignore files that would fall into the
    # STRIP_EXCLUDED set
    foreach(ep ${EXCLUDED_PATTERNS})
      list(FILTER TP_NOINST_FILES EXCLUDE REGEX ${ep})
    endforeach(ep ${EXCLUDED_PATTERNS})
    foreach(ef ${TP_NOINST_FILES})
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${BRLCAD_EXT_NOINSTALL_DIR}/${ef})
    endforeach(ef ${TP_NOINST_FILES})
  endif()

  # Package ROOT hints do not affect pkg-config.  Prefer the staged metadata
  # directories, including custom layouts, while retaining caller search paths.
  set(_brlcad_ext_pkgconfig_dirs)
  foreach(tf IN LISTS ALL_TEXT_FILES)
    if(tf MATCHES "[.]pc$")
      get_filename_component(_brlcad_ext_pkgconfig_dir "${CMAKE_BINARY_DIR}/${tf}" DIRECTORY)
      list(APPEND _brlcad_ext_pkgconfig_dirs "${_brlcad_ext_pkgconfig_dir}")
    endif()
  endforeach()
  if(_brlcad_ext_pkgconfig_dirs)
    cmake_path(CONVERT "$ENV{PKG_CONFIG_PATH}" TO_CMAKE_PATH_LIST _brlcad_ext_pkgconfig_path)
    list(PREPEND _brlcad_ext_pkgconfig_path ${_brlcad_ext_pkgconfig_dirs})
    list(REMOVE_DUPLICATES _brlcad_ext_pkgconfig_path)
    cmake_path(CONVERT "${_brlcad_ext_pkgconfig_path}" TO_NATIVE_PATH_LIST _brlcad_ext_pkgconfig_native)
    set(ENV{PKG_CONFIG_PATH} "${_brlcad_ext_pkgconfig_native}")
  endif()

  # We got these from brlcad_ext_setup, but they're now scoped to our
  # function.  Let the parent context know as well.
  set(BRLCAD_EXT_DIR "${BRLCAD_EXT_DIR}" PARENT_SCOPE)
  set(BRLCAD_EXT_INSTALL_DIR "${BRLCAD_EXT_INSTALL_DIR}" PARENT_SCOPE)
  set(BRLCAD_EXT_INVENTORY "${TP_INVENTORY}" PARENT_SCOPE)
  set(BRLCAD_EXT_NOINSTALL_DIR "${BRLCAD_EXT_NOINSTALL_DIR}" PARENT_SCOPE)

endfunction(brlcad_bext_process)

#####################################################################
# We want find_package calls that re-run every time configure is run,
# which means we need to unset cache variables.  Most of the packages
# use the brlcad_find_package wrapper for this, but in a few cases
# it's more complicated.
#####################################################################

# Not all packages will define all of these, but it shouldn't matter -
# an unset of an unused variable shouldn't be harmful
function(find_package_reset pname trigger_var)
  if(NOT "KEEP_CONFIG_DIR" IN_LIST ARGN)
    unset(${pname}_DIR CACHE)
  endif()
  unset(${pname}_CONFIG CACHE)
  unset(${pname}_DEFINITIONS CACHE)
  unset(${pname}_FOUND CACHE)
  unset(${pname}_INCLUDE_DIR CACHE)
  unset(${pname}_INCLUDE_DIRS CACHE)
  unset(${pname}_LIBRARIES CACHE)
  unset(${pname}_LIBRARY CACHE)
  unset(${pname}_LIBRARY_DEBUG CACHE)
  unset(${pname}_LIBRARY_RELEASE CACHE)
  unset(${pname}_VERSION_STRING CACHE)
  unset(${pname}_PREFIX_STR CACHE)

  # Variant- and component-aware find modules may cache results under names
  # such as ZLIB_STATIC_LIBRARY_RELEASE, OpenCV_core_LIBRARY_RELEASE, or
  # OpenVDB_openvdb_INCLUDE_DIR.  Clear those along with the package-wide
  # results so a removed bundled component cannot survive a switch to system
  # dependencies.
  get_cmake_property(_find_package_cache_vars CACHE_VARIABLES)
  foreach(_find_package_cache_var IN LISTS _find_package_cache_vars)
    if(_find_package_cache_var MATCHES
       "^${pname}_.+_(INCLUDE_DIR|INCLUDE_DIRS|LIBRARY|LIBRARIES|LIBRARY_DEBUG|LIBRARY_RELEASE)$")
      unset(${_find_package_cache_var} CACHE)
    endif()
  endforeach()
endfunction(find_package_reset pname trigger_var)

# Match the system probe in bext's OpenVDB wrapper.
function(find_package_openvdb)
  find_package_reset(OpenVDB RESET_TP KEEP_CONFIG_DIR)
  if(NOT DEFINED OpenVDB_ROOT AND NOT DEFINED ENV{OpenVDB_ROOT}
      AND NOT DEFINED OPENVDB_ROOT AND NOT DEFINED ENV{OPENVDB_ROOT})
    set(OpenVDB_ROOT "${CMAKE_BINARY_DIR}")
  endif()
  set(CMAKE_FIND_PACKAGE_PREFER_CONFIG ON)
  find_package(OpenVDB REQUIRED)

  # A system TBB may be outside PATH even when bundled OpenVDB links to it.
  # Both build tools and installed applications need its runtime DLLs.
  if(COMMAND brlcad_stage_runtime_libraries AND TARGET TBB::tbb)
    get_tgt_locs(TBB::tbb _tbb_runtime_libraries)
    list(FILTER _tbb_runtime_libraries INCLUDE REGEX "\\.[dD][lL][lL]$")
    brlcad_stage_runtime_libraries(${_tbb_runtime_libraries})
    if(_tbb_runtime_libraries)
      # Recognize package-specific notice locations in the selected SDK.
      # A generic prefix LICENSE may belong to a different package.
      get_target_property(_tbb_include_dirs TBB::tbb INTERFACE_INCLUDE_DIRECTORIES)
      set(_tbb_prefixes)
      set(_tbb_notice_dirs)
      set(_tbb_bext_notice_dirs)
      foreach(_tbb_include_dir IN LISTS _tbb_include_dirs)
        get_filename_component(_tbb_prefix "${_tbb_include_dir}" DIRECTORY)
        list(APPEND _tbb_prefixes "${_tbb_prefix}")
        list(APPEND _tbb_notice_dirs "${_tbb_prefix}/share/doc/tbb/licensing"
          "${_tbb_prefix}/share/doc/tbb" "${_tbb_prefix}/share/doc/TBB" "${_tbb_prefix}/share/tbb")
        list(APPEND _tbb_bext_notice_dirs "${_tbb_prefix}/share/doc/legal/other")
      endforeach()
      find_file(_tbb_runtime_license
        NAMES license.txt LICENSE.txt LICENSE copyright PATHS ${_tbb_notice_dirs}
        NO_DEFAULT_PATH NO_CACHE)
      if(NOT _tbb_runtime_license)
        find_file(_tbb_runtime_license NAMES oneTBB.txt PATHS ${_tbb_bext_notice_dirs}
          NO_DEFAULT_PATH NO_CACHE)
      endif()
      set(_tbb_notices_match FALSE)
      if(_tbb_runtime_license)
        set(_tbb_notices_match TRUE)
        string(TOLOWER "${_tbb_runtime_license}" _tbb_license_lower)
        foreach(_tbb_runtime IN LISTS _tbb_runtime_libraries)
          set(_tbb_runtime_matches FALSE)
          string(TOLOWER "${_tbb_runtime}" _tbb_runtime_lower)
          foreach(_tbb_prefix IN LISTS _tbb_prefixes)
            string(TOLOWER "${_tbb_prefix}" _tbb_prefix_lower)
            cmake_path(IS_PREFIX _tbb_prefix_lower "${_tbb_runtime_lower}" NORMALIZE _tbb_dll_in_sdk)
            cmake_path(IS_PREFIX _tbb_prefix_lower "${_tbb_license_lower}" NORMALIZE _tbb_notice_in_sdk)
            if(_tbb_dll_in_sdk AND _tbb_notice_in_sdk)
              set(_tbb_runtime_matches TRUE)
            endif()
          endforeach()
          if(NOT _tbb_runtime_matches)
            set(_tbb_notices_match FALSE)
          endif()
        endforeach()
      endif()
      if(_tbb_notices_match)
        install(IMPORTED_RUNTIME_ARTIFACTS TBB::tbb RUNTIME DESTINATION "${BIN_DIR}")
        set(_tbb_runtime_notices "${_tbb_runtime_license}")
        get_filename_component(_tbb_license_dir "${_tbb_runtime_license}" DIRECTORY)
        if(EXISTS "${_tbb_license_dir}/third-party-programs.txt")
          list(APPEND _tbb_runtime_notices "${_tbb_license_dir}/third-party-programs.txt")
        endif()
        install(FILES ${_tbb_runtime_notices} DESTINATION "${DOC_DIR}/legal/other/TBB")
      endif()
    endif()
  endif()
endfunction()

# OpenGL can get complicated.  Define a macro to centralize the "right" way to
# hunt for this.
#
# Will set an OPENGL_TARGETS variable, which is what should be used linking
# OpenGL in target_link_libraries lines.
function(find_package_opengl)
  cmake_parse_arguments(O "REQUIRED" "" "" ${ARGN})

  # Initialize to empty
  set(OPENGL_TARGETS "" PARENT_SCOPE)

  # Xmin's GLX implementation and Xlib facade share private Display state.
  # Using a host libGL here may configure successfully but is ABI-invalid.
  if(BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
    if(TARGET Xmin::GL)
      set(OPENGL_TARGETS Xmin::GL PARENT_SCOPE)
      brlcad_deferred_define("BRLCAD_OPENGL 1")
      brlcad_deferred_define("HAVE_GL_GL_H 1")
      brlcad_deferred_define("HAVE_GL_GLEXT_H 1")
      brlcad_deferred_define("HAVE_GL_GLX_H 1")
    elseif(O_REQUIRED)
      message(FATAL_ERROR "OpenGL requires an Xmin SDK built with XMIN_BUILD_CLIENT_GL=ON")
    endif()
    return()
  endif()

  # If we're X11, we don't want the OSX framework
  set(_TMP_FIND_FRAMEWORK ${CMAKE_FIND_FRAMEWORK})

  # Core component is always required
  set(OPENGL_COMPONENTS OpenGL)

  set(USING_X11 ${BRLCAD_ENABLE_X11})

  if(USING_X11)
    # If we're trying X11 on Mac, it currently (07/2026) doesn't work reliably
    # - most Xquartz packages aren't built for M chips and will now crash at
    # runtime due to Rosetta being removed from OSX.  Rather than set us up
    # for crashing, don't try the X11+OpenGL detection there.
    if (APPLE)
      return()
    endif()

    # Append GLX for X11 environments
    list(APPEND OPENGL_COMPONENTS GLX)

    # Windows might need some help.
    if(WIN32)
      # MSYS2/Cygwin X11 paths if building in those environments
      list(APPEND CMAKE_PREFIX_PATH "/usr/X11R6" "/usr/include/X11")
    endif()
  endif()

  # OpenGL find_package execution
  if(O_REQUIRED)
    find_package(OpenGL REQUIRED COMPONENTS ${OPENGL_COMPONENTS})
  else()
    find_package(OpenGL COMPONENTS ${OPENGL_COMPONENTS})
  endif()

  # find_package done - restoring framework setting
  set(CMAKE_FIND_FRAMEWORK ${_TMP_FIND_FRAMEWORK})

  # Use the portable legacy-GL abstraction target when it exists.  Our
  # FindOpenGL.cmake maps this to either libGL directly or the GLVND
  # OpenGL+GLX pair, which is what the desktop OpenGL code wants.
  set(OPENGL_TARGETS)
  if(TARGET OpenGL::GL)
    list(APPEND OPENGL_TARGETS OpenGL::GL)
  elseif(TARGET OpenGL::OpenGL)
    list(APPEND OPENGL_TARGETS OpenGL::OpenGL)
  endif()
  if(USING_X11 AND TARGET OpenGL::GLX AND NOT TARGET OpenGL::GL)
    list(APPEND OPENGL_TARGETS OpenGL::GLX)
  endif()

  # All done - result to parent scope
  set(OPENGL_TARGETS "${OPENGL_TARGETS}" PARENT_SCOPE)

  if(OPENGL_TARGETS)

    brlcad_deferred_define("BRLCAD_OPENGL 1")

    # Check for headers
    include(CheckIncludeFiles)
    cmake_push_check_state()
    set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} ${C_STANDARD_FLAGS}")
    # OpenGL detection precedes the general header probes.  Resolve the
    # Windows prerequisite before choosing the GL header include order.
    check_include_files(windows.h HAVE_WINDOWS_H)
    if(HAVE_WINDOWS_H)
      check_include_files("windows.h;GL/gl.h" HAVE_GL_GL_H)
    else()
      check_include_files(GL/gl.h HAVE_GL_GL_H)
    endif()
    if (HAVE_GL_GL_H)
      brlcad_deferred_define("HAVE_GL_GL_H 1")
    endif()
    # Apple's OpenGL framework provides OpenGL/gl.h instead of GL/gl.h.
    check_include_files(OpenGL/gl.h HAVE_OPENGL_GL_H)
    if (HAVE_OPENGL_GL_H)
      brlcad_deferred_define("HAVE_OPENGL_GL_H 1")
    endif()
    check_include_files(gl/device.h HAVE_GL_DEVICE_H)
    if (HAVE_GL_DEVICE_H)
      brlcad_deferred_define("HAVE_GL_DEVICE_H 1")
    endif()
    check_include_files(gl/glext.h HAVE_GL_GLEXT_H)
    if (HAVE_GL_GLEXT_H)
      brlcad_deferred_define("HAVE_GL_GLEXT_H 1")
    endif()
    check_include_files(gl/wglext.h HAVE_GL_WGLEXT_H)
    if (HAVE_GL_WGLEXT_H)
      brlcad_deferred_define("HAVE_GL_WGLEXT_H 1")
    endif()
    cmake_pop_check_state()

    if(USING_X11 AND TARGET OpenGL::GLX)
      brlcad_deferred_define("HAVE_GL_GLX_H 1")
    endif()

  endif()

endfunction()

# zlib compression/decompression library
# https://zlib.net
#
# Note - our copy is modified from Vanilla upstream to support
# specifying a custom prefix - until a similar feature is available in
# upstream zlib, we need this to reliably avoid conflicts between
# bundled and system zlib.
macro(find_package_zlib)
  cmake_parse_arguments(F "REQUIRED" "" "" ${ARGN})

  find_package_reset(ZLIB RESET_TP)
  unset(Z_PREFIX CACHE)
  unset(Z_PREFIX_STR CACHE)
  unset(ZLIB_STATUS CACHE)
  set(ZLIB_ROOT "${CMAKE_BINARY_DIR}")
  if(NOT BRLCAD_COMPONENTS OR F_REQUIRED)
    find_package(ZLIB REQUIRED)
  else()
    find_package(ZLIB)
  endif()
  if(ZLIB_FOUND AND ZLIB_LIBRARIES)
    list(GET ZLIB_LIBRARIES 0 ZLIB_FILE)
    is_subpath("${CMAKE_BINARY_DIR}" "${ZLIB_FILE}" ZLIB_LOCAL_TEST)
    if(ZLIB_LOCAL_TEST)
      set(Z_PREFIX_STR "brl_" CACHE STRING "Using local zlib" FORCE)
      set(ZLIB_STATUS "Bundled" CACHE STRING "Zlib bundled status" FORCE)
    else()
      set(ZLIB_STATUS "System" CACHE STRING "Zlib bundled status" FORCE)
    endif(ZLIB_LOCAL_TEST)
  else()
    set(ZLIB_STATUS "NotFound" CACHE STRING "Zlib bundled status" FORCE)
  endif()
endmacro(find_package_zlib)

# Eigen - linear algebra library
macro(find_package_eigen)
  cmake_parse_arguments(F "REQUIRED" "" "" ${ARGN})

  find_package_reset(Eigen3 RESET_TP)
  unset(EIGEN3_STATUS CACHE)
  set(Eigen3_ROOT "${BRLCAD_EXT_NOINSTALL_DIR}")
  if(F_REQUIRED)
    find_package(Eigen3 NO_MODULE REQUIRED)
  else()
    find_package(Eigen3 NO_MODULE)
  endif()
  set(SYS_INCLUDE_PATTERNS ${SYS_INCLUDE_PATTERNS} Eigen)
  list(REMOVE_DUPLICATES SYS_INCLUDE_PATTERNS)
  set(SYS_INCLUDE_PATTERNS ${SYS_INCLUDE_PATTERNS} Eigen CACHE STRING "Bundled system include dirs" FORCE)

  set(_EIGEN3_INCLUDE_DIR "")
  if(TARGET Eigen3::Eigen)
    get_target_property(_EIGEN3_INCLUDE_DIRS Eigen3::Eigen INTERFACE_INCLUDE_DIRECTORIES)
    if(_EIGEN3_INCLUDE_DIRS)
      list(GET _EIGEN3_INCLUDE_DIRS 0 _EIGEN3_INCLUDE_DIR)
    endif()
  endif()
  if(NOT _EIGEN3_INCLUDE_DIR AND EIGEN3_INCLUDE_DIR)
    set(_EIGEN3_INCLUDE_DIR "${EIGEN3_INCLUDE_DIR}")
  endif()
  if(NOT _EIGEN3_INCLUDE_DIR AND EIGEN3_INCLUDE_DIRS)
    list(GET EIGEN3_INCLUDE_DIRS 0 _EIGEN3_INCLUDE_DIR)
  endif()
  if(NOT _EIGEN3_INCLUDE_DIR AND Eigen3_INCLUDE_DIRS)
    list(GET Eigen3_INCLUDE_DIRS 0 _EIGEN3_INCLUDE_DIR)
  endif()

  # Let the cache know for downstream consumers and BRLCAD_Summary.cmake
  set(EIGEN3_INCLUDE_DIR "${_EIGEN3_INCLUDE_DIR}" CACHE PATH "Eigen include directory" FORCE)
  if(NOT Eigen3_FOUND)
    set(EIGEN3_STATUS "NotFound" CACHE STRING "Eigen bundled status" FORCE)
  else()
    is_subpath("${CMAKE_BINARY_DIR}" "${EIGEN3_INCLUDE_DIR}" EIGEN_LOCAL_TEST)
    is_subpath("${BRLCAD_EXT_NOINSTALL_DIR}" "${EIGEN3_INCLUDE_DIR}" EIGEN_EXT_TEST)
    if(EIGEN_LOCAL_TEST OR EIGEN_EXT_TEST)
      set(EIGEN3_STATUS "Bundled" CACHE STRING "Eigen bundled status" FORCE)
    else()
      set(EIGEN3_STATUS "System" CACHE STRING "Eigen bundled status" FORCE)
    endif()
  endif()
endmacro(find_package_eigen)

# GeometricTools - geometry library
macro(find_package_gte)
  cmake_parse_arguments(F "REQUIRED" "" "" ${ARGN})

  find_package_reset(GTE RESET_TP)
  set(GTE_ROOT "${BRLCAD_EXT_NOINSTALL_DIR}")
  if(F_REQUIRED)
    find_package(GTE REQUIRED)
  else()
    find_package(GTE)
  endif()
  set(SYS_INCLUDE_PATTERNS ${SYS_INCLUDE_PATTERNS} GTE)
  list(REMOVE_DUPLICATES SYS_INCLUDE_PATTERNS)
  set(SYS_INCLUDE_PATTERNS ${SYS_INCLUDE_PATTERNS} GTE CACHE STRING "Bundled system include dirs" FORCE)

  # Let the cache know for BRLCAD_Summary.cmake
  set(GTE_INCLUDE_DIR "${GTE_INCLUDE_DIR}" CACHE PATH "GeometricTools include directory" FORCE)
endmacro(find_package_gte)

# SPSR - PoissonRecon surface reconstruction library
macro(find_package_spsr)

  cmake_parse_arguments(F "REQUIRED" "" "" ${ARGN})

  find_package_reset(SPSR RESET_TP)
  set(SPSR_ROOT "${BRLCAD_EXT_NOINSTALL_DIR}")
  if (F_REQUIRED)
    find_package(SPSR REQUIRED)
  else ()
    find_package(SPSR)
  endif ()
  set(SYS_INCLUDE_PATTERNS ${SYS_INCLUDE_PATTERNS} SPSR)
  list(REMOVE_DUPLICATES SYS_INCLUDE_PATTERNS)
  set(SYS_INCLUDE_PATTERNS ${SYS_INCLUDE_PATTERNS} SPSR CACHE STRING "Bundled system include dirs" FORCE)

  # Let the cache know for BRLCAD_Summary.cmake
  set(SPSR_INCLUDE_DIR "${SPSR_INCLUDE_DIR}" CACHE PATH "SPSR include directory" FORCE)

endmacro(find_package_spsr)

# OpenCV - Open Source Computer Vision Library
# http://opencv.org
macro(find_package_opencv)
  cmake_parse_arguments(F "REQUIRED" "" "" ${ARGN})

  find_package_reset(OpenCV RESET_TP)

  # First, see if we have a bundled version
  set(OpenCV_DIR_TMP "${OpenCV_DIR}")
  # TODO: bext manually creates cmake/opencv4 regardless of versison
  # - need to bump the created path to make it clear we're working with 5
  set(OpenCV_DIR "${CMAKE_BINARY_DIR}/${LIB_DIR}/cmake/opencv4")
  set(OpenCV_ROOT ${CMAKE_BINARY_DIR})
  find_package(OpenCV 5 CONFIG COMPONENTS core imgproc imgcodecs highgui geometry)
  unset(OpenCV_ROOT)

  # If no bundled copy, see what the system has
  if(NOT OpenCV_FOUND)
    set(OpenCV_DIR "${OpenCV_DIR_TMP}")
    if(F_REQUIRED)
      find_package(OpenCV 5 REQUIRED COMPONENTS core imgproc imgcodecs highgui geometry)
    else()
      find_package(OpenCV 5 COMPONENTS core imgproc imgcodecs highgui geometry)
    endif()
    if(OpenCV_FOUND)
      set(OPENCV_STATUS "System" CACHE STRING "OpenCV is bundled" FORCE)
    else(OpenCV_FOUND)
      set(OPENCV_STATUS "NotFound" CACHE STRING "OpenCV is bundled" FORCE)
    endif(OpenCV_FOUND)
  else(NOT OpenCV_FOUND)
    set(OPENCV_STATUS "Bundled" CACHE STRING "OpenCV is bundled" FORCE)
  endif(NOT OpenCV_FOUND)
endmacro(find_package_opencv)

# Helper: ensure a shared library has a SONAME embedded.  Without a
# SONAME, CMake passes the full build-tree path to the linker which
# records a relative DT_NEEDED entry; at runtime the dynamic loader
# tries to resolve that relative path from CWD rather than via RUNPATH,
# causing load failures.
#
# Prefer plief (P_RPATH_EXECUTABLE) since it is already used for RPATH
# management and now supports --print-soname / --set-soname.  Fall back
# to patchelf if plief is not available.
function(_brlcad_ensure_soname lib_path)
  if(NOT lib_path OR NOT EXISTS "${lib_path}")
    return()
  endif()
  # We only do this if it's a copy in our build tree
  get_filename_component(_abs_dir "${lib_path}" ABSOLUTE)
  is_subpath("${BRLCAD_BINARY_DIR}" "${_abs_dir}" _is_local)
  if (NOT _is_local)
    return()
  endif()
  # Only shared libraries (.so / .dylib) need a SONAME.
  if(NOT lib_path MATCHES "\\.so(\\.[0-9]+)*$" AND NOT lib_path MATCHES "\\.dylib$")
    return()
  endif()
  # Determine the expected SONAME: just the bare filename.
  get_filename_component(_soname "${lib_path}" NAME)
  # Prefer the already-located P_RPATH_EXECUTABLE (plief); fall back to patchelf.
  set(_soname_tool "${P_RPATH_EXECUTABLE}")
  if(NOT _soname_tool)
    find_program(_soname_tool NAMES patchelf
      HINTS "${BRLCAD_EXT_NOINSTALL_DIR}/${BIN_DIR}" /usr/bin /usr/local/bin)
  endif()
  if(NOT _soname_tool)
    return()
  endif()
  # The path is a build-tree copy, but it may retain a read-only mode from the
  # bext install tree.  SONAME insertion rewrites the ELF file.
  if(UNIX)
    file(CHMOD "${lib_path}"
      PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE
                  GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)
  endif()
  # Read the existing SONAME (empty output = no SONAME).
  execute_process(
    COMMAND "${_soname_tool}" --print-soname "${lib_path}"
    RESULT_VARIABLE _soname_print_result
    OUTPUT_VARIABLE _existing_soname
    ERROR_VARIABLE _soname_print_error
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  if(_soname_print_result)
    string(STRIP "${_soname_print_error}" _soname_print_error)
    message(WARNING "${_soname_tool} --print-soname failed for ${lib_path}: ${_soname_print_error}")
    return()
  endif()
  if(_existing_soname STREQUAL "")
    message(STATUS "Setting SONAME ${_soname} on ${lib_path}")
    # Staged third party libraries may preserve read-only install
    # permissions.  Make the build-tree copy writable before asking
    # LIEF/patchelf to rewrite it.
    file(
      CHMOD "${lib_path}"
      PERMISSIONS
        OWNER_READ OWNER_WRITE OWNER_EXECUTE
        GROUP_READ GROUP_EXECUTE
        WORLD_READ WORLD_EXECUTE
    )
    execute_process(
      COMMAND "${_soname_tool}" --set-soname "${_soname}" "${lib_path}"
      RESULT_VARIABLE _soname_result
      OUTPUT_VARIABLE _soname_output
      ERROR_VARIABLE _soname_error
    )
    if(_soname_result)
      string(STRIP "${_soname_output}" _soname_output)
      string(STRIP "${_soname_error}" _soname_error)
      message(WARNING "${_soname_tool} --set-soname failed for ${lib_path}: ${_soname_error}${_soname_output}")
      return()
    endif()
    execute_process(
      COMMAND "${_soname_tool}" --print-soname "${lib_path}"
      RESULT_VARIABLE _soname_verify_result
      OUTPUT_VARIABLE _updated_soname
      ERROR_VARIABLE _soname_verify_error
      OUTPUT_STRIP_TRAILING_WHITESPACE
    )
    if(_soname_verify_result)
      string(STRIP "${_soname_verify_error}" _soname_verify_error)
      message(WARNING "${_soname_tool} --print-soname verification failed for ${lib_path}: ${_soname_verify_error}")
      return()
    endif()
    if(NOT "${_updated_soname}" STREQUAL "${_soname}")
      message(WARNING "${_soname_tool} did not set SONAME on ${lib_path}: expected \"${_soname}\", got \"${_updated_soname}\"")
    endif()
  endif()
endfunction()

# TCL - scripting language.  For Tcl/Tk builds we want static lib
# building on so we get the stub libraries.
macro(find_package_tcl)
  cmake_parse_arguments(F "REQUIRED" "" "" ${ARGN})

  find_package_reset(TCL RESET_TP)
  find_package_reset(TK RESET_TP)
  if(RESET_TP)
    unset(TCL_INCLUDE_PATH CACHE)
    unset(TCL_STUB_LIBRARY CACHE)
    unset(TCL_TCLSH CACHE)
    unset(TK_INCLUDE_PATH CACHE)
    unset(TK_STUB_LIBRARY CACHE)
    unset(TK_WISH CACHE)
    unset(TK_X11_GRAPHICS CACHE)
    unset(TTK_STUB_LIBRARY CACHE)
  endif(RESET_TP)

  set(TCL_ROOT "${CMAKE_BINARY_DIR}")
  if(F_REQUIRED)
    find_package(TCL ${BRLCAD_TCL_MIN_VERSION} REQUIRED)
  else()
    find_package(TCL ${BRLCAD_TCL_MIN_VERSION})
  endif()

  # Ensure the bundled Tcl/Tk shared libraries have a SONAME.  Without
  # one the linker records a relative DT_NEEDED path, which the dynamic
  # loader cannot resolve at runtime via RUNPATH.
  if(TCL_FOUND AND TCL_LIBRARY)
    _brlcad_ensure_soname("${TCL_LIBRARY}")
  endif()
  if(TK_LIBRARY)
    _brlcad_ensure_soname("${TK_LIBRARY}")
  endif()
endmacro(find_package_tcl)

# Qt - cross-platform user interface/application development toolkit
# https://download.qt.io/archive/qt
macro(find_package_qt)
  cmake_parse_arguments(F "REQUIRED" "" "" ${ARGN})

  find_package_reset(Qt5 RESET_TP)
  find_package_reset(Qt6 RESET_TP)

  set(
    QtComponents
    Core
    Widgets
    Gui
    Svg
    Network
  )
  if(BRLCAD_ENABLE_OPENGL)
    set(QtComponents ${QtComponents} OpenGL OpenGLWidgets)
  endif(BRLCAD_ENABLE_OPENGL)

  if(RESET_TP)
    foreach(qc ${QtComponents})
      unset(Qt6${qc}_DIR CACHE)
      unset(Qt6${qc}_FOUND CACHE)
      unset(Qt5${qc}_DIR CACHE)
      unset(Qt5${qc}_FOUND CACHE)
    endforeach(qc ${QtComponents})
  endif(RESET_TP)

  # First, see if we have a bundled version
  set(Qt6_DIR_TMP "${Qt6_DIR}")
  set(Qt6_DIR "${CMAKE_BINARY_DIR}/${LIB_DIR}/cmake/Qt6")
  set(Qt6_ROOT ${CMAKE_BINARY_DIR})
  find_package(Qt6 COMPONENTS ${QtComponents} QUIET)
  unset(Qt6_ROOT)

  if(NOT Qt6Widgets_FOUND)
    set(Qt6_DIR "${Qt6_DIR_TMP}")
    find_package(Qt6 COMPONENTS ${QtComponents} QUIET)
  endif(NOT Qt6Widgets_FOUND)
  if(NOT Qt6Widgets_FOUND)
    # We didn't find 6, try 5.  For non-standard install locations,
    # you may need to set the following CMake variables:
    #
    # Qt5_DIR=<install_dir>/lib/cmake/Qt5
    # QT_QMAKE_EXECUTABLE=<install_dir>/bin/qmake
    # AUTORCC_EXECUTABLE=<install_dir>/bin/rcc
    list(REMOVE_ITEM QtComponents OpenGLWidgets)
    if(F_REQUIRED)
      # This is our last attempt - if we're requiring Qt and this
      # fails, it's fatal
      find_package(Qt5 COMPONENTS ${QtComponents} REQUIRED)
    else()
      find_package(Qt5 COMPONENTS ${QtComponents} QUIET)
    endif()
  endif(NOT Qt6Widgets_FOUND)
  if(NOT Qt6Widgets_FOUND AND NOT Qt5Widgets_FOUND AND BRLCAD_ENABLE_QT)
    message(WARNING "Qt requested, but Qt installation not found - disabling.  To enable Qt, use a bext built with USE_QT=ON or install Qt.")
    set(BRLCAD_ENABLE_QT OFF)
  endif(NOT Qt6Widgets_FOUND AND NOT Qt5Widgets_FOUND AND BRLCAD_ENABLE_QT)

  # Qt's platform plugin and OpenGL implementation must use the same client
  # ABI as BRL-CAD.  Patched Xmin Qt records its private feature in Qt6::Gui;
  # checking that metadata avoids loading both Xmin and host X libraries.
  if(BRLCAD_ENABLE_QT AND Qt6Widgets_FOUND)
    get_target_property(_qt_gui_private_features Qt6::Gui QT_ENABLED_PRIVATE_FEATURES)
    if(BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
      if(NOT "xmin_x11" IN_LIST _qt_gui_private_features)
        message(FATAL_ERROR
          "BRLCAD_X11_PROVIDER=XMIN requires Qt6 built with Xmin support"
        )
      endif()
    elseif("xmin_x11" IN_LIST _qt_gui_private_features)
      message(FATAL_ERROR "Xmin-backed Qt6 cannot be used with system X11")
    endif()
    unset(_qt_gui_private_features)
  elseif(BRLCAD_ENABLE_QT AND Qt5Widgets_FOUND
         AND BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
    message(FATAL_ERROR "BRLCAD_X11_PROVIDER=XMIN requires Xmin-backed Qt6")
  endif()

  if(Qt6Widgets_FOUND)
    find_package(Qt6 COMPONENTS Test)
    if(Qt6Test_FOUND)
      config_h_append(BRLCAD "#define USE_QTTEST 1\n")
    endif(Qt6Test_FOUND)
  endif(Qt6Widgets_FOUND)
  mark_as_advanced(Qt6Widgets_DIR)
  mark_as_advanced(Qt6Core_DIR)
  mark_as_advanced(Qt6Gui_DIR)
  mark_as_advanced(Qt5Widgets_DIR)
  mark_as_advanced(Qt5Core_DIR)
  mark_as_advanced(Qt5Gui_DIR)
endmacro(find_package_qt)

function(_check_bullet_double RESULT_VAR INCDIRS LIBS)
  # Match the simulation plugin's treatment of Bullet headers while retaining
  # the library link check that distinguishes double from single precision.
  set(_bullet_probe_target "_brlcad_${RESULT_VAR}_probe")
  add_library(${_bullet_probe_target} INTERFACE IMPORTED)
  target_include_directories(${_bullet_probe_target} SYSTEM INTERFACE ${INCDIRS})
  target_link_libraries(${_bullet_probe_target} INTERFACE ${LIBS})

  cmake_push_check_state(RESET)
  set(CMAKE_REQUIRED_LIBRARIES ${_bullet_probe_target})
  set(CMAKE_REQUIRED_DEFINITIONS "-DBT_USE_DOUBLE_PRECISION")
  check_cxx_source_compiles("${_bullet_check_src}" ${RESULT_VAR})
  cmake_pop_check_state()
endfunction()

# Bullet - physics library
macro(find_package_bullet)
  cmake_parse_arguments(F "REQUIRED" "" "" ${ARGN})

  find_package_reset(Bullet RESET_TP)
  find_package_reset(BULLET RESET_TP)
  unset(BULLET_IS_DOUBLE CACHE)
  unset(BULLET_ALT_IS_DOUBLE CACHE)
  unset(BULLET_HB_IS_DOUBLE CACHE)
  unset(BULLET_STATUS CACHE)

  # Bullet is staged from bext's install tree into the build directory,
  # so prefer that location rather than noinstall.
  set(Bullet_ROOT "${CMAKE_BINARY_DIR}")
  find_package(Bullet)

  # CMake's FindBullet module locates the MSVC *_Debug libraries, but still
  # requires all release-library variables before setting Bullet_FOUND.  A
  # Debug-only bext tree intentionally has no release variants, so satisfy the
  # module with the already discovered Debug paths and let its normal library
  # list construction select those paths for the Debug configuration.
  if(
    MSVC
    AND "${CMAKE_BUILD_TYPE}" STREQUAL "Debug"
    AND NOT Bullet_FOUND
    AND BULLET_DYNAMICS_LIBRARY_DEBUG
    AND BULLET_COLLISION_LIBRARY_DEBUG
    AND BULLET_MATH_LIBRARY_DEBUG
    AND BULLET_SOFTBODY_LIBRARY_DEBUG
  )
    set(BULLET_DYNAMICS_LIBRARY "${BULLET_DYNAMICS_LIBRARY_DEBUG}" CACHE FILEPATH "Bullet dynamics library" FORCE)
    set(BULLET_COLLISION_LIBRARY "${BULLET_COLLISION_LIBRARY_DEBUG}" CACHE FILEPATH "Bullet collision library" FORCE)
    set(BULLET_MATH_LIBRARY "${BULLET_MATH_LIBRARY_DEBUG}" CACHE FILEPATH "Bullet math library" FORCE)
    set(BULLET_SOFTBODY_LIBRARY "${BULLET_SOFTBODY_LIBRARY_DEBUG}" CACHE FILEPATH "Bullet soft body library" FORCE)
    find_package(Bullet)
  endif()

  if(F_REQUIRED AND NOT Bullet_FOUND)
    find_package(Bullet REQUIRED)
  endif()

  if(BULLET_LIBRARIES OR Bullet_FOUND)
    list(GET BULLET_LIBRARIES 0 _bullet_lib0)

    is_subpath("${CMAKE_BINARY_DIR}" "${_bullet_lib0}" BULLET_LOCAL_TEST)
    is_subpath("${BRLCAD_EXT_INSTALL_DIR}" "${_bullet_lib0}" BULLET_EXT_INSTALL_TEST)
    is_subpath("${BRLCAD_EXT_NOINSTALL_DIR}" "${_bullet_lib0}" BULLET_EXT_TEST)
    if(BULLET_LOCAL_TEST OR BULLET_EXT_INSTALL_TEST OR BULLET_EXT_TEST)
      set(BULLET_STATUS "Bundled" CACHE STRING "Bullet bundled status" FORCE)
    else()
      set(BULLET_STATUS "System" CACHE STRING "Bullet bundled status" FORCE)
    endif()

    if(BULLET_STATUS STREQUAL "System")
      include(CheckCXXSourceCompiles)

      set(_bullet_check_src "
#include <btBulletDynamicsCommon.h>
int main() {
    btRigidBody::btRigidBodyConstructionInfo info(1.0, 0, 0);
    btRigidBody body(info);
    btVector3 inertia(0,0,0);
    body.setMassProps(1.0, inertia);
    return 0;
}
      ")

      _check_bullet_double(BULLET_IS_DOUBLE "${BULLET_INCLUDE_DIRS}" "${BULLET_LIBRARIES}")

      if(NOT BULLET_IS_DOUBLE)
        message(STATUS "Found system Bullet, but it is not double-precision. BRL-CAD requires double-precision Bullet.")

        # Try harder: pkg_search_module for bullet-float64 or bullet-dp
        find_package(PkgConfig)
        if(PKG_CONFIG_FOUND)
          pkg_search_module(PC_BULLET bullet-float64 bullet-dp)
          if(PC_BULLET_FOUND)
            _check_bullet_double(BULLET_ALT_IS_DOUBLE "${PC_BULLET_INCLUDE_DIRS}" "${PC_BULLET_LINK_LIBRARIES}")
            if(BULLET_ALT_IS_DOUBLE)
              set(BULLET_INCLUDE_DIRS ${PC_BULLET_INCLUDE_DIRS})
              set(BULLET_LIBRARIES ${PC_BULLET_LINK_LIBRARIES})
              set(BULLET_IS_DOUBLE ON)
            endif()
          endif()
        endif()

        # Try harder: Homebrew double-precision directory on macOS
        if(NOT BULLET_IS_DOUBLE AND APPLE)
          find_library(BULLET_HOMEBREW_DYNAMICS_LIBRARY NAMES BulletDynamics HINTS /opt/homebrew/opt/bullet/lib/bullet/double /usr/local/opt/bullet/lib/bullet/double)
          find_library(BULLET_HOMEBREW_COLLISION_LIBRARY NAMES BulletCollision HINTS /opt/homebrew/opt/bullet/lib/bullet/double /usr/local/opt/bullet/lib/bullet/double)
          find_library(BULLET_HOMEBREW_MATH_LIBRARY NAMES LinearMath HINTS /opt/homebrew/opt/bullet/lib/bullet/double /usr/local/opt/bullet/lib/bullet/double)
          if(BULLET_HOMEBREW_DYNAMICS_LIBRARY AND BULLET_HOMEBREW_COLLISION_LIBRARY AND BULLET_HOMEBREW_MATH_LIBRARY)
            set(_hb_libs ${BULLET_HOMEBREW_DYNAMICS_LIBRARY} ${BULLET_HOMEBREW_COLLISION_LIBRARY} ${BULLET_HOMEBREW_MATH_LIBRARY})
            _check_bullet_double(BULLET_HB_IS_DOUBLE "${BULLET_INCLUDE_DIRS}" "${_hb_libs}")
            if(BULLET_HB_IS_DOUBLE)
              set(BULLET_LIBRARIES ${_hb_libs})
              set(BULLET_IS_DOUBLE ON)
            endif()
          endif()
        endif()

        if(NOT BULLET_IS_DOUBLE)
          message(STATUS "Could not find a double-precision system Bullet. Falling back to bundled Bullet if possible.")
          find_package_reset(Bullet RESET_TP)
          find_package_reset(BULLET RESET_TP)
          unset(BULLET_INCLUDE_DIR)
          unset(BULLET_INCLUDE_DIRS)
          unset(BULLET_LIBRARIES)
          set(BULLET_FOUND FALSE)
          set(Bullet_FOUND FALSE)
          set(BULLET_STATUS "NotFound" CACHE STRING "Bullet bundled status" FORCE)
        endif()
      endif()

      unset(_bullet_check_src)
    endif()
  else()
    set(BULLET_STATUS "NotFound" CACHE STRING "Bullet bundled status" FORCE)
  endif()
endmacro(find_package_bullet)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

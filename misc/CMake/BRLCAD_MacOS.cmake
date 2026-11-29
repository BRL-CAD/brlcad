#                 B R L C A D _ M A C O S . C M A K E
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
#

# Object files and archives have no runtime library search path.  Inspect the
# Mach header rather than relying on a filename extension.
function(brlcad_macho_is_runtime load_commands outvar)
  if("${load_commands}" MATCHES "\n[ \t]*MH_(MAGIC|CIGAM)(_64)?[ \t]+[^ \t\n]+[ \t]+[^ \t\n]+[ \t]+[^ \t\n]+[ \t]+(EXECUTE|DYLIB|BUNDLE)[ \t]")
    set(${outvar} TRUE PARENT_SCOPE)
  else()
    set(${outvar} FALSE PARENT_SCOPE)
  endif()
endfunction()

function(brlcad_macho_rpath_args outvar runtime_var load_commands old_rpath new_rpath)
  set(${outvar} "" PARENT_SCOPE)
  brlcad_macho_is_runtime("${load_commands}" is_runtime)
  set(${runtime_var} "${is_runtime}" PARENT_SCOPE)
  if(NOT is_runtime)
    return()
  endif()

  string(REGEX MATCHALL
    "cmd LC_RPATH\n[ \t]*cmdsize [0-9]+\n[ \t]*path [^\n]+"
    rpath_commands "${load_commands}"
  )
  set(rpaths)
  foreach(command IN LISTS rpath_commands)
    string(REGEX MATCH "path (.*) [(]offset [0-9]+[)]" match "${command}")
    list(APPEND rpaths "${CMAKE_MATCH_1}")
  endforeach()

  set(args)
  if(NOT "${old_rpath}" STREQUAL "${new_rpath}" AND old_rpath IN_LIST rpaths)
    if(new_rpath IN_LIST rpaths)
      list(APPEND args -delete_rpath "${old_rpath}")
    else()
      list(APPEND args -rpath "${old_rpath}" "${new_rpath}")
    endif()
  elseif(NOT new_rpath IN_LIST rpaths AND
      "${load_commands}" MATCHES "cmd LC_(LOAD|LOAD_WEAK|REEXPORT|LOAD_UPWARD|LAZY_LOAD)_DYLIB\n[ \t]*cmdsize [0-9]+\n[ \t]*name @rpath/")
    # Stub-linked extensions may have neither @rpath imports nor room for a
    # new load command.  Existing paths still matter for transitive imports.
    list(APPEND args -add_rpath "${new_rpath}")
  endif()
  set(${outvar} "${args}" PARENT_SCOPE)
endfunction()

function(brlcad_macho_update_rpath file old_rpath new_rpath runtime_var)
  execute_process(
    COMMAND otool -hv -l "${file}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
  )
  if(NOT result EQUAL 0)
    message(FATAL_ERROR "Mach-O inspection failed for ${file}\nstdout: ${output}\nstderr: ${error}")
  endif()

  brlcad_macho_rpath_args(args is_runtime "${output}" "${old_rpath}" "${new_rpath}")
  set(${runtime_var} "${is_runtime}" PARENT_SCOPE)
  if(args)
    execute_process(
      COMMAND install_name_tool ${args} "${file}"
      RESULT_VARIABLE result
      OUTPUT_VARIABLE output
      ERROR_VARIABLE error
    )
    if(NOT result EQUAL 0)
      message(FATAL_ERROR "Mach-O RPATH update failed for ${file}\nstdout: ${output}\nstderr: ${error}")
    endif()
  endif()
endfunction()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

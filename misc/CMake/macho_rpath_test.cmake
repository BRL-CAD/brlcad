#                  M A C H O _ R P A T H _ T E S T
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

cmake_minimum_required(VERSION 3.22)
include("${CMAKE_CURRENT_LIST_DIR}/BRLCAD_MacOS.cmake")

function(expect_args name image runtime expected)
  brlcad_macho_rpath_args(actual is_runtime "${image}" "${old_rpath}" "${new_rpath}")
  if(NOT "${actual}" STREQUAL "${expected}" OR NOT "${is_runtime}" STREQUAL "${runtime}")
    message(FATAL_ERROR "${name}: expected runtime=${runtime}, args=${expected}; got runtime=${is_runtime}, args=${actual}")
  endif()
endfunction()

set(old_rpath "/producer/lib")
set(new_rpath "/staged path/lib")
set(stub [=[
Mach header
      magic cputype cpusubtype  caps    filetype ncmds sizeofcmds      flags
MH_MAGIC_64   ARM64        ALL  0x00       DYLIB     1         48   NOUNDEFS DYLDLINK TWOLEVEL
Load command 0
          cmd LC_ID_DYLIB
      cmdsize 48
         name @rpath/libstub.dylib (offset 24)
]=])
set(import [=[
Load command 1
          cmd LC_LOAD_DYLIB
      cmdsize 48
         name @rpath/libdependency.dylib (offset 24)
]=])
set(previous [=[
Load command 2
          cmd LC_RPATH
      cmdsize 32
         path /producer/lib (offset 12)
]=])
set(current [=[
Load command 3
          cmd LC_RPATH
      cmdsize 32
         path /staged path/lib (offset 12)
]=])

expect_args(stub "${stub}" TRUE "")
expect_args(add "${stub}${import}" TRUE "-add_rpath;${new_rpath}")
expect_args(rename "${stub}${import}${previous}" TRUE "-rpath;${old_rpath};${new_rpath}")
expect_args(transitive "${stub}${previous}" TRUE "-rpath;${old_rpath};${new_rpath}")
expect_args(existing "${stub}${import}${current}" TRUE "")
expect_args(both "${stub}${previous}${current}" TRUE "-delete_rpath;${old_rpath}")
string(REPLACE "LC_LOAD_DYLIB" "LC_LOAD_WEAK_DYLIB" weak_import "${import}")
expect_args(weak "${stub}${weak_import}" TRUE "-add_rpath;${new_rpath}")
string(REPLACE "@rpath/libdependency.dylib" "/usr/lib/libSystem.B.dylib" system_import "${import}")
expect_args(system "${stub}${system_import}" TRUE "")
foreach(kind IN ITEMS EXECUTE BUNDLE)
  string(REPLACE " DYLIB " " ${kind} " runtime "${stub}")
  expect_args(${kind} "${runtime}${import}" TRUE "-add_rpath;${new_rpath}")
endforeach()
string(REPLACE " DYLIB " " OBJECT " object "${stub}")
expect_args(object "${object}${import}${previous}" FALSE "")
expect_args(archive "Archive : libfixture.a" FALSE "")
expect_args(data "not an object file" FALSE "")
set(old_rpath "${new_rpath}")
expect_args(same "${stub}${import}${current}" TRUE "")

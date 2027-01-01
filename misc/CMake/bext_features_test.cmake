#                 B E X T _ F E A T U R E S _ T E S T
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

cmake_minimum_required(VERSION 3.26)
if(NOT DEFINED TEST_ROOT)
  message(FATAL_ERROR "TEST_ROOT is required")
endif()
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}")
include(BRLCAD_EXT_Setup)

function(expect_reconfigure label expected)
  brlcad_bext_reconfigure_needed(actual)
  if(NOT "${actual}" STREQUAL "${expected}")
    message(FATAL_ERROR "${label}: expected reconfigure=${expected}, got ${actual}")
  endif()
endfunction()

file(MAKE_DIRECTORY "${TEST_ROOT}")
set(BRLCAD_EXT_DIR "${CMAKE_CURRENT_BINARY_DIR}/bext_output")
set(BRLCAD_EXT_BUILD_CACHE "${TEST_ROOT}/CMakeCache.txt")
set(BRLCAD_ENABLE_QT ON)
set(BRLCAD_ENABLE_BOT_BREP OFF)
set(groups "USE_QT:BOOL=ON\nUSE_GDAL:BOOL=OFF\nUSE_TCL:BOOL=OFF\nUSE_APPLESEED:BOOL=OFF\n")
file(WRITE "${BRLCAD_EXT_BUILD_CACHE}" "${groups}ENABLE_METRIKO:BOOL=OFF\n")
expect_reconfigure("unchanged disabled feature" FALSE)
set(BRLCAD_ENABLE_BOT_BREP ON)
expect_reconfigure("enable bot brep" TRUE)
file(WRITE "${BRLCAD_EXT_BUILD_CACHE}" "${groups}")
expect_reconfigure("cache predating Metriko" TRUE)
file(APPEND "${BRLCAD_EXT_BUILD_CACHE}" "ENABLE_METRIKO:BOOL=ON\n")
expect_reconfigure("unchanged enabled feature" FALSE)
set(BRLCAD_ENABLE_QT OFF)
expect_reconfigure("disable package group" TRUE)
set(BRLCAD_ENABLE_QT ON)
set(BRLCAD_ENABLE_BOT_BREP OFF)
expect_reconfigure("disable bot brep" TRUE)

# The feature record survives removal of the managed bext build tree.
brlcad_bext_feature_options(BRLCAD_BEXT_CONFIGURED_FEATURES)
set(BRLCAD_EXT_BUILD_CACHE "${TEST_ROOT}/absent.txt")
expect_reconfigure("cleaned build" FALSE)
set(BRLCAD_ENABLE_BOT_BREP ON)
expect_reconfigure("enable after cleanup" TRUE)
set(BRLCAD_EXT_DIR "${TEST_ROOT}/external")
expect_reconfigure("external output" FALSE)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

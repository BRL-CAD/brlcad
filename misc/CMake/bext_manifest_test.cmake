#                 B E X T _ M A N I F E S T _ T E S T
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
include(BRLCAD_ExternalDeps)

set(CMAKE_SYSTEM_NAME Darwin)
file(REMOVE_RECURSE "${TEST_ROOT}")
file(MAKE_DIRECTORY "${TEST_ROOT}/install/bin")
file(WRITE "${TEST_ROOT}/install/bin/existing" "excluded tool\n")

function(expect_exclusions name entries expected_valid expected_files)
  set(manifest "${TEST_ROOT}/${name}.json")
  file(WRITE "${manifest}"
    "{\"schema\":2,\"platform\":\"Darwin\",\"files\":[${entries}]}\n")
  brlcad_load_bext_install_exclude_manifest(
    "${manifest}" valid reason)
  if(NOT "${valid}" STREQUAL "${expected_valid}")
    message(FATAL_ERROR "${name}: expected valid=${expected_valid}, got ${valid}: ${reason}")
  endif()
  if(valid AND NOT "${BEXT_INSTALL_EXCLUDED_FILES}" STREQUAL "${expected_files}")
    message(FATAL_ERROR "${name}: unexpected exclusions: ${BEXT_INSTALL_EXCLUDED_FILES}")
  endif()
endfunction()

expect_exclusions(empty "" TRUE "")
expect_exclusions(existing [["bin/existing"]] TRUE "bin/existing")
expect_exclusions(absent [["bin/macdeployqt6"]] TRUE "bin/macdeployqt6")
expect_exclusions(duplicates [["bin/existing","bin/macdeployqt6","bin/existing"]]
  TRUE "bin/existing;bin/macdeployqt6")
expect_exclusions(absolute [["/outside"]] FALSE "")
expect_exclusions(traversal [["../outside"]] FALSE "")
expect_exclusions(nested-traversal [["bin/../../outside"]] FALSE "")
expect_exclusions(non-string [[42]] FALSE "")

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

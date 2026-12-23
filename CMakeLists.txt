#                     C M A K E L I S T S . T X T
# BRL-CAD
#
# Copyright (c) 2010-2026 United States Government as represented by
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
# NOTE: BRL-CAD as a collective work is distributed under the LGPL.
#       BRL-CAD's build system is under the BSD license.
#       See the COPYING file for more details.
#

# *******************************************************************
# ***                 BRL-CAD's CMakeLists.txt                    ***
# *******************************************************************
#
# This file defines the toplevel build logic for BRL-CAD.  As
# reasonably possible, proper ordering and separation of tests should
# be added to the labeled sections below as follows:
#
#   Stage 0 - project information
#   Stage 1 - define top level options
#   Stage 2 - check programs
#   Stage 3 - check compiler characteristics
#   Stage 4 - check libraries
#   Stage 5 - check headers
#   Stage 6 - check types/structures
#   Stage 7 - check functions
#   Stage 8 - check system services
#   Stage 9 - define the BRL-CAD build targets
#
# There is an output summary printed at the end to report key info
# about the final build configuration.  Details are available in the
# CMakeCache.txt file in the build directory.
#

# ***********************************************************
# *               Stage 0 of 9 - Project Info               *
# ***********************************************************

cmake_minimum_required(VERSION 3.22)

# Tcl 8.6 is the oldest release supported by BRL-CAD.  Keep this value
# centralized so dependency discovery and compiled Tcl extensions agree.
set(BRLCAD_TCL_MIN_VERSION "8.6")

#---------------------------------------------------------------------
# BRL-CAD's version is centrally stored in include/conf/.  See HACKING
# for details on updating the version.

file(READ "${CMAKE_CURRENT_SOURCE_DIR}/include/conf/MAJOR" BRLCAD_VERSION_MAJOR)
string(STRIP ${BRLCAD_VERSION_MAJOR} BRLCAD_VERSION_MAJOR)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/include/conf/MINOR" BRLCAD_VERSION_MINOR)
string(STRIP ${BRLCAD_VERSION_MINOR} BRLCAD_VERSION_MINOR)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/include/conf/PATCH" BRLCAD_VERSION_PATCH)
string(STRIP ${BRLCAD_VERSION_PATCH} BRLCAD_VERSION_PATCH)

set(BRLCAD_VERSION "${BRLCAD_VERSION_MAJOR}.${BRLCAD_VERSION_MINOR}.${BRLCAD_VERSION_PATCH}")
if(DEFINED BRLCAD_VERSION_AMEND)
  set(BRLCAD_VERSION "${BRLCAD_VERSION}-${BRLCAD_VERSION_AMEND}")
endif(DEFINED BRLCAD_VERSION_AMEND)

#######
project(
  BRLCAD
  VERSION ${BRLCAD_VERSION}
  DESCRIPTION "Open Source Solid Modeling"
  HOMEPAGE_URL "https://brlcad.org"
  LANGUAGES C CXX
)
#######

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "FreeBSD" AND
    (CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID STREQUAL "GNU"))
  # GCC cannot reliably remap precompiled-header images on FreeBSD.
  set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
endif()

# Policy CMP0009: FILE GLOB_RECURSE calls should not follow symlinks by default
if(POLICY CMP0009)
  cmake_policy(SET CMP0009 NEW)
endif(POLICY CMP0009)

# Policy CMP0060 tells CMake to use full paths in link specifications
if(POLICY CMP0060)
  cmake_policy(SET CMP0060 NEW)
endif(POLICY CMP0060)

# Policy CMP0074 allows CMake to search
# "prefixes specified by the <PackageName>_ROOT in find_package"
# https://cmake.org/cmake/help/git-stage/policy/CMP0074.html
if(POLICY CMP0074)
  cmake_policy(SET CMP0074 NEW)
endif(POLICY CMP0074)

# add_test() supports arbitrary characters in test name
if(POLICY CMP0110)
  cmake_policy(SET CMP0110 NEW)
endif(POLICY CMP0110)

# cmake_dependent_option() supports full Condition Syntax
if(POLICY CMP0127)
  cmake_policy(SET CMP0127 NEW)
endif(POLICY CMP0127)

# Policy CMP0177 now normalizes all installation paths
if(POLICY CMP0177)
  cmake_policy(SET CMP0177 NEW)
endif(POLICY CMP0177)

message("CMAKE_SOURCE_DIR: ${CMAKE_SOURCE_DIR}")
message("CMAKE_BINARY_DIR: ${CMAKE_BINARY_DIR}")

if(NOT EXISTS "${CMAKE_SOURCE_DIR}/COPYING")
  message(FATAL_ERROR "Invalid brlcad directory: ${CMAKE_SOURCE_DIR}")
endif(NOT EXISTS "${CMAKE_SOURCE_DIR}/COPYING")

if(CMAKE_ORIGINAL_SRC_DIR)
  if(NOT "${CMAKE_ORIGINAL_SRC_DIR}" STREQUAL "${CMAKE_SOURCE_DIR}")
    message(FATAL_ERROR "Got ${CMAKE_ORIGINAL_SOURCE_DIR}/CMakeLists.txt from ${CMAKE_SOURCE_DIR}")
  endif(NOT "${CMAKE_ORIGINAL_SRC_DIR}" STREQUAL "${CMAKE_SOURCE_DIR}")
endif(CMAKE_ORIGINAL_SRC_DIR)

set(CMAKE_ORIGINAL_SRC_DIR "${CMAKE_SOURCE_DIR}" CACHE PATH "Source of original CMakeLists.txt file" FORCE)

#---------------------------------------------------------------------
# CMake derives much of its functionality from modules, typically
# stored in one directory - let CMake know where to find them.  If we
# are a subbuild, let the parent's CMAKE_MODULE_PATH supply files before
# our own, otherwise misc/CMake takes first priority.
set(BRLCAD_SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(BRLCAD_CMAKE_DIR "${BRLCAD_SOURCE_DIR}/misc/CMake")
list(APPEND CMAKE_MODULE_PATH "${BRLCAD_CMAKE_DIR}")

#---------------------------------------------------------------------
# GitHub is using .gitattributes to specify language types on files,
# so we need it if we want to correct language identifications. On the
# other hand, we DON'T want someone to use it to mark file patterns as
# text or binary - that is much too easy to get wrong, and the
# consequences can sometimes be very subtly incorrect/hard to debug.
#
# Introspect the .gitattributes file looking for problematic keywords
if(EXISTS "${BRLCAD_SOURCE_DIR}/.gitattributes")
  file(STRINGS "${BRLCAD_SOURCE_DIR}/.gitattributes" ALINES)
  set(dangerous_keywords "text;crlf;diff;eol")
  foreach(aline ${ALINES})
    if (NOT "${aline}" MATCHES "^#.*")
      foreach(kwrd ${dangerous_keywords})
	if ("${aline}" MATCHES ".*${kwrd}.*")
	  message(
	    FATAL_ERROR
	    "\nBRL-CAD does not use its .gitattributes file for identifying whether files are text or binary.  This limitation prevents subtle errors from creeping in due to inadvertent pattern matches.  See ${BRLCAD_SOURCE_DIR}/doc/git/mime_types.txt for an in-depth discussion of how to address cases where specific line endings are needed in text files.\n"
	    )
	endif()
      endforeach()
    endif()
  endforeach()
endif(EXISTS "${BRLCAD_SOURCE_DIR}/.gitattributes")

#---------------------------------------------------------------------
# Let CMake know where to look for our counting file for configuration
# passes.  It will impact whether we print certain messages
set(BRLCAD_CNT_FILE "${BRLCAD_BINARY_DIR}/CMakeTmp/BRLCAD_BUILD_COUNT")
if(NOT EXISTS ${BRLCAD_CNT_FILE})
  set(BRLCAD_PRINT_MSGS 1)
else(NOT EXISTS ${BRLCAD_CNT_FILE})
  set(BRLCAD_PRINT_MSGS 0)
endif(NOT EXISTS ${BRLCAD_CNT_FILE})

# Now that we know whether or not we're supposed to, print the CMake version
if(BRLCAD_PRINT_MSGS)
  message(STATUS "CMake version: ${CMAKE_VERSION}")
endif(BRLCAD_PRINT_MSGS)

#---------------------------------------------------------------------
# Management of build types (this normalizes or sets CMAKE_BUILD_TYPE)
include(BRLCAD_Build_Types)
InitializeBuildType()
NormalizeBuildType()

#---------------------------------------------------------------------
# Setup and checks related to system environment settings.  Some of
# these impact search results needed to set default options, so we
# do this early in the process.
include(BRLCAD_Environment_Setup)

# We do NOT want CMake looking in the User Package Registry - have encountered
# at least one case where stale or incorrect information there has resulted in
# an incorrect include directory for Eigen
set(CMAKE_FIND_USE_PACKAGE_REGISTRY FALSE)

#---------------------------------------------------------------------
# Prepare to manage and build BRL-CAD's external dependencies. Specifies a
# specific commit hash to use in the 'bext' repository.
include(BRLCAD_ExternalDeps)
brlcad_bext_init(d62e111d82923247cdca421a9e8c1602f3a58e76)

#---------------------------------------------------------------------
# Define various utilities.
include(BRLCAD_Util)

#---------------------------------------------------------------------
# Define an option to use OBJECT libraries.  If we are building with object
# libraries, we need position independent code.
include(CMakeDependentOption)
cmake_dependent_option(
  USE_OBJECT_LIBS
  "Use OBJECT libraries"
  ON
  "NOT MSVC"
  OFF
)
mark_as_advanced(USE_OBJECT_LIBS)
if(USE_OBJECT_LIBS)
  set(CMAKE_POSITION_INDEPENDENT_CODE TRUE)
endif(USE_OBJECT_LIBS)

#---------------------------------------------------------------------
# Record the CMake command line arguments (more or less) in
# CMakeFiles/CMakeOutput.log
record_cmdline_args()

#---------------------------------------------------------------------
# Set up the necessary support for timing of the configuration and
# build processes
string(TIMESTAMP CONFIG_DATE "%Y%m%d")
string(TIMESTAMP CONFIG_DATESTAMP "%a, %d %b %Y %H:%M:%S UTC" UTC)

#---------------------------------------------------------------------
# Mark the time at which the configuration process began.

set(CONFIG_DELTA_START "${CMAKE_BINARY_DIR}/CMakeTmp/CONFIG_DELTA_START")
execute_process(
  COMMAND "${CMAKE_COMMAND}" -DSTAMP_FILE=${CONFIG_DELTA_START} -P "${BRLCAD_CMAKE_DIR}/scripts/timestamp.cmake"
)

#---------------------------------------------------------------------
# Define relative install locations and output directories.  Don't set
# these if they have already been set by some other means (like a
# higher level CMakeLists.txt file including this one).
# For output directories - where built library and executable
# files will be placed after building but prior to install.  The
# necessary variables change between single and multi configuration
# build systems, so it is necessary to handle both cases on a
# conditional basis.

include(Path_Setup)

#---------------------------------------------------------------------
# For cleaning files as part of the distclean command, CMake needs
# to be aware of what various generators will (or might) write out
# in each build directory.
set(DISTCLEAN_OUTFILES
  CTestTestfile.cmake
  Testing/Temporary/CTestCostData.txt
  Testing/Temporary/LastTest.log
  Testing/Temporary/LastTestsFailed.log
  Testing/Temporary/LastTestsDisabled.log
  Testing/Temporary/LastTestRun
)
if("${CMAKE_GENERATOR}" MATCHES "Make")
  set(DISTCLEAN_OUTFILES ${DISTCLEAN_OUTFILES} Makefile)
endif("${CMAKE_GENERATOR}" MATCHES "Make")
if("${CMAKE_GENERATOR}" MATCHES "Ninja")
  set(DISTCLEAN_OUTFILES ${DISTCLEAN_OUTFILES} build.ninja rules.ninja .ninja_log)
endif("${CMAKE_GENERATOR}" MATCHES "Ninja")

#---------------------------------------------------------------------
# CMake's default "make test" target is a bit limited - define
# our own "unit" and "check" targets that automate more of the
# dependency updating process.
include(BRLCAD_Test_Wrappers)

#---------------------------------------------------------------------
# Load macros that will be used to define the BRL-CAD
# build logic
include(BRLCAD_Options)
include(BRLCAD_Targets)
include(CheckTypeSize)
include(CheckCSourceCompiles)
include(CheckCXXSourceCompiles)

#---------------------------------------------------------------------
# print out the title with a pretty box computed to wrap around
box_print("*** Configuring BRL-CAD Release ${BRLCAD_VERSION}, Build ${CONFIG_DATE} ***" "*")

#---------------------------------------------------------------------
# Set up include paths for generated header files.
include_directories(${CMAKE_BINARY_DIR}/${INCLUDE_DIR}/brlcad)

#---------------------------------------------------------------------
# We want to check /usr/local by default, so add it if it exists
if(IS_DIRECTORY /usr/local)
  set(CMAKE_PREFIX_PATH ${CMAKE_PREFIX_PATH} /usr/local)
  if(IS_DIRECTORY /usr/local/include)
    set(CMAKE_REQUIRED_INCLUDES ${CMAKE_REQUIRED_INCLUDES} /usr/local/include)
  endif(IS_DIRECTORY /usr/local/include)
endif(IS_DIRECTORY /usr/local)

#---------------------------------------------------------------------
# Intricacies involved with setting the install path mostly revolve
# around build type dependent install directories.  Also needs the
# current version defined.

include(BRLCAD_Install_Prefix)

#---------------------------------------------------------------------
# RPath is used on platforms such as Linux to allow programs to be
# relocatable.  It is also used to help programs run from their
# positions in the build directory.
#
# Managing this is somewhat involved - there are lots of situations
# where the logic will work because of a full path present in the
# rpath settings and mask a problem with the relative lookup.

# We want the full RPATH set in the build tree so we can run programs without
# needing to set LD_LIBRARY_PATH
set(CMAKE_SKIP_BUILD_RPATH FALSE)

# We DON'T want the final install directory RPATH set in the build directory -
# it should only be set to the installation value when actually installed.
set(CMAKE_BUILD_WITH_INSTALL_RPATH FALSE)

# Installed runtime paths are defined explicitly below.  Do not append
# directories discovered on the build host, since those paths may not exist
# or may resolve to unrelated libraries on the installed system.
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH FALSE)

# The following logic is what allows binaries to run successfully in the build
# directory AND install directory.
# This will need to be overridden for some targets that have a different
# relative position to LIB_DIR using the INSTALL_RPATH target property.
# However, we can cover the most common case for RPATH setting using the
# global default.
if(NOT APPLE)
  set(CMAKE_INSTALL_RPATH "${CMAKE_INSTALL_PREFIX}/${LIB_DIR}:$ORIGIN/../${LIB_DIR}")
else(NOT APPLE)
  # For OSX, use the INSTALL_NAME_DIR target property
  set(CMAKE_INSTALL_RPATH "@executable_path/../${LIB_DIR}")
  set(CMAKE_INSTALL_NAME_DIR "@executable_path/../${LIB_DIR}")
endif(NOT APPLE)

#---------------------------------------------------------------------
# For certain platforms (in particular Visual C++) we want to keep some pre-defined
# flags that are commonly used in the build logic.
if(NOT DEFINED CMAKE_C_FLAGS_DEFAULT)
  set(CMAKE_C_FLAGS_DEFAULT "${CMAKE_C_FLAGS}" CACHE STRING "Default C flags" FORCE)
endif(NOT DEFINED CMAKE_C_FLAGS_DEFAULT)
mark_as_advanced(CMAKE_C_FLAGS_DEFAULT)
if(NOT DEFINED CMAKE_CXX_FLAGS_DEFAULT)
  set(CMAKE_CXX_FLAGS_DEFAULT "${CMAKE_CXX_FLAGS}" CACHE STRING "Default CXX flags" FORCE)
endif(NOT DEFINED CMAKE_CXX_FLAGS_DEFAULT)
mark_as_advanced(CMAKE_CXX_FLAGS_DEFAULT)

# OpenBSD 6.6 doesn't tolerate these flags when using #include <iostream>,
# so we have to test
#---------------------------------------------------------------------
# We need compiler support for certain C and C++ standards when we
# build.  Set CMake's flags accordingly for what source code syntax
# (i.e., -std=xxx flags) and API (i.e., -D_POSIX_C_SOURCE defines) to
# permit and utilize respectively.  Common profiles:
#
#   2011-2016: C11 & C++11 (reliably targets: 2013)
#     ISO/IEC 9899:2011 __STDC_VERSION__==201112L
#     ISO/IEC 14882:2011 __cplusplus==201103L
#     IEEE 1003.1-2008 -D_POSIX_C_SOURCE=200809L
#     Open Group Single UNIX Specification, Version 4 (2008+) -D_XOPEN_SOURCE=700
#   2014-2017: C11 & C++14 (reliably targets: 2016)
#     ISO/IEC 9899:2011 __STDC_VERSION__==201112L
#     ISO/IEC 14882:2014 __cplusplus==201402L
#     IEEE 1003.1-2008 -D_POSIX_C_SOURCE=200809L
#     Open Group Single UNIX Specification, Version 4 (2008+) -D_XOPEN_SOURCE=700
#   2017-2020: C11 & C++17 (reliably targets: 2019)
#     ISO/IEC 9899:2011 __STDC_VERSION__==201112L
#     ISO/IEC 14882:2017 __cplusplus==201703L
#     IEEE 1003.1-2008 -D_POSIX_C_SOURCE=200809L
#     Open Group Single UNIX Specification, Version 4 (2008+) -D_XOPEN_SOURCE=700
#
# Sources: https://sourceforge.net/p/predef/wiki/Standards/

include(BRLCAD_API_Flag)
set(API_FLAGS)
brlcad_api_flag("-D_POSIX_C_SOURCE=200809L" API_FLAGS)
brlcad_api_flag("-D_XOPEN_SOURCE=700" API_FLAGS)

# C
unset(C_STANDARD_FLAGS)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(C_STANDARD_FLAGS "${CMAKE_C_FLAGS_DEFAULT} ${CMAKE_C${CMAKE_C_STANDARD}_STANDARD_COMPILE_OPTION} ${API_FLAGS}")
string(STRIP "${C_STANDARD_FLAGS}" C_STANDARD_FLAGS)

# C++
unset(CXX_STANDARD_FLAGS)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(
  CXX_STANDARD_FLAGS
  "${CMAKE_CXX_FLAGS_DEFAULT} ${CMAKE_CXX${CMAKE_CXX_STANDARD}_STANDARD_COMPILE_OPTION} ${API_FLAGS}"
)
string(STRIP "${CXX_STANDARD_FLAGS}" CXX_STANDARD_FLAGS)

#---------------------------------------------------------------------
# We will need a brlcad_config.h.in file to hold all the #cmakedefine
# statements, which will in turn be used to generate a brlcad_conf.h
# file.  In autotools this process is handled by autoheader - in the
# case of CMake we wrap the CHECK_* functions and the creation of the
# entry in the brlcad_config.h.in file into one step via a macro.
#
# To avoid hitting the disk I/O any harder than necessary, we store
# the eventual contents of brlcad_config.h.in as a CMake string until
# it is ready to process.
#
# We also allow for multiple projects with this macro, in case
# subprojects are also managing a config.h.in a file of their own.

set(CONFIG_H_FILE "${BRLCAD_BINARY_DIR}/include/brlcad_config.h.in")

set(CMAKE_CURRENT_PROJECT BRLCAD)

define_property(
  GLOBAL
  PROPERTY BRLCAD_CONFIG_H_CONTENTS
  BRIEF_DOCS "config.h.in contents"
  FULL_DOCS "config.h.in contents for BRL-CAD project"
)
define_property(
  GLOBAL
  PROPERTY BRLCAD_CONFIG_H_DEFERRED_DEFINES
  BRIEF_DOCS "Deferred config.h simple #define entries"
  FULL_DOCS "Simple config.h '#define NAME VALUE' entries to emit in sorted order"
)
if(NOT COMMAND CONFIG_H_APPEND)
  function(CONFIG_H_APPEND PROJECT_NAME NEW_CONTENTS)
    if(PROJECT_NAME)
      get_property(${PROJECT_NAME}_CONFIG_H_CONTENTS GLOBAL PROPERTY ${PROJECT_NAME}_CONFIG_H_CONTENTS)
      set(${PROJECT_NAME}_CONFIG_H_FILE_CONTENTS "${${PROJECT_NAME}_CONFIG_H_CONTENTS}${NEW_CONTENTS}")
      set_property(GLOBAL PROPERTY ${PROJECT_NAME}_CONFIG_H_CONTENTS "${${PROJECT_NAME}_CONFIG_H_FILE_CONTENTS}")
    endif(PROJECT_NAME)
  endfunction(CONFIG_H_APPEND NEW_CONTENTS)
endif(NOT COMMAND CONFIG_H_APPEND)

function(brlcad_deferred_define LINE)
  get_property(_brlcad_deferred_defines GLOBAL PROPERTY BRLCAD_CONFIG_H_DEFERRED_DEFINES)
  list(APPEND _brlcad_deferred_defines "${LINE}")
  set_property(GLOBAL PROPERTY BRLCAD_CONFIG_H_DEFERRED_DEFINES "${_brlcad_deferred_defines}")
endfunction(brlcad_deferred_define)

config_h_append(BRLCAD "/**** Define statements for CMake ****/\n")
config_h_append(BRLCAD "#if !defined(BRLCADBUILD)\n")
config_h_append(BRLCAD "  #  pragma message \"Warning: included brlcad_config.h (compile-time API) without BRLCADBUILD defined\"\n"
)
config_h_append(BRLCAD "#endif\n")
config_h_append(BRLCAD "#if !defined(HAVE_CONFIG_H)\n")
config_h_append(BRLCAD "  #  pragma message \"Warning: included brlcad_config.h (compile-time API) without HAVE_CONFIG_H defined\"\n"
)
config_h_append(BRLCAD "#endif\n")
config_h_append(BRLCAD "#ifndef __CONFIG_H__\n")
config_h_append(BRLCAD "#define __CONFIG_H__\n")

# Set up some of the define statements for path information and other basics
config_h_append(BRLCAD "#define PACKAGE \"brlcad\"\n")
config_h_append(BRLCAD "#define PACKAGE_NAME \"BRL-CAD\"\n")
config_h_append(BRLCAD "#define BRLCAD_TCL_MIN_VERSION \"${BRLCAD_TCL_MIN_VERSION}\"\n")

#----------------------------------------------------------------------
# Let our code know what the minimum active C++ standard is - behavior
# of some C++ functionality differs at runtime based on version.
config_h_append(BRLCAD "#define CXX_STANDARD ${CMAKE_CXX_STANDARD}\n")

# *******************************************************************
if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*        Stage 1 of 9 - Top Level Configure Options       *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)

include(BRLCAD_User_Options)

# The aggregate brlcad shared library is built from object library targets.
# Enable object libraries even on platforms where they are not the default.
# cmake_dependent_option sets a plain (non-cache) local variable when its
# condition is false (e.g. MSVC), which shadows any cache value.  We must
# explicitly set the plain variable here as well to make the override visible
# in the current scope and all subdirectory scopes that inherit from it.
if(BRLCAD_ENABLE_BRLCAD_LIBRARY AND NOT USE_OBJECT_LIBS)
  set(USE_OBJECT_LIBS ON CACHE BOOL "Use OBJECT libraries" FORCE)
  set(USE_OBJECT_LIBS ON)
  set(CMAKE_POSITION_INDEPENDENT_CODE TRUE)
endif()

# global msvc-specific configuration setup
if("${CMAKE_GENERATOR}" MATCHES "Visual Studio")
  # Auto-reconfiguration - by default, a CMake generated build system
  # will re-run CMake if it detects that build system logic has
  # changed.  This is normally a good thing, but becomes problematic
  # when using Visual Studio - recent versions of MSVC will
  # individually prompt for a re-loading of generated solution files
  # one at a time.  Since BRL-CAD has over a thousand such files in a
  # default build, the only viable approach is to close Visual Studio,
  # re-run CMake manually, and re-open the project in Visual Studio.
  set(CMAKE_SUPPRESS_REGENERATION ON)

  # make visual studio default to a more useful output summary instead
  # of minimal lines with no compilation context.
  if(NOT DEFINED CMAKE_VERBOSE_MAKEFILE)
    set(CMAKE_VERBOSE_MAKEFILE ON)
  endif(NOT DEFINED CMAKE_VERBOSE_MAKEFILE)
endif("${CMAKE_GENERATOR}" MATCHES "Visual Studio")

# *******************************************************************
if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*             Stage 2 of 9 - Check for Programs           *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)

# Load various wrapper macros for checking libraries, headers and
# functions
include(BRLCAD_CheckFunctions)

# Differential-validation support for the configure probe system (opt-in via
# BRLCAD_PROBE_SNAPSHOT_FILE - see misc/CMake/probe_validation/).
include(BRLCAD_Probe_Validation)

# A variety of tools, such as the benchmark utilities, need
# a Bourne shell and other commands - check for them.
include(FindShellDeps)

# If using dtrace, we will need to find it
if(BRLCAD_ENABLE_DTRACE)
  find_program(DTRACE_EXEC NAMES dtrace DOC "path to dtrace executable")
endif(BRLCAD_ENABLE_DTRACE)

# SWIG is an automatic generator of wrappers for various
# software languages
find_package(SWIG)
mark_as_advanced(SWIG_EXECUTABLE)
mark_as_advanced(SWIG_DIR)
mark_as_advanced(SWIG_VERSION)

# Doxygen is a tool for generating formatted documentation
# from structured source code comments.
include(Doxygen)
find_package(Doxygen)

# Define high level features of BRL-CAD.  We define the features here,
# to allow for the possibility that this is a Doxygen-only build (i.e.
# we won't be processing most of the build logic and are just setting
# up for our Doxygen run.
doxygen_feature("Portability Library" DESCRIPTION "Portability layer that makes sure basic low level system functionality is present across all platforms via a uniform API.")
doxygen_feature("Solid Raytracing" DESCRIPTION "Ray/geometry intersection calculations that report not just first surface hits but in/out pairs of hits to support the characterization of closed geometric volumes.")

# If we ONLY want to produce Doxygen output, there's no point in doing
# the full configure and bext build process
if(BRLCAD_DOXYGEN_ONLY)
  file(MAKE_DIRECTORY "${BRLCAD_BINARY_DIR}/doc")
  add_subdirectory(misc/doxygen)
  doxygen_feature_summary("${BRLCAD_BINARY_DIR}/CMakeTmp/features.dox")
  return()
endif(BRLCAD_DOXYGEN_ONLY)

# *******************************************************************
if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*     Stage 3 of 9 - Check for Compiler Characteristics   *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)
# load our compiler testing macro definitions
include(CompilerFlags)

# Clear out most CMake-assigned defaults - We're managing
# our own compile flags, and don't (for example) want NDEBUG
# if we have debugging flags enabled for a Release build.
# At the same time, pull in any flags that have been set
# in the environment.
clear_build_flags()

# We need the C and C++ standards
set(CMAKE_C_FLAGS "${C_STANDARD_FLAGS}")
set(CMAKE_CXX_FLAGS "${CXX_STANDARD_FLAGS}")

# Pre-warm the compiler-flag cache with one batched parallel build so the
# individual check_c_flag/check_cxx_flag calls below resolve from cache instead
# of each spawning a serial try_compile.  This was previously gated to non-MSVC
# because the batch judged success by artifact existence alone, which is wrong
# on MSVC (an unknown flag still compiles, emitting only command-line warning
# D9002).  _brlcad_run_flag_batch now scans for those diagnostics and matches
# check_compiler_flag exactly (validated via misc/CMake/probe_validation/), so
# the batch is safe - and most valuable - on MSVC.
if(MSVC)
  set(_brlcad_msvc_warning_flags w14100 w14456 w14457 w14458 w14459 w14996)
  set(_brlcad_msvc_strict_warning_flags we4100 we4456 we4457 we4458 we4459 we4996)
  set(_brlcad_msvc_cxx_strict_warning_flags we4251 we4275)
endif()

if(BRLCAD_ENABLE_PARALLEL_CONFIG_PROBES)
  foreach(_brlcad_early_flag IN ITEMS
      pipe
      fvisibility=hidden
      fno-strict-aliasing
      fno-fast-math
      fno-common
      fexceptions
    )
    _brlcad_register_flag_probe(C "${_brlcad_early_flag}")
    _brlcad_register_flag_probe(CXX "${_brlcad_early_flag}")
  endforeach()
  _brlcad_register_flag_probe(CXX ftemplate-depth-128)

  if(${CMAKE_WORD_SIZE} MATCHES "64BIT" AND NOT CMAKE_CL_64)
    foreach(_brlcad_word_flag IN ITEMS m64 "arch x86_64" 64 "mabi=64" q64)
      _brlcad_register_flag_probe(C "${_brlcad_word_flag}")
    endforeach()
  endif()
  if(${CMAKE_WORD_SIZE} MATCHES "32BIT" AND NOT ${BRLCAD_WORD_SIZE} MATCHES "AUTO")
    foreach(_brlcad_word_flag IN ITEMS m32 "arch i686" 32 "mabi=32" q32)
      _brlcad_register_flag_probe(C "${_brlcad_word_flag}")
    endforeach()
  endif()
  if(BRLCAD_DEBUGGING)
    foreach(_brlcad_debug_flag IN ITEMS g ggdb3)
      _brlcad_register_flag_probe(C "${_brlcad_debug_flag}")
      _brlcad_register_flag_probe(CXX "${_brlcad_debug_flag}")
    endforeach()
  endif()

  if(MSVC AND (BRLCAD_WARNINGS OR BRLCAD_ENABLE_STRICT))
    foreach(_brlcad_msvc_warning IN LISTS _brlcad_msvc_warning_flags)
      _brlcad_register_flag_probe(C "${_brlcad_msvc_warning}")
      _brlcad_register_flag_probe(CXX "${_brlcad_msvc_warning}")
    endforeach()
  endif()
  if(MSVC AND BRLCAD_ENABLE_STRICT)
    foreach(_brlcad_msvc_error IN LISTS _brlcad_msvc_strict_warning_flags)
      _brlcad_register_flag_probe(C "${_brlcad_msvc_error}")
      _brlcad_register_flag_probe(CXX "${_brlcad_msvc_error}")
    endforeach()
    foreach(_brlcad_msvc_error IN LISTS _brlcad_msvc_cxx_strict_warning_flags)
      _brlcad_register_flag_probe(CXX ${_brlcad_msvc_error})
    endforeach()
  endif()

  _brlcad_run_flag_batch(C)
  _brlcad_run_flag_batch(CXX)
endif()

# try to use -pipe to speed up the compiles
check_c_flag(pipe)
check_cxx_flag(pipe)

# Enable visibility restrictions.  We have to deal with this on Windows, so
# enable it wherever we can to keep the code working across all platforms.
check_c_flag(fvisibility=hidden)
check_cxx_flag(fvisibility=hidden)
# If we can, hide internal library symbols
if(FVISIBILITY_HIDDEN_CXX_FLAG_FOUND)
  set(HIDE_INTERNAL_SYMBOLS 1)
endif(FVISIBILITY_HIDDEN_CXX_FLAG_FOUND)
if(MSVC)
  # On platforms other than MSVC, the hidden symbols are a convenience and may
  # not be supported by system lib headers.  With Visual Studio, they are a
  # necessity - define an extra flag so we know to always set them in that
  # case in order to properly link against the system libs.
  set(HIDE_INTERNAL_SYMBOLS 1)
  set(HIDE_INTERNAL_SYMBOLS_EXT 1)
endif(MSVC)

# Link-time checks used by BRL-CAD library validation.  These must be probed
# before use so platforms without GNU/LLVM-style linker options are skipped.
brlcad_check_linker_flag(C "LINKER:--no-undefined" BRLCAD_LINKER_NO_UNDEFINED_C_FLAG_FOUND)
brlcad_check_linker_flag(CXX "LINKER:--no-undefined" BRLCAD_LINKER_NO_UNDEFINED_CXX_FLAG_FOUND)
if(BRLCAD_LINKER_NO_UNDEFINED_C_FLAG_FOUND AND BRLCAD_LINKER_NO_UNDEFINED_CXX_FLAG_FOUND
   AND NOT MSVC AND NOT BRLCAD_ENABLE_ADDRESS_SANITIZER)
  set(BRLCAD_LINKER_NO_UNDEFINED_FLAG "LINKER:--no-undefined" CACHE STRING "Linker flag requiring resolved shared library symbols" FORCE)
else()
  # MSVC can report success while ignoring this option with LNK4044.
  # Clang links the AddressSanitizer runtime into executables, leaving its
  # shared-library instrumentation symbols unresolved until then.
  set(BRLCAD_LINKER_NO_UNDEFINED_FLAG "" CACHE STRING "Linker flag requiring resolved shared library symbols" FORCE)
endif()
brlcad_check_linker_flags(C BRLCAD_LINKER_WHOLE_ARCHIVE_GROUP_C_FLAG_FOUND "LINKER:--whole-archive" "LINKER:--no-whole-archive")
brlcad_check_linker_flags(CXX BRLCAD_LINKER_WHOLE_ARCHIVE_GROUP_CXX_FLAG_FOUND "LINKER:--whole-archive" "LINKER:--no-whole-archive")
if(
  BRLCAD_LINKER_WHOLE_ARCHIVE_GROUP_C_FLAG_FOUND
  AND BRLCAD_LINKER_WHOLE_ARCHIVE_GROUP_CXX_FLAG_FOUND
  AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang|AppleClang"
)
  # BRL-CAD's minimum CMake version is 3.22; CMake introduced
  # LINK_LIBRARY:WHOLE_ARCHIVE in 3.24.  The option group is probed with
  # CMake's LINKER: spelling above, but stored as raw link items so
  # BRLCAD_ADDLIB can bracket one static archive on an executable link line.
  # This branch is deliberately guarded to GNU/LLVM drivers, where LINKER:
  # expands to -Wl, arguments.  When BRL-CAD raises its minimum CMake to 3.24+,
  # this should be replaced with LINK_LIBRARY:WHOLE_ARCHIVE.
  set(BRLCAD_LINKER_WHOLE_ARCHIVE_LINK_ITEM "-Wl,--whole-archive" CACHE STRING "Link item enabling whole-archive resolution" FORCE)
  set(BRLCAD_LINKER_NO_WHOLE_ARCHIVE_LINK_ITEM "-Wl,--no-whole-archive" CACHE STRING "Link item disabling whole-archive resolution" FORCE)
endif()
mark_as_advanced(
  BRLCAD_LINKER_NO_UNDEFINED_FLAG
  BRLCAD_LINKER_WHOLE_ARCHIVE_LINK_ITEM
  BRLCAD_LINKER_NO_WHOLE_ARCHIVE_LINK_ITEM
)

# check for -fno-strict-aliasing
# XXX - THIS FLAG IS REQUIRED if any level of optimization is
# enabled with GCC as we do use aliasing and type-punning.
check_c_flag(fno-strict-aliasing)
check_cxx_flag(fno-strict-aliasing)

# Ray tracing and image conversion require IEEE arithmetic, including when a
# compiler defaults to reassociation and approximate reciprocals at -O3.
check_c_flag(fno-fast-math)
check_cxx_flag(fno-fast-math)

# check for -fno-common (libtcl needs it on darwin)
check_c_flag(fno-common)
check_cxx_flag(fno-common)

# check for -fexceptions
# this is needed to resolve __Unwind_Resume when compiling and
# linking against openNURBS in librt for any -static binaries
check_c_flag(fexceptions)
check_cxx_flag(fexceptions)

# check for -ftemplate-depth-NN this is needed in libpc and
# other code using boost where the template instantiation depth
# needs to be increased from the default ANSI minimum of 17.
check_cxx_flag(ftemplate-depth-128)

# dynamic SSE optimizations for NURBS processing
#
# XXX disable the SSE flags for now as they can cause illegal instructions.
#     the test needs to also be tied to run-time functionality since gcc
#     may still output SSE instructions (e.g., for cross-compiling).
# CHECK_C_FLAG(msse)
# CHECK_C_FLAG(msse2)
# CHECK_C_FLAG(msse3)

# TODO - should be using this with MSVC, but it breaks the BUILD_SLEEP
# try_compile below with errors that appear to be coming from Windows
# headers??
# CHECK_C_FLAG("Za")

# 64bit compilation flags
if(${CMAKE_WORD_SIZE} MATCHES "64BIT" AND NOT CMAKE_CL_64)
  check_c_flag(m64 VARS 64BIT_FLAG)
  check_c_flag("arch x86_64" VARS 64BIT_FLAG)
  check_c_flag(64 VARS 64BIT_FLAG)
  check_c_flag("mabi=64" VARS  64BIT_FLAG)
  check_c_flag(q64 VARS 64BIT_FLAG)
  if(64BIT_FLAG AND ${CMAKE_WORD_SIZE} MATCHES "64BIT")
    add_new_flag(C 64BIT_FLAG ALL)
    add_new_flag(CXX 64BIT_FLAG ALL)
    add_new_flag(SHARED_LINKER 64BIT_FLAG ALL)
    add_new_flag(EXE_LINKER 64BIT_FLAG ALL)
  endif(64BIT_FLAG AND ${CMAKE_WORD_SIZE} MATCHES "64BIT")
endif(${CMAKE_WORD_SIZE} MATCHES "64BIT" AND NOT CMAKE_CL_64)

# 32 bit compilation flags
if(${CMAKE_WORD_SIZE} MATCHES "32BIT" AND NOT ${BRLCAD_WORD_SIZE} MATCHES "AUTO" AND NOT MSVC)
  check_c_flag(m32 VARS 32BIT_FLAG)
  check_c_flag("arch i686" VARS 32BIT_FLAG)
  check_c_flag(32 VARS 32BIT_FLAG)
  check_c_flag("mabi=32" VARS 32BIT_FLAG)
  check_c_flag(q32 VARS 32BIT_FLAG)
  if(32BIT_FLAG AND ${CMAKE_WORD_SIZE} MATCHES "32BIT")
    add_new_flag(C 32BIT_FLAG ALL)
    add_new_flag(CXX 32BIT_FLAG ALL)
    add_new_flag(SHARED_LINKER 32BIT_FLAG ALL)
    add_new_flag(EXE_LINKER 32BIT_FLAG ALL)
  endif(32BIT_FLAG AND ${CMAKE_WORD_SIZE} MATCHES "32BIT")
endif(${CMAKE_WORD_SIZE} MATCHES "32BIT" AND NOT ${BRLCAD_WORD_SIZE} MATCHES "AUTO" AND NOT MSVC)

# Debugging flags
if(BRLCAD_DEBUGGING)
  check_c_flag(g GROUPS DEBUG_C_FLAGS)
  check_cxx_flag(g GROUPS DEBUG_CXX_FLAGS)
  check_c_flag(ggdb3 GROUPS DEBUG_C_FLAGS)
  check_cxx_flag(ggdb3 GROUPS DEBUG_CXX_FLAGS)
  set(debug_config_list "ALL")
  add_new_flag(C DEBUG_C_FLAGS "${debug_config_list}")
  add_new_flag(CXX DEBUG_CXX_FLAGS "${debug_config_list}")
  # TODO - need to figure out a way to actually test linker flags
  add_new_flag(SHARED_LINKER DEBUG_C_FLAGS "${debug_config_list}")
  add_new_flag(EXE_LINKER DEBUG_C_FLAGS "${debug_config_list}")
  mark_as_advanced(DEBUG_FLAGS)
endif(BRLCAD_DEBUGGING)

# Warn if no minimum compilation linkage is set for Mac systems
if(APPLE AND "${CMAKE_BUILD_TYPE}" STREQUAL "Release" AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
  message(
    WARNING
    "}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}\nMACOSX_DEPLOYMENT_TARGET should be set for release builds\nto something less than the latest release for portability\ne.g., export MACOSX_DEPLOYMENT_TARGET=10.5\nSee https://github.com/brlcad/MacOSX-SDKs\n}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}}"
  )
endif(APPLE AND "${CMAKE_BUILD_TYPE}" STREQUAL "Release" AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")

# Most external projects have their own logic for handling
# the C inline issue - BRL-CAD needs a fine-grained approach.
# C and C++ sources require different treatment for the same build
# target, since C++11 doesn't allow inline to be re-defined.
include(CheckCInline)
check_c_inline(C_INLINE)
if(NOT HAVE_INLINE_KEYWORD AND HAVE___INLINE_KEYWORD)
  config_h_append(BRLCAD "#ifndef __cplusplus\n")
  config_h_append(BRLCAD "#  define inline __inline\n")
  config_h_append(BRLCAD "#endif /* !__cplusplus */\n")
elseif(HAVE_INLINE_KEYWORD)
  # this ugly hack is to avoid broken Mac OS X (10.13 era) ctype
  # headers that drop the inline keyword when compiling c99.
  config_h_append(BRLCAD "#if !defined(inline) && !defined(__cplusplus)\n")
  config_h_append(BRLCAD "#  define inline inline\n")
  config_h_append(BRLCAD "#endif /* !inline && !__cplusplus */\n")
endif(NOT HAVE_INLINE_KEYWORD AND HAVE___INLINE_KEYWORD)

# If building optimized, set _FORTIFY_SOURCE to 2.  Provides
# compile-time best-practice error checking on certain libc functions
# (e.g., memcpy), and provides run-time checks on buffer lengths and
# memory regions.  Unfortunately, glibc-1.6 made _FORTIFY_SOURCE spew
# an unquellable warning if optimization is disabled so we can't tie
# the flag to debug builds.
#
# TODO (3/2024) - is glibc-1.6 old enough now that we could fold this into the
# debug build flags?
if(${BRLCAD_OPTIMIZED} MATCHES "ON")
  config_h_append(BRLCAD "#ifndef _FORTIFY_SOURCE\n#  define _FORTIFY_SOURCE 2\n#endif\n")
endif(${BRLCAD_OPTIMIZED} MATCHES "ON")

# Enable this flag for additional reporting of undefined symbols.
# TODO: Fixing these is a work in progress.
# CHECK_C_COMPILER_FLAG("Wl,--no-undefined" NO_UNDEFINED_LINKER_FLAG)

# ******************************************************************* #
# For some tests, we need Werror to make sure the test actually fails

cmake_push_check_state(RESET)
check_c_flag(Werror VARS ERROR_FLAG)
if(ERROR_FLAG)
  set(CMAKE_REQUIRED_FLAGS "-Werror")
endif(ERROR_FLAG)

# Check whether the compiler supports __attribute__((format (__printf__, 1, 2)))
_brlcad_srccompile_probe(HAVE_PRINTF12_ATTRIBUTE
  "int pf(const char *f, ...) __attribute__((format (__printf__, 1, 2))); int pf(const char *f, ...){return 1;} int main(int argc, char *argv[]) {return pf(\"%c\",'a');}"
)

# Check whether the compiler supports __attribute__((format (__printf__, 2, 3)))
_brlcad_srccompile_probe(HAVE_PRINTF23_ATTRIBUTE
  "int pf(void *o, const char *f, ...) __attribute__((format (__printf__, 2, 3))); int pf(void *o, const char *f, ...){return 1;} int main(int argc, char *argv[]) {return pf((void *)0, \"%c\",'a');}"
)

_brlcad_srccompile_probe(HAVE_PRINTF34_ATTRIBUTE
  "int pf(void *o, int level, const char *f, ...) __attribute__((format (__printf__, 3, 4))); int pf(void *o, int level, const char *f, ...){return 1;} int main(void) {return pf((void *)0, 0, \"%c\",'a');}"
)

# Check whether the compiler supports __attribute__((format (__scanf__, 2, 3)))
_brlcad_srccompile_probe(HAVE_SCANF23_ATTRIBUTE
  "int sf(void *o, const char *f, ...) __attribute__((format (__scanf__, 2, 3))); int sf(void *o, const char *f, ...){return 1;} int main(int argc, char *argv[]) {int i = 1; return sf((void *)0, \"%d\", &i);}"
)

# Check whether the compiler supports __attribute__((deprecated))
_brlcad_srccompile_probe(HAVE_DEPRECATED_ATTRIBUTE
  "__attribute__((deprecated)) void func(void); void func(void){} void func2(void){} int main(int argc, char *argv[]) {func2(); return 0;}"
)

# Check whether the compiler supports __declspec(deprecated())
_brlcad_srccompile_probe(HAVE_DEPRECATED_DECLSPEC
  "__declspec(deprecated(\"DEPRECATED\")) void func(void); void func(void){} void func2(void){} int main(int argc, char *argv[]) {func2(); return 0;}"
)

# Check whether the compiler supports __attribute__((__noreturn__))
_brlcad_srccompile_probe(HAVE_NORETURN_ATTRIBUTE
  "#include <stdlib.h>
__attribute__((__noreturn__)) void noret(void); void noret(void){exit(1);} int main(int argc, char *argv[]) {noret(); return 0;}"
)

# Check whether the compiler supports __declspec(noreturn)
_brlcad_srccompile_probe(HAVE_NORETURN_DECLSPEC
  "#include <stdlib.h>
__declspec(noreturn) void noret(void) {exit(1);} int main(int argc, char *argv[]) {noret(); return 0;}"
)

# Check whether the compiler supports __attribute__((analyzer_noreturn))
_brlcad_srccompile_probe(HAVE_ANALYZER_NORETURN_ATTRIBUTE
  "__attribute__((analyzer_noreturn)) void anoret(void); void anoret(void){return;} int main(int argc, char *argv[]) {anoret(); return 0;}"
)

# Check whether the compiler supports __attribute__((always_inline))
_brlcad_srccompile_probe(HAVE_ALWAYS_INLINE_ATTRIBUTE
  "__attribute__((always_inline)) inline void always_inline(void); inline void always_inline(void){return;} int main(int argc, char *argv[]) {always_inline(); return 0;}"
)

# Check whether the compiler supports __forceinline
_brlcad_srccompile_probe(HAVE_FORCEINLINE
  "__forceinline inline void always_inline(void); inline void always_inline(void){return;} int main(int argc, char *argv[]) {always_inline(); return 0;}"
)

# Check whether the compiler supports __attribute__((const))
_brlcad_srccompile_probe(HAVE_CONST_ATTRIBUTE
  "__attribute__((const)) void func(void); void func(void){return;} int main(int argc, char *argv[]) {func(); return 0;}"
)

# Check whether the compiler supports __attribute__((pure))
_brlcad_srccompile_probe(HAVE_PURE_ATTRIBUTE
  "__attribute__((pure)) void func(void); void func(void){return;} int main(int argc, char *argv[]) {func(); return 0;}"
)

# Check whether the compiler supports __attribute__((cold))
_brlcad_srccompile_probe(HAVE_COLD_ATTRIBUTE
  "__attribute__((cold)) void func(void); void func(void){return;} int main(int argc, char *argv[]) {func(); return 0;}"
)

# Check whether the compiler supports __attribute__((hot))
_brlcad_srccompile_probe(HAVE_HOT_ATTRIBUTE
  "__attribute__((hot)) void func(void); void func(void){return;} int main(int argc, char *argv[]) {func(); return 0;}"
)

# Check whether the compiler supports __attribute__((nonnull))
_brlcad_srccompile_probe(HAVE_NONNULL_ATTRIBUTE
  "__attribute__((nonnull)) int *func(int *); int *func(int *v){(*v)-=1; return v;} int main(int argc, char *argv[]) {int v = 1; int *vp = func(&v); return *vp;}"
)

# Check whether the compiler supports __attribute__((warn_unused_result))
_brlcad_srccompile_probe(HAVE_WARN_UNUSED_RESULT_ATTRIBUTE
  "__attribute__((warn_unused_result)) int *func(int *); int *func(int *v){(*v)-=1; return v;} int main(int argc, char *argv[]) {int v = 1; int *vp = func(&v); return *vp;}"
)

# Check whether the compiler supports __attribute__((flatten))
_brlcad_srccompile_probe(HAVE_FLATTEN_ATTRIBUTE
  "__attribute__((flatten)) int *func(int *v){(*v)-=1; return v;} __attribute((flatten)) int main(int argc, char *argv[]) {int v = 1; int *vp = func(&v); return *vp;}"
)

# Run the batched source-compile probes registered above (the attribute/keyword
# checks).  Each probe carries its own -Werror context (captured from
# CMAKE_REQUIRED_FLAGS), so an ignored attribute is a hard failure rather than a
# warning.  No-op when parallel probes are disabled (each probe already ran
# serially).
_brlcad_run_probe_batch(SRCCOMPILE)

# Return compiler flags to try, in preference order, for the selected LTO
# mode.  GCC's "auto" controls parallel LTRANS jobs and still performs its
# full-program LTO pipeline; Clang's identically named mode means Full LTO, so
# AUTO prefers ThinLTO before falling back to Full LTO.
macro(_BRLCAD_LTO_FLAG_CANDIDATES _language _output)
  set(${_output})
  set(_brlcad_lto_compiler_id "${CMAKE_${_language}_COMPILER_ID}")
  set(_brlcad_lto_compiler_version "${CMAKE_${_language}_COMPILER_VERSION}")

  if(BRLCAD_LTO_MODE MATCHES "^OFF$")
    # No LTO compiler flag requested.
  elseif(_brlcad_lto_compiler_id STREQUAL "GNU")
    if(_brlcad_lto_compiler_version VERSION_LESS 4.9)
      if(NOT BRLCAD_LTO_MODE MATCHES "^AUTO$")
        message(
          FATAL_ERROR
          "BRLCAD_LTO_MODE=${BRLCAD_LTO_MODE} is not supported by GCC ${_brlcad_lto_compiler_version}; GCC versions before 4.9 have known BRL-CAD LTO failures."
        )
      endif()
    elseif(BRLCAD_LTO_MODE MATCHES "^THIN$")
      message(FATAL_ERROR "BRLCAD_LTO_MODE=THIN requires a Clang-family compiler; GCC does not implement LLVM ThinLTO.")
    else()
      # GCC LTO is full-program LTO.  Prefer automatic jobserver/CPU-count
      # parallelism, retaining plain -flto as a compatibility fallback.
      set(${_output} flto=auto flto)
    endif()
  elseif(_brlcad_lto_compiler_id MATCHES "Clang")
    if(BRLCAD_LTO_MODE MATCHES "^AUTO$")
      set(${_output} flto=thin flto=full flto)
    elseif(BRLCAD_LTO_MODE MATCHES "^THIN$")
      set(${_output} flto=thin)
    else()
      set(${_output} flto=full flto)
    endif()
  elseif(BRLCAD_LTO_MODE MATCHES "^THIN$")
    set(${_output} flto=thin)
  elseif(BRLCAD_LTO_MODE MATCHES "^FULL$")
    set(${_output} flto=full flto)
  else()
    set(${_output} flto=auto flto)
  endif()

  unset(_brlcad_lto_compiler_id)
  unset(_brlcad_lto_compiler_version)
endmacro()

# Test the complete LTO pipeline used by BRL-CAD: compile an archive member,
# create and index a static library with the configured archiver tools, and
# link a consumer that must extract that member.  A compile-only flag check or
# a single-object executable does not detect incompatible ar/ranlib tooling.
function(_BRLCAD_CHECK_LTO_FLAG _language _candidate _output)
  string(TOUPPER "${_candidate}" _brlcad_lto_probe_name)
  string(REGEX REPLACE "[^a-zA-Z0-9]" "_" _brlcad_lto_probe_name "${_brlcad_lto_probe_name}")
  set(_brlcad_lto_probe_var "BRLCAD_LTO_${_brlcad_lto_probe_name}_${_language}_PIPELINE_WORKS")

  if(NOT DEFINED ${_brlcad_lto_probe_var})
    if("${_language}" STREQUAL "C")
      set(_brlcad_lto_source_extension "c")
    elseif("${_language}" STREQUAL "CXX")
      set(_brlcad_lto_source_extension "cpp")
    else()
      message(FATAL_ERROR "Unsupported LTO probe language: ${_language}")
    endif()

    set(_brlcad_lto_source_dir "${CMAKE_BINARY_DIR}/CMakeTmp/LTO_${_language}_${_brlcad_lto_probe_name}_sources")
    set(_brlcad_lto_build_dir "${CMAKE_BINARY_DIR}/CMakeTmp/LTO_${_language}_${_brlcad_lto_probe_name}_build")
    file(MAKE_DIRECTORY "${_brlcad_lto_source_dir}")
    file(REMOVE_RECURSE "${_brlcad_lto_build_dir}")
    file(WRITE "${_brlcad_lto_source_dir}/archive.${_brlcad_lto_source_extension}"
      "int brlcad_lto_archive_value(void) { return 0; }\n"
    )
    file(WRITE "${_brlcad_lto_source_dir}/main.${_brlcad_lto_source_extension}"
      "int brlcad_lto_archive_value(void);\n"
      "int main(void) { return brlcad_lto_archive_value(); }\n"
    )
    file(WRITE "${_brlcad_lto_source_dir}/CMakeLists.txt"
      "cmake_minimum_required(VERSION ${CMAKE_MINIMUM_REQUIRED_VERSION})\n"
      "if(BRLCAD_LTO_AR)\n"
      "  set(CMAKE_AR \"\${BRLCAD_LTO_AR}\" CACHE FILEPATH \"Archiver used by the LTO probe\" FORCE)\n"
      "endif()\n"
      "if(BRLCAD_LTO_RANLIB)\n"
      "  set(CMAKE_RANLIB \"\${BRLCAD_LTO_RANLIB}\" CACHE FILEPATH \"Ranlib used by the LTO probe\" FORCE)\n"
      "endif()\n"
      "project(BRLCADLTOProbe LANGUAGES ${_language})\n"
      "if(BRLCAD_LTO_AR)\n"
      "  set(CMAKE_AR \"\${BRLCAD_LTO_AR}\")\n"
      "endif()\n"
      "if(BRLCAD_LTO_RANLIB)\n"
      "  set(CMAKE_RANLIB \"\${BRLCAD_LTO_RANLIB}\")\n"
      "endif()\n"
      "set(CMAKE_VERBOSE_MAKEFILE ON)\n"
      "add_library(brlcad_lto_archive STATIC archive.${_brlcad_lto_source_extension})\n"
      "target_compile_options(brlcad_lto_archive PRIVATE -${_candidate})\n"
      "add_executable(brlcad_lto_executable main.${_brlcad_lto_source_extension})\n"
      "target_compile_options(brlcad_lto_executable PRIVATE -${_candidate})\n"
      "target_link_options(brlcad_lto_executable PRIVATE -${_candidate})\n"
      "target_link_libraries(brlcad_lto_executable PRIVATE brlcad_lto_archive)\n"
    )

    set(
      _brlcad_lto_forward_vars
      CMAKE_${_language}_COMPILER
      CMAKE_${_language}_COMPILER_AR
      CMAKE_${_language}_COMPILER_RANLIB
      CMAKE_${_language}_COMPILER_EXTERNAL_TOOLCHAIN
      CMAKE_${_language}_COMPILER_TARGET
      CMAKE_${_language}_FLAGS
      CMAKE_BUILD_TYPE
      CMAKE_EXE_LINKER_FLAGS
      CMAKE_FIND_ROOT_PATH
      CMAKE_OSX_ARCHITECTURES
      CMAKE_OSX_DEPLOYMENT_TARGET
      CMAKE_OSX_SYSROOT
      CMAKE_POSITION_INDEPENDENT_CODE
      CMAKE_STATIC_LINKER_FLAGS
      CMAKE_SYSROOT
      CMAKE_SYSROOT_COMPILE
      CMAKE_SYSROOT_LINK
      CMAKE_SYSTEM_NAME
      CMAKE_SYSTEM_PROCESSOR
      CMAKE_TOOLCHAIN_FILE
    )
    if(CMAKE_BUILD_TYPE)
      string(TOUPPER "${CMAKE_BUILD_TYPE}" _brlcad_lto_build_type)
      list(APPEND _brlcad_lto_forward_vars
        CMAKE_${_language}_FLAGS_${_brlcad_lto_build_type}
        CMAKE_EXE_LINKER_FLAGS_${_brlcad_lto_build_type}
        CMAKE_STATIC_LINKER_FLAGS_${_brlcad_lto_build_type}
      )
    endif()

    set(_brlcad_lto_cmake_flags)
    foreach(_brlcad_lto_forward_var IN LISTS _brlcad_lto_forward_vars)
      if(DEFINED ${_brlcad_lto_forward_var})
        string(REPLACE ";" "\\;" _brlcad_lto_forward_value "${${_brlcad_lto_forward_var}}")
        list(APPEND _brlcad_lto_cmake_flags "-D${_brlcad_lto_forward_var}:STRING=${_brlcad_lto_forward_value}")
      endif()
    endforeach()
    foreach(_brlcad_lto_tool IN ITEMS AR RANLIB)
      if(CMAKE_${_brlcad_lto_tool})
        string(REPLACE ";" "\\;" _brlcad_lto_tool_value "${CMAKE_${_brlcad_lto_tool}}")
        list(APPEND _brlcad_lto_cmake_flags "-DBRLCAD_LTO_${_brlcad_lto_tool}:FILEPATH=${_brlcad_lto_tool_value}")
      endif()
    endforeach()

    message(STATUS "Performing Test ${_brlcad_lto_probe_var}")
    try_compile(
      ${_brlcad_lto_probe_var}
      "${_brlcad_lto_build_dir}"
      "${_brlcad_lto_source_dir}"
      BRLCADLTOProbe
      brlcad_lto_executable
      CMAKE_FLAGS ${_brlcad_lto_cmake_flags}
      OUTPUT_VARIABLE _brlcad_lto_probe_output
    )
    set(
      ${_brlcad_lto_probe_var} "${${_brlcad_lto_probe_var}}"
      CACHE INTERNAL "LTO archive pipeline test for -${_candidate} with ${_language}" FORCE
    )
    if(${_brlcad_lto_probe_var})
      message(STATUS "Performing Test ${_brlcad_lto_probe_var} - Success")
    else()
      message(STATUS "Performing Test ${_brlcad_lto_probe_var} - Failed")
      file(APPEND "${CMAKE_BINARY_DIR}/CMakeFiles/CMakeError.log"
        "=== LTO ARCHIVE PIPELINE TEST: ${_language} -${_candidate} ===\n${_brlcad_lto_probe_output}\n"
      )
    endif()
    _brlcad_probe_diagnostic(
      "LTO_${_language}_${_brlcad_lto_probe_name}"
      "=== LTO ARCHIVE PIPELINE TEST: ${_language} -${_candidate} ===\n${_brlcad_lto_probe_output}\n"
    )
  endif()

  set(${_output} "${${_brlcad_lto_probe_var}}" PARENT_SCOPE)
endfunction()

# Select the first supported flag and append only that flag to the requested
# optimization group.  Explicit modes fail rather than silently producing a
# non-LTO build when the compiler, archiver, and linker cannot honor the
# request.
macro(_BRLCAD_ENABLE_LTO_FLAG _language _flag_group)
  _brlcad_lto_flag_candidates(${_language} _brlcad_lto_candidates)
  if(_brlcad_lto_candidates)
    string(JOIN ", " _brlcad_lto_candidates_report ${_brlcad_lto_candidates})
    set(_brlcad_lto_flag_found FALSE)
    foreach(_brlcad_lto_candidate IN LISTS _brlcad_lto_candidates)
      if(NOT _brlcad_lto_flag_found)
        set(_brlcad_lto_flag "-${_brlcad_lto_candidate}")
        _brlcad_check_lto_flag(${_language} "${_brlcad_lto_candidate}" _brlcad_lto_candidate_works)
        if(_brlcad_lto_candidate_works)
          if(${_flag_group})
            set(${_flag_group} "${${_flag_group}} ${_brlcad_lto_flag}")
          else()
            set(${_flag_group} "${_brlcad_lto_flag}")
          endif()
          set(_brlcad_lto_flag_found TRUE)
        endif()
      endif()
    endforeach()
    if(NOT _brlcad_lto_flag_found)
      if(BRLCAD_LTO_MODE MATCHES "^AUTO$")
        message(
          STATUS
          "LTO is unsupported by the ${_language} toolchain; continuing without it. Tried: ${_brlcad_lto_candidates_report}"
        )
      else()
        message(
          FATAL_ERROR
          "BRLCAD_LTO_MODE=${BRLCAD_LTO_MODE} is unsupported by the ${_language} toolchain. Tried: ${_brlcad_lto_candidates_report}"
        )
      endif()
    endif()
  endif()
  unset(_brlcad_lto_flag)
  unset(_brlcad_lto_candidate)
  unset(_brlcad_lto_candidate_works)
  unset(_brlcad_lto_candidates)
  unset(_brlcad_lto_candidates_report)
  unset(_brlcad_lto_flag_found)
endmacro()

# Second flag-batch pre-warm (optimization and warning flags).
# Unlike the first batch, every consumer of these flags lives under the
# "if(NOT MSVC)" optimization/warning blocks below, so on MSVC the reference
# build never tests them.  Keep this batch gated to non-MSVC to match that -
# pre-warming them on MSVC would test flags nothing consumes and diverge from
# the reference (caught by misc/CMake/probe_validation/).
if(BRLCAD_ENABLE_PARALLEL_CONFIG_PROBES AND NOT MSVC)
  _brlcad_register_flag_probe(C Qunused-arguments)
  _brlcad_register_flag_probe(CXX Qunused-arguments)

  if(${BRLCAD_OPTIMIZED} MATCHES "ON")
    foreach(_brlcad_opt_flag IN ITEMS
        O3
        fipa-pta
        fstrength-reduce
        fexpensive-optimizations
        finline-functions
      )
      _brlcad_register_flag_probe(C "${_brlcad_opt_flag}")
      _brlcad_register_flag_probe(CXX "${_brlcad_opt_flag}")
    endforeach()

    # LTO candidates are intentionally checked separately because the batch
    # compiler-flag probes do not apply their options during linking.
    if(NOT BRLCAD_PROFILING AND NOT BRLCAD_DEBUGGING)
      _brlcad_register_flag_probe(C fomit-frame-pointer)
      _brlcad_register_flag_probe(CXX fomit-frame-pointer)
    else()
      _brlcad_register_flag_probe(C fno-omit-frame-pointer)
      _brlcad_register_flag_probe(CXX fno-omit-frame-pointer)
    endif()
  endif()

  if(${BRLCAD_OPTIMIZED} MATCHES "OFF" AND BRLCAD_DEBUGGING)
    foreach(_brlcad_stack_flag IN ITEMS fstack-protector-all qstackprotect)
      _brlcad_register_flag_probe(C "${_brlcad_stack_flag}")
      _brlcad_register_flag_probe(CXX "${_brlcad_stack_flag}")
    endforeach()
  endif()

  if(BRLCAD_WARNINGS OR BRLCAD_ENABLE_STRICT)
    foreach(_brlcad_warning_flag IN ITEMS
        pedantic
        Wall
        Wextra
        Wundef
        Wfloat-equal
        Wshadow
        Wbad-function-cast
        Wdocumentation
      )
      _brlcad_register_flag_probe(C "${_brlcad_warning_flag}")
      _brlcad_register_flag_probe(CXX "${_brlcad_warning_flag}")
    endforeach()
    _brlcad_register_flag_probe(C "Wc++-compat")
    _brlcad_register_flag_probe(CXX Wsuggest-override)
    _brlcad_register_flag_probe(C Winline)
    if("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU")
      _brlcad_register_flag_probe(CXX Wno-inline)
    else()
      _brlcad_register_flag_probe(CXX Winline)
    endif()
    foreach(_brlcad_wno_flag IN ITEMS
        Wno-error=long-long
        Wno-long-long
        Wno-error=variadic-macros
        Wno-variadic-macros
      )
      _brlcad_register_flag_probe(C "${_brlcad_wno_flag}")
      _brlcad_register_flag_probe(CXX "${_brlcad_wno_flag}")
    endforeach()
  endif()

  if(BRLCAD_ENABLE_COVERAGE)
    _brlcad_register_flag_probe(C ftest-coverage)
    _brlcad_register_flag_probe(CXX ftest-coverage)
  endif()

  if(BRLCAD_ENABLE_STRICT)
    _brlcad_register_flag_probe(C Werror)
    _brlcad_register_flag_probe(CXX Werror)
  endif()

  _brlcad_run_flag_batch(C WERROR "${ERROR_FLAG}")
  _brlcad_run_flag_batch(CXX WERROR "${ERROR_FLAG}")
endif()

# Silence check for unused arguments (used to silence clang warnings about
# unused options on the command line). By default clang generates a lot of
# warnings about such arguments, and we don't really care.
check_c_flag(Qunused-arguments)
check_cxx_flag(Qunused-arguments)

cmake_pop_check_state()

# *******************************************************************
# Compiler feature checks used by embedded geogram (libbg)
# *******************************************************************

# Check whether the compiler supports __restrict__ (GCC/Clang form)
check_c_source_compiles(
  "int main(int argc, char *argv[]) { int * __restrict__ p = (int *)0; (void)p; (void)argc; (void)argv; return 0; }"
  HAVE_RESTRICT__
)
if(HAVE_RESTRICT__)
  brlcad_deferred_define("HAVE_RESTRICT__ 1")
endif(HAVE_RESTRICT__)

# Check whether the compiler supports __restrict (MSVC / other single-underscore form).
# GCC and Clang also accept __restrict, but HAVE_RESTRICT__ above is preferred.
# This check is here so that memory.h can fall back to __restrict on MSVC.
if(NOT HAVE_RESTRICT__)
  check_c_source_compiles(
    "int main(int argc, char *argv[]) { int * __restrict p = (int *)0; (void)p; (void)argc; (void)argv; return 0; }"
    HAVE_RESTRICT
  )
  if(HAVE_RESTRICT)
    brlcad_deferred_define("HAVE_RESTRICT 1")
  endif(HAVE_RESTRICT)
endif()

# Check whether the compiler supports __builtin_assume_aligned (GCC/Clang)
check_c_source_compiles(
  "int main(int argc, char *argv[]) { void *p = (void *)0; p = __builtin_assume_aligned(p, 64); (void)p; (void)argc; (void)argv; return 0; }"
  HAVE_BUILTIN_ASSUME_ALIGNED
)
if(HAVE_BUILTIN_ASSUME_ALIGNED)
  brlcad_deferred_define("HAVE_BUILTIN_ASSUME_ALIGNED 1")
endif(HAVE_BUILTIN_ASSUME_ALIGNED)

# Check whether the compiler supports __debugbreak() (MSVC/Windows)
check_c_source_compiles(
  "int main(int argc, char *argv[]) { __debugbreak(); (void)argc; (void)argv; return 0; }"
  HAVE_DEBUGBREAK
)
if(HAVE_DEBUGBREAK)
  brlcad_deferred_define("HAVE_DEBUGBREAK 1")
endif(HAVE_DEBUGBREAK)

# An ignored pragma must not be mistaken for control of contraction.
check_c_compiler_flag("-Werror=unknown-pragmas" BRLCAD_C_WERROR_UNKNOWN_PRAGMAS)
check_c_compiler_flag("/we4068" BRLCAD_C_ERROR_UNKNOWN_PRAGMAS)
cmake_push_check_state()
if(BRLCAD_C_WERROR_UNKNOWN_PRAGMAS)
  string(APPEND CMAKE_REQUIRED_FLAGS " -Werror=unknown-pragmas")
elseif(BRLCAD_C_ERROR_UNKNOWN_PRAGMAS)
  string(APPEND CMAKE_REQUIRED_FLAGS " /we4068")
endif()
check_c_source_compiles(
  "#pragma fp_contract(off)\nint main(int argc, char *argv[]) { (void)argc; (void)argv; return 0; }"
  HAVE_PRAGMA_FP_CONTRACT
  FAIL_REGEX "unknown pragma" "ignoring.*pragma" "unrecognized.*pragma"
)
cmake_pop_check_state()
if(HAVE_PRAGMA_FP_CONTRACT)
  brlcad_deferred_define("HAVE_PRAGMA_FP_CONTRACT 1")
endif(HAVE_PRAGMA_FP_CONTRACT)

# Check for _mm_pause (x86/x86_64 spinlock hint via Intel intrinsics)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|x86|i[36789]86")
  check_c_source_compiles(
    "#include <immintrin.h>\nint main(int argc, char *argv[]) { _mm_pause(); (void)argc; (void)argv; return 0; }"
    HAVE_MM_PAUSE
  )
  if(HAVE_MM_PAUSE)
    brlcad_deferred_define("HAVE_MM_PAUSE 1")
  endif(HAVE_MM_PAUSE)
endif()

# Check for _aligned_malloc / _aligned_free (Windows-specific)
check_c_source_compiles(
  "#include <malloc.h>\nint main(int argc, char *argv[]) { void *p = _aligned_malloc(64, 64); _aligned_free(p); (void)argc; (void)argv; return 0; }"
  HAVE_ALIGNED_MALLOC
)
if(HAVE_ALIGNED_MALLOC)
  brlcad_deferred_define("HAVE_ALIGNED_MALLOC 1")
endif(HAVE_ALIGNED_MALLOC)

# On Linux the default thread stack is 8-10 MB (vs 1 MB on Windows, 512 KB on
# macOS).  geogram's exact-arithmetic predicates use this to allocate
# multi-precision temporaries on the stack for performance.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  brlcad_deferred_define("BRLCAD_HAS_BIG_STACK 1")
endif()

# Configure probes can create profile counters before training starts.  Remember
# the selected phase so a CMake rerun does not switch an instrumented build to
# profile use just because its profile directory now exists.
if("$ENV{PGO_PATH}" STREQUAL "")
  set(_brlcad_pgo_path "${CMAKE_BINARY_DIR}/profiling")
else()
  file(TO_CMAKE_PATH "$ENV{PGO_PATH}" _brlcad_pgo_path)
endif()

if(BRLCAD_PGO)
  # Preserve the phase when updating an existing MSVC generation build.
  if(MSVC AND NOT DEFINED BRLCAD_PGO_PHASE AND DEFINED BRLCAD_MSVC_PGO_PHASE)
    set(BRLCAD_PGO_PHASE "${BRLCAD_MSVC_PGO_PHASE}")
    set(BRLCAD_PGO_PATH "${BRLCAD_MSVC_PGO_PATH}")
  endif()
  if(NOT CMAKE_C_COMPILER_ID STREQUAL CMAKE_CXX_COMPILER_ID)
    message(FATAL_ERROR "PGO requires C and C++ compilers from the same compiler family")
  endif()
  if(MSVC AND NOT CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    message(FATAL_ERROR "PGO with an MSVC-compatible frontend requires MSVC; use clang/clang++ for LLVM PGO")
  endif()
  if(DEFINED BRLCAD_PGO_PHASE)
    if(NOT "${BRLCAD_PGO_PATH}" STREQUAL "${_brlcad_pgo_path}")
      message(FATAL_ERROR "PGO_PATH changed; use a fresh build directory when changing profile locations")
    endif()
  elseif(EXISTS "${_brlcad_pgo_path}")
    set(BRLCAD_PGO_PHASE USE)
  else()
    set(BRLCAD_PGO_PHASE GENERATE)
  endif()
  if(NOT BRLCAD_PGO_PHASE MATCHES "^(GENERATE|USE)$")
    message(FATAL_ERROR "Invalid internal PGO phase '${BRLCAD_PGO_PHASE}'")
  endif()
  if(NOT BRLCAD_OPTIMIZED)
    message(FATAL_ERROR "BRLCAD_PGO requires BRLCAD_OPTIMIZED=ON")
  endif()
  set(BRLCAD_PGO_PHASE "${BRLCAD_PGO_PHASE}" CACHE INTERNAL "PGO build phase" FORCE)
  set(BRLCAD_PGO_PATH "${_brlcad_pgo_path}" CACHE INTERNAL "PGO profile location" FORCE)
else()
  set(BRLCAD_PGO_PATH "${_brlcad_pgo_path}")
endif()
unset(_brlcad_pgo_path)

if(BRLCAD_PGO AND CMAKE_C_COMPILER_ID MATCHES "Clang")
  get_filename_component(_brlcad_pgo_compiler_dir "${CMAKE_C_COMPILER}" DIRECTORY)
  string(REGEX MATCH "^[0-9]+" _brlcad_pgo_compiler_major "${CMAKE_C_COMPILER_VERSION}")
  find_program(BRLCAD_LLVM_PROFDATA
    NAMES llvm-profdata-${_brlcad_pgo_compiler_major} llvm-profdata${_brlcad_pgo_compiler_major} llvm-profdata
    HINTS "${_brlcad_pgo_compiler_dir}"
    NAMES_PER_DIR
    DOC "LLVM profile merger matching the Clang compiler"
  )
  mark_as_advanced(BRLCAD_LLVM_PROFDATA)
  if(NOT BRLCAD_LLVM_PROFDATA)
    message(FATAL_ERROR "Clang PGO requires llvm-profdata from the compiler's LLVM installation")
  endif()
  unset(_brlcad_pgo_compiler_dir)
  unset(_brlcad_pgo_compiler_major)
  if(BRLCAD_PGO_PHASE STREQUAL "USE" AND NOT EXISTS "${BRLCAD_PGO_PATH}/default.profdata")
    message(FATAL_ERROR "Clang PGO requires merged default.profdata; run the PGO training script before the profile-use build")
  endif()
  if(BRLCAD_PGO_PHASE STREQUAL "GENERATE")
    # LLVM registers profile writers with atexit.  Unloading a plugin from
    # another exit handler can leave a writer pointing into unmapped code.
    check_linker_flag(C "LINKER:-z,nodelete" BRLCAD_PGO_NODELETE_SUPPORTED)
    if(BRLCAD_PGO_NODELETE_SUPPORTED)
      add_link_options("$<$<OR:$<STREQUAL:$<TARGET_PROPERTY:TYPE>,SHARED_LIBRARY>,$<STREQUAL:$<TARGET_PROPERTY:TYPE>,MODULE_LIBRARY>>:LINKER:-z,nodelete>")
    endif()
  endif()
endif()

# MSVC creates one profile database per linked image.  The target-dependent
# generator expression gives every executable and DLL a distinct database,
# while /GL also covers code contributed through object and static libraries.
if(MSVC AND BRLCAD_PGO)
  set(BRLCAD_MSVC_PGO_PHASE "${BRLCAD_PGO_PHASE}" CACHE INTERNAL "MSVC PGO build phase" FORCE)

  if(BRLCAD_MSVC_PGO_PHASE STREQUAL "GENERATE")
    # link.exe requires the PGD parent directory to exist before it links the
    # instrumented image.  Cache the phase above so an in-place CMake rerun
    # does not mistake this newly created directory for completed profiles.
    file(MAKE_DIRECTORY "${BRLCAD_PGO_PATH}")
    set(_brlcad_msvc_pgo_link_mode GENPROFILE)
    message(
      STATUS
      "MSVC PGO generation enabled; set VCPROFILE_PATH=${BRLCAD_PGO_PATH} while running training workloads"
    )
    distclean("${BRLCAD_PGO_PATH}")
  else()
    message(STATUS "MSVC PGO profile use enabled from ${BRLCAD_PGO_PATH}")
  endif()

  add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/GL>")
  add_link_options(/LTCG)
  if(_brlcad_msvc_pgo_link_mode)
    add_link_options(
      "/${_brlcad_msvc_pgo_link_mode}:PGD=${BRLCAD_PGO_PATH}/$<TARGET_PROPERTY:NAME>.pgd"
    )
  endif()
  unset(_brlcad_msvc_pgo_link_mode)
endif()

# Apply profile-use only to images exercised during training.  link.exe emits
# C4961 for an untrained PGD, and strict builds promote that warning to an
# error during LTCG.  The generation pass names PGC files after the target's
# PGD, so this check also works when OUTPUT_NAME changes the binary name.
function(_BRLCAD_MSVC_PGO_APPLY_PROFILES directory)
  get_property(_brlcad_pgo_targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
  foreach(_brlcad_pgo_target IN LISTS _brlcad_pgo_targets)
    get_target_property(_brlcad_pgo_target_type ${_brlcad_pgo_target} TYPE)
    if(_brlcad_pgo_target_type MATCHES "^(EXECUTABLE|SHARED_LIBRARY|MODULE_LIBRARY)$")
      set(_brlcad_pgo_database "${BRLCAD_PGO_PATH}/${_brlcad_pgo_target}.pgd")
      file(GLOB _brlcad_pgo_counts LIST_DIRECTORIES FALSE "${BRLCAD_PGO_PATH}/${_brlcad_pgo_target}![0-9]*.pgc")
      if(EXISTS "${_brlcad_pgo_database}" AND _brlcad_pgo_counts)
        target_link_options(${_brlcad_pgo_target} PRIVATE "/USEPROFILE:PGD=${_brlcad_pgo_database}")
        set_property(GLOBAL APPEND PROPERTY BRLCAD_MSVC_PGO_TRAINED_TARGETS ${_brlcad_pgo_target})
      endif()
      unset(_brlcad_pgo_counts)
      unset(_brlcad_pgo_database)
    endif()
  endforeach()

  get_property(_brlcad_pgo_subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
  foreach(_brlcad_pgo_subdirectory IN LISTS _brlcad_pgo_subdirectories)
    _brlcad_msvc_pgo_apply_profiles("${_brlcad_pgo_subdirectory}")
  endforeach()
endfunction()

# The following tests are almost entirely for gcc/llvm style flags, so
# we don't unnecessarily slow down the Windows build.
if(NOT MSVC)
  # This is nominally a header test, but because it can impact the C/C++ flags
  # we do it before the final caching of BRL-CAD flags.  We need this because
  # pthread headers on some BSD platforms still haven't been scrubbed for
  # c90/posix.1 compliance - see r70785
  brlcad_include_file(pthread.h PROBE_PTHREAD_H)
  if(NOT PROBE_PTHREAD_H)
    cmake_push_check_state(RESET)
    # pthread.h on FreeBSD 10 and some older Linucies use non-c90 types
    set(CMAKE_REQUIRED_DEFINITIONS "-Dclockid_t=clock_t")
    set(CMAKE_REQUIRED_FLAGS "-pthread")
    brlcad_include_file(pthread.h PROBE_PTHREAD_H_CLOCKID_T)
    cmake_pop_check_state()
    if(PROBE_PTHREAD_H_CLOCKID_T)
      set(C_STANDARD_FLAGS "${C_STANDARD_FLAGS} -Dclockid_t=clock_t -pthread")
      set(CXX_STANDARD_FLAGS "${CXX_STANDARD_FLAGS} -Dclockid_t=clock_t -pthread")
      set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Dclockid_t=clock_t -pthread")
      set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Dclockid_t=clock_t -pthread")
    endif(PROBE_PTHREAD_H_CLOCKID_T)
  endif(NOT PROBE_PTHREAD_H)

  # -O3/-Ofast can enable -ffast-math which can provoke a stack
  # corruption in the shadow computations because of strict aliasing
  # getting enabled.  we _require_ -fno-strict-aliasing until someone
  # changes how lists are managed.  -fast-math results in non-IEEE
  # floating point math among a handful of other optimizations that
  # cause substantial error in ray tracing and tessellation (and
  # probably more).

  check_c_flag(O3 GROUPS OPTIMIZE_C_FLAGS)
  check_cxx_flag(O3 GROUPS OPTIMIZE_CXX_FLAGS)

  # goes a step beyond O3, possibly using dangerous imprecise math
  # CHECK_C_FLAG(Ofast GROUPS OPTIMIZE_C_FLAGS)
  # CHECK_CXX_FLAG(Ofast GROUPS OPTIMIZE_CXX_FLAGS)

  # binaries will not necessarily work on a different machine
  # CHECK_C_FLAG(march=native GROUPS OPTIMIZE_C_FLAGS)
  # CHECK_CXX_FLAG(march=native GROUPS OPTIMIZE_CXX_FLAGS)

  # perform interprocedural analysis, slows compilation heavily
  check_c_flag(fipa-pta GROUPS OPTIMIZE_C_FLAGS)
  check_cxx_flag(fipa-pta GROUPS OPTIMIZE_CXX_FLAGS)

  # enabled at -O2, but not in older compilers
  check_c_flag(fstrength-reduce GROUPS OPTIMIZE_C_FLAGS)
  check_cxx_flag(fstrength-reduce GROUPS OPTIMIZE_CXX_FLAGS)

  # enabled at -O2, but not in older compilers
  check_c_flag(fexpensive-optimizations GROUPS OPTIMIZE_C_FLAGS)
  check_cxx_flag(fexpensive-optimizations GROUPS OPTIMIZE_CXX_FLAGS)

  # enabled at -O3, but not in older compilers
  check_c_flag(finline-functions GROUPS OPTIMIZE_C_FLAGS)
  check_cxx_flag(finline-functions GROUPS OPTIMIZE_CXX_FLAGS)

  if(BRLCAD_PGO)
    foreach(_brlcad_pgo_language C CXX)
      if(BRLCAD_PGO_PHASE STREQUAL "GENERATE")
        set(_brlcad_pgo_flags "fprofile-generate=\"${BRLCAD_PGO_PATH}\"")
      else()
        set(_brlcad_pgo_flags "fprofile-use=\"${BRLCAD_PGO_PATH}\"")
      endif()
      if(CMAKE_${_brlcad_pgo_language}_COMPILER_ID STREQUAL "GNU")
        string(APPEND _brlcad_pgo_flags " -Wno-error=coverage-mismatch -fprofile-correction")
        if(BRLCAD_PGO_PHASE STREQUAL "USE")
          string(APPEND _brlcad_pgo_flags " -Wno-error=missing-profile")
        endif()
      elseif(CMAKE_${_brlcad_pgo_language}_COMPILER_ID MATCHES "Clang")
        if(BRLCAD_PGO_PHASE STREQUAL "USE")
          # Untrained tools can share the profile name main.  IR profile
          # hash mismatches are reported as backend-plugin warnings.
          string(APPEND _brlcad_pgo_flags " -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled -Wno-error=backend-plugin")
        endif()
      else()
        message(FATAL_ERROR "PGO is unsupported by the ${_brlcad_pgo_language} compiler ${CMAKE_${_brlcad_pgo_language}_COMPILER_ID}")
      endif()
      cmake_push_check_state()
      set(CMAKE_REQUIRED_FLAGS "-${_brlcad_pgo_flags}")
      set(_brlcad_pgo_flags_found "")
      check_flag(${_brlcad_pgo_language} "${_brlcad_pgo_flags}"
        VARS _brlcad_pgo_flags_found)
      cmake_pop_check_state()
      if(NOT _brlcad_pgo_flags_found)
        message(FATAL_ERROR "The ${_brlcad_pgo_language} compiler cannot enable PGO ${BRLCAD_PGO_PHASE}")
      endif()
      # Configure probes have unrelated functions named main.  Apply profiles
      # only to project targets so those probes do not consume training data.
      separate_arguments(_brlcad_pgo_options NATIVE_COMMAND "${_brlcad_pgo_flags_found}")
      foreach(_brlcad_pgo_option IN LISTS _brlcad_pgo_options)
        add_compile_options("$<$<COMPILE_LANGUAGE:${_brlcad_pgo_language}>:${_brlcad_pgo_option}>")
        add_link_options("$<$<LINK_LANGUAGE:${_brlcad_pgo_language}>:${_brlcad_pgo_option}>")
      endforeach()
    endforeach()
    if(BRLCAD_PGO_PHASE STREQUAL "GENERATE")
      distclean("${BRLCAD_PGO_PATH}")
    endif()
    unset(_brlcad_pgo_language)
    unset(_brlcad_pgo_flags)
    unset(_brlcad_pgo_flags_found)
    unset(_brlcad_pgo_options)
    unset(_brlcad_pgo_option)
  endif()

  # CHECK_C_FLAG("finline-limit=10000 --param inline-unit-growth=300 --param large-function-growth=300" GROUPS OPTIMIZE_C_FLAGS)
  # CHECK_CXX_FLAG("finline-limit=10000 --param inline-unit-growth=300 --param large-function-growth=300" GROUPS OPTIMIZE_CXX_FLAGS)

  # GCC LTO objects require ar/ranlib wrappers or explicit plugin support.
  # Select the wrappers before probing LTO so the archive pipeline test uses
  # the same tools as the real build.
  if(CMAKE_C_COMPILER_ID MATCHES "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_GREATER 4.8)
    find_program(GCC_AR_LTO ${CMAKE_C_COMPILER}-ar NAMES gcc-ar DOC "GNU ARchiver wrapper with LTO support")
    if(GCC_AR_LTO)
      set(CMAKE_AR "${GCC_AR_LTO}")
      set(CMAKE_AR "${GCC_AR_LTO}" CACHE FILEPATH "Archiver" FORCE)
    endif(GCC_AR_LTO)
    find_program(GCC_RANLIB_LTO ${CMAKE_C_COMPILER}-ranlib NAMES gcc-ranlib DOC "GNU Ranlib wrapper with LTO support")
    if(GCC_RANLIB_LTO)
      set(CMAKE_RANLIB "${GCC_RANLIB_LTO}")
      set(CMAKE_RANLIB "${GCC_RANLIB_LTO}" CACHE FILEPATH "Ranlib" FORCE)
    endif(GCC_RANLIB_LTO)
  endif(CMAKE_C_COMPILER_ID MATCHES "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_GREATER 4.8)
  mark_as_advanced(GCC_AR_LTO)
  mark_as_advanced(GCC_RANLIB_LTO)

  # Link-time optimization is selected independently from the other release
  # flags, permitting optimized builds without LTO.  Probe it only when the
  # optimization flag group will actually be used.
  if(BRLCAD_OPTIMIZED)
    _brlcad_enable_lto_flag(C OPTIMIZE_C_FLAGS)
    _brlcad_enable_lto_flag(CXX OPTIMIZE_CXX_FLAGS)

    # When compiling with O3 + flto, GCC 6.3 (e.g. on Debian x64, and maybe
    # others, but I haven't tested) fails to link executables using libbrep.
    # See also: https://sourceforge.net/p/brlcad/discussion/362510/thread/676f80ce/
    #
    # The problem is that openNURBS' ~ON_SimpleArray virtual destructor (used by
    # ON_3dPointArray, for example) ends up having local binding in libbrep.so.
    # Then, when code calling it (by delete'ing an object) has to be linked, it
    # results in the error seen in the discussion thread above. libbrep.so's
    # entry for the destructor has the bogus value that is outside bounds,
    # causing the error in the thread.
    #
    # I don't know what tool causes the error (the compiler? the linker? ar?
    # ranlib?), and I don't know if it's a bug in the tool or in
    # libbrep/libOPENNUBRS, but finline-small-functions (activated by GCC at O2
    # and above) causes openNURBS' ~ON_SimpleArray virtual destructor to have
    # proper (weak) binding, allowing compilation to proceed.
    #
    # Going back through the commits, compilation started to fail after r70631,
    # which switched to C++98 from C++11.
    #
    # CHECK_CXX_FLAG(fno-inline-small-functions GROUPS OPTIMIZE_CXX_FLAGS)
  endif()

  # only omit the frame pointer if we have no interest in profiling or
  # debugging.

  if(${BRLCAD_OPTIMIZED} MATCHES "ON")
    if(NOT BRLCAD_PROFILING AND NOT BRLCAD_DEBUGGING)
      check_c_flag(fomit-frame-pointer GROUPS OPTIMIZE_C_FLAGS)
      check_cxx_flag(fomit-frame-pointer GROUPS OPTIMIZE_CXX_FLAGS)
    else(NOT BRLCAD_PROFILING AND NOT BRLCAD_DEBUGGING)
      check_c_flag(fno-omit-frame-pointer GROUPS OPTIMIZE_C_FLAGS)
      check_cxx_flag(fno-omit-frame-pointer GROUPS OPTIMIZE_CXX_FLAGS)
    endif(NOT BRLCAD_PROFILING AND NOT BRLCAD_DEBUGGING)
  endif(${BRLCAD_OPTIMIZED} MATCHES "ON")

  # Add optimization flags - check if BRLCAD_OPTIMIZED is on.
  if(${BRLCAD_OPTIMIZED} MATCHES "ON")
    set(opt_conf_list "ALL")
  endif(${BRLCAD_OPTIMIZED} MATCHES "ON")
  if(opt_conf_list)
    add_new_flag(C OPTIMIZE_C_FLAGS "${opt_conf_list}")
    add_new_flag(CXX OPTIMIZE_CXX_FLAGS "${opt_conf_list}")
  endif(opt_conf_list)

  # enable stack protection for unoptimized debug builds.  this is
  # intended to help make it easier to identify problematic code but
  # only when compiling unoptimized (because the extra barrier checks
  # can affect the memory footprint and runtime performance.
  if(${BRLCAD_OPTIMIZED} MATCHES "OFF" AND BRLCAD_DEBUGGING)
    check_c_flag(fstack-protector-all)
    check_cxx_flag(fstack-protector-all)
    # checking both in case compiling c/c++ with different compilers
    check_c_flag(qstackprotect)
    check_cxx_flag(qstackprotect)
  endif(${BRLCAD_OPTIMIZED} MATCHES "OFF" AND BRLCAD_DEBUGGING)

  # verbose warning flags.  we intentionally try to turn on as many as
  # possible.  adding more is encouraged (as long as all issues are
  # fixed first).
  if(BRLCAD_WARNINGS OR BRLCAD_ENABLE_STRICT)
    # also of interest:
    # -Wunreachable-code -Wmissing-declarations -Wmissing-prototypes -Wstrict-prototypes -ansi
    # -Wformat=2 (after bu_fopen_uniq() is obsolete)
    #
    # -Werror=implicit-function-declaration -Werror=implicit-fallthrough=3 
    # -Werror=maybe-uninitialized -Werror=missing-field-initializers 
    # -Werror=incompatible-pointer-types -Werror=int-conversion 
    # -Werror=redundant-decls -Werror=parentheses -Wformat-nonliteral 
    # -Wformat-security -Winit-self -Wmaybe-uninitialized 
    # -Wold-style-definition -Wredundant-decls -Wstrict-prototypes

    check_c_flag(pedantic)
    check_cxx_flag(pedantic)

    # this catches a lot, it's good
    check_c_flag(Wall)
    check_cxx_flag(Wall)

    # this catches a lot more, also good
    check_c_flag(Wextra)
    check_cxx_flag(Wextra)

    check_cxx_flag(Wsuggest-override)

    # make sure our preprocessor logic references defined symbol names
    check_c_flag(Wundef)
    check_cxx_flag(Wundef)

    # this makes sure we don't try to compare floating point exactly
    check_c_flag(Wfloat-equal)
    check_cxx_flag(Wfloat-equal)

    # make sure we're using unambiguous symbol names, no shadowing
    check_c_flag(Wshadow)
    check_cxx_flag(Wshadow)

    # make sure we're not dangerously casting return types. C-only for
    # gcc, but maybe not for clang or others.
    check_c_flag(Wbad-function-cast)
    check_cxx_flag(Wbad-function-cast)

    # C-only: this makes sure C sources will compile as C++ code
    check_c_flag(Wc++-compat)

    # FIXME: this one is a lot of work, a work-in-progress, but good to have eventually
    # this makes sure prototypes are properly declared, no k&r and no assuming () means (void)
    # CHECK_C_FLAG(Wstrict-prototypes)

    # FIXME: shouldn't be throwing away const, should be using it more.  ton of work.
    # this reports where we throw away const
    #  CHECK_C_FLAG(Wcast-qual)
    #  CHECK_CXX_FLAG(Wcast-qual)

    # check for redundant declarations
    #  CHECK_C_FLAG(Wredundant-decls)
    #  CHECK_CXX_FLAG(Wredundant-decls)

    # want inline warnings, but not for some c++ buggy compilers
    check_c_flag(Winline)
    if("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU")
      # g++ 4.7 spews unquellable bogus warnings on default
      # constructors (e.g., in opennurbs and boost) and there
      # are reports of problems with newer GCC as well.
      check_cxx_flag(Wno-inline)
    else()
      check_cxx_flag(Winline)
    endif("${CMAKE_CXX_COMPILER_ID}" STREQUAL "GNU")

    # NOTE: Cannot directly test for -Wno-... flags because GCC
    # intentionally emits no diagnostic, only warning about
    # unrecognized options when other diagnostics are produced.
    # Instead, we must use an indirect test via -Wno-error=...

    check_c_flag(Wno-error=long-long VARS long_long)
    if(long_long)
      # this makes sure we don't warn about using long long.  really, it's okay.
      check_c_flag(Wno-long-long)
      check_cxx_flag(Wno-long-long)
    endif(long_long)

    check_c_flag(Wno-error=variadic-macros VARS variadic_macros)
    if(variadic_macros)
      # this is for X11 headers, they use variadic macros
      check_c_flag(Wno-variadic-macros)
      check_cxx_flag(Wno-variadic-macros)
    endif(variadic_macros)

    # this is used to check Doxygen comment syntax
    check_c_flag(Wdocumentation)
    check_cxx_flag(Wdocumentation)
  endif(BRLCAD_WARNINGS OR BRLCAD_ENABLE_STRICT)

  if(BRLCAD_ENABLE_COVERAGE)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
      check_c_flag(fprofile-instr-generate)
      check_cxx_flag(fprofile-instr-generate)
      check_c_flag(fcoverage-mapping)
      check_cxx_flag(fcoverage-mapping)
      if(NOT FPROFILE_INSTR_GENERATE_C_FLAG_FOUND OR
         NOT FPROFILE_INSTR_GENERATE_CXX_FLAG_FOUND OR
         NOT FCOVERAGE_MAPPING_C_FLAG_FOUND OR
         NOT FCOVERAGE_MAPPING_CXX_FLAG_FOUND)
        message(FATAL_ERROR "Clang source-based coverage is not supported by this toolchain.")
      endif()
      add_compile_options(-fprofile-instr-generate -fcoverage-mapping)
      add_link_options(-fprofile-instr-generate)
    else()
      check_c_flag(ftest-coverage)
      check_cxx_flag(ftest-coverage)
      if(FTEST_COVERAGE_C_FLAG_FOUND AND FTEST_COVERAGE_CXX_FLAG_FOUND)
        set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -ftest-coverage -fprofile-arcs -fprofile-update=atomic")
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -ftest-coverage -fprofile-arcs -fprofile-update=atomic")
        set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -lgcov -ftest-coverage -fprofile-arcs -fprofile-update=atomic")
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -lgcov -ftest-coverage -fprofile-arcs -fprofile-update=atomic")
      else()
        message(FATAL_ERROR "GCC coverage is not supported by this toolchain.")
      endif()
    endif()
  endif(BRLCAD_ENABLE_COVERAGE)

  if(BRLCAD_ENABLE_STRICT)
    # NOTE: Cannot directly test for -Wno-... flags because GCC
    # intentionally emits no diagnostic, only warning about
    # unrecognized options when other diagnostics are produced.
    # Instead, we must use an indirect test via -Wno-error=...

    # Add the flag that actually turns warnings into errors
    check_c_flag(Werror)
    check_cxx_flag(Werror)

    # Turn pedantic issues into errors also
    # FIXME: need to make sure these are not getting passed to bext
    #    check_c_flag(pedantic-errors)
    #    check_cxx_flag(pedantic-errors)

  endif(BRLCAD_ENABLE_STRICT)

  # End detection of flags intended for BRL-CAD use.  Make sure all variables have
  # their appropriate values written to the cache - otherwise, DiffCache will see
  # differences and update the COUNT file.
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS}" CACHE STRING "C Compiler flags used by all targets" FORCE)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}" CACHE STRING "C++ Compiler flags used by all targets" FORCE)
  set(
    CMAKE_SHARED_LINKER_FLAGS
    "${CMAKE_SHARED_LINKER_FLAGS}"
    CACHE STRING
    "Linker flags used by all shared library targets"
    FORCE
  )
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS}" CACHE STRING "Linker flags used by all exe targets" FORCE)
  mark_as_advanced(CMAKE_C_FLAGS)
  mark_as_advanced(CMAKE_CXX_FLAGS)
  mark_as_advanced(CMAKE_SHARED_LINKER_FLAGS)
  mark_as_advanced(CMAKE_EXE_LINKER_FLAGS)
  if(CMAKE_BUILD_TYPE)
    string(TOUPPER "${CMAKE_BUILD_TYPE}" BUILD_TYPE_UPPER)
    set(
      CMAKE_C_FLAGS_${BUILD_TYPE_UPPER}
      "${CMAKE_C_FLAGS_${BUILD_TYPE_UPPER}}"
      CACHE STRING
      "C Compiler flags used for ${CMAKE_BUILD_TYPE} builds"
      FORCE
    )
    set(
      CMAKE_CXX_FLAGS_${BUILD_TYPE_UPPER}
      "${CMAKE_CXX_FLAGS_${BUILD_TYPE_UPPER}}"
      CACHE STRING
      "C++ Compiler flags used for ${CMAKE_BUILD_TYPE} builds"
      FORCE
    )
    set(
      CMAKE_SHARED_LINKER_FLAGS_${BUILD_TYPE_UPPER}
      "${CMAKE_SHARED_LINKER_FLAGS_${BUILD_TYPE_UPPER}}"
      CACHE STRING
      "Linker flags used for ${CMAKE_BUILD_TYPE} builds"
      FORCE
    )
    set(
      CMAKE_EXE_LINKER_FLAGS_${BUILD_TYPE_UPPER}
      "${CMAKE_EXE_LINKER_FLAGS_${BUILD_TYPE_UPPER}}"
      CACHE STRING
      "Exe linker flags used for ${CMAKE_BUILD_TYPE} builds"
      FORCE
    )
    mark_as_advanced(CMAKE_C_FLAGS_${BUILD_TYPE_UPPER})
    mark_as_advanced(CMAKE_CXX_FLAGS_${BUILD_TYPE_UPPER})
    mark_as_advanced(CMAKE_SHARED_LINKER_FLAGS_${BUILD_TYPE_UPPER})
    mark_as_advanced(CMAKE_EXE_LINKER_FLAGS_${BUILD_TYPE_UPPER})
  endif(CMAKE_BUILD_TYPE)

  # TODO - figure out if this should be integrated above
  check_compiler_flag(C "-Wunused-const-variable" HAVE_C_WUNUSED_CONST_VARIABLE)
else()
  add_compile_definitions(
    _CRT_SECURE_NO_WARNINGS
    _CRT_NONSTDC_NO_WARNINGS
  )
  if(BRLCAD_WARNINGS OR BRLCAD_ENABLE_STRICT)
    # Target shadowing and deprecated API use without enabling the full,
    # currently noisy MSVC level-four warning set.  Keep Microsoft's CRT
    # advisories suppressed so C4996 identifies deprecated project APIs
    # rather than Microsoft's platform-specific alternatives.
    add_compile_definitions(
      BRLCAD_MSVC_DEPRECATION_WARNINGS
    )
    foreach(_brlcad_msvc_warning IN LISTS _brlcad_msvc_warning_flags)
      check_c_flag(${_brlcad_msvc_warning})
      check_cxx_flag(${_brlcad_msvc_warning})
    endforeach()
  endif()
  if(BRLCAD_ENABLE_STRICT)
    foreach(_brlcad_msvc_error IN LISTS _brlcad_msvc_strict_warning_flags)
      check_c_flag(${_brlcad_msvc_error})
      check_cxx_flag(${_brlcad_msvc_error})
    endforeach()
    foreach(_brlcad_msvc_error IN LISTS _brlcad_msvc_cxx_strict_warning_flags)
      check_cxx_flag(${_brlcad_msvc_error})
    endforeach()
  endif()

  # Whether a debug or release build, we want our own code
  # to be usable with a debugger
  add_link_options(/DEBUG)
endif(NOT MSVC)
unset(_brlcad_msvc_warning_flags)
unset(_brlcad_msvc_strict_warning_flags)
unset(_brlcad_msvc_cxx_strict_warning_flags)

if(BRLCAD_LINKER_FAST)
  # If specifically requested, see if we can use a faster linker.  This is not
  # well tested, which is why it's hidden behind a non-publicized variable
  # rather than a proper option.  In particular, lld has a problem with lto
  # when using gcc, which is why we try gold as a fallback.
  include(CheckLinkerFlag)
  check_linker_flag(CXX "-fuse-ld=lld" HAS_LLD)
  if(HAS_LLD)
    add_link_options(
      "$<$<NOT:$<PLATFORM_ID:Darwin>>:-fuse-ld=lld>"
    )
  else()
    check_linker_flag(CXX "-fuse-ld=gold" HAS_GOLD)
    if(HAS_GOLD)
      add_link_options(
	"$<$<NOT:$<PLATFORM_ID:Darwin>>:-fuse-ld=gold>"
      )
    endif()
  endif()
endif()

# *******************************************************************
if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*             Stage 4 of 9 - Check for Libraries          *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)

# While the primary purpose of this section is to identify libraries,
# some of the headers we are looking for are associated with the
# libraries checked here.  In those cases, we will handle the header
# logic here as opposed to separating the header logic from the
# find_package call.

# TODO - need to make LINKOPT vars for anything here that will
# be referenced in a pkgconfig file

# Look for threads (doesn't check for headers)
# Post 3.1 CMake has switched to recommending using an imported target
# and setting a "prefer pthreads" flag - previously we were using the
# CMAKE_THREAD_LIBS_INIT variable
set(THREADS_PREFER_PTHREAD_FLAG TRUE)
set(CMAKE_THREAD_PREFER_PTHREAD TRUE)
find_package(Threads REQUIRED)
# By default, the Threads package doesn't stash any of its values in
# cache.  This is inconvenient for debugging, so we set them ourselves.
set(CMAKE_HP_PTHREADS_INIT ${CMAKE_HP_PTHREADS_INIT} CACHE STRING "Threads")
set(CMAKE_THREAD_LIBS_INIT ${CMAKE_THREAD_LIBS_INIT} CACHE STRING "Threads")
set(CMAKE_USE_PTHREADS_INIT ${CMAKE_USE_PTHREADS_INIT} CACHE STRING "Threads")
set(CMAKE_USE_WIN32_THREADS_INIT ${CMAKE_USE_WIN32_THREADS_INIT} CACHE STRING "Threads")
mark_as_advanced(CMAKE_HP_PTHREADS_INIT)
mark_as_advanced(CMAKE_THREAD_LIBS_INIT)
mark_as_advanced(CMAKE_USE_PTHREADS_INIT)
mark_as_advanced(CMAKE_USE_WIN32_THREADS_INIT)

# Check for the C++ STL library - need to link it explicitly in
# some compilation situations
find_package(STL)

# Check for an MPI library
set(CMAKE_Fortran_COMPILER_LOADED 0 CACHED) # silence find_package(MPI) warning
find_package(MPI COMPONENTS C)

# Check for the daemon function in -lbsd and/or -lc for adrt
brlcad_check_library(BSD bsd daemon)
brlcad_check_library(BSD c daemon)

# Mark X11 as available if it is enabled and we find Xlib.h
if(BRLCAD_ENABLE_X11)
  message("X11 provider ${BRLCAD_X11_PROVIDER_RESOLVED} detected and enabled")
  cmake_push_check_state()
  set(CMAKE_REQUIRED_INCLUDES ${BRLCAD_X11_INCLUDE_DIRS})
  brlcad_include_file("X11/Xfuncproto.h;X11/Xosdefs.h" HAVE_X11_XOSDEFS_H)
  cmake_pop_check_state()
  if(BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
    set(HAVE_X11_XLIB_H 1)
    brlcad_deferred_define("HAVE_X11_XLIB_H 1")
  else()
    if(X11_Xlib_INCLUDE_PATH)
      set(HAVE_X11_XLIB_H 1)
      brlcad_deferred_define("HAVE_X11_XLIB_H 1")
      # message("Defining HAVE_X11_XLIB_H")
    endif(X11_Xlib_INCLUDE_PATH)
    if(X11_Xi_INCLUDE_PATH)
      set(HAVE_X11_EXTENSIONS_XINPUT_H 1)
      brlcad_deferred_define("HAVE_X11_EXTENSIONS_XINPUT_H 1")
      # message("Defining HAVE_X11_EXTENSIONS_XINPUT_H")
    endif(X11_Xi_INCLUDE_PATH)
  endif()
endif(BRLCAD_ENABLE_X11)

# math library
brlcad_check_library(M m cos)

# uuid library
find_package(UUID)
if(UUID_FOUND)
  brlcad_check_library(UUID uuid uuid_generate)
endif(UUID_FOUND)

# network socket library (linux, bsd)
brlcad_check_library(SOCKET socket socket)

# network socket library (haiku, beos)
brlcad_check_library(NETWORK network socket)

# malloc library
brlcad_check_library(MALLOC c mallopt)
brlcad_check_library(MALLOC malloc mallopt)

# dynamic link library
brlcad_check_library(DL dl dlopen)

# Solaris lexer library
brlcad_check_library(SOLARIS_LEXER l yyless)

# Grumble... find_library doesn't find ws2_32.  Until we come up with
# working tests for these, set them by hand
if(WIN32)
  set(COMCTL32_LIBRARY comctl32)
  set(IMM32_LIBRARY imm32)
  # TODO - mged and adrt call this specific OpenGL library out - why doesn't
  # OPENGL_LIBRARIES do the trick?
  set(OPENGL32_LIBRARY opengl32)
  set(PSAPI_LIB psapi)
  set(RPCRT_LIB rpcrt4)
  set(WINSOCK_LIB ws2_32)
  set(WS2_32_LIBRARY ws2_32)
else()
  set(COMCTL32_LIBRARY "")
  set(IMM32_LIBRARY "")
  set(OPENGL32_LIBRARY "")
  set(PSAPI_LIB "")
  set(RPCRT_LIB "")
  set(WINSOCK_LIB "")
  set(WS2_32_LIBRARY "")
endif()

# *******************************************************************
if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*               Stage 5 of 9 - Check for Headers          *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)

# C89 headers: assert.h, ctype.h, errno.h, float.h, limits.h, locale.h,
# math.h, setjmp.h, signal.h, stdarg.h, stddef.h, stdio.h, stdlib.h,
# string.h, time.h

# C95 headers: wchar.h, wctype.h, iso646.h

# C99 headers: complex.h, fenv.h, inttypes.h, stdbool.h, stdint.h,
# tgmath.h

# POSIX.1 headers includes C89, C95, and C99 plus the following:
# aio.h, arpa/inet.h, cpio.h, dirent.h, dlfcn.h, fcntl.h, fmtmsg.h,
# fnmatch.h, ftw.h, glob.h, grp.h, iconv.h, langinfo.h, libgen.h,
# monetary.h, mqueue.h, ndbm.h, net/if.h, netdb.h, netinet/in.h,
# netinet/tcp.h, nl_types.h, poll.h, pthread.h, pwd.h, regex.h,
# sched.h, search.h, semaphore.h, spawn.h, strings.h, stropts.h,
# sys/ipc.h, sys/mman.h, sys/msg.h, sys/resource.h, sys/select.h,
# sys/stat.h, sys/statvfs.h, sys/time.h, sys/timeb.h, sys/times.h,
# sys/types.h, sys/uio.h, sys/un.h, sys/utsname.h, sys/wait.h,
# syslog.h, tar.h, termios.h, trace.h, ucontext.h, ulimit.h, unistd.h,
# utime.h, utmpx.h, wordexp.h

# Because libtclcad, bwish and mged include Tcl headers, we need to define
# STDC_HEADERS here - the Tcl headers do need the definition.  Just
# define it - we require C89, so the test itself is not needed.
brlcad_deferred_define("STDC_HEADERS 1")

# AC_HEADER_SYS_WAIT
brlcad_header_sys_wait()

# dirent.h is POSIX.1, but not present on Windows (grr)
# so we need to check for it.  Register straightforward C header probes in one
# batch; custom and C++ checks stay separate.
_brlcad_include_probe(dirent.h HAVE_DIRENT_H)

_brlcad_include_probe(arpa/inet.h HAVE_ARPA_INET_H)
_brlcad_include_probe(conio.h HAVE_CONIO_H)
_brlcad_include_probe("sys/types.h;dir.h" HAVE_DIR_H)
_brlcad_include_probe(direct.h HAVE_DIRECT_H)
_brlcad_include_probe(dlfcn.h HAVE_DLFCN_H)
_brlcad_include_probe(dslib.h HAVE_DSLIB_H)
_brlcad_include_probe(emmintrin.h HAVE_EMMINTRIN_H)
_brlcad_include_probe(getopt.h HAVE_GETOPT_H)
_brlcad_include_probe(glob.h HAVE_GLOB_H)
_brlcad_include_probe(grp.h HAVE_GRP_H)
_brlcad_include_probe(inttypes.h HAVE_INTTYPES_H)
_brlcad_include_probe(io.h HAVE_IO_H)
_brlcad_include_probe(libgen.h HAVE_LIBGEN_H)
# BRLCAD_INCLUDE_FILE(libproc.h HAVE_LIBPROC_H) - see below
_brlcad_include_probe(mach/host_info.h HAVE_MACH_HOST_INFO_H)
_brlcad_include_probe(mach/mach.h HAVE_MACH_MACH_H)
_brlcad_include_probe(mach/mach_host.h HAVE_MACH_MACH_HOST_H)
_brlcad_include_probe(mach/thread_info.h HAVE_MACH_THREAD_INFO_H)
_brlcad_include_probe(mach/thread_policy.h HAVE_MACH_THREAD_POLICY_H)
_brlcad_include_probe(memory.h HAVE_MEMORY_H)
_brlcad_include_probe("sys/types.h;ndir.h" HAVE_NDIR_H)
_brlcad_include_probe(netdb.h HAVE_NETDB_H)
_brlcad_include_probe(netinet/in.h HAVE_NETINET_IN_H)
_brlcad_include_probe(poll.h HAVE_POLL_H)
_brlcad_include_probe(process.h HAVE_PROCESS_H)
_brlcad_include_probe(pthread.h HAVE_PTHREAD_H)
_brlcad_include_probe(pthread_np.h HAVE_PTHREAD_NP_H)
_brlcad_include_probe(pwd.h HAVE_PWD_H)
_brlcad_include_probe(sched.h HAVE_SCHED_H)
_brlcad_include_probe(sgtty.h HAVE_SGTTY_H)
_brlcad_include_probe(signal.h HAVE_SIGNAL_H)
_brlcad_include_probe(stdint.h HAVE_STDINT_H)
_brlcad_include_probe(stdlib.h HAVE_STDLIB_H)
_brlcad_include_probe(string.h HAVE_STRING_H)
_brlcad_include_probe(strings.h HAVE_STRINGS_H)
_brlcad_include_probe(strsafe.h HAVE_STRSAFE_H)

# FIXME: fails freebsd due to non-encapsulated header (__BEGIN_DECLS undecl)
_brlcad_include_probe(sys/cpuset.h HAVE_SYS_CPUSET_H)

_brlcad_include_probe("sys/types.h;sys/dir.h" HAVE_SYS_DIR_H)
_brlcad_include_probe(sys/file.h HAVE_SYS_FILE_H)
_brlcad_include_probe(sys/ioctl.h HAVE_SYS_IOCTL_H)
_brlcad_include_probe(sys/ioctl_compat.h HAVE_SYS_IOCTL_COMPAT_H)
_brlcad_include_probe(sys/ipc.h HAVE_SYS_IPC_H)
_brlcad_include_probe(sys/kinfo.h HAVE_SYS_KINFO_H)
_brlcad_include_probe(sys/machd.h HAVE_SYS_MACHD_H)
_brlcad_include_probe(sys/mman.h HAVE_SYS_MMAN_H)
_brlcad_include_probe(sys/mount.h HAVE_SYS_MOUNT_H)
_brlcad_include_probe("sys/types.h;sys/ndir.h" HAVE_SYS_NDIR_H)
_brlcad_include_probe(sys/param.h HAVE_SYS_PARAM_H)
_brlcad_include_probe(sys/prctl.h HAVE_SYS_PRCTL_H)
_brlcad_include_probe(sys/resource.h HAVE_SYS_RESOURCE_H)
_brlcad_include_probe(sys/sched.h HAVE_SYS_SCHED_H)
_brlcad_include_probe(sys/select.h HAVE_SYS_SELECT_H)
_brlcad_include_probe(sys/shm.h HAVE_SYS_SHM_H)
_brlcad_include_probe(sys/signal.h HAVE_SYS_SIGNAL_H)
_brlcad_include_probe(sys/socket.h HAVE_SYS_SOCKET_H)
_brlcad_include_probe(sys/stat.h HAVE_SYS_STAT_H)
_brlcad_include_probe(sys/syscall.h HAVE_SYS_SYSCALL_H)
_brlcad_include_probe(sys/sysinfo.h HAVE_SYS_SYSINFO_H)
_brlcad_include_probe(sys/sysmp.h HAVE_SYS_SYSMP_H)
_brlcad_include_probe(sys/time.h HAVE_SYS_TIME_H)
_brlcad_include_probe(sys/times.h HAVE_SYS_TIMES_H)
_brlcad_include_probe(sys/types.h HAVE_SYS_TYPES_H)
_brlcad_include_probe(sys/uio.h HAVE_SYS_UIO_H)
_brlcad_include_probe(sys/un.h HAVE_SYS_UN_H)
_brlcad_include_probe(sys/user.h HAVE_SYS_USER_H)
_brlcad_include_probe(sys/utsname.h HAVE_SYS_UTSNAME_H)
_brlcad_include_probe(sys/wait.h HAVE_SYS_WAIT_H)
_brlcad_include_probe(syslog.h HAVE_SYSLOG_H)
_brlcad_include_probe(ulocks.h HAVE_ULOCKS_H)
_brlcad_include_probe(uuid.h HAVE_UUID_H) # for uuid_generate() on BSD
_brlcad_include_probe(unistd.h HAVE_UNISTD_H)
_brlcad_include_probe(uuid/uuid.h HAVE_UUID_UUID_H) # for uuid_generate() on Mac & Linux

_brlcad_include_probe(windows.h HAVE_WINDOWS_H)
_brlcad_include_probe(winsock2.h HAVE_WINSOCK2_H)
_brlcad_include_probe("winsock2.h;ws2tcpip.h" HAVE_WS2TCPIP_H)

# custom sys/sysctl.h test due to BSDisms when compiling
_brlcad_srccompile_probe(HAVE_SYS_SYSCTL_H
  "typedef void *rusage_info_t;\ntypedef unsigned char u_char;\ntypedef unsigned int u_int;\ntypedef unsigned long u_long;\ntypedef unsigned short u_short;\n#define SOCK_MAXADDRLEN 255\n#include <sys/types.h>\n#include <sys/sysctl.h>\nint main(void) { return 0; }"
  SRCCOMPILE_HDR
)

# custom libproc.h test due to BSDisms when compiling
_brlcad_srccompile_probe(HAVE_LIBPROC_H
  "typedef void *rusage_info_t;\ntypedef unsigned char u_char;\ntypedef unsigned int u_int;\ntypedef unsigned long u_long;\ntypedef unsigned short u_short;\n#define SOCK_MAXADDRLEN 255\n#include <sys/types.h>\n#include <libproc.h>\nint main(void) { return 0; }"
  SRCCOMPILE_HDR
)

# Resolve the header source-compile probes now: HAVE_SYS_SYSCTL_H feeds the
# standard-header cppflags used by later function probes, so it must be set
# before the function-checking stage.
_brlcad_run_probe_batch(SRCCOMPILE_HDR)

_brlcad_include_probe(termios.h HAVE_TERMIOS_H)
_brlcad_include_probe(termio.h HAVE_TERMIO_H)

_brlcad_run_probe_batch(INCLUDE_PROBE C_FLAGS "${C_STANDARD_FLAGS}")

# Probe the operations needed by the legacy terminal backends, not just
# headers that may contain only forward declarations.
_brlcad_srccompile_probe(HAVE_WORKING_TERMIO [=[
#include <termio.h>
#include <sys/ioctl.h>
int main(void)
{
    struct termio state = {0};
    state.c_lflag &= ~(ECHO | ICANON | ISIG);
    state.c_cc[VMIN] = 1;
    state.c_cc[VTIME] = 0;
    (void)&ioctl;
    return ioctl(0, TCGETA, &state) + ioctl(0, TCSETA, &state);
}
]=] SRCCOMPILE_TERMINAL)
cmake_push_check_state()
if(HAVE_SYS_IOCTL_COMPAT_H)
  list(APPEND CMAKE_REQUIRED_DEFINITIONS "-DHAVE_SYS_IOCTL_COMPAT_H=1")
endif()
_brlcad_srccompile_probe(HAVE_WORKING_SGTTY [=[
#if defined(HAVE_SYS_IOCTL_COMPAT_H)
#  if defined(__FreeBSD__) && !defined(COMPAT_43TTY)
#    define COMPAT_43TTY 1
#  endif
#  include <sys/ioctl_compat.h>
#endif
#include <sgtty.h>
#include <sys/ioctl.h>
int main(void)
{
    struct sgttyb state = {0};
    state.sg_flags = (state.sg_flags & ~ECHO) | CBREAK | RAW;
    (void)&ioctl;
    return ioctl(0, TIOCGETP, &state) + ioctl(0, TIOCSETP, &state);
}
]=] SRCCOMPILE_TERMINAL)
cmake_pop_check_state()
_brlcad_run_probe_batch(SRCCOMPILE_TERMINAL C_FLAGS "${C_STANDARD_FLAGS}")

# Preserve the legacy thread backend when POSIX threads are unavailable.
find_library(SOLARIS_THREAD_LIBRARY NAMES thread)
mark_as_advanced(SOLARIS_THREAD_LIBRARY)
cmake_push_check_state()
if(SOLARIS_THREAD_LIBRARY)
  list(APPEND CMAKE_REQUIRED_LIBRARIES "${SOLARIS_THREAD_LIBRARY}")
endif()
check_c_source_compiles([=[
#include <thread.h>
#include <synch.h>
static void *thread_test(void *arg) { return arg; }
int main(void)
{
    thread_t thread;
    mutex_t mutex = DEFAULTMUTEX;
    (void)&thr_setconcurrency;
    (void)&thr_create;
    (void)&thr_join;
    (void)&mutex_init;
    (void)&mutex_lock;
    (void)&mutex_unlock;
    (void)&mutex_destroy;
    int status = thr_setconcurrency(1);
    status += thr_create(0, 0, thread_test, 0, 0, &thread);
    status += thr_join(thread, 0, 0);
    status += mutex_init(&mutex, USYNC_THREAD, 0);
    status += mutex_lock(&mutex);
    status += mutex_unlock(&mutex);
    status += mutex_destroy(&mutex);
    return status;
}
]=] HAVE_SOLARIS_THREADS)
cmake_pop_check_state()
if(HAVE_SOLARIS_THREADS)
  brlcad_deferred_define("HAVE_SOLARIS_THREADS 1")
endif()

# C++
brlcad_include_file_cxx(istream HAVE_ISTREAM)
brlcad_include_file_cxx(limits HAVE_LIMITS)

# Other special-case tests that need custom macros
brlcad_check_basename()
brlcad_check_dirname()

# may have the header, but ensure it works in pedantic mode (gcc bug)
if(HAVE_EMMINTRIN_H)
  check_c_source_compiles("#include <emmintrin.h>\nint main(void) { return 0; }" HAVE_EMMINTRIN)
  if(HAVE_EMMINTRIN)
    brlcad_deferred_define("HAVE_EMMINTRIN 1")
  endif(HAVE_EMMINTRIN)
endif(HAVE_EMMINTRIN_H)

# *******************************************************************
if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*          Stage 6 of 9 - Check for Types/Structures      *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)

_brlcad_struct_probe(STRUCT "struct stat" MEMBER st_blksize HEADER sys/stat.h VAR STRUCT_STAT_ST_BLKSIZE)
_brlcad_struct_probe(STRUCT "struct stat" MEMBER st_blocks HEADER sys/stat.h VAR STRUCT_STAT_ST_BLOCKS)
_brlcad_struct_probe(STRUCT "struct stat" MEMBER st_rdev HEADER sys/stat.h VAR STRUCT_STAT_ST_RDEV)
_brlcad_struct_probe(STRUCT "struct rusage" MEMBER ru_maxrss HEADER sys/resource.h VAR STRUCT_RUSAGE_RU_MAXRSS)
_brlcad_run_probe_batch(STRUCT_PROBE C_FLAGS "${C_STANDARD_FLAGS}")

# timespec can come in through sys/select.h
if(HAVE_SYS_SELECT_H)
  brlcad_struct_member("struct timespec" tv_sec sys/select.h STRUCT_TIMESPEC)
endif(HAVE_SYS_SELECT_H)

# socklen_t
brlcad_type_size("socklen_t" "")
if(NOT HAVE_SOCKLEN_T)
  brlcad_type_size("socklen_t" "sys/types.h")
  if(NOT HAVE_SOCKLEN_T)
    brlcad_type_size("socklen_t" "sys/socket.h")
  endif(NOT HAVE_SOCKLEN_T)
endif(NOT HAVE_SOCKLEN_T)
if(HAVE_WS2TCPIP_H AND NOT HAVE_SOCKLEN_T)
  brlcad_type_size("socklen_t" "winsock2.h;ws2tcpip.h")
endif()

# FIXME: false negative on barebones linux
brlcad_type_size("cpu_set_t" "sched.h")

brlcad_type_size("gid_t" "")
if(NOT HAVE_GID_T)
  brlcad_type_size("gid_t" "sys/types.h")
endif()
brlcad_type_size("int" "")
brlcad_type_size("intptr_t" "stdint.h")
brlcad_type_size("long" "")
brlcad_type_size("long long" "")
brlcad_type_size("mode_t" "")
if(NOT HAVE_MODE_T)
  brlcad_type_size("mode_t" "sys/types.h;sys/stat.h")
endif()
brlcad_type_size("off_t" "")
brlcad_type_size("pid_t" "")
if(NOT HAVE_PID_T)
  brlcad_type_size("pid_t" "sys/types.h")
endif()
brlcad_type_size("ptrdiff_t" "")
brlcad_type_size("size_t" "")
brlcad_type_size("ssize_t" "")
brlcad_type_size("uid_t" "")
if(NOT HAVE_UID_T)
  brlcad_type_size("uid_t" "sys/types.h")
endif()
brlcad_type_size("uint64_t" "")
brlcad_type_size("uintptr_t" "")
brlcad_deferred_define("SIZEOF_VOID_P ${CMAKE_SIZEOF_VOID_P}")

# see if compile settings disable historic unsigned bsd types.
# typically disabled on posix conformant systems.
brlcad_type_size("u_char" "sys/types.h")
brlcad_type_size("u_int" "sys/types.h")
brlcad_type_size("u_long" "sys/types.h")
brlcad_type_size("u_short" "sys/types.h")
if(HAVE_U_CHAR AND HAVE_U_INT AND HAVE_U_LONG AND HAVE_U_SHORT)
  brlcad_deferred_define("HAVE_U_TYPES 1")
endif(HAVE_U_CHAR AND HAVE_U_INT AND HAVE_U_LONG AND HAVE_U_SHORT)

# If we have an off_t that's too small, we'll need to deal with that in order to
# support large files successfully.
if(CMAKE_SIZEOF_VOID_P AND HAVE_OFF_T)
  if(${CMAKE_SIZEOF_VOID_P} GREATER ${HAVE_OFF_T})
    if(NOT DEFINED OFF_T_SIZE_MISMATCH)
      message("Note: platform void pointer size (${CMAKE_SIZEOF_VOID_P}) is greater than off_t size (${HAVE_OFF_T})")
    endif(NOT DEFINED OFF_T_SIZE_MISMATCH)
    brlcad_deferred_define("OFF_T_SIZE_MISMATCH 1")
    set(OFF_T_SIZE_MISMATCH 1 CACHE INTERNAL "Have off_t that is too small for platform.")
  endif(${CMAKE_SIZEOF_VOID_P} GREATER ${HAVE_OFF_T})
  if(CMAKE_WORD_SIZE STREQUAL "64BIT")
    brlcad_deferred_define("HAVE_OFF_T_64BIT 1")
  endif(CMAKE_WORD_SIZE STREQUAL "64BIT")
endif(CMAKE_SIZEOF_VOID_P AND HAVE_OFF_T)

# see if we have a TLS intrinsic, first check C++11 compliance
check_cxx_source_compiles("static thread_local int i = 0; int main(void) { return i; }" HAVE_THREAD_LOCAL)
if(HAVE_THREAD_LOCAL)
  brlcad_deferred_define("HAVE_THREAD_LOCAL 1")
else(HAVE_THREAD_LOCAL)
  # try GCC except Mac OS X
  include(CheckCXXSourceRuns)
  check_cxx_source_runs("static __thread int i = 0; int main(void) { return i; }" HAVE___THREAD)
  if(HAVE___THREAD)
    brlcad_deferred_define("HAVE___THREAD 1")
  else(HAVE___THREAD)
    # try Windows
    check_cxx_source_compiles(
      "static __declspec(thread) int i = 0; int main(void) { return i; }"
      HAVE___DECLSPEC_THREAD
    )
    if(HAVE___DECLSPEC_THREAD)
      brlcad_deferred_define("HAVE___DECLSPEC_THREAD 1")
    endif(HAVE___DECLSPEC_THREAD)
  endif(HAVE___THREAD)
endif(HAVE_THREAD_LOCAL)

# see if the compiler supports %z as a size_t print width specifier
brlcad_check_percent_z()

# see if the compiler supports [static] array hints
brlcad_check_static_arrays()

# see if we have a TLS intrinsic, first check C++11 compliance
check_cxx_source_compiles("static thread_local int i = 0; int main(void) { return i; }" HAVE_THREAD_LOCAL)

# *******************************************************************
if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*              Stage 7 of 9 - Check for Functions         *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)

include(CheckSymbolExists)

_brlcad_func_probe(FUNC XQueryExtension VAR HAVE_XQUERYEXTENSION)
_brlcad_func_probe(FUNC _putenv VAR HAVE__PUTENV)
_brlcad_func_probe(FUNC _putenv_s VAR HAVE__PUTENV_S)
_brlcad_func_probe(FUNC _splitpath VAR HAVE__SPLITPATH)
_brlcad_func_probe(FUNC _strtoi64 VAR HAVE__STRTOI64)
_brlcad_func_probe(FUNC alarm VAR HAVE_ALARM)
_brlcad_func_probe(FUNC asinh VAR HAVE_ASINH LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC confstr VAR HAVE_CONFSTR) # darwin/mac/linux
_brlcad_func_probe(FUNC dlopen VAR HAVE_DLOPEN)
_brlcad_func_probe(FUNC dladdr VAR HAVE_DLADDR)
_brlcad_func_probe(FUNC drand48 VAR HAVE_DRAND48)
_brlcad_func_probe(FUNC fchmod VAR HAVE_FCHMOD)
_brlcad_func_probe(FUNC fdopen VAR HAVE_FDOPEN)
_brlcad_func_probe(FUNC fmax VAR HAVE_FMAX LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC fmemopen VAR HAVE_FMEMOPEN)
_brlcad_func_probe(FUNC fork VAR HAVE_FORK)
_brlcad_func_probe(FUNC fseeko VAR HAVE_FSEEKO) # implies ftello
_brlcad_func_probe(FUNC fsync VAR HAVE_FSYNC)
_brlcad_func_probe(FUNC funopen VAR HAVE_FUNOPEN)
_brlcad_func_probe(FUNC get_nprocs VAR HAVE_GET_NPROCS)
_brlcad_func_probe(FUNC getcwd VAR HAVE_GETCWD)
_brlcad_func_probe(FUNC getegid VAR HAVE_GETEGID)
_brlcad_func_probe(FUNC getenv_s VAR HAVE_GETENV_S)
_brlcad_func_probe(FUNC geteuid VAR HAVE_GETEUID)
if(HAVE_WS2TCPIP_H)
  set(
    gethostname_decl_test
    "#include <winsock2.h>\n#include <ws2tcpip.h>\nint main(void) { char name[256] = {0}; return gethostname(name, sizeof(name)); }"
  )
  brlcad_function_exists(
    gethostname
    DECL_TEST_SRCS gethostname_decl_test
    REQUIRED_LIBS ${WINSOCK_LIB}
  )
else()
  _brlcad_func_probe(FUNC gethostname VAR HAVE_GETHOSTNAME)
endif()
_brlcad_func_probe(FUNC getloadavg VAR HAVE_GETLOADAVG)
_brlcad_func_probe(FUNC getopt_long VAR HAVE_GETOPT_LONG)
_brlcad_func_probe(FUNC getpid VAR HAVE_GETPID)
_brlcad_func_probe(FUNC getprogname VAR HAVE_GETPROGNAME)
_brlcad_func_probe(FUNC getrusage VAR HAVE_GETRUSAGE)
_brlcad_func_probe(FUNC gettimeofday VAR HAVE_GETTIMEOFDAY)
_brlcad_func_probe(FUNC htonl VAR HAVE_HTONL)
_brlcad_func_probe(FUNC htonll VAR HAVE_HTONLL)
_brlcad_func_probe(FUNC hypot VAR HAVE_HYPOT LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC isascii VAR HAVE_ISASCII)
_brlcad_func_probe(FUNC logb VAR HAVE_LOGB LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC lrand48 VAR HAVE_LRAND48)
_brlcad_func_probe(FUNC lseek VAR HAVE_LSEEK)
_brlcad_func_probe(FUNC lstat VAR HAVE_LSTAT)
_brlcad_func_probe(FUNC mkstemp VAR HAVE_MKSTEMP)
_brlcad_func_probe(FUNC modff VAR HAVE_MODFF LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC nextafter VAR HAVE_NEXTAFTER LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC nextafterf VAR HAVE_NEXTAFTERF LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC nextafterl VAR HAVE_NEXTAFTERL LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC ntohll VAR HAVE_NTOHLL)
_brlcad_func_probe(FUNC pipe VAR HAVE_PIPE)
_brlcad_func_probe(FUNC _pipe VAR HAVE__PIPE)
_brlcad_func_probe(FUNC pclose VAR HAVE_PCLOSE)
_brlcad_func_probe(FUNC popen VAR HAVE_POPEN)
_brlcad_func_probe(FUNC posix_memalign VAR HAVE_POSIX_MEMALIGN) # IEEE Std 1003.1-2001
_brlcad_func_probe(FUNC proc_pidpath VAR HAVE_PROC_PIDPATH) # Mac OS X
_brlcad_func_probe(FUNC program_invocation_name VAR HAVE_PROGRAM_INVOCATION_NAME)
_brlcad_func_probe(FUNC putenv VAR HAVE_PUTENV)
_brlcad_func_probe(FUNC random VAR HAVE_RANDOM)
_brlcad_func_probe(FUNC realpath VAR HAVE_REALPATH)
_brlcad_func_probe(FUNC rint VAR HAVE_RINT LIBS ${M_LIBRARY})
_brlcad_func_probe(FUNC select VAR HAVE_SELECT LIBS ${SOCKET_LIBRARY} ${WINSOCK_LIB})
_brlcad_func_probe(FUNC setenv VAR HAVE_SETENV)
_brlcad_func_probe(FUNC setpgid VAR HAVE_SETPGID)
_brlcad_func_probe(FUNC setpgrp VAR HAVE_SETPGRP)
_brlcad_func_probe(FUNC setpriority VAR HAVE_SETPRIORITY)
_brlcad_func_probe(FUNC setsid VAR HAVE_SETSID)
_brlcad_func_probe(FUNC shmat VAR HAVE_SHMAT)
_brlcad_func_probe(FUNC shmctl VAR HAVE_SHMCTL)
_brlcad_func_probe(FUNC shmdt VAR HAVE_SHMDT)
_brlcad_func_probe(FUNC shmget VAR HAVE_SHMGET)
_brlcad_func_probe(FUNC srand48 VAR HAVE_SRAND48)
_brlcad_func_probe(FUNC strcasecmp VAR HAVE_STRCASECMP)
_brlcad_func_probe(FUNC strdup VAR HAVE_STRDUP)
_brlcad_func_probe(FUNC strlcat VAR HAVE_STRLCAT)
_brlcad_func_probe(FUNC strlcpy VAR HAVE_STRLCPY)
_brlcad_func_probe(FUNC strncasecmp VAR HAVE_STRNCASECMP)
_brlcad_func_probe(FUNC strtoll VAR HAVE_STRTOLL)
_brlcad_func_probe(FUNC sync VAR HAVE_SYNC)
_brlcad_func_probe(FUNC syscall VAR HAVE_SYSCALL)
_brlcad_func_probe(FUNC sysctl VAR HAVE_SYSCTL)
_brlcad_func_probe(FUNC sysmp VAR HAVE_SYSMP)
_brlcad_func_probe(FUNC time VAR HAVE_TIME)
_brlcad_func_probe(FUNC toascii VAR HAVE_TOASCII)
_brlcad_func_probe(FUNC tzset VAR HAVE_TZSET)
_brlcad_func_probe(FUNC uname VAR HAVE_UNAME)
_brlcad_func_probe(FUNC vfork VAR HAVE_VFORK)
_brlcad_func_probe(FUNC wait VAR HAVE_WAIT)
_brlcad_func_probe(FUNC writev VAR HAVE_WRITEV)

# We may want access to some POSIX functions even when compiling in strict
# mode, if they are present. For those cases, we need to record the DECL
# test result.
_brlcad_func_probe(FUNC kill VAR HAVE_KILL)
_brlcad_func_probe(FUNC fileno VAR HAVE_FILENO)

# test for daemon(), which is deprecated on Mac OS X 10.5+
_brlcad_func_probe(FUNC daemon VAR HAVE_DAEMON)

# sysconf may not always define everything we want on various
# systems - do some extra checks
_brlcad_func_probe(FUNC sysconf VAR HAVE_SYSCONF)

_brlcad_run_probe_batch(FUNC_EXISTS)

# C11 interfaces may be macros, intrinsics, or inline wrappers rather than
# standalone link symbols.  Test real calls with their standard headers.
set(
  FPCLASSIFY_C_SOURCE
  [[
#include <math.h>
int main(void) { return fpclassify(0.0) == FP_ZERO ? 0 : 1; }
]]
)
set(
  ISINF_C_SOURCE
  [[
#include <math.h>
int main(void) { return isinf(HUGE_VAL) ? 0 : 1; }
]]
)
set(
  ISNAN_C_SOURCE
  [[
#include <math.h>
int main(void) { return isnan(NAN) ? 0 : 1; }
]]
)
set(
  SNPRINTF_C_SOURCE
  [[
#include <stdio.h>
int main(void) { char buffer[2]; return snprintf(buffer, sizeof(buffer), "%s", "") < 0; }
]]
)
set(
  VSNPRINTF_C_SOURCE
  [[
#include <stdarg.h>
#include <stdio.h>
static int format(char *buffer, size_t size, const char *fmt, ...)
{
  int ret;
  va_list args;
  va_start(args, fmt);
  ret = vsnprintf(buffer, size, fmt, args);
  va_end(args);
  return ret;
}
int main(void) { char buffer[2]; return format(buffer, sizeof(buffer), "%s", "") < 0; }
]]
)
set(
  VSSCANF_C_SOURCE
  [[
#include <stdarg.h>
#include <stdio.h>
static int scan(const char *text, const char *fmt, ...)
{
  int ret;
  va_list args;
  va_start(args, fmt);
  ret = vsscanf(text, fmt, args);
  va_end(args);
  return ret;
}
int main(void) { int value = 0; return scan("1", "%d", &value) != 1; }
]]
)
cmake_push_check_state()
set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} ${C_STANDARD_FLAGS}")
set(CMAKE_REQUIRED_LIBRARIES ${M_LIBRARY})
foreach(_c11_interface FPCLASSIFY ISINF ISNAN SNPRINTF VSNPRINTF VSSCANF)
  check_c_source_compiles("${${_c11_interface}_C_SOURCE}" ${_c11_interface}_C_COMPILES)
  set(
    HAVE_${_c11_interface}
    ${${_c11_interface}_C_COMPILES}
    CACHE BOOL
    "Have usable ${_c11_interface}"
    FORCE
  )
  set(
    HAVE_DECL_${_c11_interface}
    ${${_c11_interface}_C_COMPILES}
    CACHE BOOL
    "Have declaration for ${_c11_interface}"
    FORCE
  )
  mark_as_advanced(HAVE_${_c11_interface} HAVE_DECL_${_c11_interface})
  if(${_c11_interface}_C_COMPILES)
    brlcad_deferred_define("HAVE_${_c11_interface} 1")
    brlcad_deferred_define("HAVE_DECL_${_c11_interface} 1")
  endif()
endforeach()
cmake_pop_check_state()
unset(_c11_interface)

if(BRLCAD_ENABLE_PARALLEL_CONFIG_PROBES)
    standard_header_cppflags(_decl_hdr_flags)
    set(_decl_src_dir "${CMAKE_BINARY_DIR}/CMakeTmp/FUNC_DECL_sources")
    file(MAKE_DIRECTORY "${_decl_src_dir}")
    get_property(_func_batch_vars GLOBAL PROPERTY "BRLCAD_PROBE_BATCH_FUNC_EXISTS")
    foreach(_fvar IN LISTS _func_batch_vars)
      if(${_fvar})
        string(REGEX REPLACE "^HAVE_" "" _func_uc "${_fvar}")
        string(TOLOWER "${_func_uc}" _func_lc)
        get_property(_func_libs GLOBAL PROPERTY "BRLCAD_PROBE_FUNC_EXISTS_${_fvar}_LIBS")
        get_property(_func_includes GLOBAL PROPERTY "BRLCAD_PROBE_FUNC_EXISTS_${_fvar}_INCLUDES")
        get_property(_func_defs GLOBAL PROPERTY "BRLCAD_PROBE_FUNC_EXISTS_${_fvar}_DEFINITIONS")
        get_property(_func_flags GLOBAL PROPERTY "BRLCAD_PROBE_FUNC_EXISTS_${_fvar}_FLAGS")
        set(_decl_defs ${_func_defs})
        if(_decl_hdr_flags)
          separate_arguments(_decl_hdr_def_list NATIVE_COMMAND "${_decl_hdr_flags}")
          list(APPEND _decl_defs ${_decl_hdr_def_list})
        endif()
        list(REMOVE_DUPLICATES _decl_defs)
        file(WRITE "${_decl_src_dir}/HAVE_DECL_${_func_uc}.c"
          "${standard_header_template}\nint main(void) { (void)${_func_lc}; return 0; }\n"
        )
        if(_func_libs)
          _brlcad_register_probe(
            BATCH FUNC_DECL
            VAR "HAVE_DECL_${_func_uc}"
            LIBS ${_func_libs}
            INCLUDES ${_func_includes}
            DEFINITIONS ${_decl_defs}
            FLAGS ${_func_flags}
          )
        else()
          _brlcad_register_probe(
            BATCH FUNC_DECL
            VAR "HAVE_DECL_${_func_uc}"
            INCLUDES ${_func_includes}
            DEFINITIONS ${_decl_defs}
            FLAGS ${_func_flags}
          )
        endif()
      endif()
    endforeach()
    unset(_fvar)
    unset(_func_uc)
    unset(_func_lc)
    unset(_func_libs)
    unset(_func_includes)
    unset(_func_defs)
    unset(_func_flags)
    unset(_decl_defs)
    unset(_decl_hdr_def_list)
    unset(_decl_src_dir)
    _brlcad_run_probe_batch(FUNC_DECL C_FLAGS "${C_STANDARD_FLAGS}")
    get_property(_decl_batch_vars GLOBAL PROPERTY "BRLCAD_PROBE_BATCH_FUNC_DECL")
    foreach(_dvar IN LISTS _decl_batch_vars)
      set(${_dvar} "${${_dvar}}" CACHE BOOL "Cache decl test result" FORCE)
      mark_as_advanced(${_dvar})
    endforeach()
    unset(_dvar)
    unset(_decl_batch_vars)
    unset(_decl_hdr_flags)
    unset(_func_batch_vars)
endif()

# On native Windows, pipe() is provided by the generated compatibility section
# as a binary-mode wrapper around the probed _pipe() CRT function.
if(WIN32 AND NOT MINGW AND NOT CYGWIN AND NOT HAVE_PIPE AND HAVE__PIPE)
  set(HAVE_PIPE 1 CACHE INTERNAL "pipe available via _pipe compatibility wrapper")
  if(CONFIG_H_FILE)
    brlcad_deferred_define("HAVE_PIPE 1")
  endif()
endif()

if(WIN32 AND NOT MINGW AND NOT CYGWIN AND NOT HAVE_PUTENV AND HAVE__PUTENV)
  set(HAVE_PUTENV 1 CACHE INTERNAL "putenv available via _putenv compatibility alias")
  if(CONFIG_H_FILE)
    brlcad_deferred_define("HAVE_PUTENV 1")
  endif()
endif()

# ALLOCA test - based on AC_FUNC_ALLOCA
brlcad_alloca()

if(HAVE_DAEMON)
  check_c_source_compiles(
    "#include <stdlib.h>\nint main(void) { (void)daemon; return 0; }"
    HAVE_WORKING_DAEMON_FUNCTION
  )
  if(HAVE_WORKING_DAEMON_FUNCTION)
    brlcad_deferred_define("HAVE_WORKING_DAEMON_FUNCTION 1")
  endif(HAVE_WORKING_DAEMON_FUNCTION)
endif(HAVE_DAEMON)

if(HAVE_SYSCONF)
  check_c_source_compiles(
    "#include <unistd.h>\nint main(void) { (void)sysconf(_SC_AVPHYS_PAGES); return 0; }"
    HAVE_SYSCONF_AVPHYS
  )
  if(HAVE_SYSCONF_AVPHYS)
    brlcad_deferred_define("HAVE_SYSCONF_AVPHYS 1")
  endif(HAVE_SYSCONF_AVPHYS)
endif(HAVE_SYSCONF)

# ntohll and htonll may be harder to spot - do some extra tests
if("${HAVE_NTOHLL}" STREQUAL "")
  check_symbol_exists(ntohll "sys/_endian.h" HAVE_NTOHLL_SYS__ENDIAN)
  if(HAVE_NTOHLL_SYS__ENDIAN)
    set(HAVE_NTOHLL 1 CACHE INTERNAL "Have function NTOHLL")
    brlcad_deferred_define("HAVE_NTOHLL 1")
  endif(HAVE_NTOHLL_SYS__ENDIAN)
endif("${HAVE_NTOHLL}" STREQUAL "")
if("${HAVE_HTONLL}" STREQUAL "")
  check_symbol_exists(htonll "sys/_endian.h" HAVE_HTONLL_SYS__ENDIAN)
  if(HAVE_HTONLL_SYS__ENDIAN)
    set(HAVE_HTONLL 1 CACHE INTERNAL "Have function HTONLL")
    brlcad_deferred_define("HAVE_HTONLL 1")
  endif(HAVE_HTONLL_SYS__ENDIAN)
endif("${HAVE_HTONLL}" STREQUAL "")

# Test for _snprintf() if we don't have snprintf
if(NOT HAVE_SNPRINTF)
  brlcad_function_exists(_snprintf)
  if(HAVE__SNPRINTF)
    config_h_append(BRLCAD "#define snprintf _snprintf\n")
  endif(HAVE__SNPRINTF)
endif(NOT HAVE_SNPRINTF)

if(HAVE_REALPATH AND NOT HAVE_WORKING_REALPATH)
  check_c_source_runs(
    "#include<limits.h>\n#include <stdlib.h>\nint main(void) { char dir[PATH_MAX]; const char *d = \"/tmp/REALPATH_TEST_PATH\"; d = (const char *)realpath(d, dir); return 0; }"
    HAVE_WORKING_REALPATH
  )
endif(HAVE_REALPATH AND NOT HAVE_WORKING_REALPATH)
if(HAVE_WORKING_REALPATH)
  brlcad_deferred_define("HAVE_WORKING_REALPATH 1")
endif(HAVE_WORKING_REALPATH)

cmake_push_check_state()
set(CMAKE_REQUIRED_FLAGS "${CMAKE_REQUIRED_FLAGS} ${C_STANDARD_FLAGS}")
_brlcad_srccompile_probe(HAVE_WORKING_STRTOK_R_FUNCTION
  "#include <string.h>\nint main(void) { char text[] = \"a b\"; char *state = NULL; char *(*tokenize)(char *, const char *, char **) = strtok_r; return tokenize(text, \" \", &state) == NULL; }"
  SRCCOMPILE_FUNC
)
_brlcad_run_probe_batch(SRCCOMPILE_FUNC)
cmake_pop_check_state()

# Entropy interfaces may be linkable even when the selected POSIX profile
# hides their declarations.  Preserve both results and retry hidden
# declarations with the libc-supported extension profile used only by
# secure_random.c.  Undeclared symbols are not used: an implicit declaration
# does not establish the interface's ABI.
macro(_brlcad_secure_random_probe _srp_function _srp_decl_source)
  string(TOUPPER "${_srp_function}" _srp_function_uc)

  cmake_push_check_state(RESET)
  set(CMAKE_REQUIRED_FLAGS "${C_STANDARD_FLAGS}")
  check_function_exists(${_srp_function} HAVE_LINKABLE_${_srp_function_uc})
  check_c_source_compiles(
    "${_srp_decl_source}"
    HAVE_DECL_${_srp_function_uc}
  )
  cmake_pop_check_state()

  set(
    HAVE_${_srp_function_uc}
    ${HAVE_LINKABLE_${_srp_function_uc}}
    CACHE BOOL "Have function ${_srp_function}" FORCE
  )
  mark_as_advanced(
    HAVE_${_srp_function_uc}
    HAVE_DECL_${_srp_function_uc}
    HAVE_LINKABLE_${_srp_function_uc}
  )

  if(HAVE_${_srp_function_uc} AND NOT HAVE_DECL_${_srp_function_uc})
    cmake_push_check_state(RESET)
    set(CMAKE_REQUIRED_FLAGS "${C_STANDARD_FLAGS}")
    set(CMAKE_REQUIRED_DEFINITIONS -D_DEFAULT_SOURCE=1)
    check_c_source_compiles(
      "${_srp_decl_source}"
      HAVE_DECL_${_srp_function_uc}_WITH_DEFAULT_SOURCE
    )
    cmake_pop_check_state()
    mark_as_advanced(HAVE_DECL_${_srp_function_uc}_WITH_DEFAULT_SOURCE)
  endif()

  if(HAVE_${_srp_function_uc})
    brlcad_deferred_define("HAVE_${_srp_function_uc} 1")
  endif()
  if(HAVE_DECL_${_srp_function_uc})
    brlcad_deferred_define("HAVE_DECL_${_srp_function_uc} 1")
  endif()
  if(HAVE_${_srp_function_uc} AND
      (HAVE_DECL_${_srp_function_uc} OR
       HAVE_DECL_${_srp_function_uc}_WITH_DEFAULT_SOURCE))
    set(BU_SECURE_RANDOM_USE_${_srp_function_uc} 1)
    if(HAVE_DECL_${_srp_function_uc}_WITH_DEFAULT_SOURCE)
      set(BU_SECURE_RANDOM_USE_DEFAULT_SOURCE 1)
    endif()
  endif()

  unset(_srp_function_uc)
endmacro()

_brlcad_secure_random_probe(
  getentropy
  "#include <unistd.h>\nint main(void) { (void)getentropy; return 0; }"
)
_brlcad_secure_random_probe(
  getrandom
  "#include <sys/types.h>\n#include <sys/random.h>\nint main(void) { (void)getrandom; return 0; }"
)
_brlcad_secure_random_probe(
  arc4random_buf
  "#include <stdlib.h>\nint main(void) { (void)arc4random_buf; return 0; }"
)

# BSD's setmode() changes permission strings rather than descriptor modes.
_brlcad_srccompile_probe(HAVE_SETMODE
  "#include <io.h>\nint main(void) { int (*set_binary_mode)(int, int) = _setmode; return set_binary_mode(0, 0); }"
  SRCCOMPILE_WIN
)

# GetFullPathName
_brlcad_srccompile_probe(HAVE_GETFULLPATHNAME
  "
#include <windows.h>
int main(void) {
const char *path = \"Windows\";
char *resolved_path;
(void)GetFullPathName(path, MAX_PATH, resolved_path, NULL);
return 0;
}
"
  SRCCOMPILE_WIN
)

# If we have GetProcessTimes, use it instead of clock() for Windows CPU time.
# https://docs.microsoft.com/en-us/cpp/c-runtime-library/reference/clock
_brlcad_srccompile_probe(HAVE_GETPROCESSTIMES
  "
#include <windows.h>
int main(void) {
FILETIME a,b,c,d;
(void)GetProcessTimes(GetCurrentProcess(),&a,&b,&c,&d);
return 0;
}
"
  SRCCOMPILE_WIN
)

# Current-thread CPU time on Windows.
_brlcad_srccompile_probe(HAVE_GETTHREADTIMES
  "
#include <windows.h>
int main(void) {
FILETIME a,b,c,d;
(void)GetThreadTimes(GetCurrentThread(),&a,&b,&c,&d);
return 0;
}
"
  SRCCOMPILE_WIN
)

if(HAVE_MACH_MACH_H AND HAVE_MACH_THREAD_INFO_H)
  # Current-thread CPU time on macOS when POSIX thread CPU timers are unavailable.
  _brlcad_srccompile_probe(HAVE_MACH_THREAD_CPUTIME
    "
#include <mach/mach.h>
#include <mach/thread_info.h>
int main(void) {
thread_t thread = mach_thread_self();
thread_basic_info_data_t info;
mach_msg_type_number_t count = THREAD_BASIC_INFO_COUNT;
(void)thread_info(thread, THREAD_BASIC_INFO, (thread_info_t)&info, &count);
(void)mach_port_deallocate(mach_task_self(), thread);
return 0;
}
"
    SRCCOMPILE_MACH
  )
endif()

# GetCurrentProcessId
_brlcad_srccompile_probe(HAVE_GETCURRENTPROCESSID
  "
#include <windows.h>
int main(void) {
DWORD cpid = GetCurrentProcessId();
return 0;
}
"
  SRCCOMPILE_WIN
)

# Resolve the Windows-API source-compile probes registered above.
_brlcad_run_probe_batch(SRCCOMPILE_WIN)
if(HAVE_MACH_MACH_H AND HAVE_MACH_THREAD_INFO_H)
  _brlcad_run_probe_batch(SRCCOMPILE_MACH)
endif()


if(HAVE_NETDB_H)
  check_c_source_compiles("
#include <stddef.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>

int main(void) {
struct addrinfo hints = {0};
hints.ai_family = AF_UNSPEC;
hints.ai_socktype = SOCK_STREAM;
struct addrinfo *res = NULL;
return getaddrinfo(\"localhost\", NULL, &hints, &res);
}
  " HAVE_GETADDRINFO)
  if(HAVE_GETADDRINFO)
    brlcad_deferred_define("HAVE_GETADDRINFO 1")
  endif(HAVE_GETADDRINFO)
endif()

# functionality tests for lrint
set(lrint_test "long int lrint(double); int main(void) {return lrint(3.14);}")
set(lrint_test_negative "long int lrint(double); int main(void) {return lrint(-1);}")
# decl test for lrint
set(lrint_decl_test "#include <math.h>\nint main(void) { (void)lrint(0); return 0; }")
brlcad_function_exists(lrint DECL_TEST_SRCS lrint_decl_test
  WORKING_TEST_SRCS lrint_test lrint_test_negative
  REQUIRED_LIBS ${M_LIBRARY}
)
if(HAVE_DECL_LRINT)
  brlcad_deferred_define("HAVE_DECL_LRINT 1")
endif(HAVE_DECL_LRINT)
if(NOT HAVE_LRINT AND NOT DEFINED HAVE_WORKING_LRINT_MACRO)
  cmake_push_check_state(RESET)
  set(CMAKE_REQUIRED_LIBRARIES ${M_LIBRARY})
  # NOTE: this must match the lrint #define in include/common.h
  check_c_source_compiles(
    "#define lrint(_x) (((_x) < 0.0) ? ceil((_x)-0.5) : floor((_x)+0.5))\nint main(void) {return lrint(3.14);}"
    HAVE_WORKING_LRINT_MACRO
  )
  cmake_pop_check_state()
endif(NOT HAVE_LRINT AND NOT DEFINED HAVE_WORKING_LRINT_MACRO)
if(HAVE_WORKING_LRINT_MACRO)
  brlcad_deferred_define("HAVE_WORKING_LRINT_MACRO 1")
endif(HAVE_WORKING_LRINT_MACRO)

# test for tgamma
set(tgamma_test "#include <math.h>\nint main(void) {double tga = tgamma(3.14); return 0;}")
brlcad_function_exists(tgamma COMPILE_TEST_SRCS tgamma_test REQUIRED_LIBS ${M_LIBRARY})

# Check for logb in C++
check_cxx_source_compiles("#include <cmath>\nint main(void) {return logb(3.14);}" HAVE_CXX_LOGB)
if(HAVE_CXX_LOGB)
  brlcad_deferred_define("HAVE_CXX_LOGB 1")
endif(HAVE_CXX_LOGB)

#-----------------------------------------------------------------------

brlcad_function_exists(_fseeki64)
brlcad_function_exists(_lseeki64)
brlcad_function_exists(_ftelli64)

# *******************************************************************
if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*          Stage 8 of 9 - Check for System Services       *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)

# COUNT - Count how many times the configuration has changed.
set(buildCounter 0)
if(EXISTS "${BRLCAD_CNT_FILE}")
  file(READ "${BRLCAD_CNT_FILE}" buildCounter_raw)
  string(STRIP ${buildCounter_raw} buildCounter)
  math(EXPR buildCounter "${buildCounter} + 1")
  file(WRITE "${BRLCAD_CNT_FILE}" "${buildCounter}\n")
else(EXISTS "${BRLCAD_CNT_FILE}")
  file(WRITE "${BRLCAD_CNT_FILE}" "${buildCounter}\n")
endif(EXISTS "${BRLCAD_CNT_FILE}")
distclean("${BRLCAD_CNT_FILE}")
set(BRLCAD_COMPILE_COUNT ${buildCounter})

# DATE - RFC2822 timestamp
set(BRLCAD_COMPILE_DATE \"${CONFIG_DATESTAMP}\")

# HOST
cmake_host_system_information(RESULT BRLCAD_COMPILE_HOSTNAME QUERY HOSTNAME)
string(STRIP "${BRLCAD_COMPILE_HOSTNAME}" BRLCAD_COMPILE_HOSTNAME)

# USER
set(BRLCAD_COMPILE_USER $ENV{USERNAME})
string(STRIP "${BRLCAD_COMPILE_USER}" BRLCAD_COMPILE_USER)

if(MSVC OR MINGW)
  # By default, do not warn when built on machines using only VS Express
  # From: http://www.cmake.org/pipermail/cmake/2011-May/044166.html
  if(NOT DEFINED CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_NO_WARNINGS)
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_NO_WARNINGS ON)
  endif()
  if(CMAKE_CXX_COMPILER_ID STREQUAL "IntelLLVM")
    # Recent oneAPI releases keep math runtimes beside the compiler rather
    # than in the redist directories searched by InstallRequiredSystemLibraries.
    get_filename_component(intel_runtime_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    foreach(intel_runtime IN ITEMS libmmd.dll svml_dispmd.dll)
      if(EXISTS "${intel_runtime_dir}/${intel_runtime}")
        list(APPEND CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS "${intel_runtime_dir}/${intel_runtime}")
      endif()
    endforeach()
    unset(intel_runtime)
    unset(intel_runtime_dir)
  elseif(MINGW)
    get_filename_component(mingw_runtime_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
    file(GLOB mingw_runtime_libraries
      "${mingw_runtime_dir}/libgcc_s_*-1.dll"
      "${mingw_runtime_dir}/libstdc++-6.dll"
      "${mingw_runtime_dir}/libwinpthread-1.dll")
    list(APPEND CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS ${mingw_runtime_libraries})
    unset(mingw_runtime_libraries)
    unset(mingw_runtime_dir)
  endif()
  # Compiler runtimes must be available to configure-time build tools.
  if(MSVC)
    include(InstallRequiredSystemLibraries)
  endif()
  function(brlcad_stage_runtime_libraries)
    foreach(runtime IN LISTS ARGN)
      get_filename_component(runtime_name "${runtime}" NAME)
      configure_file("${runtime}"
        "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/${runtime_name}" COPYONLY)
    endforeach()
  endfunction()
  brlcad_stage_runtime_libraries(${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
endif()

if(MSVC)
  # Enable utf-8 support - apparently this is not enabled by default in Visual
  # Studio in all situations:
  # https://learn.microsoft.com/en-us/cpp/build/reference/utf-8-set-source-and-executable-character-sets-to-utf-8
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} /utf-8")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /utf-8 /bigobj")

  # Allow MSVC-style compiler drivers to forward these options to the linker.
  add_link_options("LINKER:/STACK:10000000" "LINKER:/NOLOGO")
endif(MSVC)

# Enable sanitizers only after the configure-time platform tests have run.
# Instrumenting try_run executables can make otherwise valid feature checks
# fail when configuring under a debugger, tracer, or restricted runtime where
# sanitizer runtimes cannot inspect the process.
if(BRLCAD_ENABLE_THREAD_SANITIZER AND
   (BRLCAD_ENABLE_ADDRESS_SANITIZER OR BRLCAD_ENABLE_UNDEFINED_SANITIZER))
  message(FATAL_ERROR
    "BRLCAD_ENABLE_THREAD_SANITIZER must use a separate build from "
    "AddressSanitizer and UndefinedBehaviorSanitizer"
  )
endif()

if(BRLCAD_ENABLE_ADDRESS_SANITIZER)
  if(MSVC)
    message(FATAL_ERROR "BRLCAD_ENABLE_ADDRESS_SANITIZER is not yet supported with MSVC")
  endif()
  if(BRLCAD_OPTIMIZED OR NOT BRLCAD_DEBUGGING)
    message(FATAL_ERROR "BRLCAD_ENABLE_ADDRESS_SANITIZER requires BRLCAD_OPTIMIZED=OFF and BRLCAD_DEBUGGING=ON")
  endif()

  # The compiler driver flag must also be present during the probe link:
  # putting -lasan directly in CMAKE_REQUIRED_LINK_OPTIONS places the library
  # before the try-compile object and makes a working toolchain appear broken.
  cmake_push_check_state()
  set(CMAKE_REQUIRED_FLAGS "-fsanitize=address")
  list(APPEND CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=address")
  check_c_compiler_flag("-fsanitize=address" BRLCAD_ASAN_C_SUPPORTED)
  check_cxx_compiler_flag("-fsanitize=address" BRLCAD_ASAN_CXX_SUPPORTED)
  check_c_compiler_flag("-fsanitize-address-use-after-return=always" BRLCAD_ASAN_C_USE_AFTER_RETURN_SUPPORTED)
  check_cxx_compiler_flag("-fsanitize-address-use-after-return=always" BRLCAD_ASAN_CXX_USE_AFTER_RETURN_SUPPORTED)
  check_c_compiler_flag("-fsanitize-address-use-after-scope" BRLCAD_ASAN_C_USE_AFTER_SCOPE_SUPPORTED)
  check_cxx_compiler_flag("-fsanitize-address-use-after-scope" BRLCAD_ASAN_CXX_USE_AFTER_SCOPE_SUPPORTED)
  check_c_compiler_flag("-fno-omit-frame-pointer" BRLCAD_ASAN_C_FRAME_POINTER_SUPPORTED)
  check_cxx_compiler_flag("-fno-omit-frame-pointer" BRLCAD_ASAN_CXX_FRAME_POINTER_SUPPORTED)
  cmake_pop_check_state()

  if(NOT BRLCAD_ASAN_C_SUPPORTED OR NOT BRLCAD_ASAN_CXX_SUPPORTED)
    message(FATAL_ERROR "BRLCAD_ENABLE_ADDRESS_SANITIZER was requested, but the C/C++ compiler and linker do not support -fsanitize=address")
  endif()

  # Directory options instrument build targets without contaminating any
  # try_compile/try_run checks performed by nested CMake logic.
  add_compile_options(-fsanitize=address)
  add_link_options(-fsanitize=address)
  if(BRLCAD_ASAN_C_USE_AFTER_RETURN_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-fsanitize-address-use-after-return=always>)
  endif()
  if(BRLCAD_ASAN_CXX_USE_AFTER_RETURN_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fsanitize-address-use-after-return=always>)
  endif()
  if(BRLCAD_ASAN_C_USE_AFTER_SCOPE_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-fsanitize-address-use-after-scope>)
  endif()
  if(BRLCAD_ASAN_CXX_USE_AFTER_SCOPE_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fsanitize-address-use-after-scope>)
  endif()
  if(BRLCAD_ASAN_C_FRAME_POINTER_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-fno-omit-frame-pointer>)
  endif()
  if(BRLCAD_ASAN_CXX_FRAME_POINTER_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-omit-frame-pointer>)
  endif()
endif()

if(BRLCAD_ENABLE_UNDEFINED_SANITIZER)
  if(MSVC)
    message(FATAL_ERROR "BRLCAD_ENABLE_UNDEFINED_SANITIZER is not yet supported with MSVC")
  endif()
  if(BRLCAD_OPTIMIZED OR NOT BRLCAD_DEBUGGING)
    message(FATAL_ERROR "BRLCAD_ENABLE_UNDEFINED_SANITIZER requires BRLCAD_OPTIMIZED=OFF and BRLCAD_DEBUGGING=ON")
  endif()

  cmake_push_check_state()
  set(CMAKE_REQUIRED_FLAGS "-fsanitize=undefined")
  list(APPEND CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=undefined")
  check_c_compiler_flag("-fsanitize=undefined" BRLCAD_UBSAN_C_SUPPORTED)
  check_cxx_compiler_flag("-fsanitize=undefined" BRLCAD_UBSAN_CXX_SUPPORTED)
  check_c_compiler_flag("-fno-sanitize-recover=undefined" BRLCAD_UBSAN_C_NO_RECOVER_SUPPORTED)
  check_cxx_compiler_flag("-fno-sanitize-recover=undefined" BRLCAD_UBSAN_CXX_NO_RECOVER_SUPPORTED)
  check_c_compiler_flag("-fno-omit-frame-pointer" BRLCAD_UBSAN_C_FRAME_POINTER_SUPPORTED)
  check_cxx_compiler_flag("-fno-omit-frame-pointer" BRLCAD_UBSAN_CXX_FRAME_POINTER_SUPPORTED)
  cmake_pop_check_state()

  if(NOT BRLCAD_UBSAN_C_SUPPORTED OR NOT BRLCAD_UBSAN_CXX_SUPPORTED)
    message(FATAL_ERROR "BRLCAD_ENABLE_UNDEFINED_SANITIZER was requested, but the C/C++ compiler and linker do not support -fsanitize=undefined")
  endif()
  if(NOT BRLCAD_UBSAN_C_NO_RECOVER_SUPPORTED OR NOT BRLCAD_UBSAN_CXX_NO_RECOVER_SUPPORTED)
    message(FATAL_ERROR "BRLCAD_ENABLE_UNDEFINED_SANITIZER requires C/C++ support for -fno-sanitize-recover=undefined")
  endif()

  add_compile_options(-fsanitize=undefined)
  add_link_options(-fsanitize=undefined)
  add_compile_options($<$<COMPILE_LANGUAGE:C>:-fno-sanitize-recover=undefined>)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-sanitize-recover=undefined>)
  if(BRLCAD_UBSAN_C_FRAME_POINTER_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-fno-omit-frame-pointer>)
  endif()
  if(BRLCAD_UBSAN_CXX_FRAME_POINTER_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-omit-frame-pointer>)
  endif()
endif()

if(BRLCAD_ENABLE_THREAD_SANITIZER)
  if(MSVC)
    message(FATAL_ERROR "BRLCAD_ENABLE_THREAD_SANITIZER is not yet supported with MSVC")
  endif()
  if(BRLCAD_OPTIMIZED OR NOT BRLCAD_DEBUGGING)
    message(FATAL_ERROR "BRLCAD_ENABLE_THREAD_SANITIZER requires BRLCAD_OPTIMIZED=OFF and BRLCAD_DEBUGGING=ON")
  endif()

  cmake_push_check_state()
  set(CMAKE_REQUIRED_FLAGS "-fsanitize=thread")
  list(APPEND CMAKE_REQUIRED_LINK_OPTIONS "-fsanitize=thread")
  check_c_compiler_flag("-fsanitize=thread" BRLCAD_TSAN_C_SUPPORTED)
  check_cxx_compiler_flag("-fsanitize=thread" BRLCAD_TSAN_CXX_SUPPORTED)
  check_c_compiler_flag("-fno-omit-frame-pointer" BRLCAD_TSAN_C_FRAME_POINTER_SUPPORTED)
  check_cxx_compiler_flag("-fno-omit-frame-pointer" BRLCAD_TSAN_CXX_FRAME_POINTER_SUPPORTED)
  check_c_compiler_flag("-Wno-error=tsan" BRLCAD_TSAN_C_NO_ERROR_SUPPORTED)
  check_cxx_compiler_flag("-Wno-error=tsan" BRLCAD_TSAN_CXX_NO_ERROR_SUPPORTED)
  cmake_pop_check_state()

  if(NOT BRLCAD_TSAN_C_SUPPORTED OR NOT BRLCAD_TSAN_CXX_SUPPORTED)
    message(FATAL_ERROR "BRLCAD_ENABLE_THREAD_SANITIZER was requested, but the C/C++ compiler and linker do not support -fsanitize=thread")
  endif()

  add_compile_options(-fsanitize=thread)
  add_link_options(-fsanitize=thread)
  if(BRLCAD_TSAN_C_FRAME_POINTER_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-fno-omit-frame-pointer>)
  endif()
  if(BRLCAD_TSAN_CXX_FRAME_POINTER_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-fno-omit-frame-pointer>)
  endif()
  # GCC warns that ThreadSanitizer does not model atomic_thread_fence.  Keep
  # that warning visible, but do not let BRL-CAD's global -Werror prevent a
  # TSan build from reaching the runtime tests which characterize the impact.
  if(BRLCAD_TSAN_C_NO_ERROR_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-Wno-error=tsan>)
  endif()
  if(BRLCAD_TSAN_CXX_NO_ERROR_SUPPORTED)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-error=tsan>)
  endif()
endif()

# Instrumented executables can be substantially slower, especially when a
# test drives geometry work through nested execute_process calls whose timeout
# is not managed by CTest.  Supply a common multiplier for those scripts while
# permitting CI and developers to tune it for their host.
if(BRLCAD_ENABLE_ADDRESS_SANITIZER OR
   BRLCAD_ENABLE_UNDEFINED_SANITIZER OR
   BRLCAD_ENABLE_THREAD_SANITIZER)
  set(_brlcad_test_timeout_scale_default 4)
else()
  set(_brlcad_test_timeout_scale_default 1)
endif()
set(
  BRLCAD_TEST_TIMEOUT_SCALE "${_brlcad_test_timeout_scale_default}"
  CACHE STRING "Multiplier for test-script subprocess timeouts"
)
mark_as_advanced(BRLCAD_TEST_TIMEOUT_SCALE)
if(NOT BRLCAD_TEST_TIMEOUT_SCALE MATCHES "^[1-9][0-9]*$")
  message(FATAL_ERROR "BRLCAD_TEST_TIMEOUT_SCALE must be a positive integer")
endif()
unset(_brlcad_test_timeout_scale_default)

# Build-time scanners are implementation tools, not leak-test subjects.  An
# instrumented scanner still needs to run while building, including under
# ptrace-based CI/sandbox environments where LeakSanitizer cannot initialize.
# GCC ThreadSanitizer on x86-64 Linux likewise needs address randomization
# disabled before process startup to reserve its shadow address range.
set(BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER)
set(BRLCAD_SANITIZER_TEST_LAUNCHER)
if(BRLCAD_ENABLE_ADDRESS_SANITIZER)
  set(
    BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER
    ${CMAKE_COMMAND} -E env ASAN_OPTIONS=detect_leaks=0
  )
endif()
if(BRLCAD_ENABLE_THREAD_SANITIZER AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
  find_program(BRLCAD_SETARCH_EXECUTABLE NAMES setarch)
  if(BRLCAD_SETARCH_EXECUTABLE)
    set(
      BRLCAD_SANITIZER_BUILD_TOOL_LAUNCHER
      ${BRLCAD_SETARCH_EXECUTABLE} x86_64 -R
    )
    set(
      BRLCAD_SANITIZER_TEST_LAUNCHER
      ${BRLCAD_SETARCH_EXECUTABLE} x86_64 -R
    )
  else()
    message(WARNING
      "ThreadSanitizer build tools and tests may need to be run with "
      "address randomization disabled, but setarch was not found"
    )
  endif()
endif()

#-----------------------------------------------------------------------------
# Add misc/tools for tools that are used in BRL-CAD's build process or for
# maintenance activities.
include(BRLCAD_Path_Privacy)
brlcad_configure_path_privacy()

add_subdirectory(misc/tools)

# Now that the user options are set and we have misc/tools... if we're going to
# be bundling 3rd party dependencies, we need to get them staged - some of the
# build steps will require that dependencies work during the build process, and
# the most reliably way to do that is to get them in place in the build
# directory.  Because the feature flags may impact what we're looking to use,
# we wait until they are set to do the find_package calls.
#
# The way BRL-CAD handles bundled dependencies is simple - if a dependency
# is found in the specified BRLCAD_EXT_DIR directory by find_package, that
# version is used in preference to a system version.  If no bundled version
# is found the standard system search logic will kick in.  (System versions
# will NOT be bundled with BRL-CAD.)
#
# Note that while feature flags can change which elements of BRL-CAD are built,
# they WON'T change what's bundled with BRL-CAD for install - that's based
# strictly on the contents of the user's specified external dependencies
# directory.  If (for example) STEP support is disabled, this logic will not
# skip bundling the STEPCODE external dependencies - the user should set up an
# external dependencies repository without that component if they don't want to
# bundle it.
#
# This logic will also set up the necessary steps to install the bundling
# targets as part of BRL-CAD's install process.
#
# The exception to the above indifference to user settings is when BRL-CAD's
# configure logic undertakes the building of the dependencies itself, rather
# than using a pre-built bext repository.  In that situation, enough info is
# available to make intelligent decisions about what to turn on and off at
# configure time, and we don't have to solve the problem of figuring out which
# output files correspond to which project(s).  To allow us to also pass
# detailed info about which components are enabled to the bext build process,
# we need to know from the BRL-CAD build what component dependencies are.
# Since we can't add_subdirectory src/ until we have the dependencies set
# up, we have a chicken-egg problem.  To resolve it, we break the dependency
# info out into a separate file used both here and by src/ :
include(${CMAKE_SOURCE_DIR}/src/source_dirs.cmake)

# Now we have the necessary info - trigger the primary management logic
brlcad_bext_process()

if(MINGW)
  if(NOT BRLCAD_DISABLE_RELOCATION)
    # Scan the producer SDK so repeat configures keep all runtime install rules.
    set(mingw_runtime_manifest "${BRLCAD_BINARY_DIR}/CMakeFiles/mingw-runtime-libraries.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
      "${BRLCAD_CMAKE_DIR}/BRLCAD_MinGW_Runtime.cmake")
    execute_process(
      COMMAND "${CMAKE_COMMAND}"
        "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
        "-DCMAKE_OBJDUMP=${CMAKE_OBJDUMP}"
        "-DBRLCAD_RUNTIME_BUNDLE_DIRECTORY=${BRLCAD_EXT_INSTALL_DIR}"
        "-DBRLCAD_RUNTIME_INVENTORY=${BRLCAD_EXT_INVENTORY}"
        "-DBRLCAD_RUNTIME_MANIFEST=${mingw_runtime_manifest}"
        -P "${BRLCAD_CMAKE_DIR}/BRLCAD_MinGW_Runtime.cmake"
      RESULT_VARIABLE mingw_runtime_result)
    if(NOT mingw_runtime_result EQUAL 0)
      message(FATAL_ERROR "Could not collect MinGW runtime libraries")
    endif()
    file(STRINGS "${mingw_runtime_manifest}" mingw_runtime_libraries)
    list(APPEND CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS ${mingw_runtime_libraries})
    unset(mingw_runtime_libraries)
    unset(mingw_runtime_manifest)
    unset(mingw_runtime_result)
  endif()
  list(REMOVE_DUPLICATES CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
  include(InstallRequiredSystemLibraries)
  brlcad_stage_runtime_libraries(${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
endif()


# Zlib is discovered indirectly by packages such as OpenVDB, OpenNURBS, and
# PNG.  Select it now so none of those packages can create an imported target
# from stale cache entries; a later lookup cannot replace an existing target.
find_package_zlib()

# Look for Qt once, before any Qt consumer requires it.  An externally
# provided bext (or system) without Qt then disables Qt support with a
# message, instead of failing in the first consumer's required lookup.
if(BRLCAD_ENABLE_QT)
  find_package_qt()
endif(BRLCAD_ENABLE_QT)

# Define some Tcl related variables for libtclcad
if(BRLCAD_ITCL_BUILD)
  config_h_append(BRLCAD "#cmakedefine ITCL_VERSION \"${ITCL_VERSION}\"\n")
endif(BRLCAD_ITCL_BUILD)
if(BRLCAD_ITK_BUILD)
  config_h_append(BRLCAD "#cmakedefine ITK_VERSION \"${ITK_VERSION}\"\n")
endif(BRLCAD_ITK_BUILD)
if(DEFINED IWIDGETS_VERSION)
  set(IWIDGETS_VERSION "4.1.1")
  config_h_append(BRLCAD "#cmakedefine IWIDGETS_VERSION \"${IWIDGETS_VERSION}\"\n")
endif(DEFINED IWIDGETS_VERSION)

if(BRLCAD_PRINT_MSGS)
  message("***********************************************************")
  message("*        Stage 9 of 9 - Output and Summarize Config       *")
  message("***********************************************************")
endif(BRLCAD_PRINT_MSGS)

# If we're building AsciiDoc documentation, we need to define
# some logic before the BRLCAD_ADDEXEC targets are defined
if(BRLCAD_EXTRADOCS)
  include(AsciiDoc)
endif(BRLCAD_EXTRADOCS)

# CTest Testing support (ON by default, may be controlled with BUILD_TESTING
# variable.)
include(CTest)
mark_as_advanced(BUILD_TESTING)

# Set up the BRL-CAD wrapper around find_package
include(BRLCAD_Find_Package)

# TLS is optional, but all consumers must use one discovery result so imported
# targets and feature tests remain visible throughout the source and regression
# directory trees.
brlcad_find_package(OpenSSL QUIET)
set(_OPENSSL_FOUND FALSE)
if(OpenSSL_FOUND OR OPENSSL_FOUND)
  set(_OPENSSL_FOUND TRUE)
endif()


###
# traverse into the source tree with intentional ordering
###

# sources before anything else so we can use tools built
verbose_add_subdirectory("" src)

# headers after sources - BRLCAD_COMPONENTS builds will install
# only a subset of headers, and that logic needs to know which
# library targets are active.
verbose_add_subdirectory("" include)

# require geometry conversion tools
verbose_add_subdirectory("" db)

# scripts that primarily require rendering
if(TARGET rt)
  verbose_add_subdirectory("" sh)
  verbose_add_subdirectory("" bench)
  verbose_add_subdirectory("" regress)
endif(TARGET rt)

# docs after we're all done with build tasks
# NOTE: doc/docbook/resources is added separately (earlier)
# NOTE: doc/doxygenis added separately (earlier)
verbose_add_subdirectory("" doc)

# add misc last
# NOTE: misc/tools is added separately (earlier)
verbose_add_subdirectory("" misc)

# Keep registered command schemas and their manual pages synchronized.
# BRLCAD_ADDEXEC records schema-capable targets as they are declared; finalize
# tests only after every executable-producing directory has been processed.
if(BUILD_TESTING AND TARGET argdoc AND NOT CMAKE_CROSSCOMPILING)
  get_property(bu_arg_targets GLOBAL PROPERTY BRLCAD_ARG_SCHEMA_TARGETS)
  list(REMOVE_DUPLICATES bu_arg_targets)
  list(SORT bu_arg_targets)
  set(argdoc_update_commands)
  set(argdoc_update_dependencies argdoc)
  foreach(arg_target ${bu_arg_targets})
    string(REPLACE "-" "_" arg_test_name ${arg_target})
    set(arg_man_page "${CMAKE_SOURCE_DIR}/doc/asciidoc/system/man1/${arg_target}.adoc")
    if(EXISTS "${arg_man_page}")
      list(
        APPEND
        argdoc_update_commands
        COMMAND
          "$<TARGET_FILE:argdoc>" --update
          --man-page "${arg_man_page}"
          -- "$<TARGET_FILE:${arg_target}>" --command-schema
      )
      list(APPEND argdoc_update_dependencies ${arg_target})
      brlcad_add_test(
        NAME argdoc_${arg_test_name}
        COMMAND
          "$<TARGET_FILE:argdoc>" --check
          --man-page "${arg_man_page}"
          -- "$<TARGET_FILE:${arg_target}>" --command-schema
      )
      set_tests_properties(argdoc_${arg_test_name} PROPERTIES TIMEOUT 30)
    else()
      brlcad_add_test(
        NAME argdoc_${arg_test_name}_schema
        COMMAND "$<TARGET_FILE:argdoc>" --render -- "$<TARGET_FILE:${arg_target}>" --command-schema
      )
      set_tests_properties(argdoc_${arg_test_name}_schema PROPERTIES TIMEOUT 30)
    endif()
  endforeach()

  if(TARGET gsh)
    list(
      APPEND
      argdoc_update_commands
      COMMAND
        "$<TARGET_FILE:argdoc>"
        --update-directory "${CMAKE_SOURCE_DIR}/doc/asciidoc/system/mann"
        --allow-undocumented "${CMAKE_SOURCE_DIR}/src/util/tests/argdoc_ged_undocumented.txt"
        -- "$<TARGET_FILE:gsh>" --command-schema all
    )
    list(APPEND argdoc_update_dependencies gsh)
    brlcad_add_test(
      NAME argdoc_ged_commands
      COMMAND
        "$<TARGET_FILE:argdoc>"
        --audit-directory "${CMAKE_SOURCE_DIR}/doc/asciidoc/system/mann"
        --allow-undocumented "${CMAKE_SOURCE_DIR}/src/util/tests/argdoc_ged_undocumented.txt"
        -- "$<TARGET_FILE:gsh>" --command-schema all
    )
    set_tests_properties(argdoc_ged_commands PROPERTIES TIMEOUT 60)
  endif()
  list(REMOVE_DUPLICATES argdoc_update_dependencies)
  add_custom_target(
    update-command-manpages
    ${argdoc_update_commands}
    DEPENDS ${argdoc_update_dependencies}
    COMMENT "Updating generated command manual-page regions"
    USES_TERMINAL
  )
endif()

if(MSVC AND BRLCAD_PGO AND BRLCAD_MSVC_PGO_PHASE STREQUAL "USE")
  set_property(GLOBAL PROPERTY BRLCAD_MSVC_PGO_TRAINED_TARGETS)
  _brlcad_msvc_pgo_apply_profiles("${CMAKE_SOURCE_DIR}")
  get_property(_brlcad_msvc_pgo_targets GLOBAL PROPERTY BRLCAD_MSVC_PGO_TRAINED_TARGETS)
  list(LENGTH _brlcad_msvc_pgo_targets _brlcad_msvc_pgo_target_count)
  if(_brlcad_msvc_pgo_target_count EQUAL 0)
    message(
      FATAL_ERROR
      "No MSVC PGO counter files were found in ${BRLCAD_PGO_PATH}. "
      "Set VCPROFILE_PATH to that directory while running the training workloads "
      "before configuring the profile-use build."
    )
  endif()
  message(STATUS "MSVC PGO will use training data for ${_brlcad_msvc_pgo_target_count} linked targets")
  unset(_brlcad_msvc_pgo_target_count)
  unset(_brlcad_msvc_pgo_targets)
endif()

#------------------------------------------------------------------------------
# CMake package configuration files for modern find_package(BRLCAD CONFIG)
#
# BRLCAD_ADDLIB() attaches installed public library targets to the BRLCADTargets
# and BRLCADStaticTargets export sets.  Generate the package files after all
# subdirectories have had a chance to define their targets.
include(CMakePackageConfigHelpers)

set(BRLCAD_CMAKE_INSTALL_DIR "${LIB_DIR}/cmake/BRLCAD")
set(BRLCAD_MODULE_INSTALL_DIR "${BRLCAD_CMAKE_INSTALL_DIR}/modules")
set(BRLCAD_BUILD_MODULE_DIR "${BRLCAD_BINARY_DIR}/modules")

set(
  BRLCAD_PACKAGE_MODULE_FILES
  "${BRLCAD_CMAKE_DIR}/FindLMDB.cmake"
  "${BRLCAD_CMAKE_DIR}/FindMANIFOLD.cmake"
  "${BRLCAD_CMAKE_DIR}/FindMMESH.cmake"
  "${BRLCAD_CMAKE_DIR}/FindNETPBM.cmake"
  "${BRLCAD_CMAKE_DIR}/FindOPENNURBS.cmake"
  "${BRLCAD_CMAKE_DIR}/FindOSMESA.cmake"
  "${BRLCAD_CMAKE_DIR}/FindPNG.cmake"
  "${BRLCAD_CMAKE_DIR}/FindREGEX.cmake"
  "${BRLCAD_CMAKE_DIR}/FindSTRUETYPE.cmake"
  "${BRLCAD_CMAKE_DIR}/FindTCL.cmake"
  "${BRLCAD_CMAKE_DIR}/FindZLIB.cmake"
)
if(BRLCAD_ENABLE_TCL AND BRLCAD_ENABLE_TK)
  list(APPEND BRLCAD_PACKAGE_MODULE_FILES "${BRLCAD_CMAKE_DIR}/FindLITEHTML.cmake")
endif()

foreach(_brlcad_dep ZLIB LMDB MANIFOLD MMESH REGEX STRUETYPE PNG NETPBM OPENNURBS)
  if("${${_brlcad_dep}_STATUS}" STREQUAL "Bundled")
    set(BRLCAD_FIND_DEP_${_brlcad_dep} "find_dependency(${_brlcad_dep} MODULE)")
  else()
    set(BRLCAD_FIND_DEP_${_brlcad_dep} "find_dependency(${_brlcad_dep})")
  endif()
endforeach()

set(BRLCAD_FIND_DEP_JPEG "find_dependency(JPEG)")
set(BRLCAD_FIND_DEP_OSMESA "")
if(TARGET libdm AND LIBDM_STATIC_CORE)
  set(BRLCAD_FIND_DEP_OSMESA "find_dependency(OSMESA MODULE)")
endif()

set(BRLCAD_HAVE_TCL FALSE)
if(BRLCAD_ENABLE_TCL)
  set(BRLCAD_HAVE_TCL TRUE)
endif()

set(BRLCAD_HAVE_QT FALSE)
if(BRLCAD_ENABLE_QT)
  set(BRLCAD_HAVE_QT TRUE)
  # Qt creates deployment support files while configuring the build tree.
  distclean("${BRLCAD_BINARY_DIR}/.qt")
endif()

set(BRLCAD_HAVE_STEP FALSE)
if(BRLCAD_ENABLE_STEP)
  set(BRLCAD_HAVE_STEP TRUE)
endif()

set(BRLCAD_HAVE_GDAL FALSE)
if(BRLCAD_ENABLE_GDAL)
  set(BRLCAD_HAVE_GDAL TRUE)
endif()

set(BRLCAD_HAVE_OPENCL FALSE)
if(BRLCAD_ENABLE_OPENCL)
  set(BRLCAD_HAVE_OPENCL TRUE)
endif()

set(BRLCAD_HAVE_OPENVDB FALSE)
if(TARGET librt OR TARGET librt-static)
  set(BRLCAD_HAVE_OPENVDB TRUE)
  list(
    APPEND
    BRLCAD_PACKAGE_MODULE_FILES
    "${BRLCAD_CMAKE_DIR}/FindBlosc.cmake"
    "${BRLCAD_CMAKE_DIR}/FindIlmBase.cmake"
    "${BRLCAD_CMAKE_DIR}/FindOpenVDB.cmake"
    "${BRLCAD_CMAKE_DIR}/FindTBB.cmake"
    "${BRLCAD_CMAKE_DIR}/OpenVDBUtils.cmake"
  )
endif()

set(BRLCAD_HAVE_OPENGL FALSE)
if(BRLCAD_ENABLE_OPENGL)
  set(BRLCAD_HAVE_OPENGL TRUE)
endif()

set(BRLCAD_HAVE_OSMESA FALSE)
if(BRLCAD_ENABLE_OSMESA)
  set(BRLCAD_HAVE_OSMESA TRUE)
endif()

# Build-tree package files support BRLCAD_DIR=<build_dir> consumers.
set(BRLCAD_INCLUDE_INSTALL_DIR "${BRLCAD_BINARY_DIR}/${INCLUDE_DIR}")
set(BRLCAD_LIB_INSTALL_DIR "${BRLCAD_BINARY_DIR}/${LIB_DIR}")
set(BRLCAD_DATA_INSTALL_DIR "${BRLCAD_BINARY_DIR}/${DATA_DIR}")
configure_package_config_file(
  "${BRLCAD_CMAKE_DIR}/BRLCADConfig.cmake.in"
  "${BRLCAD_BINARY_DIR}/BRLCADConfig.cmake"
  INSTALL_PREFIX "${BRLCAD_BINARY_DIR}"
  INSTALL_DESTINATION "."
  PATH_VARS
    BRLCAD_INCLUDE_INSTALL_DIR
    BRLCAD_LIB_INSTALL_DIR
    BRLCAD_DATA_INSTALL_DIR
)
distclean("${BRLCAD_BINARY_DIR}/BRLCADConfig.cmake")

write_basic_package_version_file(
  "${BRLCAD_BINARY_DIR}/BRLCADConfigVersion.cmake"
  VERSION "${BRLCAD_VERSION}"
  COMPATIBILITY SameMajorVersion
)
distclean("${BRLCAD_BINARY_DIR}/BRLCADConfigVersion.cmake")

file(MAKE_DIRECTORY "${BRLCAD_BUILD_MODULE_DIR}")
foreach(_brlcad_module_file ${BRLCAD_PACKAGE_MODULE_FILES})
  get_filename_component(_brlcad_module_name "${_brlcad_module_file}" NAME)
  configure_file(
    "${_brlcad_module_file}"
    "${BRLCAD_BUILD_MODULE_DIR}/${_brlcad_module_name}"
    COPYONLY
  )
endforeach()
distclean("${BRLCAD_BUILD_MODULE_DIR}")

export(
  EXPORT BRLCADTargets
  NAMESPACE BRLCAD::
  FILE "${BRLCAD_BINARY_DIR}/BRLCADTargets.cmake"
)
distclean("${BRLCAD_BINARY_DIR}/BRLCADTargets.cmake")
if(BUILD_STATIC_LIBS)
  export(
    EXPORT BRLCADStaticTargets
    NAMESPACE BRLCAD::
    FILE "${BRLCAD_BINARY_DIR}/BRLCADStaticTargets.cmake"
  )
  distclean("${BRLCAD_BINARY_DIR}/BRLCADStaticTargets.cmake")
endif()

# Install-tree package files use the final installation prefix.
set(BRLCAD_INCLUDE_INSTALL_DIR "${INCLUDE_DIR}")
set(BRLCAD_LIB_INSTALL_DIR "${LIB_DIR}")
set(BRLCAD_DATA_INSTALL_DIR "${DATA_DIR}")
configure_package_config_file(
  "${BRLCAD_CMAKE_DIR}/BRLCADConfig.cmake.in"
  "${BRLCAD_BINARY_DIR}/CMakeFiles/BRLCADConfig.cmake"
  INSTALL_DESTINATION "${BRLCAD_CMAKE_INSTALL_DIR}"
  PATH_VARS
    BRLCAD_INCLUDE_INSTALL_DIR
    BRLCAD_LIB_INSTALL_DIR
    BRLCAD_DATA_INSTALL_DIR
)

install(
  FILES
    "${BRLCAD_BINARY_DIR}/CMakeFiles/BRLCADConfig.cmake"
    "${BRLCAD_BINARY_DIR}/BRLCADConfigVersion.cmake"
  DESTINATION "${BRLCAD_CMAKE_INSTALL_DIR}"
)

install(
  EXPORT BRLCADTargets
  NAMESPACE BRLCAD::
  FILE BRLCADTargets.cmake
  DESTINATION "${BRLCAD_CMAKE_INSTALL_DIR}"
)

if(BUILD_STATIC_LIBS)
  install(
    EXPORT BRLCADStaticTargets
    NAMESPACE BRLCAD::
    FILE BRLCADStaticTargets.cmake
    DESTINATION "${BRLCAD_CMAKE_INSTALL_DIR}"
  )
endif()

install(
  FILES ${BRLCAD_PACKAGE_MODULE_FILES}
  DESTINATION "${BRLCAD_MODULE_INSTALL_DIR}"
)

# Make sure we have the target dir
file(MAKE_DIRECTORY "${BRLCAD_BINARY_DIR}/${DATA_DIR}/data")

# Emit simple feature-test defines in sorted order.  Keeping these entries out
# of the immediate append stream makes brlcad_config.h deterministic when
# independent platform probes are evaluated in a different order.
get_property(_brlcad_deferred_defines GLOBAL PROPERTY BRLCAD_CONFIG_H_DEFERRED_DEFINES)
if(_brlcad_deferred_defines)
  list(SORT _brlcad_deferred_defines)
  list(REMOVE_DUPLICATES _brlcad_deferred_defines)
  foreach(_brlcad_def ${_brlcad_deferred_defines})
    config_h_append(BRLCAD "#define ${_brlcad_def}\n")
  endforeach()
endif()
unset(_brlcad_def)
unset(_brlcad_deferred_defines)

brlcad_append_native_windows_config()

# Finalize brlcad_config.h
config_h_append(BRLCAD "#endif /* __CONFIG_H__ */\n")
get_property(CONFIG_H_FILE_CONTENTS GLOBAL PROPERTY ${CMAKE_PROJECT_NAME}_CONFIG_H_CONTENTS)
set_source_files_properties(${CONFIG_H_FILE} PROPERTIES GENERATED TRUE)
file(WRITE ${CONFIG_H_FILE} "${CONFIG_H_FILE_CONTENTS}")
build_cfg_hdr(${CONFIG_H_FILE} ${INCLUDE_DIR}/brlcad)

#---------------------------------------------------------------------
# Rules for the toplevel documentation files
set(
  toplevel_DOCFILES
  AUTHORS
  CHANGES.adoc
  COPYING
  HACKING
  INSTALL
  ISSUES.adoc
  NEWS
  README
)
brlcad_adddata(toplevel_DOCFILES ".")

get_property(_brlcad_missing_manpages GLOBAL PROPERTY BRLCAD_EXEC_MISSING_MANPAGES)
if(_brlcad_missing_manpages)
  list(REMOVE_DUPLICATES _brlcad_missing_manpages)
  list(SORT _brlcad_missing_manpages)
  list(LENGTH _brlcad_missing_manpages _brlcad_missing_manpages_count)
  message("No man pages defined for ${_brlcad_missing_manpages_count} executables:")
  string(REPLACE ";" "\n" _brlcad_missing_manpages_list "${_brlcad_missing_manpages}")
  message("${_brlcad_missing_manpages_list}")
endif(_brlcad_missing_manpages)

get_property(_brlcad_arg_schema_execs GLOBAL PROPERTY BRLCAD_EXEC_ARG_SCHEMA_TARGETS)
get_property(_brlcad_no_options_execs GLOBAL PROPERTY BRLCAD_EXEC_NO_OPTIONS_TARGETS)
get_property(
  _brlcad_self_contained_execs
  GLOBAL
  PROPERTY BRLCAD_EXEC_SELF_CONTAINED_OPTIONS_TARGETS
)
get_property(_brlcad_unclassified_execs GLOBAL PROPERTY BRLCAD_EXEC_UNCLASSIFIED_TARGETS)
list(REMOVE_DUPLICATES _brlcad_arg_schema_execs)
list(REMOVE_DUPLICATES _brlcad_no_options_execs)
list(REMOVE_DUPLICATES _brlcad_self_contained_execs)
list(REMOVE_DUPLICATES _brlcad_unclassified_execs)
list(LENGTH _brlcad_arg_schema_execs _brlcad_arg_schema_execs_count)
list(LENGTH _brlcad_no_options_execs _brlcad_no_options_execs_count)
list(LENGTH _brlcad_self_contained_execs _brlcad_self_contained_execs_count)
list(LENGTH _brlcad_unclassified_execs _brlcad_unclassified_execs_count)
string(
  CONCAT
  _brlcad_exec_option_summary
  "Executable option handling: ${_brlcad_arg_schema_execs_count} BU_ARG, "
  "${_brlcad_no_options_execs_count} optionless, "
  "${_brlcad_self_contained_execs_count} self-contained, "
  "${_brlcad_unclassified_execs_count} unclassified"
)
message(STATUS "${_brlcad_exec_option_summary}")

# Now that everything is configured, print a summary of the build
# settings.
if(NOT BRLCAD_DISABLE_SUMMARY)
  include(BRLCAD_Summary)
  brlcad_summary()
endif(NOT BRLCAD_DISABLE_SUMMARY)

# *******************************************************************
# ***                      Timestamp Rules                        ***
# *******************************************************************
# Set up rules to print a timestamp string during build
set(BUILD_DELTA_START "${CMAKE_BINARY_DIR}/CMakeTmp/BUILD_DELTA_START")

add_custom_command(
  OUTPUT ${BUILD_DELTA_START}
  COMMAND "${CMAKE_COMMAND}" -DSTAMP_FILE=${BUILD_DELTA_START} -P "${BRLCAD_CMAKE_DIR}/scripts/timestamp.cmake"
  COMMENT ""
)
add_custom_target(
  timestamp
  ALL
  COMMAND "${CMAKE_COMMAND}" -DMSG=\"Build Time:\" -P "${BRLCAD_CMAKE_DIR}/scripts/printtime.cmake"
  DEPENDS ${BUILD_DELTA_START}
)
set_target_properties(timestamp PROPERTIES FOLDER "Compilation Utilities")
add_custom_target(
  buildtimedelta
  ALL
  COMMAND ${CMAKE_BINARY_DIR}/CMakeTmp/dreport${EXE_EXT} final ${BUILD_DELTA_START} ${CONFIG_DELTA_START}
  COMMAND ${CMAKE_COMMAND} -E remove ${BUILD_DELTA_START}
)
set_target_properties(buildtimedelta PROPERTIES FOLDER "Compilation Utilities")

#------------------------------------------------------------------------------
# We want the timestamp to come first, so make all targets depend on timestamp.
# Similarly, buildtimedelta needs to depend on every target not excluded from
# the default build list.  Doing this without function overrides for
# bookkeeping drives a minimum CMake version requirement of 3.7, in order to
# get the SUBDIRECTORIES and BUILDSYTEM_TARGETS properties.

# First, use the SUBDIRECTORIES property to build up a list of all
# active directories in CMake:
# https://cmake.org/cmake/help/latest/prop_dir/SUBDIRECTORIES.html
#
# We do this because we need to use get_property on them, and get_property will
# produce an error if we give it a non-CMake processed directory.  As a side
# benefit, it should also be considerably faster than using FILE_GLOB and
# trying to trim down the results.
set(ALL_DIRS)
get_property(SUBDIRS DIRECTORY "${CMAKE_SOURCE_DIR}" PROPERTY SUBDIRECTORIES)
while(SUBDIRS)
  list(POP_FRONT SUBDIRS CDIR)
  set(ALL_DIRS ${ALL_DIRS} ${CDIR})
  get_property(CSUBDIRS DIRECTORY "${CDIR}" PROPERTY SUBDIRECTORIES)
  set(SUBDIRS ${SUBDIRS} ${CSUBDIRS})
endwhile(SUBDIRS)

# Next, for all active directories, collect the list of targets using the
# BUILDSYSTEM_TARGETS property set on each directory.

# Iterate over all the SUBDIRECTORIES identified directories to build up the
# comprehensive set.  As target names are unique, we don't need to worry about
# removing duplicates.  Because we're using the set of all active directories
# assembled above, this should collect all build targets we need to care about
# for timestamping purposes.
set(ALL_TARGETS)
foreach(ad ${ALL_DIRS})
  get_property(DIR_TARGETS DIRECTORY "${ad}" PROPERTY BUILDSYSTEM_TARGETS SET)
  if(DIR_TARGETS)
    get_property(DIR_TARGETS DIRECTORY "${ad}" PROPERTY BUILDSYSTEM_TARGETS)
    set(ALL_TARGETS ${ALL_TARGETS} ${DIR_TARGETS})
  endif(DIR_TARGETS)
endforeach(ad ${ALL_DIRS})

# Now, set up the target dependencies for timestamp and buildtimedelta.  These
# dependencies will produce a build-tool-independent ordering that gives us the
# timing behavior we want.
foreach(ctarget ${ALL_TARGETS})
  if(NOT ${ctarget} MATCHES "timestamp")
    add_dependencies(${ctarget} timestamp)
    if(NOT ${ctarget} MATCHES "managed_files" AND NOT ${ctarget} MATCHES ".*_cp$" AND NOT ${ctarget} MATCHES "asciiquack" AND NOT ${ctarget} MATCHES ".*asciidoc.*")
      add_dependencies(${ctarget} managed_files)
    endif()
  endif(NOT ${ctarget} MATCHES "timestamp")
  if(NOT ${ctarget} MATCHES "buildtimedelta")
    get_target_property(not_in_all ${ctarget} EXCLUDE_FROM_ALL)
    get_target_property(not_in_default ${ctarget} EXCLUDE_FROM_DEFAULT_BUILD)
    if(NOT not_in_all AND NOT not_in_default)
      add_dependencies(buildtimedelta ${ctarget})
    endif(NOT not_in_all AND NOT not_in_default)
  endif(NOT ${ctarget} MATCHES "buildtimedelta")
endforeach(ctarget ${ALL_TARGETS})

#------------------------------------------------------------------------------
# Use the set of all directories assembled above to also set up distclean rules.
# This eliminates the need to override add_subdirectory.
foreach(ad ${ALL_DIRS})
  get_property(BDIR DIRECTORY "${ad}" PROPERTY BINARY_DIR)
  distclean("${BDIR}/CMakeFiles")
  distclean("${BDIR}/cmake_install.cmake")
  foreach(clearpattern ${DISTCLEAN_OUTFILES})
    distclean("${BDIR}/${clearpattern}")
  endforeach(clearpattern ${DISTCLEAN_OUTFILES})
endforeach(ad ${ALL_DIRS})

#------------------------------------------------------------------------------
# Generate the SBOM after all other install rules so it describes the actual
# install or CPack staging tree rather than the build tree.
get_property(BRLCAD_BEXT_COMPONENT_MANIFEST GLOBAL PROPERTY BRLCAD_BEXT_COMPONENT_MANIFEST)
get_property(BRLCAD_BEXT_SBOM GLOBAL PROPERTY BRLCAD_BEXT_SBOM)
get_property(
  BRLCAD_BEXT_INCORPORATED_COMPONENTS
  GLOBAL PROPERTY BRLCAD_BEXT_INCORPORATED_COMPONENTS
)
get_property(BRLCAD_BEXT_SBOM_REQUIRED GLOBAL PROPERTY BRLCAD_BEXT_SBOM_REQUIRED)
if(NOT BRLCAD_BEXT_SBOM_REQUIRED)
  set(BRLCAD_BEXT_SBOM_REQUIRED FALSE)
endif()
option(BRLCAD_SBOM_ALLOW_DIRTY "Allow non-release SBOMs from dirty source trees" OFF)
brlcad_repository_git_command(BRLCAD_SBOM_GIT_COMMAND)
execute_process(
  COMMAND ${BRLCAD_SBOM_GIT_COMMAND} rev-parse HEAD
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  RESULT_VARIABLE BRLCAD_SBOM_GIT_RESULT
  OUTPUT_VARIABLE BRLCAD_SBOM_REVISION
  OUTPUT_STRIP_TRAILING_WHITESPACE
)
if(NOT BRLCAD_SBOM_GIT_RESULT EQUAL 0)
  set(BRLCAD_SBOM_REVISION "${BRLCAD_VERSION}")
endif()
file(TIMESTAMP "${CMAKE_SOURCE_DIR}/CMakeLists.txt" BRLCAD_SBOM_CREATED "%Y-%m-%dT%H:%M:%SZ" UTC)
set(BRLCAD_SBOM_EXECUTABLE "$<TARGET_FILE:brlcad-sbom>")
set(BRLCAD_INSTALL_SBOM_SCRIPT_IN "${CMAKE_BINARY_DIR}/CMakeFiles/BRLCAD_GenerateInstallSbom.cmake.in")
set(BRLCAD_INSTALL_SBOM_SCRIPT "${CMAKE_BINARY_DIR}/CMakeFiles/BRLCAD_GenerateInstallSbom-$<CONFIG>.cmake")
configure_file(
  "${BRLCAD_CMAKE_DIR}/BRLCAD_GenerateInstallSbom.cmake.in"
  "${BRLCAD_INSTALL_SBOM_SCRIPT_IN}"
  @ONLY
)
file(GENERATE OUTPUT "${BRLCAD_INSTALL_SBOM_SCRIPT}" INPUT "${BRLCAD_INSTALL_SBOM_SCRIPT_IN}")
install(SCRIPT "${BRLCAD_INSTALL_SBOM_SCRIPT}")
distclean("${BRLCAD_INSTALL_SBOM_SCRIPT_IN}")

# CPack is used to produce tgz files, RPMS, etc.
#
# TODO - CPack's package_source makes lots of copies of files, which is a problem
# (or at least REALLY slows things down) if we want to include bext as part of the
# overall release tarballs.  May have to look into a custom solution to do the
# job more efficiently
brlcad_install_path_privacy()

brlinst_add_host()
if(BRLINST_HOST_BINARY_DIR)
  set(BRLINST_BUILTIN_INTEGRATION ON)
  include("${CMAKE_SOURCE_DIR}/misc/tools/brlinst/cmake/BRLCAD.cmake")
  brlinst_brlcad_configure()
endif()
include(BRLCAD_CPack)

# Some files to ignore for distcheck.  The files and directories prefixed with
# a "." character are "hidden" and may not be present, so check for them first.
set(hidden_files
  .github/actions/prepare-bext/action.yml
  .github/scripts/pgo-build.py
  .github/scripts/build-with-diagnostics.py
  .github/workflows/distcheck.yml
  .github/workflows/linux_interactive.yml
  .github/workflows/push.yml
  .github/workflows/scheduled.yml
  .gitattributes
  .gitignore
)
foreach(hf ${hidden_files})
  if(EXISTS ${CMAKE_SOURCE_DIR}/${hf})
    cmakefiles(${hf})
  endif(EXISTS ${CMAKE_SOURCE_DIR}/${hf})
endforeach(hf ${hidden_files})

set(toplevel_ignore_files
  AGENTS.md
  BUGS
  CMakeLists.txt
  ChangeLog
  TODO
)
cmakefiles(${toplevel_ignore_files})

# Handle some toplevel distclean listings
distclean("${CMAKE_BINARY_DIR}/CMakeCache.txt")
distclean("${CMAKE_BINARY_DIR}/cmakefiles.cmake")
distclean("${CMAKE_BINARY_DIR}/brlcadexec.cmake")
distclean("${CMAKE_BINARY_DIR}/cmake_install.cmake")
distclean("${CMAKE_BINARY_DIR}/install_manifest.txt")
distclean("${CMAKE_BINARY_DIR}/CMakeFiles")
distclean("${CMAKE_BINARY_DIR}/CMakeTmp")
distclean("${CMAKE_BINARY_DIR}/include/brlcad_config.h.in")
distclean("${CMAKE_BINARY_DIR}/CMakeDoxyfile.in")
distclean("${CMAKE_BINARY_DIR}/CMakeDoxygenDefaults.cmake")
distclean("${CMAKE_BINARY_DIR}/CPackProperties.cmake")
foreach(clearpattern ${DISTCLEAN_OUTFILES})
  distclean("${CMAKE_BINARY_DIR}/${clearpattern}")
endforeach(clearpattern ${DISTCLEAN_OUTFILES})
if("${CMAKE_GENERATOR}" MATCHES "Ninja*")
  distclean("${CMAKE_BINARY_DIR}/.ninja_log")
  distclean("${CMAKE_BINARY_DIR}/.ninja_deps")
endif("${CMAKE_GENERATOR}" MATCHES "Ninja*")

# ----------------------------------------------------------------------------
# Define a distcheck target.  This performs a variety of tests to determine
# whether BRL-CAD is in a distribution ready state.  Default to the standard
# set of tests - Debug and Release build configurations
include(Distcheck)

# ----------------------------------------------------------------------------
# Mark various miscellaneous things as advanced that we don't want in our
# default view
mark_as_advanced(CMAKE_BACKWARDS_COMPATIBILITY)
mark_as_advanced(EXECUTABLE_OUTPUT_PATH)
mark_as_advanced(LIBRARY_OUTPUT_PATH)
mark_as_advanced(CMAKE_CXX_COMPILER)
mark_as_advanced(CMAKE_C_COMPILER)
mark_as_advanced(CMAKE_AR)

# ----------------------------------------------------------------------------
# Because the build-time-delta needs a configure-file but comes at the
# end of the CMake configure, the preparation of the final distclean
# list must account for it.  Also, the distclean script itself must
# be added to the list, as it is generated by CMake
distclean("${CMAKE_BINARY_DIR}/CMakeTmp/timedelta_end.c")
get_property(CMAKE_DISTCLEAN_TARGET_LIST GLOBAL PROPERTY CMAKE_DISTCLEAN_TARGET_LIST)
list(REMOVE_DUPLICATES CMAKE_DISTCLEAN_TARGET_LIST)
configure_file("${BRLCAD_CMAKE_DIR}/distclean.cmake.in" "${BRLCAD_BINARY_DIR}/distclean.cmake" @ONLY)
distclean("${BRLCAD_BINARY_DIR}/distclean.cmake")
if("${CMAKE_GENERATOR}" MATCHES "Visual Studio")
  add_custom_target(distclean COMMAND ${CMAKE_COMMAND} -P "${BRLCAD_BINARY_DIR}/distclean.cmake")
else("${CMAKE_GENERATOR}" MATCHES "Visual Studio")
  add_custom_target(
    distclean
    COMMAND ${CMAKE_COMMAND} -E echo "Running clean target..."
    COMMAND ${CMAKE_COMMAND} --build ${BRLCAD_BINARY_DIR} --target clean
    COMMAND ${CMAKE_COMMAND} -E echo "Running clean target... done."
    COMMAND ${CMAKE_COMMAND} -P "${BRLCAD_BINARY_DIR}/distclean.cmake"
  )
endif("${CMAKE_GENERATOR}" MATCHES "Visual Studio")
if(TARGET distclean)
  set_target_properties(distclean PROPERTIES FOLDER "Compilation Utilities")
endif(TARGET distclean)

# Have touched every file that we are going to touch with the build system -
# time to write out our list for future processing.
get_property(CMAKE_IGNORE_FILES GLOBAL PROPERTY CMAKE_IGNORE_FILES)
list(REMOVE_DUPLICATES CMAKE_IGNORE_FILES)
string(REPLACE ";" "\n" CMAKE_IGNORE_FILES "${CMAKE_IGNORE_FILES}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/cmakefiles.cmake" "${CMAKE_IGNORE_FILES}")

get_property(BRLCAD_EXEC_FILES GLOBAL PROPERTY BRLCAD_EXEC_FILES)
list(REMOVE_DUPLICATES BRLCAD_EXEC_FILES)
list(SORT BRLCAD_EXEC_FILES)
string(REPLACE ";" "\n" BRLCAD_EXEC_FILES "${BRLCAD_EXEC_FILES}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/brlcadexec.cmake" "${BRLCAD_EXEC_FILES}")

# Done with all really time-consuming steps - do the configure time delta
execute_process(COMMAND "${CMAKE_BINARY_DIR}/CMakeTmp/dreport" "Elapsed configuration time: " "${CONFIG_DELTA_START}")

# Write out the Doxygen feature list
doxygen_feature_summary("${BRLCAD_BINARY_DIR}/CMakeTmp/features.dox")

# If requested, emit a snapshot of all configure test results.  This runs
# last so it captures every probe outcome, and is used to differentially
# validate that batched (and, later, Ninja-driven) probes produce results
# identical to the reference try_compile path.  See
# misc/CMake/probe_validation/ for the comparison tooling.
if(BRLCAD_PROBE_SNAPSHOT_FILE)
  brlcad_write_probe_snapshot("${BRLCAD_PROBE_SNAPSHOT_FILE}")
endif(BRLCAD_PROBE_SNAPSHOT_FILE)

add_custom_target(
  print-warning-message
  ${CMAKE_COMMAND} -E echo ""
  COMMAND ${CMAKE_COMMAND} -E echo "\"**********************************************************************\""
  COMMAND ${CMAKE_COMMAND} -E echo "NOTE: The \"test\" target runs all of BRL-CAD\\'s available unit tests"
  COMMAND ${CMAKE_COMMAND} -E echo "      including tests for API currently under development.  It is not"
  COMMAND ${CMAKE_COMMAND} -E echo "      necessarily cause for concern if any of these tests fail.  It is"
  COMMAND ${CMAKE_COMMAND} -E echo "      always helpful to fix tests that are failing, except this one."
  COMMAND ${CMAKE_COMMAND} -E echo "\"**********************************************************************\""
  COMMAND ${CMAKE_COMMAND} -E echo ""
  COMMAND false
)
set_target_properties(print-warning-message PROPERTIES FOLDER "Compilation Utilities")

add_test(
  NAME "NOTE: some 'test' tests are expected to fail, 'regress' must pass"
  COMMAND ${CMAKE_COMMAND} --build . --target print-warning-message
  )

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

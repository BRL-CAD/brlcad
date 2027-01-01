# Distributed under the OSI-approved BSD 3-Clause License.  See accompanying
# file Copyright.txt or https://cmake.org/licensing for details.

#[=======================================================================[.rst:
FindLIB3MF
----------

Find the lib3mf library (version 2 or newer) from the 3MF Consortium.

IMPORTED Targets
^^^^^^^^^^^^^^^^

This module defines :prop_tgt:`IMPORTED` target ``lib3mf::lib3mf``, if
lib3mf has been found.

Result Variables
^^^^^^^^^^^^^^^^

This module defines the following variables:

::

  LIB3MF_INCLUDE_DIRS   - where to find lib3mf_implicit.hpp
  LIB3MF_LIBRARIES      - List of libraries when using lib3mf.
  LIB3MF_FOUND          - True if lib3mf found.

Hints
^^^^^

A user may set ``LIB3MF_ROOT`` to a lib3mf installation root to tell this
module where to look.
#]=======================================================================]

if(POLICY CMP0144)
  cmake_policy(SET CMP0144 NEW)
endif()

find_package(lib3mf CONFIG QUIET)
if(TARGET lib3mf::lib3mf)
  set(LIB3MF_FOUND TRUE)
  get_target_property(LIB3MF_INCLUDE_DIRS lib3mf::lib3mf INTERFACE_INCLUDE_DIRECTORIES)
  set(LIB3MF_LIBRARIES lib3mf::lib3mf)
  return()
endif()

# lib3mf_implicit.hpp only exists in lib3mf 2.x, so the old 1.x API is
# never picked up by mistake.
find_path(LIB3MF_INCLUDE_DIR NAMES lib3mf_implicit.hpp PATH_SUFFIXES Bindings/Cpp lib3mf/Bindings/Cpp)

# lib3mf names its library file without the usual "lib" prefix
# (lib3mf.so, lib3mf.lib), so search for both spellings.
find_library(LIB3MF_LIBRARY NAMES 3mf lib3mf)

mark_as_advanced(LIB3MF_INCLUDE_DIR LIB3MF_LIBRARY)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(LIB3MF REQUIRED_VARS LIB3MF_LIBRARY LIB3MF_INCLUDE_DIR)

if(LIB3MF_FOUND)
  set(LIB3MF_INCLUDE_DIRS ${LIB3MF_INCLUDE_DIR})
  set(LIB3MF_LIBRARIES ${LIB3MF_LIBRARY})

  if(NOT TARGET lib3mf::lib3mf)
    add_library(lib3mf::lib3mf UNKNOWN IMPORTED)
    set_target_properties(
      lib3mf::lib3mf PROPERTIES
      INTERFACE_INCLUDE_DIRECTORIES "${LIB3MF_INCLUDE_DIRS}"
      IMPORTED_LOCATION "${LIB3MF_LIBRARY}"
    )
  endif()
endif()

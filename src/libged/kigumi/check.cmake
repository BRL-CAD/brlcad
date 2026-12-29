# An installed kigumiConfig.cmake can require missing dependencies even
# with QUIET.  Probe it in another CMake process so a failed search or a
# rejected imported target cannot affect other BRL-CAD components.
function(ged_find_kigumi)
  set(probe "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/KigumiCheck")
  set(src "${CMAKE_CURRENT_FUNCTION_LIST_DIR}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${src}/CMakeLists.txt")

  set(args -G "${CMAKE_GENERATOR}")
  if(CMAKE_GENERATOR_PLATFORM)
    list(APPEND args -A "${CMAKE_GENERATOR_PLATFORM}")
  endif()
  if(CMAKE_GENERATOR_TOOLSET)
    list(APPEND args -T "${CMAKE_GENERATOR_TOOLSET}")
  endif()
  # Reconsider package locations on each configure, including after a
  # package is removed or the user changes the search path.
  foreach(var IN ITEMS CMAKE_TOOLCHAIN_FILE CMAKE_CXX_COMPILER CMAKE_CXX_FLAGS
      CMAKE_BUILD_TYPE CMAKE_OSX_ARCHITECTURES CMAKE_OSX_SYSROOT
      CMAKE_FIND_ROOT_PATH kigumi_DIR kigumi_ROOT
      CMAKE_DISABLE_FIND_PACKAGE_kigumi)
    if(DEFINED ${var})
      string(REPLACE ";" "\\;" value "${${var}}")
      list(APPEND args "-D${var}=${value}")
    else()
      list(APPEND args "-U${var}")
    endif()
  endforeach()

  set(log "${probe}/probe.log")
  file(MAKE_DIRECTORY "${probe}")
  execute_process(
    COMMAND "${CMAKE_COMMAND}" -S "${src}" -B "${probe}" ${args}
      "-DCMAKE_PREFIX_PATH=${CMAKE_BINARY_DIR};${CMAKE_PREFIX_PATH}"
    OUTPUT_FILE "${log}" ERROR_FILE "${log}" RESULT_VARIABLE status)
  if(status EQUAL 0)
    file(STRINGS "${probe}/package.txt" kigumi_DIR)
    if(NOT kigumi_DIR)
      message(STATUS "Kigumi not found, disabling bot trim")
      return()
    endif()
    set(log "${probe}/build.log")
    execute_process(COMMAND "${CMAKE_COMMAND}" --build "${probe}"
      OUTPUT_FILE "${log}" ERROR_FILE "${log}" RESULT_VARIABLE status)
  endif()
  if(NOT status EQUAL 0)
    message(STATUS "Kigumi compatibility check failed, disabling bot trim (see ${log})")
    return()
  endif()

  # Load exactly the package whose public usage requirements passed.
  include(CMakeFindDependencyMacro)
  brlcad_find_package(kigumi CONFIG QUIET)
  if(TARGET kigumi::kigumi)
    message(STATUS "Kigumi supports C++17 plate trimming (${kigumi_DIR})")
  endif()
endfunction()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

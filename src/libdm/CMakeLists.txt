option(LIBDM_STATIC_CORE "Build eligible display backends into libdm" ON)

# Main libdm library
set(
  LIBDM_SRCS
  null/dm-Null.c
  null/if_null.c
  txt/if_debug.c
  adc.c
  asize.c
  axes.c
  clip.c
  dm-generic.c
  dm_init.cpp
  dm_plugins.cpp
  dm_util.c
  faceplate.c
  fb_window.cpp
  fb_generic.c
  fb_log.c
  fb_paged_io.c
  fb_rect.c
  fb_util.c
  fbserv.c
  grid.c
  if_disk.c
  if_mem.c
  if_remote.c
  if_stack.c
  labels.c
  options.c
  rect.c
  scale.c
  view.c
  vers.c
)

set_property(SOURCE dm_obj.c APPEND PROPERTY COMPILE_DEFINITIONS FB_USE_INTERNAL_API)
set_property(
  SOURCE dm_init.cpp fb_window.cpp
  APPEND
  PROPERTY COMPILE_DEFINITIONS "DM_PLUGIN_SUFFIX=\"${CMAKE_SHARED_LIBRARY_SUFFIX}\""
)

# Files related to key/mouse binding management
brlcad_manage_files(dm_bindings.json ${DATA_DIR}/bindings)
brlcad_manage_files(dm_schema.json ${DATA_DIR}/bindings)
brlcad_manage_files(fb_schema.json ${DATA_DIR}/bindings)

brlcad_find_package(PNG REQUIRED)

set(DM_LOCAL_INCLUDE_DIRS
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${PNG_INCLUDE_DIRS}
  ${BRLCAD_SOURCE_DIR}/src/libbg
)

set(LIBDM_PUBLIC_LIBS ${libdm_deps})

# Compile the shared implementation separately in each provider's owner.
# The native copy belongs to libdm; OSMesa and alternate providers compile
# the same source set with their own headers, definitions, and GL entry points.
set(DM_GL_IMPLEMENTATION_SRCS
  ${CMAKE_CURRENT_SOURCE_DIR}/dm-gl.c
  ${CMAKE_CURRENT_SOURCE_DIR}/dm-gl_lod.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/dm-extgl.cpp
)
if(BRLCAD_ENABLE_OPENGL AND OPENGL_TARGETS)
  list(APPEND LIBDM_SRCS ${DM_GL_IMPLEMENTATION_SRCS})
  list(APPEND LIBDM_PRIVATE_LIBS ${OPENGL_TARGETS})
endif()

# Note - libdm_deps is defined by ${BRLCAD_SOURCE_DIR}/src/source_dirs.cmake
brlcad_addlib(libdm "${LIBDM_SRCS}" "" "${DM_LOCAL_INCLUDE_DIRS}"
  PUBLIC_LIBS ${LIBDM_PUBLIC_LIBS}
  PRIVATE_LIBS PNG::PNG ${WINSOCK_LIB} ${LIBDM_PRIVATE_LIBS}
  UNITY_BUILD_SKIP dm_init.cpp fb_window.cpp faceplate.c view.c ${DM_GL_IMPLEMENTATION_SRCS} dm-extgl.cpp
)
set_target_properties(libdm PROPERTIES
  VERSION 20.0.1
  SOVERSION 20
)

if(OpenSSL_FOUND OR OPENSSL_FOUND)
  target_compile_definitions(libdm PRIVATE HAVE_PKG_TLS=1)
  if(TARGET libdm-obj)
    target_compile_definitions(libdm-obj PRIVATE HAVE_PKG_TLS=1)
  endif()
  if(TARGET libdm-brlcad-obj)
    target_compile_definitions(libdm-brlcad-obj PRIVATE HAVE_PKG_TLS=1)
  endif()
endif()

if(TARGET profont_ProFont_ttf_cp)
  add_dependencies(libdm profont_ProFont_ttf_cp)
endif()


add_custom_command(
  OUTPUT "${CMAKE_BINARY_DIR}/dm_plugins.sentinel"
  COMMAND ${CMAKE_COMMAND} -E touch "${CMAKE_BINARY_DIR}/dm_plugins.sentinel"
)
add_custom_target(dm_plugins_sentinel DEPENDS "${CMAKE_BINARY_DIR}/dm_plugins.sentinel")
set_target_properties(dm_plugins_sentinel PROPERTIES FOLDER "BRL-CAD Plugins/dm")

# BACKEND and FRAMEBUFFER name the interface objects for built-in registration.
# PLUGIN_ONLY retains isolation for alternate GL providers.
function(dm_plugin_library name)
  cmake_parse_arguments(DMPL "PLUGIN_ONLY" "BACKEND;FRAMEBUFFER" "LIBS;INCLUDES;SYSTEM_INCLUDES;DEFINITIONS;PLUGIN_SOURCES" ${ARGN})
  set(backend_sources ${DMPL_UNPARSED_ARGUMENTS})
  if(NOT backend_sources)
    message(FATAL_ERROR "dm_plugin_library(${name}) called with no source files")
  endif()

  if(LIBDM_STATIC_CORE AND NOT DMPL_PLUGIN_ONLY)
    if(NOT DMPL_BACKEND)
      message(FATAL_ERROR "dm_plugin_library(${name}) requires a built-in backend symbol")
    endif()
    set_property(GLOBAL APPEND PROPERTY DM_BUILTIN_DISPLAYS ${DMPL_BACKEND})
    if(DMPL_FRAMEBUFFER)
      set_property(GLOBAL APPEND PROPERTY DM_BUILTIN_FRAMEBUFFERS ${DMPL_FRAMEBUFFER})
    endif()

    set(absolute_sources)
    foreach(source ${backend_sources})
      get_filename_component(source "${source}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
      list(APPEND absolute_sources "${source}")
    endforeach()
    set(backend_sources ${absolute_sources})
    # These files compile in libdm's directory, so keep backend definitions
    # and local include paths on the sources and skip unity batches.
    set_source_files_properties(${backend_sources} TARGET_DIRECTORY libdm
      PROPERTIES SKIP_UNITY_BUILD_INCLUSION ON
    )
    if(DMPL_DEFINITIONS)
      set_property(SOURCE ${backend_sources} TARGET_DIRECTORY libdm APPEND
        PROPERTY COMPILE_DEFINITIONS ${DMPL_DEFINITIONS})
    endif()
    if(DMPL_INCLUDES)
      set_property(SOURCE ${backend_sources} TARGET_DIRECTORY libdm APPEND
        PROPERTY INCLUDE_DIRECTORIES ${DMPL_INCLUDES})
    endif()

    list(REMOVE_ITEM DMPL_LIBS libdm)
    brlcad_resolve_libdeps(backend_static_libs STATIC ${DMPL_LIBS})
    foreach(dm_target libdm libdm-static libdm-brlcad-obj)
      if(NOT TARGET ${dm_target})
        continue()
      endif()
      target_sources(${dm_target} PRIVATE ${backend_sources})
      if(DMPL_SYSTEM_INCLUDES)
        target_include_directories(${dm_target} SYSTEM PRIVATE ${DMPL_SYSTEM_INCLUDES})
      endif()
      if(dm_target STREQUAL "libdm-static")
        target_link_libraries(${dm_target} PRIVATE ${backend_static_libs})
      elseif(dm_target STREQUAL "libdm-brlcad-obj")
        brlcad_filter_aggregate_deps(backend_aggregate_libs ${DMPL_LIBS})
        brlcad_aggregate_dep_usage_requirements(${dm_target} ${DMPL_LIBS})
        target_link_libraries(${dm_target} PRIVATE ${backend_aggregate_libs})
      else()
        target_link_libraries(${dm_target} PRIVATE ${DMPL_LIBS})
      endif()
    endforeach()
    brlcad_register_aggregate_link_libs(${DMPL_LIBS})
  else()
    list(APPEND backend_sources ${DMPL_PLUGIN_SOURCES})
    add_library(${name} SHARED ${backend_sources})
    target_compile_definitions(${name} PRIVATE DM_PLUGIN BRLCADBUILD HAVE_CONFIG_H ${DMPL_DEFINITIONS})
    target_include_directories(${name} PRIVATE ${DMPL_INCLUDES})
    target_include_directories(${name} SYSTEM PRIVATE ${DMPL_SYSTEM_INCLUDES})
    target_link_libraries(${name} PRIVATE ${DMPL_LIBS})
    validate_style(${name} "${backend_sources}")
    plugin_setup(${name} dm)
    add_dependencies(dm_plugins_sentinel ${name})
    # On some platforms distclean has additional cleanup to do
    distclean("${CMAKE_BINARY_DIR}/${LIBEXEC_DIR}/dm/${name}.exp")
    distclean("${CMAKE_BINARY_DIR}/${LIBEXEC_DIR}/dm/${name}.pdb")
  endif()
endfunction()

# This target is supplied so applications wanting to run libdm
# commands at build time can depend on the plugins being built as well as
# libdm itself.
add_custom_target(dm_plugins ALL DEPENDS dm_plugins_sentinel)
set_target_properties(dm_plugins PROPERTIES FOLDER "BRL-CAD Plugins")

# Backend implementations
add_subdirectory(X)
add_subdirectory(extgl)
add_subdirectory(glx)
add_subdirectory(plot)
add_subdirectory(postscript)
add_subdirectory(qtgl)
add_subdirectory(swrast)
add_subdirectory(tkswrast)
add_subdirectory(txt)
add_subdirectory(wgl)

# Explicit references retain built-in backends when linking static archives.
get_property(DM_BUILTIN_DISPLAYS GLOBAL PROPERTY DM_BUILTIN_DISPLAYS)
get_property(DM_BUILTIN_FRAMEBUFFERS GLOBAL PROPERTY DM_BUILTIN_FRAMEBUFFERS)
set(DM_BUILTIN_DECLARATIONS "")
set(DM_BUILTIN_DISPLAY_ENTRIES "")
set(DM_BUILTIN_FRAMEBUFFER_ENTRIES "")
foreach(backend ${DM_BUILTIN_DISPLAYS})
  string(APPEND DM_BUILTIN_DECLARATIONS "extern struct dm ${backend};\n")
  string(APPEND DM_BUILTIN_DISPLAY_ENTRIES "    &${backend},\n")
endforeach()
foreach(backend ${DM_BUILTIN_FRAMEBUFFERS})
  string(APPEND DM_BUILTIN_DECLARATIONS "extern struct fb ${backend};\n")
  string(APPEND DM_BUILTIN_FRAMEBUFFER_ENTRIES "    &${backend},\n")
endforeach()
configure_file(dm_builtin.h.in dm_builtin.h @ONLY)
foreach(dm_target libdm libdm-obj libdm-static libdm-brlcad-obj)
  if(TARGET ${dm_target})
    target_include_directories(${dm_target} PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
  endif()
endforeach()

add_subdirectory(tests)

set(
  libdm_ignore_files
  CMakeLists.txt
  README
  README.bindings
  TODO
  dm-gl.c
  fb-gl.cpp
  dm-gl_lod.cpp
  dm_builtin.h.in
  dm-gl.h
  dm-extgl.cpp
  if_TEMPLATE.c
  null/dm-Null.h
  include/backends.h
  include/bindings_x11.h
  include/fb_window.h
  include/private.h
  include/calltable.h
  include/gl_text.h
  include/x11_font.h
  fontstash/LICENSE.fontstash
  fontstash/README.md
  fontstash/fontstash.h
  fontstash/glfontstash.h
)
cmakefiles(${libdm_ignore_files})

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

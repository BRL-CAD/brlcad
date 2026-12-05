set(PS_SRCS dm-ps.c)

if(BRLCAD_ENABLE_TCL)
  set(TCL_ENABLE_TK OFF)
  find_package_tcl(REQUIRED)

  dm_plugin_library(dm-ps
    ${PS_SRCS}
    BACKEND dm_ps
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
    SYSTEM_INCLUDES ${TCL_INCLUDE_PATH}
    LIBS libdm libbu ${TCL_LIBRARY}
  )
endif(BRLCAD_ENABLE_TCL)

cmakefiles(
  CMakeLists.txt
  ${PS_SRCS}
  dm-ps.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

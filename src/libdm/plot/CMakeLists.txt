set(PLOT_SRCS dm-plot.c)

if(BRLCAD_ENABLE_TCL)
  set(TCL_ENABLE_TK OFF)
  find_package_tcl(REQUIRED)

  dm_plugin_library(dm-plot
    ${PLOT_SRCS}
    BACKEND dm_plot
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}
    SYSTEM_INCLUDES ${TCL_INCLUDE_PATH}
    LIBS libdm libbu ${TCL_LIBRARY}
  )
endif(BRLCAD_ENABLE_TCL)

cmakefiles(
  ${PLOT_SRCS}
  CMakeLists.txt
  dm-plot.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

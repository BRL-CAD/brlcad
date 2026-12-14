brlcad_find_package(OSMESA REQUIRED)

if(BRLCAD_ENABLE_TK)
  set(TCL_ENABLE_TK ON)
  find_package_tcl(TCL)

  if(TCL_FOUND AND TK_FOUND)
    set(TKSWRAST_INCLUDE_DIRS
      ${CMAKE_CURRENT_SOURCE_DIR}
      ${CMAKE_CURRENT_SOURCE_DIR}/..
      ${BRLCAD_SOURCE_DIR}/include
      ${BRLCAD_SOURCE_DIR}/src/libbu
      ${BU_INCLUDE_DIRS}
    )
    # Third-party headers are system includes so their warnings do not
    # trip -Werror.  Aqua Tk installs its own Xlib emulation headers
    # (X11/*.h) alongside tk.h, so this matters there in particular.
    set(TKSWRAST_SYSTEM_INCLUDE_DIRS
      ${BRLCAD_BINARY_DIR}/include
      ${OSMESA_INCLUDE_DIR}
      ${TCL_INCLUDE_PATH}
      ${TK_INCLUDE_PATH}
    )

    set(TKSWRAST_LIBS
      libdm
      libbu
      STRUETYPE::STRUETYPE
      ${TCL_LIBRARY}
      ${TK_LIBRARY}
    )
    set(TKSWRAST_COMPILE_DEFINITIONS)
    list(APPEND TKSWRAST_COMPILE_DEFINITIONS BRLCADBUILD HAVE_CONFIG_H HAVE_TK OSMESA)

    # If Tk is using X11, we need the X11 headers/libs as well.  Aqua Tk
    # builds do not need or want these.
    if("${TK_WINDOWING_SYSTEM}" STREQUAL "x11")
      list(APPEND TKSWRAST_SYSTEM_INCLUDE_DIRS ${BRLCAD_X11_INCLUDE_DIRS})
      list(APPEND TKSWRAST_LIBS ${BRLCAD_X11_LIBRARIES})
      list(APPEND TKSWRAST_COMPILE_DEFINITIONS TKSWRAST_X11)
      # MIT-SHM lives in Xext, which FindX11 links with the system X11.
      if(X11_XShm_FOUND AND NOT BRLCAD_X11_PROVIDER_RESOLVED STREQUAL "XMIN")
        list(APPEND TKSWRAST_COMPILE_DEFINITIONS TKSWRAST_XSHM)
      endif()
    elseif("${TK_WINDOWING_SYSTEM}" STREQUAL "aqua")
      # Tk's Xlib emulation declares XPutImage and friends only for Aqua
      # builds that define this.
      list(APPEND TKSWRAST_COMPILE_DEFINITIONS MAC_OSX_TK)
    endif()

    include_directories(${TKSWRAST_INCLUDE_DIRS})
    include_directories(SYSTEM ${TKSWRAST_SYSTEM_INCLUDE_DIRS})

    add_definitions(-DUSE_MGL_NAMESPACE)

    set(TKSWRAST_SRCS dm-tkswrast.cpp)

    dm_plugin_library(dm-tkswrast
      ${TKSWRAST_SRCS}
      BACKEND dm_tkswrast
      INCLUDES ${TKSWRAST_INCLUDE_DIRS}
      SYSTEM_INCLUDES ${TKSWRAST_SYSTEM_INCLUDE_DIRS}
      LIBS ${TKSWRAST_LIBS}
      DEFINITIONS ${TKSWRAST_COMPILE_DEFINITIONS} USE_MGL_NAMESPACE DMGL_LOCAL_IMPLEMENTATION
    )
  endif(TCL_FOUND AND TK_FOUND)
endif(BRLCAD_ENABLE_TK)

cmakefiles(
  CMakeLists.txt
  dm-tkswrast.cpp
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8 cino=N-s

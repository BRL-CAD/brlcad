set(QTGL_SRCS
  dm-qtgl.cpp
  fb-qtgl.cpp
)

if(BRLCAD_ENABLE_QT AND BRLCAD_ENABLE_OPENGL AND OPENGL_TARGETS)

  find_package_qt(REQUIRED)

  include_directories(
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${BRLCAD_BINARY_DIR}/include
    ${BRLCAD_SOURCE_DIR}/include
    ${BRLCAD_SOURCE_DIR}/src/libbu
    ${BU_INCLUDE_DIRS}
  )

  set(qtgl_linklibs
    libdm
    libbu
    STRUETYPE::STRUETYPE
  )

  if(Qt6Widgets_FOUND)
    list(APPEND qtgl_linklibs
      Qt6::Core
      Qt6::Widgets
      Qt6::OpenGL
      Qt6::OpenGLWidgets
      ${OPENGL_TARGETS}
    )
  else()
    list(APPEND qtgl_linklibs
      Qt5::Core
      Qt5::Widgets
      Qt5::OpenGL
      ${OPENGL_TARGETS}
    )
  endif()

  dm_plugin_library(dm-qtgl
    ${QTGL_SRCS}
    BACKEND dm_qtgl
    FRAMEBUFFER qtgl_interface
    INCLUDES ${CMAKE_CURRENT_SOURCE_DIR} ${BRLCAD_SOURCE_DIR}/src/libbu
    DEFINITIONS FB_USE_INTERNAL_API
    LIBS ${qtgl_linklibs}
  )
endif()

cmakefiles(
  CMakeLists.txt
  ${QTGL_SRCS}
  dm-qtgl.h
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

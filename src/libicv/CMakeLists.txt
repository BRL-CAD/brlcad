brlcad_find_package(NETPBM REQUIRED)
brlcad_find_package(PNG REQUIRED)
brlcad_find_package(JPEG REQUIRED)
brlcad_find_package(STRUETYPE REQUIRED)
brlcad_find_package(OpenEXR 3.5 CONFIG REQUIRED)
cmake_push_check_state()
set(CMAKE_REQUIRED_INCLUDES ${JPEG_INCLUDE_DIRS} ${JPEG_INCLUDE_DIR})
brlcad_include_file("stddef.h;stdio.h;jpeglib.h" HAVE_JPEGLIB_H)
cmake_pop_check_state()
find_package_opencv()

if(TARGET JPEG::JPEG)
  if(JPEG_INCLUDE_DIRS)
    set_property(TARGET JPEG::JPEG APPEND PROPERTY INTERFACE_INCLUDE_DIRECTORIES "${JPEG_INCLUDE_DIRS}")
  endif()
  if(JPEG_LIBRARY_RELEASE)
    set_property(TARGET JPEG::JPEG APPEND PROPERTY IMPORTED_CONFIGURATIONS RELEASE)
    set_target_properties(JPEG::JPEG PROPERTIES IMPORTED_LOCATION_RELEASE "${JPEG_LIBRARY_RELEASE}")
  endif()
  if(JPEG_LIBRARY_DEBUG)
    set_property(TARGET JPEG::JPEG APPEND PROPERTY IMPORTED_CONFIGURATIONS DEBUG)
    set_target_properties(JPEG::JPEG PROPERTIES IMPORTED_LOCATION_DEBUG "${JPEG_LIBRARY_DEBUG}")
  endif()
  if(JPEG_LIBRARY)
    set_target_properties(JPEG::JPEG PROPERTIES IMPORTED_LOCATION "${JPEG_LIBRARY}")
  elseif(JPEG_LIBRARY_RELEASE)
    set_target_properties(JPEG::JPEG PROPERTIES IMPORTED_LOCATION "${JPEG_LIBRARY_RELEASE}")
  elseif(JPEG_LIBRARY_DEBUG)
    set_target_properties(JPEG::JPEG PROPERTIES IMPORTED_LOCATION "${JPEG_LIBRARY_DEBUG}")
  endif()
endif()

set(
  LIBICV_SOURCES
  PImgHash.cpp
  anim.cpp
  asciiart.cpp
  bw.c
  color_space.c
  crop.c
  diff.cpp
  diff_approx.cpp
  dpix.c
  encoding.c
  exr.cpp
  fileformat.c
  filter.c
  jpeg.c
  operations.c
  pix.c
  png.cpp
  ppm.c
  rle.cpp
  rot.c
  size.c
  stat.c
  sun.c
  svg.cpp
)


# Note - libicv_deps is defined by ${BRLCAD_SOURCE_DIR}/src/source_dirs.cmake
set(ICV_LIBS PNG::PNG NETPBM::NETPBM JPEG::JPEG STRUETYPE::STRUETYPE
  OpenEXR::OpenEXR)
set(LOCAL_ICV_INCLUDE_DIRS
  ${PNG_INCLUDE_DIRS}
  ${NETPBM_INCLUDE_DIR}
  ${JPEG_INCLUDE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}/../libbu
)

brlcad_addlib(libicv "${LIBICV_SOURCES}" "" "${LOCAL_ICV_INCLUDE_DIRS}"
  PUBLIC_LIBS ${libicv_deps}
  PRIVATE_LIBS ${ICV_LIBS}
)
set_target_properties(libicv PROPERTIES VERSION 20.0.1 SOVERSION 20)

if(TARGET profont_ProFont_ttf_cp)
  add_dependencies(libicv profont_ProFont_ttf_cp)
endif()

if(HIDE_INTERNAL_SYMBOLS)
  set_property(TARGET libicv APPEND PROPERTY COMPILE_DEFINITIONS NETPBM_DLL_IMPORTS)
  if(TARGET libicv-obj)
    set_property(TARGET libicv-obj APPEND PROPERTY COMPILE_DEFINITIONS NETPBM_DLL_IMPORTS)
  endif(TARGET libicv-obj)
  if(TARGET libicv-brlcad-obj)
    set_property(TARGET libicv-brlcad-obj APPEND PROPERTY COMPILE_DEFINITIONS NETPBM_DLL_IMPORTS)
  endif(TARGET libicv-brlcad-obj)
  # Anyone who needs to import libicv will also need to import the library defines
  set_property(TARGET libicv APPEND PROPERTY INTERFACE_COMPILE_DEFINITIONS NETPBM_DLL_IMPORTS)
endif(HIDE_INTERNAL_SYMBOLS)

add_subdirectory(tests)

cmakefiles(
  CMakeLists.txt
  PImgHash.h
  TODO
  apngmini.hpp
  gif_load.h
  icv_private.h
  msf_gif.h
  nanosvg.h
  nanosvgrast.h
  pixcii.hpp
  rle.hpp
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

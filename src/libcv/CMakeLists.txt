set(CV_INCLUDE_DIRS "${BRLCAD_BINARY_DIR}/include;${BRLCAD_SOURCE_DIR}/include")
brlcad_addlib(libcv "analysis.c;spectral.c;stats.c;transform.c;window.c" "${CV_INCLUDE_DIRS}" ""
  PRIVATE_LIBS libfft ${M_LIBRARY}
)
set_target_properties(libcv PROPERTIES VERSION 20.0.1 SOVERSION 20)

add_subdirectory(tests)
cmakefiles(CMakeLists.txt)

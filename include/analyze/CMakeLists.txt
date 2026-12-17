set(
  analyze_headers
  assembly.h
  contour.h
  debug.h
  defines.h
  density.h
  diff.h
  gqa.h
  grid.h
  heal.h
  info.h
  interior.h
  nirt.h
  polygonize.h
  sampling.h
  voxelize.h
  worker.h
)
brlcad_manage_files(analyze_headers ${INCLUDE_DIR}/brlcad/analyze REQUIRED libanalyze)

cmakefiles(CMakeLists.txt)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

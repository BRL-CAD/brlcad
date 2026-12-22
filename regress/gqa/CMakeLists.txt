set(GQA_GFILE "${CMAKE_SOURCE_DIR}/src/libged/tests/ged_tests.g")
set(TSCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-gqa_plot.cmake.in")
if(TARGET gqa AND TARGET bview_plot3 AND TARGET plot3stat)
  brlcad_regression_test(regress-gqa_plot "bview_plot3;gqa;plot3stat" TEST_SCRIPT "${TSCRIPT}" EXEC gqa VEXEC bview_plot3)
endif(TARGET gqa AND TARGET bview_plot3 AND TARGET plot3stat)

if(SH_EXEC AND TARGET mged AND TARGET gqa)
  brlcad_add_test(NAME regress-gqa COMMAND ${SH_EXEC} "${CMAKE_CURRENT_SOURCE_DIR}/gqa.sh" ${CMAKE_SOURCE_DIR})
  brlcad_regression_test(regress-gqa "gqa;mged" TEST_DEFINED)
endif(SH_EXEC AND TARGET mged AND TARGET gqa)

# list of temporary files
set(
  gqa_outfiles
  density_table.txt
  gqa.adj_air.plot3
  gqa.exp_air.plot3
  gqa.g
  gqa.gaps.plot3
  gqa.log
  gqa.mass_air.am.out
  gqa.mass_air.aw.out
  gqa.mass_mix.am.out
  gqa.mass_mix.aw.out
  gqa.mass_mix.u0.out
  gqa.missing_density.out
  gqa.mged
  gqa.overlaps.plot3
  gqa.ovlp_refine.out
  gqa.ovlp_sort_50.out
  gqa.ovlp_sort_100.out
  gqa.ovlp_vol.out
  gqa.ovlp_vol_azel.out
  gqa.ovlp_vol_cc.out
  gqa.sphere_adaptive.out
  gqa.volume.plot3
  ovlp_overlaps.plot3
  ovlpmulti_overlaps.plot3
)

set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_MAKE_CLEAN_FILES "${gqa_outfiles}")
distclean(${gqa_outfiles})

cmakefiles(
  CMakeLists.txt
  gqa.sh
  regress-gqa_plot.cmake.in
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

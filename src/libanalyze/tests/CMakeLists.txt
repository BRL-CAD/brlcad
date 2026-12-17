brlcad_addexec(analyze_contour contour.cpp "libanalyze;libwdb;librt;libbg;libbu" TEST)
brlcad_add_test(NAME analyze_contour COMMAND analyze_contour)

brlcad_addexec(analyze_interior interior.cpp "libanalyze;libwdb;librt;libbg;libbu" TEST)
brlcad_add_test(NAME analyze_interior COMMAND analyze_interior)

brlcad_addexec(analyze_raydiff raydiff.c "libanalyze;librt;libbu" TEST)
brlcad_addexec(analyze_sp solid_partitions.c "libanalyze;librt;libbu" TEST)
brlcad_addexec(analyze_nhit nhit.cpp "libanalyze;librt;libbu" TEST_USESDATA)
brlcad_addexec(analyze_voxelize voxelize.c "libanalyze;libwdb;librt;libbu" TEST)
brlcad_add_test(NAME analyze_voxelize COMMAND analyze_voxelize)
brlcad_addexec(analyze_sampling sampling_test.c "libanalyze;libbn" TEST)

#####################################
#      analyze_densities testing    #
#####################################
brlcad_addexec(analyze_densities density.cpp "libanalyze;libbu" TEST)
brlcad_addexec(analyze_assembly assembly.cpp "libanalyze;libbn;libbu" TEST)

brlcad_add_test(NAME analyze_densities_null        COMMAND analyze_densities)
brlcad_add_test(NAME analyze_densities_std        COMMAND analyze_densities std)
brlcad_add_test(NAME analyze_assembly             COMMAND analyze_assembly)
brlcad_add_test(NAME analyze_sampling_interval    COMMAND analyze_sampling)

cmakefiles(
  CMakeLists.txt
  arbs.g
  contour.cpp
  raydiff.g
  sampling_test.c
  voxelize.c
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

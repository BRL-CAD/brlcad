if(TARGET gcv-assetimport)
  gcv_regress_util("3mf" "tetra.3mf" DEPS "gcv;gcv-assetimport" GCV_OPTIONS "--input-format=assetimport" EXPECTED_FILE_SIZE "768")
endif(TARGET gcv-assetimport)

# Only one g->3mf export test can exist (they share the regress-g-3mf
# target), so prefer the dedicated plugin when it was built.
if(TARGET gcv-3mf)
  gcv_regress_util("3mf" "tetra.g" DEPS "gcv;gcv-3mf" EXPECTED_FILE_SIZE "1576" EXPORTER)
elseif(TARGET gcv-assetimport)
  gcv_regress_util("3mf" "tetra.g" DEPS "gcv;gcv-assetimport" GCV_OPTIONS "--output-format=assetimport" EXPECTED_FILE_SIZE "1052" EXPORTER)
endif(TARGET gcv-3mf)

cmakefiles(
  CMakeLists.txt
  tetra.3mf
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

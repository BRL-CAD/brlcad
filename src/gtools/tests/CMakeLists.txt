brlcad_addexec(bigdb bigdb.c "libged;libwdb;librt;libbu" TEST_USESDATA)

brlcad_add_test(
  NAME brep_audit_surface_trees_all
  COMMAND
    brep-audit --surface-trees-all --surface-tree-depth=0
    ${CMAKE_SOURCE_DIR}/regress/nurbs/sph.g
)

brlcad_add_test(
  NAME brep_audit_prep_repeat
  COMMAND
    brep-audit --prep-only --prep-repeat=3
    ${CMAKE_SOURCE_DIR}/regress/nurbs/sph.g sph.brep
)

brlcad_add_test(
  NAME brep_audit_ray_depth_compare
  COMMAND
    brep-audit --ray-depth-compare --ray-count=4 --feature-ray-count=3
    ${CMAKE_SOURCE_DIR}/regress/nurbs/sph.g sph.brep
)

brlcad_add_test(
  NAME brep_audit_ray_depth_compare_multiface
  COMMAND
    brep-audit --ray-depth-compare --ray-count=4 --feature-ray-count=3
    ${CMAKE_SOURCE_DIR}/src/libbrep/tests/nurbs_csg.g
    recursive_child_linkage_complex_subtractions.s
)

brlcad_add_test(NAME slow-bigdb_1gb COMMAND bigdb 1)
if(TEST slow-bigdb_1gb)
  set_property(TEST slow-bigdb_1gb PROPERTY SKIP_RETURN_CODE 123)
endif(TEST slow-bigdb_1gb)

brlcad_add_test(NAME slow-bigdb_5gb COMMAND bigdb 5)
if(TEST slow-bigdb_5gb)
  set_property(TEST slow-bigdb_5gb PROPERTY SKIP_RETURN_CODE 123)
endif(TEST slow-bigdb_5gb)

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  brlcad_add_test(NAME brep_audit_corpus COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/brep_audit_corpus.py")
endif()

cmakefiles(CMakeLists.txt brep_audit_corpus.py)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

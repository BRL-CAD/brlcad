set(RT_TEST_LIBS "librt;${M_LIBRARY}")

brlcad_addexec(rt_db_ident_test db_ident.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_db_ident COMMAND rt_db_ident_test)

brlcad_addexec(rt_db_timestamp db_timestamp.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_db_timestamp COMMAND rt_db_timestamp)

brlcad_addexec(rt_db_anim db_anim.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_db_anim COMMAND rt_db_anim)
brlcad_add_test(NAME rt_db_anim_instances COMMAND rt_db_anim)
if(BUILD_TESTING AND TARGET rt_db_anim)
  set_tests_properties(rt_db_anim PROPERTIES ENVIRONMENT "LIBRT_USE_COMB_INSTANCE_SPECIFIERS=0")
  set_tests_properties(rt_db_anim_instances PROPERTIES ENVIRONMENT "LIBRT_USE_COMB_INSTANCE_SPECIFIERS=1")
endif()

brlcad_addexec(rt_v4_region_test v4_region.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_v4_region COMMAND rt_v4_region_test)

if(TARGET librt-static)
  brlcad_addexec(rt_static_init static_init.cpp "librt-static;${M_LIBRARY}" TEST)
  brlcad_add_test(NAME rt_static_init COMMAND rt_static_init)
  if(BUILD_TESTING AND TARGET rt_static_init)
    set_tests_properties(rt_static_init PROPERTIES TIMEOUT 10)
  endif()
endif()

brlcad_addexec(bundle bundle.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_bundle COMMAND bundle)
set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_MAKE_CLEAN_FILES "${CMAKE_CURRENT_BINARY_DIR}/bundle.plot3")
distclean("${CMAKE_CURRENT_BINARY_DIR}/bundle.plot3")

brlcad_addexec(rt_pattern rt_pattern.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_pattern_5 COMMAND rt_pattern 5)
brlcad_add_test(NAME rt_pattern_6 COMMAND rt_pattern 6)
set_property(
  DIRECTORY
  APPEND
  PROPERTY ADDITIONAL_MAKE_CLEAN_FILES "${CMAKE_CURRENT_BINARY_DIR}/rt_pattern_test_5.plot3"
           "${CMAKE_CURRENT_BINARY_DIR}/rt_pattern_test_6.plot3"
)
distclean("${CMAKE_CURRENT_BINARY_DIR}/rt_pattern_test_5.plot3")
distclean("${CMAKE_CURRENT_BINARY_DIR}/rt_pattern_test_6.plot3")

brlcad_addexec(rt_timer_contract timer.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_timer_contract COMMAND rt_timer_contract)

brlcad_addexec(rt_dvec dvec.cpp "${RT_TEST_LIBS}" NO_STRICT TEST)
brlcad_add_test(NAME rt_dvec COMMAND rt_dvec)

brlcad_addexec(rt_ssi ssi.cpp "${RT_TEST_LIBS}" TEST)

# disabled prior to 7.22.2 release due to unresolved failures in the implementation
# BRLCAD_ADD_TEST(NAME rt_ssi COMMAND rt_ssi)

# NURBS testing
brlcad_addexec(rt_nurbs_tester nurbs_tests.cpp "librt;libbrep;libbu;${M_LIBRARY}" TEST)

brlcad_addexec(rt_brep_import brep_import.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_brep_import_invalid COMMAND rt_brep_import)

# disabled prior to 7.22.2 release due to unresolved failures in the implementation
#BRLCAD_ADD_TEST(NAME NURBS-get_closest_point-distinct_points nurbs_tester ${CMAKE_CURRENT_SOURCE_DIR}/nurbs_surfaces.g 1)

# materialX testing
#set(MATERIALX_LIBS ${CMAKE_CURRENT_SOURCE_DIR}/../../../MaterialXSource/lib/MaterialXCore.lib;${CMAKE_CURRENT_SOURCE_DIR}/../../../MaterialXSource/lib/MaterialXFormat.lib;${CMAKE_CURRENT_SOURCE_DIR}/../../../MaterialXSource/lib/MaterialXGenOsl.lib;${CMAKE_CURRENT_SOURCE_DIR}/../../../MaterialXSource/lib/MaterialXGenShader.lib)
set(USING_MATERIALX NO)
if(USING_MATERIALX)
  brlcad_addexec(materialx_test materialx_test.cpp "${RT_TEST_LIBS}" TEST)
  brlcad_add_test(NAME rt_mtlx_test COMMAND materialx_test)
else(USING_MATERIALX)
  cmakefiles(materialx_test.cpp)
endif(USING_MATERIALX)

# diff testing
brlcad_addexec(rt_diff diff.c "${RT_TEST_LIBS}" TEST)

brlcad_addexec(rt_default_object default_object.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_default_object COMMAND rt_default_object)

brlcad_addexec(rt_canonicalize canonicalize.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_canonicalize COMMAND rt_canonicalize)

brlcad_addexec(rt_db_name db_name.c "librt;libbu" TEST)
brlcad_add_test(NAME rt_db_name COMMAND rt_db_name)

brlcad_addexec(rt_db_version db_version.c "librt;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_db_version COMMAND rt_db_version)

brlcad_addexec(rt_db_paths db_paths.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_db_paths COMMAND rt_db_paths)

brlcad_addexec(rt_bound_internal bound_internal.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_bound_internal COMMAND rt_bound_internal)

brlcad_addexec(rt_extrude_bbox extrude_bbox.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_extrude_bbox COMMAND rt_extrude_bbox)
brlcad_addexec(rt_revolve_bbox revolve_bbox.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_revolve_bbox COMMAND rt_revolve_bbox)
brlcad_addexec(rt_revolve_shot revolve_shot.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_revolve_shot COMMAND rt_revolve_shot)
brlcad_addexec(rt_revolve_brep revolve_brep.cpp "librt;libbrep;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_revolve_brep COMMAND rt_revolve_brep)
brlcad_addexec(rt_extrude_bezier extrude_bezier.cpp "librt;libwdb;libbrep;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_extrude_bezier COMMAND rt_extrude_bezier)
brlcad_addexec(rt_extrude_bench extrude_bench.c "librt;libwdb;libbu;${M_LIBRARY}" NO_INSTALL)
brlcad_addexec(rt_sketch_bezier sketch_bezier.cpp "librt;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_sketch_bezier COMMAND rt_sketch_bezier)

brlcad_addexec(rt_inmem_write inmem_write.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_inmem_write COMMAND rt_inmem_write)

brlcad_addexec(rt_binunif binunif.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_binunif COMMAND rt_binunif)

brlcad_addexec(rt_tree_prune tree_prune.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_tree_prune COMMAND rt_tree_prune)

brlcad_addexec(rt_reprep_prune reprep_prune.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)

# Note - this feature is not available in a BRLCAD_ENABLE_RUNTIME_DEBUG=OFF
# build, since it has an unavoidable performance overhead in the hot loop to
# check if the setting is enabled.
if (BRLCAD_ENABLE_RUNTIME_DEBUG)
  brlcad_addexec(rt_rtcmp_capture rtcmp_capture.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
  brlcad_add_test(NAME rt_rtcmp_capture COMMAND rt_rtcmp_capture)
  brlcad_add_test(NAME rt_rtcmp_capture_primitives COMMAND rt_rtcmp_capture primitives)
  brlcad_add_test(NAME rt_reprep_prune COMMAND rt_reprep_prune)
endif()

brlcad_addexec(rt_submodel_xform submodel_xform.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_submodel_xform COMMAND rt_submodel_xform)

brlcad_addexec(rt_lcomb_large lcomb_large.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_lcomb_large COMMAND rt_lcomb_large)

if(BRLCAD_ENABLE_BINARY_ATTRIBUTES)
  brlcad_addexec(rt_binary_attribute binary_attribute.c "${RT_TEST_LIBS}" TEST)
  brlcad_add_test(NAME rt_binary_attribute COMMAND rt_binary_attribute)
endif(BRLCAD_ENABLE_BINARY_ATTRIBUTES)

# size testing
brlcad_addexec(db5_size db5_size.c "${RT_TEST_LIBS}" TEST)

# datum testing
brlcad_addexec(rt_datum rt_datum.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_datum_basic COMMAND rt_datum)

brlcad_addexec(rt_datum_annot_semantics datum_annot_semantics.c
  "librt;libwdb;libbv;libbu;${M_LIBRARY}" TEST)
if(TARGET osifont_osifont-lgpl3fe_ttf_cp)
  add_dependencies(rt_datum_annot_semantics osifont_osifont-lgpl3fe_ttf_cp)
endif()
brlcad_add_test(NAME rt_datum_annot_semantics COMMAND rt_datum_annot_semantics)

# perturb testing
#BRLCAD_ADDEXEC(rt_perturb rt_perturb.c "librt;libwdb" TEST)
#BRLCAD_ADD_TEST(NAME rt_perturb_basic COMMAND rt_perturb)

# cyclic path testing
brlcad_addexec(rt_cyclic cyclic.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_cyclic_basic COMMAND rt_cyclic ${CMAKE_CURRENT_SOURCE_DIR}/cyclic_tests.g)

brlcad_addexec(rt_cache cache.cpp "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_cache_serial_single_object COMMAND rt_cache 1)
brlcad_add_test(NAME rt_cache_parallel_single_object COMMAND rt_cache 2)
brlcad_add_test(NAME rt_cache_serial_multiple_identical_objects COMMAND rt_cache 3 10)
brlcad_add_test(NAME rt_cache_parallel_multiple_identical_objects  COMMAND rt_cache 4 10)
brlcad_add_test(NAME rt_cache_serial_multiple_different_objects COMMAND rt_cache 5 10)
brlcad_add_test(NAME rt_cache_parallel_multiple_different_objects  COMMAND rt_cache 6 10)
brlcad_add_test(NAME rt_cache_parallel_multiple_different_objects_hierarchy_1  COMMAND rt_cache 7 10)
brlcad_add_test(NAME rt_cache_empty_entry_recovery COMMAND rt_cache 14 10)
if(TEST rt_cache_empty_entry_recovery)
  set_tests_properties(rt_cache_empty_entry_recovery PROPERTIES TIMEOUT 30)
endif()
brlcad_add_test(NAME rt_cache_brep_depth_variants COMMAND rt_cache 8)
brlcad_add_test(NAME rt_cache_brep_concurrent_depth_variants COMMAND rt_cache 9)
brlcad_add_test(NAME rt_cache_payload_compression COMMAND rt_cache 11)
brlcad_add_test(NAME rt_cache_corruption_recovery COMMAND rt_cache 12)
brlcad_add_test(NAME rt_cache_format_migration COMMAND rt_cache 13)

# lod testing
brlcad_addexec(rt_lod lod.c "librt;libbg;${M_LIBRARY}" TEST)

# VDS vertex tree construction and traversal.  Compile the private VDS
# implementation into the test because its symbols are not part of librt's ABI.
brlcad_addexec(rt_vds_tree "vds_tree.c;../vds/vds.c" "libbu;${M_LIBRARY}" TEST)
if(TARGET rt_vds_tree)
  target_include_directories(rt_vds_tree PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../vds
  )
endif()
brlcad_add_test(NAME rt_vds_tree COMMAND rt_vds_tree)

# bv_polygon <-> sketch testing
brlcad_addexec(rt_bv_poly_sketch bv_poly_sketch.c "librt;libbv;${M_LIBRARY}" TEST)

# arb8 testing
brlcad_addexec(rt_arb8 arb8_tests.c "librt;libwdb;libbg;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_arb8_tests COMMAND rt_arb8)

# search stress and correctness testing
brlcad_addexec(rt_search_stress search_stress.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_search_stress COMMAND rt_search_stress)

# Tessellation timing utility (no automated test, just a tool)
brlcad_addexec(rt_tess_timing tess_timing.c "librt;libnmg;libwdb;libbu;${M_LIBRARY}" NO_INSTALL)

brlcad_addexec(bot_match bot_match.cpp "librt;libbg;${M_LIBRARY}" TEST)

brlcad_addexec(rt_bot_split
  "bot_split.cpp;../primitives/bot/decimate_validate.cpp"
  "librt;libbg;${M_LIBRARY}"
  TEST
)
if(TARGET rt_bot_split)
  target_include_directories(rt_bot_split PRIVATE ${BRLCAD_SOURCE_DIR}/src/libbg)
endif()
brlcad_add_test(NAME rt_bot_split COMMAND rt_bot_split)

brlcad_addexec(rt_ars_inside ars_inside.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_ars_inside COMMAND rt_ars_inside)

brlcad_addexec(rt_pnts_bounds pnts_bounds.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_pnts_bounds COMMAND rt_pnts_bounds)

brlcad_addexec(rt_sample_pnts sample_pnts.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_sample_pnts COMMAND rt_sample_pnts)

brlcad_addexec(rt_poly_roots_test poly_roots.c "librt;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_poly_roots COMMAND rt_poly_roots_test)

# boolweave testing
brlcad_addexec(rt_boolweave rt_boolweave.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_boolweave COMMAND rt_boolweave)

# ft_shot vs ft_vshot: validates the sph vectorized shot matches the
# scalar shot, and times the vector callback (short 0.1s/phase budget)
brlcad_addexec(rt_vshot vshot_test.cpp "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_vshot COMMAND rt_vshot 0.1)

# Primitive-generic vshot benchmark: shot*N vs vshot(N) across batch
# sizes with coherent + incoherent rays (long-running tool, not a test)
brlcad_addexec(rt_vshot_bench vshot_bench.cpp "${RT_TEST_LIBS}" NO_INSTALL)

# Tests for primitive editing
add_subdirectory(edit)

# prim_tess: NMG tessellation quality tests
brlcad_addexec(rt_prim_tess prim_tess.c "librt;libnmg;libwdb;libbg;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_prim_tess COMMAND rt_prim_tess)

# Solid primitive-to-BRep topology
brlcad_addexec(rt_primitive_brep primitive_brep.cpp "librt;libbrep;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_primitive_brep COMMAND rt_primitive_brep)

# Faceted B-Reps generated from implicit primitives
brlcad_addexec(rt_implicit_brep implicit_brep.cpp "librt;libbrep;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_implicit_brep COMMAND rt_implicit_brep)

# BREP archive I/O and concurrent import
brlcad_addexec(rt_brep_io brep_io.cpp "librt;libbrep;libbu;Threads::Threads;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_brep_io COMMAND rt_brep_io)

# Persistent crash-isolated B-Rep evaluation workers
brlcad_addexec(rt_brep_boolean_worker_test brep_boolean_worker.cpp "librt;libbrep;libwdb;libbu;${M_LIBRARY}" TEST)
add_dependencies(rt_brep_boolean_worker_test brep_boolean_worker)
brlcad_add_test(NAME rt_brep_boolean_worker COMMAND rt_brep_boolean_worker_test)
set_tests_properties(rt_brep_boolean_worker PROPERTIES TIMEOUT 60)

brlcad_addexec(rt_brep_analytic brep_analytic.cpp "librt;libbrep;libbn;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_brep_analytic COMMAND rt_brep_analytic)

# Directed analytic primitive vs converted-BRep ray intersections
find_package_eigen(REQUIRED)
brlcad_addexec(rt_brep_ray "brep_ray.cpp;brep_planes.cpp" "librt;libbrep;libwdb;libbu;${M_LIBRARY}" TEST)
if(TARGET rt_brep_ray)
  target_include_directories(rt_brep_ray SYSTEM PRIVATE "${EIGEN3_INCLUDE_DIR}")
  # Keep Eigen template instantiations out of the main ray test translation unit.
  set_target_properties(rt_brep_ray PROPERTIES UNITY_BUILD OFF)
endif()
brlcad_add_test(NAME rt_brep_ray_moving_planes COMMAND rt_brep_ray --moving-planes-test)
brlcad_add_test(NAME rt_brep_ray_midpoint COMMAND rt_brep_ray --moving-planes-test)
set_property(TEST rt_brep_ray_midpoint PROPERTY ENVIRONMENT
  "LIBRT_BREP_SOLVER=robust" "LIBRT_BREP_REFINEMENT_MIDPOINT=1" "LIBRT_BREP_PROFILE=1")
set_property(TEST rt_brep_ray_midpoint PROPERTY FAIL_REGULAR_EXPRESSION
  "BREP refinement midpoint: probes=0 ")
brlcad_add_test(NAME rt_brep_ray COMMAND rt_brep_ray --directed-only)
brlcad_add_test(
  NAME rt_brep_ray_incomplete_transaction_recovery
  COMMAND rt_brep_ray --incomplete-recovery-only --surface-tree-depth=3
)
foreach(mode fast selective deferred)
  brlcad_add_test(
    NAME rt_brep_ray_instances_${mode}
    COMMAND rt_brep_ray --instances-only --surface-tree-depth=2
  )
  set_property(TEST rt_brep_ray_instances_${mode} PROPERTY ENVIRONMENT "LIBRT_BREP_SHARE_INSTANCES=1")
endforeach()
set_property(TEST rt_brep_ray_instances_fast APPEND PROPERTY ENVIRONMENT "LIBRT_BREP_SOLVER=fast")
set_property(TEST rt_brep_ray_instances_selective rt_brep_ray_instances_deferred APPEND PROPERTY ENVIRONMENT
  "LIBRT_BREP_ROUTE_DIRECT=1" "LIBRT_BREP_ROUTE_PUBLISH=1")
set_property(TEST rt_brep_ray_instances_deferred APPEND PROPERTY ENVIRONMENT "LIBRT_BREP_DEFER_PREP=1")
brlcad_add_test(
  NAME rt_brep_ray_deferred_recovery
  COMMAND rt_brep_ray --deferred-recovery-only --surface-tree-depth=2
)
brlcad_add_test(
  NAME rt_brep_ray_deferred_eviction
  COMMAND rt_brep_ray --deferred-recovery-only --surface-tree-depth=2
)
# Compare routed publication with independent trim, pole and grazing
# oracles when the fast solver returns an empty or partial partition.
foreach(suite seam pole affine)
  brlcad_add_test(
    NAME rt_brep_ray_selective_${suite}
    COMMAND rt_brep_ray --${suite}-only --surface-tree-depth=2
  )
endforeach()
set_property(
  TEST rt_brep_ray_deferred_recovery rt_brep_ray_deferred_eviction
    rt_brep_ray_selective_seam rt_brep_ray_selective_pole rt_brep_ray_selective_affine
  PROPERTY ENVIRONMENT
    "LIBRT_BREP_ROUTE_DIRECT=1"
    "LIBRT_BREP_ROUTE_PUBLISH=1"
    "LIBRT_BREP_DEFER_PREP=1"
)
set_property(TEST rt_brep_ray_deferred_eviction APPEND PROPERTY ENVIRONMENT "LIBRT_BREP_CERT_CACHE_BYTES=0")
brlcad_add_test(
  NAME rt_brep_ray_status2_packless
  COMMAND rt_brep_ray --status2-routing-only
)
set_property(
  TEST rt_brep_ray_status2_packless
  PROPERTY ENVIRONMENT "LIBRT_BREP_ROUTING_PACK_CACHE_BYTES=0"
)

# Mixed collapsed-pole and regular BREP ray events
brlcad_addexec(rt_brep_mixed_pole brep_mixed_pole.cpp librt;libbrep;libbu;${M_LIBRARY} TEST)
brlcad_add_test(NAME rt_brep_mixed_pole COMMAND rt_brep_mixed_pole)

# Internal Bezier-span duplicate BREP ray events
brlcad_addexec(rt_brep_adjacent_span brep_adjacent_span.cpp "librt;libbrep;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_brep_adjacent_span COMMAND rt_brep_adjacent_span)

# Internal Bezier-span junction BREP ray events
brlcad_addexec(rt_brep_span_junction brep_span_junction.cpp "librt;libbrep;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_brep_span_junction COMMAND rt_brep_span_junction)
foreach(span_junction_face_index 0 1 2 3 4)
  brlcad_add_test(
    NAME rt_brep_span_junction_face_${span_junction_face_index}
    COMMAND rt_brep_span_junction ${span_junction_face_index})
endforeach()

brlcad_add_test(
  NAME rt_brep_ray_pole
  COMMAND rt_brep_ray --pole-only --surface-tree-depth=2
)
# Pole observations depend on the Newton seeds at each tree depth.
# Depth 3 formerly halved axial chords and depth 4 lost an oblique pair.
foreach(depth 3 4)
  brlcad_add_test(
    NAME rt_brep_ray_pole_depth_${depth}
    COMMAND rt_brep_ray --pole-only --surface-tree-depth=${depth}
  )
endforeach()
brlcad_add_test(NAME rt_brep_ray_crofton COMMAND rt_brep_ray --crofton-only)
brlcad_add_test(
  NAME rt_brep_ray_regular_stream
  COMMAND rt_brep_ray --regular-stream-only --surface-tree-depth=0
)
brlcad_add_test(
  NAME rt_brep_ray_crofton_hard
  COMMAND rt_brep_ray --crofton-hard-only
)
brlcad_add_test(NAME rt_brep_ray_seam COMMAND rt_brep_ray --seam-only)
brlcad_add_test(
  NAME rt_brep_ray_seam_authority
  COMMAND rt_brep_ray --seam-authority-only
)
brlcad_add_test(
  NAME rt_brep_ray_throughput
  COMMAND rt_brep_ray --throughput-only
)
brlcad_add_test(
  NAME rt_brep_ray_restriction
  COMMAND rt_brep_ray --restriction-only
)
brlcad_add_test(NAME rt_brep_ray_endpoint COMMAND rt_brep_ray --endpoint-only)
brlcad_add_test(
  NAME rt_brep_ray_nonisoparametric
  COMMAND rt_brep_ray --nonisoparametric-only
)
brlcad_add_test(
  NAME rt_brep_ray_contact_trim
  COMMAND rt_brep_ray --contact-trim-only
)
brlcad_add_test(
  NAME rt_brep_ray_defect
  COMMAND rt_brep_ray --defect-only
)
brlcad_add_test(NAME rt_brep_ray_interval COMMAND rt_brep_ray --interval-only)
brlcad_add_test(NAME rt_brep_ray_degree COMMAND rt_brep_ray --degree-only)
brlcad_add_test(
  NAME rt_brep_ray_local_root
  COMMAND rt_brep_ray --local-root-only
)
brlcad_add_test(
  NAME rt_brep_ray_evaluation_cache
  COMMAND rt_brep_ray --evaluation-cache-only
)
brlcad_add_test(NAME rt_brep_ray_cleanup COMMAND rt_brep_ray --cleanup-only)
brlcad_add_test(
  NAME rt_brep_ray_cleanup_reasons
  COMMAND rt_brep_ray --cleanup-reasons-only
)
brlcad_add_test(
  NAME rt_brep_ray_grazing_root
  COMMAND rt_brep_ray --grazing-root-only
)
brlcad_add_test(
  NAME rt_brep_ray_grazing_coarse
  COMMAND rt_brep_ray --surface-tree-depth=2 --grazing-root-only
)
brlcad_add_test(
  NAME rt_brep_ray_trim_interval
  COMMAND rt_brep_ray --trim-interval-only
)
brlcad_add_test(
  NAME rt_brep_ray_trim_classifier
  COMMAND rt_brep_ray --trim-classifier-only
)
brlcad_add_test(
  NAME rt_brep_ray_source_union
  COMMAND rt_brep_ray --source-union-only
)
brlcad_add_test(NAME rt_brep_ray_fold COMMAND rt_brep_ray --fold-only)
brlcad_add_test(NAME rt_brep_ray_affine COMMAND rt_brep_ray --affine-only)
brlcad_add_test(
  NAME rt_brep_ray_status2_routing
  COMMAND rt_brep_ray --status2-routing-only
)
set_property(
  TEST rt_brep_ray_status2_routing
  PROPERTY ENVIRONMENT "LIBRT_BREP_ROUTING_PACK_CACHE_BYTES=8388608"
)
brlcad_add_test(
  NAME rt_brep_ray_status2_proxy_throughput
  COMMAND rt_brep_ray --status2-proxy-throughput
)
brlcad_add_test(
  NAME rt_brep_ray_status2_proxy_polycurve_throughput
  COMMAND rt_brep_ray --status2-proxy-polycurve-throughput
)
brlcad_add_test(
  NAME rt_brep_ray_status2_polycurve_throughput
  COMMAND rt_brep_ray --status2-polycurve-throughput
)
set_tests_properties(
  rt_brep_ray_throughput
  rt_brep_ray_status2_proxy_throughput
  rt_brep_ray_status2_proxy_polycurve_throughput
  rt_brep_ray_status2_polycurve_throughput
  PROPERTIES RUN_SERIAL TRUE
)
brlcad_add_test(NAME rt_brep_ray_curve COMMAND rt_brep_ray --curve-only)
brlcad_add_test(NAME rt_brep_ray_plate COMMAND rt_brep_ray --plate-only)

# stand-alone Crofton estimator tests
brlcad_addexec(rt_crofton crofton.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_crofton COMMAND rt_crofton)

# standalone DSP surface area + volume checks
brlcad_addexec(rt_dsp_sa_vol_check dsp_sa_vol_check.c "librt;libbu" TEST)
brlcad_add_test(NAME rt_dsp_sa_vol_check COMMAND rt_dsp_sa_vol_check)
# "-c" compares against Crofton
brlcad_add_test(NAME rt_dsp_sa_vol_compare COMMAND rt_dsp_sa_vol_check -c)

# DSP raytrace consistency + timing check (HBB+DDA path)
brlcad_addexec(rt_dsp_raytrace_check dsp_raytrace_check.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_dsp_raytrace_check COMMAND rt_dsp_raytrace_check)

# in-memory test for primitives
brlcad_addexec(rt_invalid_inmem invalid_inmem.c "librt;libbn;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_test_invalid_in_memory COMMAND rt_invalid_inmem)

brlcad_addexec(rt_metaball_adjust metaball_adjust.c "${RT_TEST_LIBS}" TEST)
brlcad_add_test(NAME rt_metaball_adjust COMMAND rt_metaball_adjust)

brlcad_addexec(rt_external_view external_view.c "librt;libwdb;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_external_view COMMAND rt_external_view)

brlcad_addexec(rt_obj_dispatch obj_dispatch.c "librt;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_obj_dispatch COMMAND rt_obj_dispatch)

brlcad_addexec(rt_eto_wireframe eto_wireframe.c "librt;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME rt_eto_wireframe COMMAND rt_eto_wireframe)

set(
  distcheck_files
  CMakeLists.txt
  arb_intersect.g
  ars_inside.c
  binary_attribute.c
  binunif.c
  bound_internal.c
  brep_boolean_worker.cpp
  brep_boolean_tests.g
  brep_import.c
  brep_io.cpp
  brep_mixed_pole.cpp
  brep_analytic.cpp
  brep_nurbs_fixture.h
  brep_planes.cpp
  brep_planes.h
  brep_ray.cpp
  canonicalize.c
  crofton.c
  cyclic_tests.g
  datum_annot_semantics.c
  db_anim.c
  db_name.c
  db_paths.c
  db_timestamp.c
  db_version.c
  default_object.c
  dsp_raytrace_check.c
  dsp_sa_vol_check.c
  extrude_bench.c
  extrude_bbox.c
  extreme_ssi_test.g
  invalid_inmem.c
  implicit_brep.cpp
  lcomb_large.c
  matrix_tests.g
  metaball_adjust.c
  nurbs_surfaces.g
  pnts_bounds.c
  poly_roots.c
  prim_tess.c
  primitive_brep.cpp
  reprep_prune.c
  revolve_bbox.c
  revolve_brep.cpp
  revolve_shot.c
  rt_datum.c
  rt_perturb.c
  rtcmp_capture.c
  sample_pnts.c
  search_stress.c
  sketch.g
  static_init.cpp
  submodel_xform.c
  tess_timing.c
  timer.c
  tree_prune.c
  vds_tree.c
)

cmakefiles(${distcheck_files})

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

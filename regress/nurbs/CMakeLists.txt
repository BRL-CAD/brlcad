# All NURBS ray tests will use the same template script
set(TSCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-test.cmake.in")

if(TARGET NIST_MBE_PMI_3.g)
  set(NHIT_NAME "NIST03_MISS_01")
  set(NHIT_OPTS "-M -b")
  set(NHIT_GFILE "${DATA_DIR}/db/nist/NIST_MBE_PMI_3.g")
  set(NHIT_ARGS "Document -114.61944548140064626 -127.49462006675899772 -134.83948901109894791 35 25")
  brlcad_regression_test(regress-nurbs_${NHIT_NAME} "analyze_nhit;NIST_MBE_PMI_3.g" TEST_SCRIPT "${TSCRIPT}" EXEC analyze_nhit)
  distclean(${CMAKE_CURRENT_BINARY_DIR}/regress-nurbs_${NHIT_NAME}.log)
endif(TARGET NIST_MBE_PMI_3.g)

set(CSG_MODEL NIST_MBE_PMI_2.g)
set(CSG_OBJECT Document_item)
set(CSG_MAX_BREPS 6)
set(CSG_REFLEX_CAP_LIMITS 0.001 0.011)
set(CSG_REFLEX_CAP_FACES 34)
set(CSG_REFLEX_CAP_MOUNT_FACES 143)
set(CSG_REFLEX_CAP_MAX_BBOX_MM 900 720 420)
set(CSG_REFLEX_CAP_RAY_LIMIT_UM 11)
set(CSG_REFLEX_CAP_POSE "0.36 -0.48 0.8 40 0.8 0.6 0 -23 -0.48 0.64 0.6 11 0 0 0 1")
set(CSG_REFLEX_CAP_RAYS
  "xyz 279.6927915 -64.18499365 265.3647539\; dir -0.179508646 -0.6699353874 0.7203910207"
  "xyz 279.6927915 64.18499365 265.3647539\; dir -0.179508646 0.6699353874 0.7203910207"
  "xyz 775 500 260\; dir 0 -1 0"
  "xyz 6 500 260\; dir 0 -1 0"
  "xyz 610 251 350\; dir 0 0 -1"
  "xyz 610 -251 350\; dir 0 0 -1"
  "xyz 260.23 -650 362.2\; dir 0 1 0"
  "xyz -100 140.26 350.3\; dir 1 0 0"
  "xyz 736 224 500\; dir 0 0 -1"
  "xyz 75 500 225.5\; dir 0 -1 0"
  "xyz 520.23 -650 74.8\; dir 0 1 0"
  "xyz 640.23 -650 74.8\; dir 0 1 0"
  "xyz 210.23 -650 87.4\; dir 0 1 0"
)
set(CSG_OBLIQUE_CONE_ROLLS 2)
set(CSG_DRAFTED_PROFILE_ROLLS 2)
set(CSG_REFLEX_CAP_POSE_RAYS
  "xyz 521.2769903 101.2301187 40.74514297\; dir -0.9014827209 0.2524049699 -0.3515972626"
  "xyz 517.1113954 74.95233313 9.230334814\; dir -0.83325869 0.5455681492 -0.08964011456"
)
set(CSG_REFLEX_CAP_MOUNT_POSE_RAYS
  "xyz 599.1228 3.184 -609.8304\; dir -0.48 0.6 0.64"
  "xyz 642.3228 99.184 -667.4304\; dir -0.48 0.6 0.64"
  "xyz 497.6028 -244.816 -453.4704\; dir -0.48 0.6 0.64"
)
brlcad_regression_test(regress-nurbs_nist2_csg "mged;nirt;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")
unset(CSG_REFLEX_CAP_LIMITS)
unset(CSG_REFLEX_CAP_FACES)
unset(CSG_REFLEX_CAP_MOUNT_FACES)
unset(CSG_REFLEX_CAP_MAX_BBOX_MM)
unset(CSG_REFLEX_CAP_RAY_LIMIT_UM)
unset(CSG_REFLEX_CAP_POSE)
unset(CSG_REFLEX_CAP_RAYS)
unset(CSG_REFLEX_CAP_POSE_RAYS)
unset(CSG_REFLEX_CAP_MOUNT_POSE_RAYS)
unset(CSG_OBLIQUE_CONE_ROLLS)
unset(CSG_DRAFTED_PROFILE_ROLLS)

set(CSG_MODEL NIST_MBE_PMI_4.g)
set(CSG_OBJECT Document_item)
set(CSG_ONLY_REVOLVE OFF)
set(CSG_MAX_BREPS 2)
set(CSG_MIN_EXTRUDES 33)
set(CSG_TORUS_FITS 0.01 10 6)
set(CSG_TORUS_SEAM_FITS 12 4)
set(CSG_TORUS_CORNERS 4 0.011)
set(CSG_MAX_APPROXIMATE_BREPS 0)
set(CSG_DRAFTED_ROLL_STATIONS 8)
set(CSG_DRAFTED_POSE "0.36 -0.48 0.8 40 0.8 0.6 0 -23 -0.48 0.64 0.6 11 0 0 0 1")
set(CSG_DRAFTED_POSE_RAY "xyz 47.4 -144.75 167.8\; dir -0.8 0 -0.6")
set(CSG_APPROXIMATE_ASSEMBLY_RAYS
  "xyz -500 224.1 29.99\; dir 1 0 0"
  "xyz -350.5 -300 29.99\; dir 0 1 0"
  "xyz 390.5 161.85 -10\; dir 0 0 1"
  "xyz -500 228.81081 0.01\; dir 1 0 0"
  "xyz -170 0 100\; dir 0 0 -1"
  "xyz -170 23.75 100\; dir 0 0 -1"
  "xyz -140 0 100\; dir 0 0 -1"
)
set(CSG_APPROXIMATE_RAYS
  "dir -0.424264068712 -0.424264068712 -0.8\; xyz -306.825082063137 -187.726091889458 -38.6"
  "dir -0.706137715918 -0.706137715918 -0.052335956243\; xyz -308.659079219483 -189.560089045803 -19.973832021879"
  "dir -0.424264068712 -0.424264068712 -0.8\; xyz -310.774950023039 -191.675959849359 -0.6"
)
set(CSG_APPROXIMATE_RAY_LIMIT_UM 11)
set(CSG_RAYS
  "xyz 210 0 -130\; dir 0 0 1"
  "xyz 210 12.7 -130\; dir 0 0 1"
  "xyz 2 3 -130\; dir 0 0 1"
  "xyz 84 -37 -130\; dir 0 0 1"
  "xyz -293 95 10\; dir 0 0 -1"
  "xyz -140 -95 10\; dir 0 0 -1"
  "xyz -200 128 10\; dir 0 0 -1"
  "xyz -400 -95 -70\; dir 1 0 0"
  "xyz 117.25 111.855 -140\; dir 0 0 1"
  "xyz 117.25 -111.855 -140\; dir 0 0 1"
  "xyz -277 -44 -140\; dir 0 0 1"
  "xyz 39 -111 -140\; dir 0 0 1"
  "xyz 39 111 -140\; dir 0 0 1"
  "xyz -500 -140 -39\; dir 1 0 0"
  "xyz 33 -550 24\; dir 0 1 0"
  "xyz -308.654993 -50 100\; dir 0 0 -1"
)
brlcad_regression_test(regress-nurbs_nist4_csg "mged;nirt;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")
unset(CSG_MIN_EXTRUDES)
unset(CSG_TORUS_FITS)
unset(CSG_TORUS_SEAM_FITS)
unset(CSG_TORUS_CORNERS)
unset(CSG_MAX_APPROXIMATE_BREPS)
unset(CSG_DRAFTED_ROLL_STATIONS)
unset(CSG_DRAFTED_POSE)
unset(CSG_DRAFTED_POSE_RAY)
unset(CSG_APPROXIMATE_ASSEMBLY_RAYS)
unset(CSG_APPROXIMATE_RAYS)
unset(CSG_APPROXIMATE_RAY_LIMIT_UM)

set(CSG_MODEL NIST_MBE_PMI_5.g)
set(CSG_OBJECT Document_item)
set(CSG_MAX_BREPS 1)
set(CSG_AXIAL_PARTITION ON)
set(CSG_TORUS_FITS 0.02 4 0)
set(CSG_OFFSET_CYLINDER_FITS 4 0.011)
set(CSG_TRIM_PULLBACK_EDGES 8 10 184 244)
set(CSG_TRIM_PULLBACK_MIN_MM 2.5)
set(CSG_CROSSED_RAIL_LIMITS 0.001 0.011)
set(CSG_CROSSED_RAIL_MAX_BREP_FACES 56)
set(CSG_CROSSED_RAIL_RAY_LIMIT_UM 11)
set(CSG_CROSSED_RAIL_POSE "0.36 -0.48 0.8 40 0.8 0.6 0 -23 -0.48 0.64 0.6 11 0 0 0 1")
set(CSG_CROSSED_RAIL_POSE_RAYS
  "xyz -292 117 -213\; dir 0.8 0 0.6"
  "xyz -354.8021621621622 -111.92972972972973 -129.26378378378377\; dir 0.8 0 0.6"
  "xyz -407.92 -95.6 -58.44\; dir 0.8 0 0.6"
)
set(CSG_CROSSED_RAIL_RAYS
  "xyz 100 100 -400\; dir 0 0 1"
  "xyz 185 185 -400\; dir 0 0 1"
  "xyz -186 127 -400\; dir 0 0 1"
  "xyz -25 150 -400\; dir 0 0 1"
  "xyz -250 12.7 -400\; dir 0 0 1"
  "xyz -145.94594594594594 46.378378378378386 -400\; dir 0 0 1"
  "xyz -120 -26 3\; dir 1 0 0"
)
set(CSG_RAYS
  "xyz -120 -26 3\; dir 1 0 0"
  "xyz -120 -20 6\; dir 1 0 0"
  "xyz -67 -120 3\; dir 0 1 0"
  "xyz -67 -120 7.3\; dir 0 1 0"
  "xyz -20 -120 1.5\; dir 0 1 0"
  "xyz -120 67.59 0.074\; dir 1 0 0"
  "xyz -330 -275.05 -128.23\; dir 1 0 0"
  "xyz -350 -276.87 -101.65\; dir 1 0 0"
  "xyz -350 151.13 -36.17\; dir 1 0 0"
  "xyz -350 100.15 -6.345\; dir 1 0 0"
  "xyz -350 12.7 -7.45\; dir 1 0 0"
  "xyz -350 12.7 -7.47\; dir 1 0 0"
)
brlcad_regression_test(regress-nurbs_nist5_csg "mged;nirt;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")
unset(CSG_AXIAL_PARTITION)
unset(CSG_TORUS_FITS)
unset(CSG_OFFSET_CYLINDER_FITS)
unset(CSG_TRIM_PULLBACK_EDGES)
unset(CSG_TRIM_PULLBACK_MIN_MM)
unset(CSG_CROSSED_RAIL_LIMITS)
unset(CSG_CROSSED_RAIL_MAX_BREP_FACES)
unset(CSG_CROSSED_RAIL_RAY_LIMIT_UM)
unset(CSG_CROSSED_RAIL_POSE)
unset(CSG_CROSSED_RAIL_POSE_RAYS)
unset(CSG_CROSSED_RAIL_RAYS)

set(CSG_MODEL NIST_MBE_PMI_6.g)
set(CSG_OBJECT Document_item)
set(CSG_ONLY_REVOLVE OFF)
set(CSG_MAX_BREPS 0)
set(CSG_AUDIT ON)
set(CSG_RAYS
  "xyz 109.95 49.5 333.05\; dir 0 0 -1"
  "xyz 108.65 32 -25\; dir 0 0 1"
  "xyz 119.96 -25 32.05\; dir 0 1 0"
  "xyz 159.45 34.8 -25\; dir 0 0 1"
  "xyz 234.94 105 138.256\; dir 0 -1 0"
  "xyz 234.96 105 138.256\; dir 0 -1 0"
  "xyz 265 32 188.595\; dir -1 0 0"
  "xyz 265 62 260.985\; dir -1 0 0"
)
brlcad_regression_test(regress-nurbs_nist6_csg "mged;nirt;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")

set(CSG_MODEL NIST_MBE_PMI_7-10.g)
set(CSG_OBJECT Solid1)
set(CSG_MAX_BREPS 9)
set(CSG_MAX_BREP_FACES 52)
set(CSG_PARTITION_SHELLS 4)
set(CSG_CUTTER_SLABS 3)
set(CSG_BLEND_SHELLS 8)
set(CSG_APPROXIMATE_BLEND_PATCHES 8)
set(CSG_TANGENT_ENVELOPE_LIMIT 0.011)
set(CSG_TANGENT_ENVELOPE_TIGHT 0.0005)
set(CSG_TANGENT_ENVELOPE_CORNERS 4)
set(CSG_TANGENT_ENVELOPE_RAY_LIMIT_UM 11)
set(CSG_MAX_APPROXIMATE_BREPS 0)
set(CSG_TANGENT_ENVELOPE_RAYS
  "xyz 6.06367825121 0.240508769754 -10\; dir 0 0 1"
  "xyz 6.06367825121 0.240508769754 10\; dir 0 0 -1"
  "xyz 5.90959347893 -10 -4.24644003879\; dir 0 1 0"
  "xyz 4.74315915 0.00372147702 -8\; dir 0 0 1"
  "xyz 20.4914607 -4.35759823 2.74588456\; dir -0.999847695 0.0174524064 0"
  "xyz -20.4914607 -4.35759823 -2.74588456\; dir 0.999847695 0.0174524064 0"
)
set(CSG_RAYS
  "xyz 5.9 0.399 20\; dir 0 0 -1"
  "xyz 5.9 0.402 20\; dir 0 0 -1"
  "xyz 5.9 0.409 20\; dir 0 0 -1"
  "xyz 5.77 0.402 20\; dir 0 0 -1"
  "xyz 5.77 0.411 20\; dir 0 0 -1"
  "xyz 5.94 0.399 20\; dir 0 0 -1"
  "xyz 20 0.402 2.81919623\; dir -1 0 0"
  "xyz 20 0.409 2.82119623\; dir -1 0 0"
  "xyz 4.717 2 -4.254\; dir -0.08 -1 0.01"
  "xyz -5.985 2 -3.401\; dir 0.015 -1 -0.01"
  "xyz 20 -3.992 3.02\; dir -1 0 0"
  "xyz 20 -3.989 3.02\; dir -1 0 0"
  "xyz 20 -3.9908 3.02\; dir -1 -0.0001 0"
  "xyz 20 -4.209 3.02\; dir -1 0 0"
  "xyz 20 -4.208 3.02\; dir -1 0 0"
  "xyz 20 -4.075 2.751\; dir -1 0 0"
  "xyz -3.775 -4.13 20\; dir 0 0 -1"
  "xyz 3.78 2 -3.775\; dir 0 -1 0"
  "xyz -20 -4.15 -2.755\; dir 1 0 0"
  "xyz 20 -4.442 3.02\; dir -1 0 0"
  "xyz 20 -4.440 3.02\; dir -1 0 0"
  "xyz 20 -4.488 2.9\; dir -1 0 0"
  "xyz 20 -4.491 2.9\; dir -1 0 0"
  "xyz 3.839 2 2.839\; dir 0 -1 0"
  "xyz 3.855 2 2.855\; dir 0 -1 0"
  "xyz 5.6116171937758 -3.8588637784260 -22.8033659090994\; dir -0.0029998365134 -0.0099994550445 0.9999455044550"
  "xyz 5.4916237332412 -4.2588419802080 17.1944542690994\; dir 0.0029998365134 0.0099994550445 -0.9999455044550"
  "xyz -11.951092238425169 7.1149713138898285 10.705371950832479\; dir 0.5256234983261474 -0.5554884613579858 -0.6443232940888604"
  "xyz -3.408960911535701 -16.89775197694327 16.425374477777233\; dir -0.053229865220057154 0.6453521461467933 -0.7620283386543983"
)
brlcad_regression_test(regress-nurbs_nist7_csg "mged;nirt;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")

set(CSG_TRANSFORM_SOURCE ${CSG_OBJECT}.s)
set(CSG_TRANSFORM_MATRIX "0.8 -0.48 0.36 13 0.6 0.64 -0.48 -7 0 0.6 0.8 5 0 0 0 1")
set(CSG_OBJECT Solid1_tilted)
unset(CSG_TANGENT_ENVELOPE_TIGHT)
set(CSG_TANGENT_ENVELOPE_RAYS
  "xyz 14.1354983915 1.59213256337 -2.85569473815\; dir 0.36 -0.48 0.8"
  "xyz 21.3354983915 -8.00786743663 13.1443052619\; dir -0.36 0.48 -0.8"
  "xyz 20.9989563692 -7.81595269403 -4.39715203103\; dir -0.48 0.64 0.6"
  "xyz 13.912741011 -0.311722764707 -1.39776711379\; dir 0.36 -0.48 0.8"
  "xyz 32.473334152 1.187988964 4.58214871\; dir -0.80825531107 -0.5887390769 0.01047144384"
  "xyz -2.2900398512 -20.765714698 0.188733414\; dir 0.79150100093 0.6110781571 0.01047144384"
)
set(CSG_RAYS
  "xyz 11.1323366413894 4.8429131344405 -15.5580109943351\; dir 0.3623802508145 -0.4881733952749 0.7939567305372"
  "xyz 25.6275466739686 -14.6840226765561 16.2002582271547\; dir -0.3623802508145 0.4881733952749 -0.7939567305372"
  "xyz 17.499269029263424 -5.028531434076689 -0.14096716390220876\; dir 0.8536609177718002 0.0564285541557283 0.5177633202003615"
  "xyz 18.434620246951432 -5.4577290807478125 1.2189880923209913\; dir -0.023960739582059437 0.5325113189630902 -0.8460836708830106"
)
brlcad_regression_test(regress-nurbs_nist7_csg_tilted "mged;nirt;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")
unset(CSG_TRANSFORM_SOURCE)
unset(CSG_TRANSFORM_MATRIX)
unset(CSG_TANGENT_ENVELOPE_LIMIT)
unset(CSG_TANGENT_ENVELOPE_CORNERS)
unset(CSG_TANGENT_ENVELOPE_RAY_LIMIT_UM)
unset(CSG_TANGENT_ENVELOPE_RAYS)
unset(CSG_MAX_APPROXIMATE_BREPS)

set(CSG_OBJECT Solid1_1)
unset(CSG_AUDIT)
unset(CSG_PARTITION_SHELLS)
unset(CSG_CUTTER_SLABS)
unset(CSG_BLEND_SHELLS)
unset(CSG_APPROXIMATE_BLEND_PATCHES)
set(CSG_MAX_BREPS 1)
set(CSG_MAX_BREP_FACES 34)
set(CSG_RAIL_BLENDS 8 0.001 0.011)
set(CSG_RAIL_BLEND_RAY_LIMIT_UM 11)
set(CSG_RAIL_BLEND_RAYS
  "xyz 5.745849714285714 0.9422820512820513 8\; dir 0 0 -1"
  "xyz -8 0.9423569703729108 4.031937666666666\; dir 1 0 0"
  "xyz 5.749 8 -3.146\; dir 0 -1 0"
)
set(CSG_RAYS
  "xyz 20 0.8713701474 -4.3426075414\; dir -1 0 0"
  "xyz 20 2.39 3.095\; dir -1 0 0"
  "xyz -5.107 2.418 12\; dir 0 0 -1"
  "xyz -4.9 8 3.1124\; dir 0 -1 0"
  "xyz 5.659 8 -3.057\; dir 0 -1 0"
  "xyz -8 2.361 -3.611\; dir 1 0 0"
  "xyz -6.335488583030 -14.192470978749 1.879687719416\; dir 0.603670583467 0.757043188768 -0.249934865509"
  "xyz -6.149436436040 -14.363345578367 -1.806881342488\; dir 0.594368699160 0.765543577783 0.246310535653"
  "xyz -0.089739019318 -14.364797534719 7.862294003854\; dir 0.246195576242 0.765669799781 -0.594253730272"
  "xyz -0.166804341910 -14.190979511780 -8.052605093542\; dir 0.250048542878 0.756914991393 0.603784251210"
  "xyz 0.089739019318 -14.364797534719 7.862294003854\; dir -0.246195576242 0.765669799781 -0.594253730272"
  "xyz 0.089739019318 -14.362435633543 -7.866578690890\; dir -0.246195576242 0.765491294920 0.594483654645"
  "xyz 6.149436436039 -14.363887589895 1.802596655453\; dir -0.594368699160 0.765617516918 -0.246080611280"
  "xyz 6.149436436040 -14.363345578367 -1.806881342489\; dir -0.594368699160 0.765543577783 0.246310535653"
)
brlcad_regression_test(regress-nurbs_nist8_csg "mged;nirt;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")

set(CSG_OBJECT Solid1_3)
unset(CSG_MAX_BREP_FACES)
unset(CSG_RAIL_BLENDS)
unset(CSG_RAIL_BLEND_RAY_LIMIT_UM)
unset(CSG_RAIL_BLEND_RAYS)
set(CSG_MAX_BREPS 1)
set(CSG_TORUS_FITS 0.011 0 1)
set(CSG_ROLLING_BALL_RESIDUAL_MM 0.0005)
set(CSG_ROLLING_BALL_TIGHT_MM 0.0001)
set(CSG_CORRUGATION_DEVIATION 0.011)
set(CSG_CORRUGATION_RAY_LIMIT_UM 11)
set(CSG_CORRUGATION_ADDED_TORI 33)
set(CSG_CORRUGATION_MAX_BREP_FACES 69)
set(CSG_CORRUGATION_POSE "0.36 -0.48 0.8 40 0.8 0.6 0 -23 -0.48 0.64 0.6 11 0 0 0 1")
set(CSG_CORRUGATION_POSE_RAY "xyz 42.4856 -25.752 9.1942\; dir -0.48 0.6 0.64")
set(CSG_DRILLED_BORE_RAYS
  "xyz -5 -3.3410869565217394 -0.0528260869565218\; dir 1 0 0"
  "xyz -5 -3.35 -0.058074241475199795\; dir 1 0 0"
  "xyz -5 -3.228913043478261 0.07804347826086955\; dir 1 0 0"
  "xyz 0.09695652173913061 -4.5 0.07804347826086955\; dir 0 1 0"
  "xyz 0.944565217391304 -3.228913043478261 -1\; dir 0 0 1"
  "xyz 0.339130434782609 -4.5 2.041086956521739\; dir 0 1 0"
  "xyz -0.709166666666667 -4.5 1.690625\; dir 0 1 0"
  "xyz -0.737 -4.5 1.733264341202\; dir 0 1 0"
)
set(CSG_CORRUGATION_RAYS
  "${CSG_DRILLED_BORE_RAYS}"
  "xyz -2.4195 -4 1.12\; dir 0 1 0"
  "xyz -1.9865 -4 1.12\; dir 0 1 0"
  "xyz -2.2505 -4 1.12\; dir 0 1 0"
  "xyz -5 -2.77 1.12\; dir 1 0 0"
  "xyz -1.9865 -2.84 -1\; dir 0 0 1"
  "xyz -2.4195 -4 -0.347\; dir 0 1 0"
  "xyz -1.9865 -4 2.596\; dir 0 1 0"
  "xyz -2.2505 -4 -0.334\; dir 0 1 0"
  "xyz -2.2505 -4 2.559\; dir 0 1 0"
  "xyz -2.2505 -4 2.561\; dir 0 1 0"
  "xyz -2.2505 -2.751 -1\; dir 0 0 1"
  "xyz -5 -3.642398 1.12\; dir 1 0 0"
  "xyz -5 -3.640398 1.12\; dir 1 0 0"
  "xyz -5 -3.559658 1.12\; dir 1 0 0"
  "xyz -5 -3.557658 1.12\; dir 1 0 0"
  "xyz -5 -3.051847 1.12\; dir 1 0 0"
  "xyz -5 -3.049847 1.12\; dir 1 0 0"
  "xyz -1 -5 1.12\; dir 0 1 0"
  "xyz -3.658701 -3.61 -1\; dir 0 0 1"
  "xyz -3.656701 -3.61 -1\; dir 0 0 1"
  "xyz 1.179819 -3.61 -1\; dir 0 0 1"
  "xyz 1.181819 -3.61 -1\; dir 0 0 1"
  "xyz -5 -3.61 2.24\; dir 1 0 0"
  "xyz -5 -3.6405 2.4\; dir 1 0 0"
  "xyz -5 -3.63 0.1\; dir 1 0 0"
  "xyz -5 -3.6005 2.4\; dir 1 0 0"
  "xyz -5 -3.5595 2.23\; dir 1 0 0"
  "xyz -3.69 -3.58 -1\; dir 0 0 1"
  "xyz 1.214 -3.57 -1\; dir 0 0 1"
  "xyz -0.476 -4 1.123\; dir 0 1 0"
  "xyz -0.44 -4 0.905\; dir 0 1 0"
  "xyz -0.44 -4 1.341\; dir 0 1 0"
  "xyz -0.462 -4 0.874\; dir 0 1 0"
  "xyz -0.462 -4 1.372\; dir 0 1 0"
  "xyz -0.291 -4 1.123\; dir 0 1 0"
  "xyz -5 -2.85 1.123\; dir 1 0 0"
  "xyz -0.44 -2.85 -1\; dir 0 0 1"
  "xyz -3.606264968 -4 2.58611536\; dir 0 1 0"
  "xyz 1.2214697752 -4 0.621614006\; dir 0 1 0"
)
set(CSG_RAYS
  "${CSG_DRILLED_BORE_RAYS}"
  "xyz 0.2204 -4 1.8200\; dir 0 1 0"
  "xyz 0.632 -2.994 3\; dir 0 0 -1"
  "xyz -1 -2.985 2.030\; dir 1 0 0"
  "xyz 0.3 -4 0.14\; dir 0 1 0"
  "xyz 0.47 -4 0.14\; dir 0 1 0"
  "xyz 1.114 -4 -0.161\; dir 0 1 0"
)
brlcad_regression_test(regress-nurbs_nist10_csg "mged;nirt;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
unset(CSG_DRILLED_BORE_RAYS)
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")

set(CSG_MODEL NIST_MBE_PMI_11.g)
set(CSG_OBJECT Document_item)
unset(CSG_MAX_BREPS)
unset(CSG_TORUS_FITS)
unset(CSG_ROLLING_BALL_RESIDUAL_MM)
unset(CSG_ROLLING_BALL_TIGHT_MM)
unset(CSG_CORRUGATION_DEVIATION)
unset(CSG_CORRUGATION_RAY_LIMIT_UM)
unset(CSG_CORRUGATION_ADDED_TORI)
unset(CSG_CORRUGATION_MAX_BREP_FACES)
unset(CSG_CORRUGATION_POSE)
unset(CSG_CORRUGATION_POSE_RAY)
unset(CSG_CORRUGATION_RAYS)
unset(CSG_RAYS)
set(CSG_ONLY_REVOLVE ON)
brlcad_regression_test(regress-nurbs_nist11_csg "mged;${CSG_MODEL}" EXEC mged
  TEST_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/regress-nurbs-csg.cmake.in")
distclean("${CMAKE_CURRENT_BINARY_DIR}/${CSG_MODEL}-${CSG_OBJECT}-csg.g")

set(csg_bench_deps mged rt rtweight)
foreach(model IN ITEMS 1 2 3 4 5 6 7-10 11)
  list(APPEND csg_bench_deps "NIST_MBE_PMI_${model}.g")
endforeach()
set(csg_bench_available ON)
foreach(dependency IN LISTS csg_bench_deps)
  if(NOT TARGET "${dependency}")
    set(csg_bench_available OFF)
    break()
  endif()
endforeach()
if(csg_bench_available)
  set(CSG_BENCH_DIR "${CMAKE_CURRENT_BINARY_DIR}/csg-bench")
  configure_file(regress-nurbs-csg-bench.cmake.in regress-nurbs-csg-bench.cmake @ONLY)
  add_custom_target(regress-nurbs-csg-bench
    COMMAND "${CMAKE_COMMAND}" "-DMGED=$<TARGET_FILE:mged>" "-DRT=$<TARGET_FILE:rt>"
      "-DRTWEIGHT=$<TARGET_FILE:rtweight>"
      -P "${CMAKE_CURRENT_BINARY_DIR}/regress-nurbs-csg-bench.cmake"
    DEPENDS ${csg_bench_deps}
    USES_TERMINAL
    VERBATIM
  )
  add_target_deps(regress-nurbs-csg-bench ged_plugins)
  set_target_properties(regress-nurbs-csg-bench PROPERTIES
    EXCLUDE_FROM_DEFAULT_BUILD ON
    FOLDER "BRL-CAD Regression Tests/nurbs"
  )
  distclean("${CMAKE_CURRENT_BINARY_DIR}/regress-nurbs-csg-bench.cmake" "${CSG_BENCH_DIR}")
endif()

set(NHIT_NAME "PLATE_MODE_CYL_HIT_01")
set(NHIT_OPTS "-b")
set(NHIT_GFILE "${CMAKE_SOURCE_DIR}/src/libbrep/tests/plate_mode_samples.g")
set(NHIT_ARGS "sph.brep 0 0 0 0 0")
#BRLCAD_REGRESSION_TEST(regress-nurbs_${NHIT_NAME} "analyze_nhit" TEST_SCRIPT "${TSCRIPT}" EXEC analyze_nhit)
#set_target_properties(regress-nurbs-${NHIT_NAME} PROPERTIES FOLDER "BRL-CAD Regression Tests/nurbs")
#DISTCLEAN(${CMAKE_CURRENT_BINARY_DIR}/regress-nurbs_${NHIT_NAME}.log)

set(NHIT_NAME "SPH_SOLID_HIT_LEN_01")
set(NHIT_OPTS "-L 2000 -b")
set(NHIT_GFILE "${CMAKE_CURRENT_SOURCE_DIR}/sph.g")
set(NHIT_ARGS "sph.brep 0 0 0 0 0")
brlcad_regression_test(regress-nurbs_${NHIT_NAME} "analyze_nhit" TEST_SCRIPT "${TSCRIPT}" EXEC analyze_nhit)
distclean(${CMAKE_CURRENT_BINARY_DIR}/regress-nurbs_${NHIT_NAME}.log)

set(NHIT_NAME "BOX_PLATE_HIT_LEN_01")
set(NHIT_OPTS "-L .1 -b")
set(NHIT_GFILE "${CMAKE_SOURCE_DIR}/src/libbrep/tests/plate_mode_samples.g")
set(NHIT_ARGS "box.s 0 0 0 270 90")
brlcad_regression_test(regress-nurbs_${NHIT_NAME} "analyze_nhit" TEST_SCRIPT "${TSCRIPT}" EXEC analyze_nhit)
distclean(${CMAKE_CURRENT_BINARY_DIR}/regress-nurbs_${NHIT_NAME}.log)

cmakefiles(
  CMakeLists.txt
  README.md
  brep-3dm.tar.bz2
  regress-nurbs-test.cmake.in
  regress-nurbs-csg.cmake.in
  regress-nurbs-csg-bench.cmake.in
  sph.g
)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

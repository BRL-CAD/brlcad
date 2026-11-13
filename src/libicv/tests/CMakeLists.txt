brlcad_addexec(icv_robustness robustness.c "libicv;libbu;${M_LIBRARY}" TEST)
brlcad_add_test(NAME icv_robustness COMMAND icv_robustness)

brlcad_addexec(icv_exr_test exr_test.cpp "libicv;libbu;OpenEXR::OpenEXR" TEST)
brlcad_add_test(NAME icv_exr_test COMMAND icv_exr_test ${CMAKE_CURRENT_BINARY_DIR})
brlcad_add_test(NAME icv_exr_streams COMMAND ${CMAKE_COMMAND}
  "-DEXEC=$<TARGET_FILE:icv_exr_test>" -P "${CMAKE_CURRENT_SOURCE_DIR}/exr_streams.cmake")
cmakefiles(exr_streams.cmake)


brlcad_addexec(icv_demo demo.c "libicv;libbu" TEST)
brlcad_add_test(NAME icv_demo COMMAND icv_demo)

brlcad_addexec(icv_fileformat_test fileformat.c "libicv;libbu" TEST)
brlcad_add_test(NAME icv_fileformat_test COMMAND icv_fileformat_test)
if(BUILD_TESTING AND TARGET icv_fileformat_test)
  set_tests_properties(icv_fileformat_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endif()

brlcad_addexec(icv_svg_test svg.cpp "libicv;libbu" TEST)
brlcad_add_test(NAME icv_svg_test COMMAND icv_svg_test)
if(TARGET icv_svg_test AND TARGET profont_ProFont_ttf_cp)
  add_dependencies(icv_svg_test profont_ProFont_ttf_cp)
endif()

brlcad_addexec(icv_sun_test sun.c "libicv;libbu" TEST)
brlcad_add_test(NAME icv_sun_test COMMAND icv_sun_test)

brlcad_addexec(icv_rle rle.cpp "libicv;libbu" TEST)
brlcad_add_test(NAME icv_rle  COMMAND icv_rle)
distclean(
  ${CMAKE_CURRENT_BINARY_DIR}/test_invalid_channels.rle
  ${CMAKE_CURRENT_BINARY_DIR}/test_oversized.rle
)

brlcad_addexec(icv_diff_test icv_diff_test.c "libicv;libbu" TEST)
brlcad_add_test(NAME icv_diff_test COMMAND icv_diff_test ${CMAKE_CURRENT_BINARY_DIR})

brlcad_addexec(icv_png_json_test icv_png_json_test.cpp "libicv;libbu" TEST)
brlcad_add_test(NAME icv_png_json_test COMMAND icv_png_json_test ${CMAKE_CURRENT_BINARY_DIR})

brlcad_addexec(icv_pimghash "pimghash.cpp;../PImgHash.cpp" "libicv;libbu" TEST)
brlcad_add_test(NAME icv_pimghash COMMAND icv_pimghash)

brlcad_addexec(icv_apngmini apngmini.cpp "libicv;libbu;PNG::PNG;ZLIB::ZLIB" TEST)
brlcad_add_test(NAME icv_apngmini COMMAND icv_apngmini)

brlcad_addexec(icv_anim_test anim.cpp "libicv;libbu" TEST)
brlcad_add_test(NAME icv_anim_test COMMAND icv_anim_test "${CMAKE_CURRENT_SOURCE_DIR}/gears_animation.gif")
if(BUILD_TESTING AND TARGET icv_anim_test)
  set_tests_properties(icv_anim_test PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
endif()

cmakefiles(CMakeLists.txt anim.cpp gears_animation.gif svg.cpp)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

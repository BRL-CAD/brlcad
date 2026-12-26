function(ged_draw_test_dependencies test_target)
  if(NOT TARGET "${test_target}")
    return()
  endif()
  foreach(dependency IN LISTS ARGN)
    if(TARGET "${dependency}")
      add_dependencies("${test_target}" "${dependency}")
    endif()
  endforeach()
endfunction()

brlcad_addexec(ged_test_draw_color draw_color.cpp "libged;libwdb;librt;libbu" TEST)
ged_draw_test_dependencies(ged_test_draw_color ged_plugins)
brlcad_add_test(NAME ged_test_drawing_color COMMAND ged_test_draw_color)
if(TARGET ged_test_draw_color)
  set_property(TEST ged_test_drawing_color APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
endif()

set(draw_test_common_srcs util.cpp)
set(basic_view_test_srcs basic.cpp)
set(basic_view_test_ctrls basic.apng)
set(annotate_test_srcs annotate.cpp)
set(annotate_test_ctrls annotate.apng)
set(faceplate_test_srcs faceplate.cpp)
set(faceplate_test_ctrls faceplate.apng)
set(lod_test_srcs lod.cpp)
set(lod_test_ctrls lod.apng)
set(select_test_srcs select.cpp)
set(select_test_ctrls select.apng)
set(quad_test_srcs quad.cpp)
set(quad_test_ctrls quad_00.apng quad_01.apng quad_02.apng quad_03.apng)
set(aet_test_srcs aet.cpp)
set(aet_test_ctrls aet_00.apng aet_01.apng aet_02.apng aet_03.apng)
set(texture_test_srcs texture.cpp)
set(fog_test_srcs fog.cpp)
set(cobb_edit_test_srcs cobb_edit.cpp)
set(cobb_edit_test_ctrls cobb_edit.apng)

if(TARGET libdm)
  set(draw_test_libs libged libdm PNG::PNG ZLIB::ZLIB Threads::Threads)
  set(draw_test_deps dm-swrast ged_plugins)

  brlcad_addexec(ged_test_draw "${basic_view_test_srcs};${draw_test_common_srcs}" "${draw_test_libs}" TEST)
  ged_draw_test_dependencies(ged_test_draw ${draw_test_deps})
  brlcad_add_test(NAME ged_test_drawing_basic COMMAND ged_test_draw -c "${CMAKE_CURRENT_SOURCE_DIR}")

  brlcad_addexec(ged_test_annotate "${annotate_test_srcs};${draw_test_common_srcs}" "${draw_test_libs}" TEST)
  ged_draw_test_dependencies(ged_test_annotate ${draw_test_deps})
  # Database targets are configured after libged, including in component builds.
  cmake_language(
    DEFER DIRECTORY "${CMAKE_SOURCE_DIR}"
    CALL ged_draw_test_dependencies ged_test_annotate m35.g
  )
  brlcad_add_test(
    NAME ged_test_drawing_annotate
    COMMAND ged_test_annotate "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/${DATA_DIR}/db/m35.g"
  )
  distclean(${CMAKE_CURRENT_BINARY_DIR}/m35_annotate_tmp.g)
  distclean(${CMAKE_CURRENT_BINARY_DIR}/ged_annotate_test_cache)

  brlcad_addexec(ged_test_faceplate "${faceplate_test_srcs};${draw_test_common_srcs}" "${draw_test_libs}" TEST)
  ged_draw_test_dependencies(ged_test_faceplate ${draw_test_deps})
  brlcad_add_test(NAME ged_test_drawing_faceplate COMMAND ged_test_faceplate -c "${CMAKE_CURRENT_SOURCE_DIR}")
  distclean(${CMAKE_CURRENT_BINARY_DIR}/ged_draw_test_fp_cache)

  brlcad_addexec(ged_test_lod "${lod_test_srcs};${draw_test_common_srcs}" "${draw_test_libs}" TEST)
  ged_draw_test_dependencies(ged_test_lod ${draw_test_deps})
  brlcad_add_test(NAME ged_test_drawing_lod COMMAND ged_test_lod -c "${CMAKE_CURRENT_SOURCE_DIR}")
  distclean(${CMAKE_CURRENT_BINARY_DIR}/moss_lod_tmp.g)

  if(TARGET dm-swrast OR LIBDM_STATIC_CORE)
    brlcad_addexec(ged_test_draw_fog "${fog_test_srcs}" "libged;libdm;libwdb" TEST)
    ged_draw_test_dependencies(ged_test_draw_fog ${draw_test_deps})
    brlcad_add_test(NAME ged_test_drawing_fog COMMAND ged_test_draw_fog)
    set_property(TEST ged_test_drawing_fog APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})

    brlcad_addexec(ged_test_draw_texture "${texture_test_srcs}" "libged;libdm;libwdb" TEST)
    ged_draw_test_dependencies(ged_test_draw_texture ${draw_test_deps})
    brlcad_add_test(NAME ged_test_drawing_texture COMMAND ged_test_draw_texture)

    brlcad_addexec(ged_test_cobb_edit "${cobb_edit_test_srcs};${draw_test_common_srcs}" "${draw_test_libs};libicv;libbrep" TEST)
    ged_draw_test_dependencies(ged_test_cobb_edit ${draw_test_deps})
    cmake_language(
      DEFER DIRECTORY "${CMAKE_SOURCE_DIR}"
      CALL ged_draw_test_dependencies ged_test_cobb_edit brep_cobb
    )
    brlcad_add_test(
      NAME ged_test_drawing_cobb_edit
      COMMAND ged_test_cobb_edit -b $<TARGET_FILE:brep_cobb> -c "${CMAKE_CURRENT_SOURCE_DIR}"
    )
    set_property(TEST ged_test_drawing_cobb_edit APPEND PROPERTY ENVIRONMENT BRLCAD_ROOT=${CMAKE_BINARY_DIR})
    distclean(${CMAKE_CURRENT_BINARY_DIR}/cobb_edit.apng)
    distclean(${CMAKE_CURRENT_BINARY_DIR}/cobb_edit_tmp.g)
    distclean(${CMAKE_CURRENT_BINARY_DIR}/ged_cobb_edit_test_cache)
  endif()

  brlcad_addexec(ged_test_select_draw "${select_test_srcs};${draw_test_common_srcs}" "${draw_test_libs}" TEST)
  ged_draw_test_dependencies(ged_test_select_draw ${draw_test_deps})
  brlcad_add_test(NAME ged_test_drawing_select COMMAND ged_test_select_draw -c "${CMAKE_CURRENT_SOURCE_DIR}")
  distclean(${CMAKE_CURRENT_BINARY_DIR}/moss_select_tmp.g)

  brlcad_addexec(ged_test_quad "${quad_test_srcs};${draw_test_common_srcs}" "${draw_test_libs}" TEST)
  ged_draw_test_dependencies(ged_test_quad ${draw_test_deps})
  brlcad_add_test(NAME ged_test_drawing_quad COMMAND ged_test_quad -c "${CMAKE_CURRENT_SOURCE_DIR}")
  distclean(${CMAKE_CURRENT_BINARY_DIR}/moss_quad_tmp.g)

  # The idea here is to test view stability across resize events.
  # Note on APNG animation playback: These control images combine test frames of
  # different sizes (e.g. 512x512, 600x600). Viewers that play these animations
  # will use a global canvas size (600x600) and smaller frames will not fill
  # the canvas, causing viewers to flash a transparent or white background for
  # the unfilled space. This is purely visual when viewed natively, and the
  # extraction tool recovers the original exact frame dimensions perfectly.
  brlcad_addexec(ged_test_aet "${aet_test_srcs};${draw_test_common_srcs}" "${draw_test_libs}" TEST)
  ged_draw_test_dependencies(ged_test_aet ${draw_test_deps})
  # AET test execution is not ready yet.
endif()

cmakefiles(
  README
  empty.png
  moss.g
  moss.png
  rook.g
  ${draw_test_common_srcs}
  ${basic_view_test_srcs}
  ${basic_view_test_ctrls}
  ${annotate_test_srcs}
  ${annotate_test_ctrls}
  ${faceplate_test_srcs}
  ${faceplate_test_ctrls}
  ${lod_test_srcs}
  ${lod_test_ctrls}
  ${select_test_srcs}
  ${select_test_ctrls}
  ${quad_test_srcs}
  ${quad_test_ctrls}
  ${aet_test_srcs}
  ${aet_test_ctrls}
  ${texture_test_srcs}
  ${fog_test_srcs}
  ${cobb_edit_test_srcs}
  ${cobb_edit_test_ctrls}
)

cmakefiles(CMakeLists.txt)

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

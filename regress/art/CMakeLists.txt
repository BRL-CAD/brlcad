set(ART_TEST_SHADER_NAMES
  art_diffuse
  art_color
  art_uv
  art_normals
  art_footprints
  art_parameters
  art_texture
  art_emission
  art_graph_value
  art_bump_field
  art_bump_normal
  art_sdk_helpers
  art_normal_reference
  art_color_check
  art_transfer
  art_image_field
  art_array_values
  art_absorption_reference
  art_refraction_reference
  art_mirror_mixture
  art_mirror_node
  art_surface_reference
  art_coat_source
  art_coat_reference
  art_instance_materials
)
cmakefiles(CMakeLists.txt art_scene.cpp art_test_mesh.h art_test_commands.cmake
  regress-art.cmake.in regress-art-bump.cmake.in regress-art-normal.cmake.in
  regress-art-texture.cmake.in regress-art-color.cmake.in
  regress-art-image-maps.cmake.in regress-art-resources.cmake.in
  regress-art-transmission.cmake.in regress-art-refraction.cmake.in
  regress-art-mixture.cmake.in regress-art-surface.cmake.in
  regress-art-metal-energy.cmake.in regress-art-coat.cmake.in
  regress-art-materials.cmake.in regress-art-inspect.cmake.in)
foreach(shader IN LISTS ART_TEST_SHADER_NAMES)
  cmakefiles("${shader}.osl")
endforeach()

if(TARGET art AND BUILD_TESTING)
  get_target_property(renderer_prefix art ART_RENDERER_PREFIX)
  find_program(ART_OSLC_EXECUTABLE NAMES oslc
    HINTS "${renderer_prefix}/bin" NO_DEFAULT_PATH REQUIRED)
  find_path(ART_OSL_SHADER_INCLUDE_DIR stdosl.h
    HINTS "${renderer_prefix}/share/OSL/shaders" "${renderer_prefix}/shaders" NO_DEFAULT_PATH REQUIRED)
  find_path(ART_OSL_HELPER_INCLUDE_DIR NAMES appleseed/as_osl_extensions.h
    HINTS "${renderer_prefix}/shaders/include" NO_DEFAULT_PATH REQUIRED)
  find_program(ART_MAKETX_EXECUTABLE NAMES maketx
    HINTS "${renderer_prefix}/bin" NO_DEFAULT_PATH REQUIRED)
  find_program(ART_OIIOTOOL_EXECUTABLE NAMES oiiotool
    HINTS "${renderer_prefix}/bin" NO_DEFAULT_PATH REQUIRED)
  # SDK helper includes are outside the source tree; track their updates too.
  file(GLOB_RECURSE ART_OSL_HELPER_HEADERS CONFIGURE_DEPENDS
    "${ART_OSL_HELPER_INCLUDE_DIR}/appleseed/*.h")
  set(ART_TEST_SHADERS)
  foreach(shader IN LISTS ART_TEST_SHADER_NAMES)
    set(compiled "${CMAKE_CURRENT_BINARY_DIR}/${shader}.oso")
    add_custom_command(OUTPUT "${compiled}"
      COMMAND "${ART_OSLC_EXECUTABLE}" "-I${ART_OSL_SHADER_INCLUDE_DIR}"
        "-I${ART_OSL_HELPER_INCLUDE_DIR}"
        -o "${compiled}" "${CMAKE_CURRENT_SOURCE_DIR}/${shader}.osl"
      DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${shader}.osl"
        "${ART_OSLC_EXECUTABLE}" "${ART_OSL_SHADER_INCLUDE_DIR}/stdosl.h"
        ${ART_OSL_HELPER_HEADERS}
      VERBATIM)
    list(APPEND ART_TEST_SHADERS "${compiled}")
  endforeach()
  add_custom_target(art_test_shaders DEPENDS ${ART_TEST_SHADERS})
  brlcad_addexec(art_scene_test art_scene.cpp "libged;libwdb;librt;libicv;libbu" TEST)
  add_dependencies(art_scene_test art_test_shaders)
  brlcad_regression_test(regress-art "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-bump "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-normal "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-texture "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-color "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-image-maps "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-resources "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-transmission "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-refraction "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-mixture "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-surface "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-metal-energy "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-coat "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-materials "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  brlcad_regression_test(regress-art-inspect "art;art_scene_test" EXEC art VEXEC art_scene_test TIMEOUT 120)
  add_test(NAME regress-art-intersections COMMAND art_intersection_test)
  brlcad_regression_test(regress-art-intersections "art_intersection_test" TEST_DEFINED TIMEOUT 120)
  distclean("${CMAKE_CURRENT_BINARY_DIR}/output" "${CMAKE_CURRENT_BINARY_DIR}/bump-output"
    "${CMAKE_CURRENT_BINARY_DIR}/normal-output" "${CMAKE_CURRENT_BINARY_DIR}/texture-output"
    "${CMAKE_CURRENT_BINARY_DIR}/color-output"
    "${CMAKE_CURRENT_BINARY_DIR}/image-maps-output"
    "${CMAKE_CURRENT_BINARY_DIR}/resources-output"
    "${CMAKE_CURRENT_BINARY_DIR}/transmission-output"
    "${CMAKE_CURRENT_BINARY_DIR}/refraction-output"
    "${CMAKE_CURRENT_BINARY_DIR}/mixture-output"
    "${CMAKE_CURRENT_BINARY_DIR}/surface-output"
    "${CMAKE_CURRENT_BINARY_DIR}/metal-energy-output"
    "${CMAKE_CURRENT_BINARY_DIR}/coat-output"
    "${CMAKE_CURRENT_BINARY_DIR}/materials-output"
    "${CMAKE_CURRENT_BINARY_DIR}/inspect-output")
endif()

# Local Variables:
# tab-width: 8
# mode: cmake
# indent-tabs-mode: t
# End:
# ex: shiftwidth=2 tabstop=8

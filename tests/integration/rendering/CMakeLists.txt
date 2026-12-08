# Integration scenarios of the renderer's material and model draw paths on
# this Mac's Metal device (Apple hosts with the shader toolchain, added by
# tests/CMakeLists.txt). material_buffer_tests needs the device only;
# model_draw_tests also reads the build's forward lit artifacts and writes
# its synthetic converted layers under this directory's binary directory.
# pw0_draws_with_materials reads PW0 from the cache of the fixture pw0_cache
# (integration/tools/content_converter); without BW_CHARACTER_EXPORTS or
# BW_GAME_DATA it is registered DISABLED.
add_executable(rendering_material_buffer_tests material_buffer_tests.cpp)
target_link_libraries(rendering_material_buffer_tests PRIVATE bw_test_harness bw_material_buffer)
foreach(scenario IN ITEMS material_buffer_ranges material_upload)
  add_test(NAME integration.rendering.materials.${scenario}
    COMMAND rendering_material_buffer_tests ${scenario})
  set_tests_properties(integration.rendering.materials.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

add_executable(rendering_model_draw_tests model_draw_tests.cpp)
# The render graph comes through bw_model, which links it publicly after the
# scene module that uses it; naming it here first would emit it twice.
target_link_libraries(rendering_model_draw_tests PRIVATE bw_test_harness bw_model
  bw_content_converter bw_postprocess)
add_dependencies(rendering_model_draw_tests shader_artifacts)
set(model_draw_shaders "${CMAKE_BINARY_DIR}/shaders/metal")
foreach(scenario IN ITEMS forward_lit_pixels failures_named environment_cube_direction_hdr
    precomputed_diffuse_light)
  add_test(NAME integration.rendering.model_draw.${scenario}
    COMMAND rendering_model_draw_tests ${scenario} "${model_draw_shaders}"
      "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(integration.rendering.model_draw.${scenario} PROPERTIES TIMEOUT 10)
endforeach()
foreach(scenario IN ITEMS pw0_draws_with_materials)
  add_test(NAME integration.rendering.model_draw.${scenario}
    COMMAND rendering_model_draw_tests ${scenario} "${model_draw_shaders}"
      "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}")
  set_tests_properties(integration.rendering.model_draw.${scenario}
    PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
  if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
    set_tests_properties(integration.rendering.model_draw.${scenario} PROPERTIES DISABLED TRUE)
  endif()
endforeach()

# The scene's culling dispatch and depth hierarchy on the Metal device with
# the build's compute artifacts (bw/rendering/scene/culling.hpp,
# depth_hierarchy.hpp): synthetic instances and depth targets, nothing read
# from game data.
add_executable(rendering_scene_culling_tests scene/culling_tests.cpp)
# feed_boxes registers fixture B in the geometry feed (row 20 of the
# animation slice's list), encoded with the converter's encoders.
target_link_libraries(rendering_scene_culling_tests PRIVATE bw_test_harness bw_scene
  bw_geometry_feed bw_content_converter)
add_dependencies(rendering_scene_culling_tests shader_artifacts)
foreach(scenario IN ITEMS records_match_cpu occlusion_two_phase feed_boxes)
  add_test(NAME integration.scene.culling.${scenario}
    COMMAND rendering_scene_culling_tests ${scenario} "${CMAKE_BINARY_DIR}/shaders/metal")
  set_tests_properties(integration.scene.culling.${scenario} PROPERTIES TIMEOUT 10)
endforeach()
add_executable(rendering_scene_depth_hierarchy_tests scene/depth_hierarchy_tests.cpp)
target_link_libraries(rendering_scene_depth_hierarchy_tests PRIVATE bw_test_harness bw_scene)
add_dependencies(rendering_scene_depth_hierarchy_tests shader_artifacts)
add_test(NAME integration.scene.depth_hierarchy.furthest_depth
  COMMAND rendering_scene_depth_hierarchy_tests furthest_depth "${CMAKE_BINARY_DIR}/shaders/metal")
set_tests_properties(integration.scene.depth_hierarchy.furthest_depth PROPERTIES TIMEOUT 10)

# The post chain on the Metal device with the build's post-processing
# artifacts (bw/rendering/postprocess/post_chain.hpp, exposure.hpp,
# tone_mapping.hpp, bloom.hpp, grade_bake.hpp): synthetic scene colour,
# nothing read from game data.
add_executable(rendering_postprocess_tests postprocess/post_chain_tests.cpp)
target_link_libraries(rendering_postprocess_tests PRIVATE bw_test_harness bw_postprocess)
add_dependencies(rendering_postprocess_tests shader_artifacts)
foreach(scenario IN ITEMS uniform_field bloom table)
  add_test(NAME integration.rendering.postprocess.${scenario}
    COMMAND rendering_postprocess_tests ${scenario} "${CMAKE_BINARY_DIR}/shaders/metal")
  set_tests_properties(integration.rendering.postprocess.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

# The geometry feed on the Metal device with the build's skinning kernel
# (bw/rendering/geometry/skinned_instances.hpp): fixture B of
# tests/support, encoded with the converter's encoders; nothing read from
# game data.
add_executable(rendering_geometry_feed_tests geometry/feed_copy_tests.cpp)
target_link_libraries(rendering_geometry_feed_tests PRIVATE bw_test_harness bw_geometry_feed
  bw_content_converter)
add_dependencies(rendering_geometry_feed_tests shader_artifacts)
foreach(scenario IN ITEMS skinning_copy shapes_and_boxes)
  add_test(NAME integration.rendering.geometry.feed_copy.${scenario}
    COMMAND rendering_geometry_feed_tests ${scenario} "${CMAKE_BINARY_DIR}/shaders/metal")
  set_tests_properties(integration.rendering.geometry.feed_copy.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

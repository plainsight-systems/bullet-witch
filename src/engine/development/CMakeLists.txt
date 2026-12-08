# Development components (CMakeLists.txt, BW_DEVELOPMENT): added only when
# BW_DEVELOPMENT_ENABLED, so a Release or MinSizeRel build has none of
# them.
#
# The console variable registry (public/bw/development/console.hpp): the
# standard library only, no world, game or runtime owner.
bw_header_interface(bw_development_headers "${CMAKE_CURRENT_SOURCE_DIR}")
bw_development_target(bw_development_headers)
add_library(bw_development console.cpp)
target_link_libraries(bw_development PUBLIC bw_development_headers)
bw_development_target(bw_development)

# The preview scene, its character and its camera
# (preview/public/bw/development/preview): the world, characters,
# animation, physics, content, camera and math headers its declarations
# name, and the renderer's model scene, scene and post-processing headers.
# No platform window, game, host or tool headers.
bw_header_interface(bw_preview_headers "${CMAKE_CURRENT_SOURCE_DIR}/preview")
target_link_libraries(bw_preview_headers INTERFACE bw_world_headers bw_characters_headers
  bw_animation_headers bw_physics_headers bw_content_headers bw_camera_headers bw_math_headers
  bw_texture_asset_headers bw_scene_headers bw_postprocess_headers bw_geometry_headers
  bw_materials_headers bw_graph_headers bw_rhi_headers)
bw_development_target(bw_preview_headers)

# The preview's implementation: one world, one physics scene with its
# floor, the character's model, movement and secondary rig, and the
# camera, over the production libraries. No platform window, game, host
# or tool library: a game's parts reach it through the participant and
# policy interfaces its headers state.
add_library(bw_preview preview/scene.cpp preview/character.cpp preview/camera.cpp)
target_link_libraries(bw_preview PUBLIC bw_preview_headers bw_world bw_world_secondary
  bw_characters bw_physics bw_model bw_scene bw_camera bw_postprocess bw_content bw_math)
bw_development_target(bw_preview)

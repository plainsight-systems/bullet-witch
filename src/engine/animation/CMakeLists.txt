# Animation: the skeleton, clip, clip set and rig payloads and their
# readers, the rig bound to a skeleton, the controls and the player
# (public/bw/animation/). The header interface carries the layouts; the
# module library adds the payload decoders and the binding.
bw_header_interface(bw_animation_headers "${CMAKE_CURRENT_SOURCE_DIR}")
add_library(bw_animation
  skeleton_asset.cpp
  clip_asset.cpp
  clip_set_asset.cpp
  rig_asset.cpp
  bound_rig.cpp
  pose.cpp
  sampling.cpp
  weighted_set.cpp
  controls.cpp
  player.cpp
  secondary_motion.cpp)
# The clip set and skeleton decoders validate their asset ids with the
# content module's asset id rule (a constexpr header function).
target_link_libraries(bw_animation PUBLIC bw_animation_headers PRIVATE bw_content_headers)
# The secondary-motion bridge names the physics scene's drive and the
# secondary payload (headers only): it steps nothing itself.
target_link_libraries(bw_animation_headers INTERFACE bw_physics_headers)

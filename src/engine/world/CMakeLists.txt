# World: objects, clocks, tick functions and the tick with its publication
# (public/bw/world). It evaluates the camera, so its headers link the
# camera's.
bw_header_interface(bw_world_headers "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_world_headers INTERFACE bw_math bw_camera_headers)
# The implementation: the tick's order, the camera step and the publication.
add_library(bw_world world.cpp)
target_link_libraries(bw_world PUBLIC bw_world_headers bw_camera)
# One character instance's secondary rig (public/bw/world/secondary_rig.hpp):
# the player, the bridge and the physics scene composed; its own library so
# the world's tick links no physics.
add_library(bw_world_secondary secondary_rig.cpp)
target_link_libraries(bw_world_secondary PUBLIC bw_world_headers bw_animation bw_physics
  bw_content)

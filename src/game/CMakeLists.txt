# The game's own rules. This slice holds the actions and default mappings
# (input/public/bw/game/input) and Alicia's views
# (characters/alicia/public/bw/game/characters/alicia).
bw_header_interface(bw_game_input_headers "${CMAKE_CURRENT_SOURCE_DIR}/input")
target_link_libraries(bw_game_input_headers INTERFACE bw_input_headers)
bw_header_interface(bw_game_alicia_headers "${CMAKE_CURRENT_SOURCE_DIR}/characters/alicia")
target_link_libraries(bw_game_alicia_headers INTERFACE bw_game_input_headers bw_camera_headers
  bw_characters_headers)
# The game's stage collision table (physics/public/bw/game/physics).
bw_header_interface(bw_game_physics_headers "${CMAKE_CURRENT_SOURCE_DIR}/physics")
target_link_libraries(bw_game_physics_headers INTERFACE bw_physics_headers bw_content_headers)
# The tables and their load; Alicia's rigs and director.
add_library(bw_game_input input/actions.cpp)
target_link_libraries(bw_game_input PUBLIC bw_game_input_headers bw_input)
add_library(bw_game_alicia characters/alicia/view.cpp)
target_link_libraries(bw_game_alicia PUBLIC bw_game_alicia_headers bw_game_input bw_camera
  bw_characters)
# A stage piece's profiles and bodies in a physics scene.
add_library(bw_game_physics physics/stage_collision.cpp)
target_link_libraries(bw_game_physics PUBLIC bw_game_physics_headers bw_physics)

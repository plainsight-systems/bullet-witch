# The game's own rules. This slice holds the actions and default mappings
# (input/public/bw/game/input) and Alicia's views
# (characters/alicia/public/bw/game/characters/alicia).
bw_header_interface(bw_game_input_headers "${CMAKE_CURRENT_SOURCE_DIR}/input")
target_link_libraries(bw_game_input_headers INTERFACE bw_input_headers)
bw_header_interface(bw_game_alicia_headers "${CMAKE_CURRENT_SOURCE_DIR}/characters/alicia")
target_link_libraries(bw_game_alicia_headers INTERFACE bw_game_input_headers bw_camera_headers
  bw_characters_headers bw_animation_headers bw_math_headers)
# The game's stage collision table (physics/public/bw/game/physics).
bw_header_interface(bw_game_physics_headers "${CMAKE_CURRENT_SOURCE_DIR}/physics")
target_link_libraries(bw_game_physics_headers INTERFACE bw_physics_headers bw_content_headers)
# The tables and their load; Alicia's rigs, director and locomotion.
add_library(bw_game_input input/actions.cpp)
target_link_libraries(bw_game_input PUBLIC bw_game_input_headers bw_input)
add_library(bw_game_alicia characters/alicia/view.cpp characters/alicia/aim.cpp
  characters/alicia/locomotion.cpp)
target_link_libraries(bw_game_alicia PUBLIC bw_game_alicia_headers bw_game_input bw_camera bw_animation
  bw_characters)
# A stage piece's profiles and bodies in a physics scene.
add_library(bw_game_physics physics/stage_collision.cpp)
target_link_libraries(bw_game_physics PUBLIC bw_game_physics_headers bw_physics)
# The game's stage package policy (stage/public/bw/game/stage): a package
# loaded and decoded, its collision pieces, cube row and class cutoffs.
# Its gimmicks at run time: resident until started, then collided with and
# drawn where their motion puts them.
bw_header_interface(bw_game_stage_headers "${CMAKE_CURRENT_SOURCE_DIR}/stage")
target_link_libraries(bw_game_stage_headers INTERFACE bw_content_headers bw_animation_headers
  bw_physics_headers bw_math_headers bw_characters_headers)
add_library(bw_game_stage stage/stage_package.cpp stage/gimmicks.cpp)
target_link_libraries(bw_game_stage PUBLIC bw_game_stage_headers bw_content bw_animation
  bw_game_physics bw_characters)
# The game's wind (wind/public/bw/game/wind): the original's wind driver
# animating a wind source in the scene's sources.
bw_header_interface(bw_game_wind_headers "${CMAKE_CURRENT_SOURCE_DIR}/wind")
target_link_libraries(bw_game_wind_headers INTERFACE bw_physics_headers bw_math)
add_library(bw_game_wind wind/wind_driver.cpp)
target_link_libraries(bw_game_wind PUBLIC bw_game_wind_headers bw_physics)

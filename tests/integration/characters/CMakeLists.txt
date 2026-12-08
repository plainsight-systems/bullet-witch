# Integration: a character's movement through the real solver library, on
# meshes made in the test (bw/characters/character_movement.hpp).
add_executable(character_movement_tests character_movement_tests.cpp)
target_link_libraries(character_movement_tests PRIVATE bw_test_harness bw_characters bw_allocator)
add_test(NAME integration.characters.character_movement.table
  COMMAND character_movement_tests movement_table)
set_tests_properties(integration.characters.character_movement.table PROPERTIES TIMEOUT 10)
add_test(NAME integration.characters.character_movement.input_velocity
  COMMAND character_movement_tests input_velocity_table)
set_tests_properties(integration.characters.character_movement.input_velocity PROPERTIES TIMEOUT 10)

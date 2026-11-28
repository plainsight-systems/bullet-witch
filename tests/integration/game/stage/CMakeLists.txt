# Integration: st01_a's collision with the game's profiles and her rigs, on
# the asset the fixture st01_a_collision converts; DISABLED without
# BW_GAME_DATA.
add_executable(game_stage_run_tests stage_run_tests.cpp)
target_link_libraries(game_stage_run_tests PRIVATE bw_test_harness bw_game_physics bw_game_alicia
  bw_camera_scene_sweep bw_allocator)
add_test(NAME integration.game.stage_run COMMAND game_stage_run_tests stage_run
  "${BW_ST01A_COLLISION_CACHE}/data/data/stable/graphics/bg/01/terrain/st01_a/hit/cpe_hit/collision.bwc")
set_tests_properties(integration.game.stage_run
  PROPERTIES FIXTURES_REQUIRED st01_a_collision TIMEOUT 10)
if(BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.game.stage_run PROPERTIES DISABLED TRUE)
endif()

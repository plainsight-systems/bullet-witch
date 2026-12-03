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

# Integration: a stage's start, the point her spawn and the wide view stand
# on, and the unscripted preview policy over a physics scene
# (bw/game/stage/stage_package.hpp, contracts 6 to 6b), on a collision
# payload the test builds; no game data.
add_executable(game_stage_start_tests stage_start_tests.cpp)
target_link_libraries(game_stage_start_tests PRIVATE bw_test_harness bw_game_stage bw_allocator)
foreach(scenario scripted_start preview_places preview_fails)
  add_test(NAME integration.game.stage_start.${scenario}
    COMMAND game_stage_start_tests ${scenario})
  set_tests_properties(integration.game.stage_start.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

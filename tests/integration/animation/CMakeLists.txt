# Integration scenarios of the animation player (player.hpp, layers.hpp) on
# fixture A (support/bw/testing/player_fixture.hpp), whose payloads the
# converter's encoders write; one CTest entry per scenario.
set(animation_player_scenarios
  requests_refused
  fades_and_starts
  stack_and_tracks
  sets_root_events
  groups
  play_events
  secondary_pose_publication)
add_executable(animation_player_integration_tests player_tests.cpp)
target_link_libraries(animation_player_integration_tests PRIVATE bw_test_harness bw_content_converter)
foreach(scenario IN LISTS animation_player_scenarios)
  add_test(NAME integration.animation.player.${scenario}
    COMMAND animation_player_integration_tests ${scenario})
  set_tests_properties(integration.animation.player.${scenario} PROPERTIES TIMEOUT 10)
endforeach()
# Integration scenarios of the controls (controls.hpp) on fixture A's
# skeleton and its controls rig, bound to it; one CTest entry per scenario.
add_executable(animation_controls_integration_tests controls_tests.cpp)
target_link_libraries(animation_controls_integration_tests PRIVATE bw_test_harness bw_content_converter)
foreach(scenario IN ITEMS aim root_frame)
  add_test(NAME integration.animation.controls.${scenario}
    COMMAND animation_controls_integration_tests ${scenario})
  set_tests_properties(integration.animation.controls.${scenario} PROPERTIES TIMEOUT 10)
endforeach()
# Integration scenario of the rig's binding (bound_rig.hpp, contract 9) on
# a rig the converter cooks and a skeleton its encoder writes.
add_executable(animation_bound_rig_integration_tests bound_rig_tests.cpp)
target_link_libraries(animation_bound_rig_integration_tests PRIVATE bw_test_harness
  bw_content_converter)
add_test(NAME integration.animation.bound_rig.bind COMMAND animation_bound_rig_integration_tests bind)
set_tests_properties(integration.animation.bound_rig.bind PROPERTIES TIMEOUT 10)

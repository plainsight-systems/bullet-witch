# Unit tests of the animation module's public contracts: skeleton_asset.hpp,
# one CTest entry per scenario named as the first argument. It links the
# module library, which holds the decoder.
set(animation_skeleton_asset_scenarios
  rejections_named)
add_executable(animation_skeleton_asset_tests skeleton_asset_tests.cpp)
target_link_libraries(animation_skeleton_asset_tests PRIVATE bw_test_harness bw_animation)
foreach(scenario IN LISTS animation_skeleton_asset_scenarios)
  add_test(NAME unit.animation.skeleton_asset.${scenario}
    COMMAND animation_skeleton_asset_tests ${scenario})
  set_tests_properties(unit.animation.skeleton_asset.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

# sampling.hpp, pose.hpp and weighted_set.hpp: pure functions over payloads
# laid out by the tests; each links the module library.
set(animation_sampling_scenarios channel_values root_and_events)
set(animation_pose_scenarios operations)
set(animation_weighted_set_scenarios lookup)
foreach(header IN ITEMS sampling pose weighted_set)
  add_executable(animation_${header}_tests ${header}_tests.cpp)
  target_link_libraries(animation_${header}_tests PRIVATE bw_test_harness bw_animation)
  foreach(scenario IN LISTS animation_${header}_scenarios)
    add_test(NAME unit.animation.${header}.${scenario} COMMAND animation_${header}_tests ${scenario})
    set_tests_properties(unit.animation.${header}.${scenario} PROPERTIES TIMEOUT 10)
  endforeach()
endforeach()

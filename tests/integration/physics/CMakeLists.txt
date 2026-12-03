# Integration: the scene through the real solver library, on meshes made in
# the test (bw/physics/scene.hpp). The library allocates through the
# process's allocator, which the test links.
set(physics_scene_scenarios trace_hit_fields load_errors sweep_hit_fields penetrating_start
  modes_and_order asks simple_against_complex overlap secondary_kinematic_dynamic_reset
  secondary_instance_isolation secondary_parent_excitation secondary_applied_force
  secondary_swing_pyramid secondary_floor_anywhere secondary_reset_while_moving
  secondary_runtime_options)
add_executable(physics_scene_tests scene_tests.cpp)
target_link_libraries(physics_scene_tests PRIVATE bw_test_harness bw_physics bw_allocator
  bw_content_converter)
foreach(scenario IN LISTS physics_scene_scenarios)
  add_test(NAME integration.physics.scene.${scenario} COMMAND physics_scene_tests ${scenario})
  set_tests_properties(integration.physics.scene.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

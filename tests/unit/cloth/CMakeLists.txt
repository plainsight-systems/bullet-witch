# Unit tests of the cloth module's payload contracts (cloth_asset.hpp,
# bodies_asset.hpp) in one executable, one CTest entry per scenario named as
# the first argument. It links the module library, which holds the decoders.
set(cloth_asset_scenarios
  cloth_rejections_named
  bodies_rejections_named)
add_executable(cloth_asset_tests cloth_asset_tests.cpp)
target_link_libraries(cloth_asset_tests PRIVATE bw_test_harness bw_cloth)
foreach(scenario IN LISTS cloth_asset_scenarios)
  add_test(NAME unit.cloth.cloth_asset.${scenario} COMMAND cloth_asset_tests ${scenario})
  set_tests_properties(unit.cloth.cloth_asset.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

# Unit tests of one character's cloth stepped (simulation.hpp) on synthetic
# cloths from the shared cloth fixture, one CTest entry per scenario.
set(cloth_simulation_scenarios
  first_step_and_reset
  free_fall_and_skin
  edge_spring
  bending_and_buckling
  bending_guard
  body_surface
  area_spring
  tether
  max_distance
  backstop
  collision_and_friction
  reference_carry
  wind_on_a_triangle
  iterations_for_dt
  output_normals)
add_executable(cloth_simulation_tests simulation_tests.cpp)
target_link_libraries(cloth_simulation_tests PRIVATE bw_test_harness bw_cloth)
foreach(scenario IN LISTS cloth_simulation_scenarios)
  add_test(NAME unit.cloth.simulation.${scenario} COMMAND cloth_simulation_tests ${scenario})
  set_tests_properties(unit.cloth.simulation.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

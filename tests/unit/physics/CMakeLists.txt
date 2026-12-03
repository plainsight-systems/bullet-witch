# Unit: the pure parts of physics (bw/physics/channels.hpp, hit.hpp,
# description.hpp, secondary_asset.hpp), one table-driven scenario per invariant.
set(physics_scenarios answers order_hits description_errors secondary_asset_binding)
add_executable(physics_tests physics_tests.cpp)
target_link_libraries(physics_tests PRIVATE bw_test_harness bw_physics)
foreach(scenario IN LISTS physics_scenarios)
  add_test(NAME unit.physics.${scenario} COMMAND physics_tests ${scenario})
  set_tests_properties(unit.physics.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

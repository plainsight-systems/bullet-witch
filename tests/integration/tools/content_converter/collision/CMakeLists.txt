# Integration: the Collision job on the player's install. The fixture
# st01_a_collision converts stage 01's piece st01_a's collision asset once
# into BW_ST01A_COLLISION_CACHE (tests/CMakeLists.txt), removed first so the
# conversion is a fresh one; every scenario that reads it requires the
# fixture. Without BW_GAME_DATA they are registered DISABLED.
set(st01a_collision_id "data.data.stable.graphics.bg.01.terrain.st01_a.hit.cpe_hit.collision")
add_test(NAME integration.content_converter.collision.st01_a_cache_removed
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${BW_ST01A_COLLISION_CACHE}")
add_test(NAME integration.content_converter.collision.st01_a_cache
  COMMAND content_converter convert --install "${BW_GAME_DATA}" --out "${BW_ST01A_COLLISION_CACHE}"
    --only "${st01a_collision_id}")
set_tests_properties(integration.content_converter.collision.st01_a_cache_removed
  integration.content_converter.collision.st01_a_cache
  PROPERTIES FIXTURES_SETUP st01_a_collision TIMEOUT 120)
set_tests_properties(integration.content_converter.collision.st01_a_cache
  PROPERTIES DEPENDS integration.content_converter.collision.st01_a_cache_removed)

add_executable(content_converter_collision_tests collision_tests.cpp)
target_link_libraries(content_converter_collision_tests PRIVATE bw_test_harness bw_conversion)
add_test(NAME integration.content_converter.collision.st01_a
  COMMAND content_converter_collision_tests st01_a "${BW_ST01A_COLLISION_CACHE}"
    "${st01a_collision_id}")
set_tests_properties(integration.content_converter.collision.st01_a
  PROPERTIES FIXTURES_REQUIRED st01_a_collision TIMEOUT 10)
if(BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.content_converter.collision.st01_a_cache_removed
    integration.content_converter.collision.st01_a_cache
    integration.content_converter.collision.st01_a PROPERTIES DISABLED TRUE)
endif()

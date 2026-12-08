# Integration scenarios of the content converter's runs.
#
# The fixture pw0_cache: the content_converter executable imports the six
# exported costumes with their animations (--animations) once into
# BW_PW0_TEST_CACHE, removed first so the import
# is a fresh one, from the export root BW_CHARACTER_EXPORTS with the
# player's install at BW_GAME_DATA as the install gate (tests/CMakeLists.txt).
# The run exiting 0 is the executable's probe; every scenario that reads the
# imported assets (integration/rendering, integration/hosts,
# integration/tools/character_viewer) requires the fixture instead of
# importing again. Without either variable the fixture and its consumers
# are registered DISABLED, so ctest lists them as not run by name rather
# than passing them; a supplied export tree that does not import fails the
# fixture.
add_test(NAME integration.content_converter.pw0_cache_removed
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${BW_PW0_TEST_CACHE}")
add_test(NAME integration.content_converter.pw0_cache
  COMMAND content_converter import-characters --exports "${BW_CHARACTER_EXPORTS}"
    --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}" --animations)
add_test(NAME integration.content_converter.pw0_cache_slice
  COMMAND content_converter import-slice --exports "${BW_CHARACTER_EXPORTS}"
    --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}" --set animation)
# The last step adds one small real stage package and what it draws and
# collides with (import-slice --set stage-fixture), for the hosts'
# stage_line; its record is the cache's.
add_test(NAME integration.content_converter.pw0_cache_stage
  COMMAND content_converter import-slice --exports "${BW_CHARACTER_EXPORTS}"
    --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}" --set stage-fixture)
set_tests_properties(integration.content_converter.pw0_cache_removed
  integration.content_converter.pw0_cache integration.content_converter.pw0_cache_slice
  integration.content_converter.pw0_cache_stage
  PROPERTIES FIXTURES_SETUP pw0_cache TIMEOUT 120)
set_tests_properties(integration.content_converter.pw0_cache
  PROPERTIES DEPENDS integration.content_converter.pw0_cache_removed)
set_tests_properties(integration.content_converter.pw0_cache_slice
  PROPERTIES DEPENDS integration.content_converter.pw0_cache)
set_tests_properties(integration.content_converter.pw0_cache_stage
  PROPERTIES DEPENDS integration.content_converter.pw0_cache_slice)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.content_converter.pw0_cache_removed
    integration.content_converter.pw0_cache integration.content_converter.pw0_cache_slice
    integration.content_converter.pw0_cache_stage PROPERTIES DISABLED TRUE)
endif()

# The fixture secondary_cache: the same exports imported once with the
# secondary set (import-slice --set secondary: the animation set and each
# costume's secondary rig) into <build>/tests/secondary_cache, removed
# first, for the character viewer's chain scenario
# (integration/tools/character_viewer), which names the same directory.
# Disabled like pw0_cache without either variable.
set(bw_secondary_test_cache "${CMAKE_BINARY_DIR}/tests/secondary_cache")
add_test(NAME integration.content_converter.secondary_cache_removed
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${bw_secondary_test_cache}")
add_test(NAME integration.content_converter.secondary_cache
  COMMAND content_converter import-slice --exports "${BW_CHARACTER_EXPORTS}"
    --install "${BW_GAME_DATA}" --out "${bw_secondary_test_cache}" --set secondary)
set_tests_properties(integration.content_converter.secondary_cache_removed
  integration.content_converter.secondary_cache
  PROPERTIES FIXTURES_SETUP secondary_cache TIMEOUT 120)
set_tests_properties(integration.content_converter.secondary_cache
  PROPERTIES DEPENDS integration.content_converter.secondary_cache_removed)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.content_converter.secondary_cache_removed
    integration.content_converter.secondary_cache PROPERTIES DISABLED TRUE)
endif()

# Each scenario imports into <scenario>.tmp under this directory's binary
# directory, removed before and after it runs.
add_executable(content_converter_convert_integration_tests convert_tests.cpp)
target_link_libraries(content_converter_convert_integration_tests PRIVATE bw_test_harness
  bw_conversion)
add_test(NAME integration.content_converter.convert.cache_dependencies
  COMMAND content_converter_convert_integration_tests cache_dependencies
    "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(integration.content_converter.convert.cache_dependencies
  PROPERTIES TIMEOUT 30)
# player_sources reads the fixture's cache.
add_test(NAME integration.content_converter.convert.player_sources
  COMMAND content_converter_convert_integration_tests player_sources
    "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}")
set_tests_properties(integration.content_converter.convert.player_sources
  PROPERTIES FIXTURES_REQUIRED pw0_cache TIMEOUT 60)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.content_converter.convert.player_sources
    PROPERTIES DISABLED TRUE)
endif()

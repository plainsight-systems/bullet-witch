# Integration scenarios of the host executables, each run as a child process
# with every path passed from here; nothing is discovered from the
# environment. The child's stdout and stderr go to files in this directory's
# binary directory, one pair per scenario.
#
# game_host opens a real window and draws on this Mac's Metal device, so the
# run and the missing-artifact probe need a logged-in GUI session, Apple
# hosts and the shader artifacts the build produced (tests/CMakeLists.txt
# adds this directory only with APPLE and BW_SHADER_TOOLCHAIN). The
# missing-artifact probe is given a directory under the build tree that the
# build never creates.
#
# character_rest reads the six costumes of the fixture pw0_cache
# (integration/tools/content_converter), imported from BW_CHARACTER_EXPORTS
# with the install gate at BW_GAME_DATA (tests/CMakeLists.txt), and runs
# each under the authored script tools/scenarios/import/rest.txt, dumping
# under character_rest/ in this binary directory; without either variable
# the scenarios that read the cache are registered DISABLED, so ctest lists
# them as not run by name rather than passing them.
add_executable(game_host_tests game_host_tests.cpp)
target_link_libraries(game_host_tests PRIVATE bw_test_harness bw_contracts
  bw_game_alicia_headers)
add_dependencies(game_host_tests game_host shader_artifacts)
add_test(NAME integration.hosts.game_host_runs_one_second
  COMMAND game_host_tests game_host_runs_one_second "$<TARGET_FILE:game_host>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(integration.hosts.game_host_runs_one_second PROPERTIES TIMEOUT 60)
add_test(NAME integration.hosts.game_host_unknown_option_exits_2
  COMMAND game_host_tests game_host_unknown_option_exits_2 "$<TARGET_FILE:game_host>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(integration.hosts.game_host_unknown_option_exits_2 PROPERTIES TIMEOUT 30)
add_test(NAME integration.hosts.game_host_missing_shaders_exits_1
  COMMAND game_host_tests game_host_missing_shaders_exits_1 "$<TARGET_FILE:game_host>"
    "${CMAKE_BINARY_DIR}/shaders/no-such-artifact-directory" "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(integration.hosts.game_host_missing_shaders_exits_1 PROPERTIES TIMEOUT 60)
add_test(NAME integration.hosts.character_rest
  COMMAND game_host_tests character_rest "$<TARGET_FILE:game_host>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}"
    "${PROJECT_SOURCE_DIR}/tools/scenarios/import/rest.txt")
set_tests_properties(integration.hosts.character_rest
  PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.hosts.character_rest PROPERTIES DISABLED TRUE)
endif()
# character_motion runs each costume with stand, walk and run (--clip)
# under tools/scenarios/import/motion.txt from the same cache, dumping under
# character_motion/ in this binary directory.
add_test(NAME integration.hosts.character_motion
  COMMAND game_host_tests character_motion "$<TARGET_FILE:game_host>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}"
    "${PROJECT_SOURCE_DIR}/tools/scenarios/import/motion.txt")
set_tests_properties(integration.hosts.character_motion
  PROPERTIES TIMEOUT 120 FIXTURES_REQUIRED pw0_cache)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.hosts.character_motion PROPERTIES DISABLED TRUE)
endif()
# scripted_turn runs game_host on the same PW0 cache under a script it
# writes into this binary directory, with --fixed-step and --dump; the two
# PNGs stay under scripted_turn_dump/ after the run. Without BW_GAME_DATA it
# is registered DISABLED.
add_test(NAME integration.hosts.scripted_turn
  COMMAND game_host_tests scripted_turn "$<TARGET_FILE:game_host>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}")
set_tests_properties(integration.hosts.scripted_turn
  PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.hosts.scripted_turn PROPERTIES DISABLED TRUE)
endif()
# stage_line runs game_host with --stage, --collision and --place: the real
# stage package stage.03_e.default, which the pw0_cache fixture's last step
# imports into the PW0 cache (import-slice --set stage-fixture), drawn
# beside PW0, and the st01_a collision read from the st01_a_collision
# fixture's directory given as the overrides layer, so nothing is converted
# again. Without BW_GAME_DATA it is registered DISABLED.
add_test(NAME integration.hosts.stage_line
  COMMAND game_host_tests stage_line "$<TARGET_FILE:game_host>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}"
    "${BW_ST01A_COLLISION_CACHE}")
set_tests_properties(integration.hosts.stage_line
  PROPERTIES TIMEOUT 10 FIXTURES_REQUIRED "pw0_cache;st01_a_collision")
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.hosts.stage_line PROPERTIES DISABLED TRUE)
endif()

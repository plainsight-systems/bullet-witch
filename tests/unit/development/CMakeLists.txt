# Unit: the console variable registry (bw/development/console.hpp), one
# scenario.
add_executable(console_tests console_tests.cpp)
target_link_libraries(console_tests PRIVATE bw_test_harness bw_development)
bw_development_target(console_tests)
add_test(NAME unit.development.registry_admission ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
  COMMAND console_tests registry_admission)
set_tests_properties(unit.development.registry_admission PROPERTIES TIMEOUT 10)

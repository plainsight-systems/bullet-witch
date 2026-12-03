# Unit: dev_viewer's command line (bw/dev_viewer/viewer_options.hpp),
# one table scenario over the rows this table adds to the option grammar.
add_executable(viewer_options_tests viewer_options_tests.cpp)
bw_development_target(viewer_options_tests)
target_link_libraries(viewer_options_tests PRIVATE bw_test_harness bw_viewer_options)
add_test(NAME unit.dev_viewer.options.rows ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
  COMMAND viewer_options_tests rows)
set_tests_properties(unit.dev_viewer.options.rows PROPERTIES TIMEOUT 10)

# Unit: dev_viewer's input script (bw/dev_viewer/script.hpp),
# one table scenario over every command form and each error name.
add_executable(viewer_script_tests script_tests.cpp)
bw_development_target(viewer_script_tests)
target_link_libraries(viewer_script_tests PRIVATE bw_test_harness bw_viewer_script)
foreach(scenario IN ITEMS parse_table animation_commands)
  add_test(NAME unit.dev_viewer.script.${scenario} ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
    COMMAND viewer_script_tests ${scenario})
  set_tests_properties(unit.dev_viewer.script.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

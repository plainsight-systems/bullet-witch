# Unit: the hit reader and the collision payload's writer
# (bw/content_converter/hit_reader.hpp, bw/content/collision_payload.hpp),
# on records and containers built in memory from the stated framing.
set(content_converter_hit_scenarios read_record classes_and_build payload_round_trip)
add_executable(content_converter_hit_tests hit_tests.cpp)
target_link_libraries(content_converter_hit_tests PRIVATE bw_test_harness bw_content_converter)
foreach(scenario IN LISTS content_converter_hit_scenarios)
  add_test(NAME unit.content_converter.hit.${scenario}
    COMMAND content_converter_hit_tests ${scenario})
  set_tests_properties(unit.content_converter.hit.${scenario} PROPERTIES TIMEOUT 10)
endforeach()

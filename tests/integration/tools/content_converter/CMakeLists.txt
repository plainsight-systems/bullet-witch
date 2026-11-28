# Integration scenarios of the content converter's run. pw0_counts and the
# fixture read the player's install at BW_GAME_DATA (tests/CMakeLists.txt);
# without BW_GAME_DATA they are registered DISABLED, so ctest lists them as
# not run by name rather than passing them. The other scenarios convert a
# synthetic install they build and run on every machine. Nothing is written
# under the player's install.
#
# The fixture pw0_cache: the content_converter executable converts PW0 once
# into BW_PW0_TEST_CACHE, removed first so the conversion is a fresh one, and
# a second run into the same cache converts the descriptions authored for
# PW0 (remaster.chara.pw0.); two more runs add M20 (model.m20.) and its rig
# (remaster.chara.m20.), the character whose material clip moves a texture;
# five more add PW1 to PW5 (model.pw1. to model.pw5.), the player
# character's other models, PW1 to PW4 under PW0's rig and PW0 to PW3 with
# their cloth and bodies, and a last run converts PW5's own description
# (remaster.chara.pw5.). Each run rewrites the cache record, so the runs go
# in this order.
# The run exiting 0 is the executable's probe; every scenario that reads
# converted PW0 assets (here, integration/content, integration/hosts)
# requires the fixture instead of converting again.
add_test(NAME integration.content_converter.pw0_cache_removed
  COMMAND "${CMAKE_COMMAND}" -E rm -rf "${BW_PW0_TEST_CACHE}")
add_test(NAME integration.content_converter.pw0_cache
  COMMAND content_converter convert --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}"
    --only model.pw0.)
add_test(NAME integration.content_converter.pw0_cache_authored
  COMMAND content_converter convert --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}"
    --only remaster.chara.pw0.)
add_test(NAME integration.content_converter.pw0_cache_m20
  COMMAND content_converter convert --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}"
    --only model.m20.)
add_test(NAME integration.content_converter.pw0_cache_m20_authored
  COMMAND content_converter convert --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}"
    --only remaster.chara.m20.)
# PW1 to PW5, each its model, chained after M20's rig.
set(bw_fixture_previous integration.content_converter.pw0_cache_m20_authored)
set(bw_fixture_extra)
foreach(costume IN ITEMS pw1 pw2 pw3 pw4 pw5)
  set(name integration.content_converter.pw0_cache_${costume})
  add_test(NAME ${name}
    COMMAND content_converter convert --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}"
      --only model.${costume}.)
  set_tests_properties(${name} PROPERTIES DEPENDS ${bw_fixture_previous})
  set(bw_fixture_previous ${name})
  list(APPEND bw_fixture_extra ${name})
endforeach()
add_test(NAME integration.content_converter.pw0_cache_pw5_authored
  COMMAND content_converter convert --install "${BW_GAME_DATA}" --out "${BW_PW0_TEST_CACHE}"
    --only remaster.chara.pw5.)
set_tests_properties(integration.content_converter.pw0_cache_pw5_authored
  PROPERTIES DEPENDS ${bw_fixture_previous})
list(APPEND bw_fixture_extra integration.content_converter.pw0_cache_pw5_authored)
set_tests_properties(integration.content_converter.pw0_cache_removed
  integration.content_converter.pw0_cache integration.content_converter.pw0_cache_authored
  integration.content_converter.pw0_cache_m20 integration.content_converter.pw0_cache_m20_authored
  ${bw_fixture_extra} PROPERTIES FIXTURES_SETUP pw0_cache TIMEOUT 120)
set_tests_properties(integration.content_converter.pw0_cache
  PROPERTIES DEPENDS integration.content_converter.pw0_cache_removed)
set_tests_properties(integration.content_converter.pw0_cache_authored
  PROPERTIES DEPENDS integration.content_converter.pw0_cache)
set_tests_properties(integration.content_converter.pw0_cache_m20
  PROPERTIES DEPENDS integration.content_converter.pw0_cache_authored)
set_tests_properties(integration.content_converter.pw0_cache_m20_authored
  PROPERTIES DEPENDS integration.content_converter.pw0_cache_m20)

# Each scenario converts into <scenario>.tmp under this directory's binary
# directory, removed before and after it runs.
add_executable(content_converter_convert_integration_tests convert_tests.cpp)
target_link_libraries(content_converter_convert_integration_tests PRIVATE bw_test_harness
  bw_conversion)
foreach(scenario IN ITEMS incremental_reconverts_dependents shared_texture_resolves
    collision_fails_second_container material_base_color_record_failures input_hash_from_items)
  add_test(NAME integration.content_converter.convert.${scenario}
    COMMAND content_converter_convert_integration_tests ${scenario}
      "${CMAKE_CURRENT_BINARY_DIR}")
  set_tests_properties(integration.content_converter.convert.${scenario} PROPERTIES TIMEOUT 30)
endforeach()
foreach(scenario IN ITEMS pw0_counts pw0_animation cloth_and_bodies)
  add_test(NAME integration.content_converter.convert.${scenario}
    COMMAND content_converter_convert_integration_tests ${scenario}
      "${CMAKE_CURRENT_BINARY_DIR}" "${BW_GAME_DATA}" "${BW_PW0_TEST_CACHE}")
  set_tests_properties(integration.content_converter.convert.${scenario}
    PROPERTIES FIXTURES_REQUIRED pw0_cache TIMEOUT 120)
endforeach()
if(BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.content_converter.convert.pw0_counts
    integration.content_converter.convert.pw0_animation
    integration.content_converter.convert.cloth_and_bodies
    integration.content_converter.pw0_cache_removed integration.content_converter.pw0_cache
    integration.content_converter.pw0_cache_authored integration.content_converter.pw0_cache_m20
    integration.content_converter.pw0_cache_m20_authored ${bw_fixture_extra}
    PROPERTIES DISABLED TRUE)
endif()

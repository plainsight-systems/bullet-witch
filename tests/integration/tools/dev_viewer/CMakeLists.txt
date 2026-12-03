# Integration scenarios of the dev_viewer executable, run as a child
# process with every path passed from here; nothing is discovered from the
# environment. The child's stdout and stderr go to files in this directory's
# binary directory, one pair per scenario, beside the dumped file.
#
# dumps_first_frame, scripted_input_dumps and dump_through_chain open a real
# window and draw on this Mac's Metal device from the PW0 cache of the
# fixture pw0_cache
# (integration/tools/content_converter), imported from the exported
# characters at BW_CHARACTER_EXPORTS with the install gate at BW_GAME_DATA;
# they need a logged-in GUI session, Apple hosts and the build's shader
# artifacts (tests/CMakeLists.txt adds this directory only with APPLE and
# BW_SHADER_TOOLCHAIN). Without either variable they are registered
# DISABLED. The usage probe opens no window.
add_executable(dev_viewer_tests dev_viewer_tests.cpp)
bw_development_target(dev_viewer_tests)
# The orbit constants and the script's frame time give the camera the
# scripted run's dump lines are checked against.
# animation_frames reads each script's first play with the script parse.
# The aim row places the model as the preview does, from the game's
# character constants.
target_link_libraries(dev_viewer_tests PRIVATE bw_test_harness bw_contracts
  bw_scene_headers bw_dev_viewer_headers bw_viewer_script bw_characters_headers
  bw_game_alicia_headers)
add_dependencies(dev_viewer_tests dev_viewer shader_artifacts)
# The viewer draws the preview scene, whose floor and locomotion set are
# the overrides layer content_converter --dev-viewer-assets writes; it is
# written once at build time into this directory's binary directory (no
# game data is read) and its path compiled in, and every run with a cache
# mounts it as --overrides.
set(bw_preview_assets "${CMAKE_CURRENT_BINARY_DIR}/preview_assets")
add_custom_command(OUTPUT "${bw_preview_assets}/converted_cache.txt"
  COMMAND content_converter --dev-viewer-assets --output "${bw_preview_assets}"
  DEPENDS content_converter VERBATIM)
add_custom_target(dev_viewer_preview_assets DEPENDS "${bw_preview_assets}/converted_cache.txt")
add_dependencies(dev_viewer_tests dev_viewer_preview_assets)
target_compile_definitions(dev_viewer_tests PRIVATE BW_PREVIEW_ASSETS="${bw_preview_assets}")
add_test(NAME integration.tools.dev_viewer.dumps_first_frame ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
  COMMAND dev_viewer_tests dumps_first_frame "$<TARGET_FILE:dev_viewer>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}")
set_tests_properties(integration.tools.dev_viewer.dumps_first_frame
  PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.tools.dev_viewer.dumps_first_frame
    PROPERTIES DISABLED TRUE)
endif()
add_test(NAME integration.tools.dev_viewer.scripted_input_dumps ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
  COMMAND dev_viewer_tests scripted_input_dumps "$<TARGET_FILE:dev_viewer>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}")
set_tests_properties(integration.tools.dev_viewer.scripted_input_dumps
  PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.tools.dev_viewer.scripted_input_dumps
    PROPERTIES DISABLED TRUE)
endif()
# dump_through_chain runs the viewer twice on one script and compares the
# two dumps (bw/rendering/postprocess/post_chain.hpp, contract 4); it needs
# what dumps_first_frame needs.
add_test(NAME integration.tools.dev_viewer.dump_through_chain ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
  COMMAND dev_viewer_tests dump_through_chain "$<TARGET_FILE:dev_viewer>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}")
set_tests_properties(integration.tools.dev_viewer.dump_through_chain
  PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.tools.dev_viewer.dump_through_chain
    PROPERTIES DISABLED TRUE)
endif()
add_test(NAME integration.tools.dev_viewer.dump_without_asset_exits_2 ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
  COMMAND dev_viewer_tests dump_without_asset_exits_2 "$<TARGET_FILE:dev_viewer>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(integration.tools.dev_viewer.dump_without_asset_exits_2
  PROPERTIES TIMEOUT 30)
# image_unchanged compares the PW0 frame at 320 by 180 points with a
# reference frame this path dumped at an earlier run (model_scene.hpp,
# contract 2a, its last sentence); the reference's path is BW_SCENE_REFERENCE_FRAME (tests/CMakeLists.txt),
# given on the configure command line, and the scenario is registered
# DISABLED without it or without BW_GAME_DATA.
add_test(NAME integration.tools.dev_viewer.image_unchanged ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
  COMMAND dev_viewer_tests image_unchanged "$<TARGET_FILE:dev_viewer>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}"
    "${BW_SCENE_REFERENCE_FRAME}")
set_tests_properties(integration.tools.dev_viewer.image_unchanged
  PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "" OR
    BW_SCENE_REFERENCE_FRAME STREQUAL "")
  set_tests_properties(integration.tools.dev_viewer.image_unchanged
    PROPERTIES DISABLED TRUE)
endif()
# animation_frames runs each scenario script of tools/scenarios/animation
# (the slice's frames) with the model its first play names, one entry per
# script, from a working directory of its own under this directory's binary
# directory, where the script's dumps land; it needs what dumps_first_frame
# needs. With BW_ANIMATION_REFERENCE_FRAMES (tests/CMakeLists.txt) given,
# the entry also compares each dump with the frame of its name there;
# without it, it asserts the run alone. animation_command_refused runs a
# script whose play names a layer PW0's rig does not have.
# aim.txt, face.txt, m20.txt and chain.txt run as the scenarios of their
# names, which read their exports. chain.txt needs a costume with a
# secondary rig: it runs on the cache of the fixture secondary_cache
# (integration/tools/content_converter, which names this directory).
set(bw_secondary_test_cache "${CMAKE_BINARY_DIR}/tests/secondary_cache")
file(GLOB bw_animation_scripts CONFIGURE_DEPENDS
  "${PROJECT_SOURCE_DIR}/tools/scenarios/animation/*.txt")
foreach(script IN LISTS bw_animation_scripts)
  get_filename_component(name "${script}" NAME_WE)
  set(directory "${CMAKE_CURRENT_BINARY_DIR}/animation_frames/${name}")
  file(MAKE_DIRECTORY "${directory}")
  set(cache "${BW_PW0_TEST_CACHE}")
  set(fixture pw0_cache)
  if(name STREQUAL "chain")
    set(cache "${bw_secondary_test_cache}")
    set(fixture secondary_cache)
  endif()
  set(arguments "$<TARGET_FILE:dev_viewer>" "${CMAKE_BINARY_DIR}/shaders/metal"
    "${directory}" "${cache}" "${script}")
  if(NOT BW_ANIMATION_REFERENCE_FRAMES STREQUAL "" AND NOT name STREQUAL "chain")
    list(APPEND arguments "${BW_ANIMATION_REFERENCE_FRAMES}")
  endif()
  set(scenario animation_frames)
  if(name MATCHES "^(aim|face|m20|chain)$")
    set(scenario ${name})
  endif()
  if(name STREQUAL "chain")
    # PW0, the costume with the most bodies; no reference frames.
    add_test(NAME integration.tools.dev_viewer.animation_frames.${name} ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
      COMMAND dev_viewer_tests ${scenario} ${arguments} "" model.pw0.mesh
      WORKING_DIRECTORY "${directory}")
  else()
    add_test(NAME integration.tools.dev_viewer.animation_frames.${name} ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
      COMMAND dev_viewer_tests ${scenario} ${arguments}
      WORKING_DIRECTORY "${directory}")
  endif()
  set_tests_properties(integration.tools.dev_viewer.animation_frames.${name}
    PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED ${fixture})
  if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
    set_tests_properties(integration.tools.dev_viewer.animation_frames.${name}
      PROPERTIES DISABLED TRUE)
  endif()
endforeach()
# The player character's other models play her clips: override.txt, which
# shows and hides the magazine by the reload's events, on PW1 and on PW2.
foreach(costume IN ITEMS pw1 pw2)
  set(directory "${CMAKE_CURRENT_BINARY_DIR}/animation_frames/override_${costume}")
  file(MAKE_DIRECTORY "${directory}")
  add_test(NAME integration.tools.dev_viewer.animation_frames.override_${costume} ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
    COMMAND dev_viewer_tests animation_frames "$<TARGET_FILE:dev_viewer>"
      "${CMAKE_BINARY_DIR}/shaders/metal" "${directory}" "${BW_PW0_TEST_CACHE}"
      "${PROJECT_SOURCE_DIR}/tools/scenarios/animation/override.txt" "" model.${costume}.mesh
    WORKING_DIRECTORY "${directory}")
  set_tests_properties(integration.tools.dev_viewer.animation_frames.override_${costume}
    PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
  if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
    set_tests_properties(integration.tools.dev_viewer.animation_frames.override_${costume}
      PROPERTIES DISABLED TRUE)
  endif()
endforeach()
add_test(NAME integration.tools.dev_viewer.animation_command_refused ${BW_DEVELOPMENT_TEST_CONFIGURATIONS}
  COMMAND dev_viewer_tests animation_command_refused "$<TARGET_FILE:dev_viewer>"
    "${CMAKE_BINARY_DIR}/shaders/metal" "${CMAKE_CURRENT_BINARY_DIR}" "${BW_PW0_TEST_CACHE}")
set_tests_properties(integration.tools.dev_viewer.animation_command_refused
  PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED pw0_cache)
if(BW_CHARACTER_EXPORTS STREQUAL "" OR BW_GAME_DATA STREQUAL "")
  set_tests_properties(integration.tools.dev_viewer.animation_command_refused
    PROPERTIES DISABLED TRUE)
endif()

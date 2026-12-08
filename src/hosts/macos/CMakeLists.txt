add_executable(engine_host engine_host.cpp)
# Global operators remain executable-local, never a transitive library choice.
target_sources(engine_host PRIVATE ../../engine/core/memory/global_allocation.cpp)
target_link_libraries(engine_host PRIVATE bw_runtime bw_allocator)

# game_host's command line as rows of the option table
# (public/bw/hosts/option_table.hpp, game_host_options.hpp), a library of its
# own so the unit tests link the parse without the host. Its headers name
# only the standard library, so it is defined on every platform and the
# header checks compile them everywhere. The --asset row checks its value
# with the content module's id rule (a constexpr header function), so the
# library links the content headers privately.
bw_header_interface(bw_game_host_options_headers "${CMAKE_CURRENT_SOURCE_DIR}")
# The development trace (game_host_options.hpp, BW_CAPTURE_TRACE, declared
# at the top level): off for a game build, which then compiles none of its
# options, state or calls; on for a development or capture build. Every
# includer of the host's headers sees the same value.
target_compile_definitions(bw_game_host_options_headers INTERFACE
  BW_CAPTURE_TRACE=$<BOOL:${BW_CAPTURE_TRACE}>)
add_library(bw_game_host_options game_host_options.cpp)
target_link_libraries(bw_game_host_options PUBLIC bw_game_host_options_headers
  PRIVATE bw_content_headers)

# The final-surface probes game_host and character_viewer share
# (surface_probe/surface_probe.hpp), a development library that exists only
# with the trace, on the hosts that draw; its directory is its includers'
# include path.
if(APPLE AND BW_CAPTURE_TRACE)
  add_library(bw_surface_probe surface_probe/surface_probe.hpp surface_probe/surface_probe.cpp
    surface_probe/surface_capture.cpp surface_probe/replay_trace.hpp surface_probe/replay_trace.cpp)
  target_include_directories(bw_surface_probe PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/surface_probe")
  target_link_libraries(bw_surface_probe PUBLIC bw_model bw_animation bw_world_secondary)
endif()

# The game executable's first stage: the AppKit window (macos/window.hpp), the
# Metal device and viewport, and the fixture cube drawn with pulled vertices,
# or with --cache and --asset a model drawn by the model module's scene
# (bw/rendering/model_scene.hpp), seen through the player's camera of the
# world's tick and taken to the back buffer by the post chain
# (bw/rendering/postprocess).
# Apple hosts only, because the window adapter and the Metal backend exist
# only there. Its default shader directory is <executable directory>/shaders/metal,
# where the build writes the artifacts when the shader toolchain is configured.
if(APPLE)
  # The shell (game_host.cpp) and its host-private parts: the scene it calls
  # (host_scene.hpp), the cube scene, the adapter over the model scene, the
  # stage scene of two model scenes, what they share, the failure line and,
  # with BW_CAPTURE_TRACE, the development trace (frame_trace.hpp) and the
  # light trace (light_trace.hpp). No test
  # includes these headers.
  add_executable(game_host game_host.cpp
    host_scene.hpp host_failure.hpp scene_support.hpp scene_support.cpp
    cube_scene.hpp cube_scene.cpp model_scene.hpp model_scene.cpp stage_scene.hpp
    stage_scene.cpp)
  if(BW_CAPTURE_TRACE)
    target_sources(game_host PRIVATE frame_trace.hpp frame_trace.cpp light_trace.hpp
      light_trace.cpp)
    target_link_libraries(game_host PRIVATE bw_surface_probe)
  endif()
  target_sources(game_host PRIVATE ../../engine/core/memory/global_allocation.cpp)
  target_link_libraries(game_host PRIVATE bw_game_host_options bw_window bw_allocator
    bw_platform_time bw_platform_process bw_model bw_postprocess bw_scene)
  # With --asset the host runs the world's tick: the world, the player's
  # input and controller, the camera, the game's tables and Alicia's view,
  # the scripted device and the step; --dump encodes the back buffer with
  # the capture tool's PNG writer.
  target_link_libraries(game_host PRIVATE bw_game_alicia bw_scripted_device bw_runtime_headers
    bw_capture)
  # Without --script the host also polls the pad (macos/pad.hpp).
  target_link_libraries(game_host PRIVATE bw_pad)
  # The physics scene the host makes with --asset, and with --collision the
  # stage piece's bodies in it (bw/game/physics/stage_collision.hpp, which
  # the stage's gimmicks bring); her rig and the game's wind
  # (bw/game/wind/wind_driver.hpp).
  target_link_libraries(game_host PRIVATE bw_game_stage bw_camera_scene_sweep
    bw_world_secondary bw_game_wind)
  if(BW_SHADER_TOOLCHAIN)
    add_dependencies(game_host shader_artifacts)
  endif()
endif()

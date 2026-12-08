# dev_viewer: the windowed composition that draws a converted model
# under an orbit camera and dumps the frame (docs/architecture/
# source-layout.md, tools/dev_viewer). Its command line
# (public/bw/dev_viewer/viewer_options.hpp) is a table of the host
# option module, so the header interface links that module's headers and
# is defined on every platform; the executable is Apple-only like game_host.
# The input script (public/bw/dev_viewer/script.hpp) names the
# window's event type, so the interface links the window contract's headers.
bw_header_interface(bw_dev_viewer_headers "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(bw_dev_viewer_headers INTERFACE bw_game_host_options_headers
  bw_platform_window_headers)
# The development components (CMakeLists.txt, BW_DEVELOPMENT): this
# directory is added only when they are, and each target below is kept out
# of a multi-configuration build's Release and MinSizeRel configurations.
bw_development_target(bw_dev_viewer_headers)

# The parse as a library of its own, so the unit tests link it without the
# executable; like game_host's, it names only the standard library and is
# defined on every platform. The --asset row checks its value with the
# content module's id rule, so it links the content headers privately.
add_library(bw_viewer_options viewer_options.cpp)
target_link_libraries(bw_viewer_options PUBLIC bw_dev_viewer_headers
  PRIVATE bw_content_headers)
bw_development_target(bw_viewer_options)

# The input script's parse as a library of its own, for the same reason: a
# pure function of the text over the window contract's event constructors,
# defined on every platform. A play's SOURCE is checked with the content
# module's id rule, so it links the content headers privately.
add_library(bw_viewer_script script.cpp)
target_link_libraries(bw_viewer_script PUBLIC bw_dev_viewer_headers
  PRIVATE bw_content_headers)
bw_development_target(bw_viewer_script)

# The viewer: game_host's window, device, viewport and frame loop around the
# preview scene's character and floor, one --asset at a time, seen through
# the preview camera's orbit (bw/development/preview/camera.hpp) and taken to
# the back buffer by the post chain (bw/rendering/postprocess), with the
# frame read back through the render graph and written by the capture
# library, the geometry feed's copy buffer read back the same way for a
# script's export (export.cpp), and the commands of --script applied one
# per frame. The drawn character lives in the preview scene (bw_preview,
# src/engine/development/preview): its world, physics scene, floor, light,
# character movement and secondary rig. The game's parts reach it through
# the adapters of preview_adapters.cpp (the game's locomotion, the
# player's controller and camera, the game's wind), which link the game's
# Alicia, input and wind libraries. Its switches are console variables in a
# registry of its own (switches.cpp, bw_development), and each dump's state
# sidecar is written by state_sidecar.cpp. Apple hosts
# only, because the window adapter and the Metal backend exist only there.
# Its default shader directory is <executable directory>/shaders/metal, as
# game_host's.
if(APPLE)
  add_executable(dev_viewer main.cpp export.cpp preview_adapters.hpp preview_adapters.cpp
    switches.hpp switches.cpp state_sidecar.hpp state_sidecar.cpp)
  bw_development_target(dev_viewer)
  # The development trace (trace.hpp; script.hpp, contract 7) exists only in
  # a build with BW_CAPTURE_TRACE (src/hosts/macos), like game_host's.
  if(BW_CAPTURE_TRACE)
    target_sources(dev_viewer PRIVATE trace.hpp trace.cpp)
    target_link_libraries(dev_viewer PRIVATE bw_surface_probe)
  endif()
  # Global operators remain executable-local, never a transitive library choice.
  target_sources(dev_viewer PRIVATE
    ${PROJECT_SOURCE_DIR}/src/engine/core/memory/global_allocation.cpp)
  target_link_libraries(dev_viewer PRIVATE bw_preview bw_development bw_viewer_options bw_viewer_script bw_window
    bw_allocator bw_platform_time bw_platform_process bw_model bw_postprocess bw_scene bw_capture
    bw_world_secondary bw_camera_scene_sweep bw_game_alicia bw_game_input bw_game_wind)
  # Without --script the viewer polls the pad (macos/pad.hpp), as game_host
  # does.
  target_link_libraries(dev_viewer PRIVATE bw_pad)
  if(BW_SHADER_TOOLCHAIN)
    add_dependencies(dev_viewer shader_artifacts)
  endif()
endif()

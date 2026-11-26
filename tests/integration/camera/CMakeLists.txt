# Integration: the camera's sweep over a physics scene, through the solver.
add_executable(camera_scene_sweep_tests scene_sweep_tests.cpp)
target_link_libraries(camera_scene_sweep_tests PRIVATE bw_test_harness bw_camera_scene_sweep
  bw_allocator)
add_test(NAME integration.camera.scene_sweep COMMAND camera_scene_sweep_tests scene_sweep)
set_tests_properties(integration.camera.scene_sweep PROPERTIES TIMEOUT 10)

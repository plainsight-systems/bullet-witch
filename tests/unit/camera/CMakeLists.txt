# Unit: rigs and the evaluator (bw/camera), one scenario per invariant.
add_executable(camera_tests camera_tests.cpp)
target_link_libraries(camera_tests PRIVATE bw_test_harness bw_camera)
add_test(NAME unit.camera.stack.table COMMAND camera_tests stack_table)
add_test(NAME unit.camera.load_errors COMMAND camera_tests load_errors)
add_test(NAME unit.camera.interpolate_and_push COMMAND camera_tests interpolate_and_push)
add_test(NAME unit.camera.collision_nodes COMMAND camera_tests collision_nodes)
set_tests_properties(unit.camera.stack.table unit.camera.load_errors
  unit.camera.interpolate_and_push unit.camera.collision_nodes PROPERTIES TIMEOUT 10)

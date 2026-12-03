# SF.11 self-contained header checks: every public and internal header compiles alone.
# Public API and compiler-required/private detail are intentionally separate.
set(BW_PUBLIC_HEADERS
  bw/memory/alignment.hpp
  bw/math/rotation/quaternion.hpp
  bw/math/rotation/quaternion_register.hpp
  bw/math/simd/register.hpp
  bw/platform/math/register_types.hpp
  bw/math/vector/vector3.hpp
  bw/math/matrix/matrix4.hpp
  bw/math/frame/basis.hpp
  bw/diagnostics/math_diagnostic.hpp
  bw/platform/math/math.hpp
  bw/platform/diagnostics/diagnostic_output.hpp
  bw/concurrency/word_mutex.hpp
  bw/platform/tasks/task_dispatch.hpp
  bw/tasks/named_thread_dispatch.hpp
  bw/memory/global_allocation.hpp
  bw/memory/allocator.hpp
  bw/platform/memory/allocator_platform.hpp
  bw/platform/memory/allocator_sync.hpp
  bw/memory/memory_failure.hpp
  bw/platform/memory/memory_failure.hpp
  bw/platform/time/platform_time.hpp
  bw/platform/os/macos/platform_time.hpp
  bw/platform/memory/platform_memory.hpp
  bw/platform/os/macos/platform_memory.hpp
  bw/runtime/engine.hpp
  bw/runtime/engine_loop.hpp
  bw/rendering/shaders/parameter_block.hpp
  bw/rendering/shaders/permutation.hpp
  bw/rendering/shaders/root_layout.hpp
  bw/rendering/shaders/artifact.hpp
  bw/rendering/shaders/compiler_options.hpp
  bw/rendering/rhi/build.hpp
  bw/rendering/rhi/result.hpp
  bw/rendering/rhi/access.hpp
  bw/rendering/rhi/format.hpp
  bw/rendering/rhi/lifetime.hpp
  bw/rendering/rhi/descriptor_allocator.hpp
  bw/rendering/rhi/memory_suballocator.hpp
  bw/rendering/rhi/resources.hpp
  bw/rendering/rhi/transitions.hpp
  bw/rendering/rhi/binding_structure.hpp
  bw/rendering/rhi/pipeline_states.hpp
  bw/rendering/rhi/pipeline_cache.hpp
  bw/rendering/rhi/synchronization.hpp
  bw/rendering/rhi/queries.hpp
  bw/rendering/rhi/command_list.hpp
  bw/rendering/rhi/viewport.hpp
  bw/rendering/rhi/backend.hpp
  bw/rendering/rhi/device.hpp
  bw/platform/window/window.hpp
  bw/platform/window/cursor_capture.hpp
  bw/platform/os/macos/window.hpp
  bw/rendering/geometry/vertex_streams.hpp
  bw/rendering/geometry/pulled_mesh_fixture.hpp
  bw/hosts/option_table.hpp
  bw/hosts/game_host_options.hpp
  bw/content/asset_id.hpp
  bw/content/cooked_asset.hpp
  bw/content/layers.hpp
  bw/content/loader.hpp
  bw/content/vdf.hpp
  bw/content/install.hpp
  bw/rendering/geometry/mesh_asset.hpp
  bw/rendering/geometry/morph_targets_asset.hpp
  bw/rendering/geometry/mesh_resources.hpp
  bw/rendering/shaders/artifact_file.hpp
  bw/rendering/scene/view.hpp
  bw/rendering/model_resources.hpp
  bw/rendering/pulled_cube_fixture.hpp
  bw/rendering/texture_asset.hpp
  bw/rendering/materials/material_asset.hpp
  bw/rendering/materials/shading.hpp
  bw/rendering/materials/material.hpp
  bw/rendering/materials/lit_template.hpp
  bw/rendering/materials/material_buffer.hpp
  bw/rendering/scene/fixture_light.hpp
  bw/rendering/scene/reflection_capture.hpp
  bw/rendering/scene/forward_pass.hpp
  bw/rendering/model_draw.hpp
  bw/rendering/graph/access.hpp
  bw/rendering/graph/declaration.hpp
  bw/rendering/graph/compiled_frame.hpp
  bw/rendering/graph/schedule_policy.hpp
  bw/rendering/graph/builder.hpp
  bw/rendering/graph/executor.hpp
  bw/platform/process/executable_directory.hpp
  bw/animation/skeleton_asset.hpp
  bw/content_converter/cpr_container.hpp
  bw/content_converter/secondary_import.hpp
  bw/content_converter/rat_index.hpp
  bw/content_converter/asset_data.hpp
  bw/content_converter/character_import.hpp
  bw/content_converter/source_bases.hpp
  bw/content_converter/texture_reader.hpp
  bw/content_converter/material_mapping.hpp
  bw/content_converter/conversion.hpp
  bw/rendering/scene/orbit.hpp
  bw/rendering/model_scene.hpp
  bw/capture/png.hpp
  bw/rendering/scene/instance.hpp
  bw/rendering/scene/instance_set.hpp
  bw/rendering/scene/frame_views.hpp
  bw/rendering/scene/detail_level.hpp
  bw/rendering/scene/cluster_records.hpp
  bw/rendering/scene/scene_geometry.hpp
  bw/rendering/scene/cpu_order.hpp
  bw/rendering/scene/draw_records.hpp
  bw/rendering/scene/depth_shaders.hpp
  bw/rendering/scene/compute_shaders.hpp
  bw/rendering/scene/depth_hierarchy.hpp
  bw/rendering/scene/culling.hpp
  bw/rendering/scene/depth_pass.hpp
  bw/content_converter/clusters.hpp
  bw/rendering/postprocess/post_shaders.hpp
  bw/rendering/postprocess/exposure.hpp
  bw/rendering/postprocess/bloom.hpp
  bw/rendering/postprocess/grade.hpp
  bw/rendering/postprocess/grade_bake.hpp
  bw/rendering/postprocess/tone_mapping.hpp
  bw/rendering/postprocess/post_chain.hpp
  bw/rendering/geometry/deformation_shaders.hpp
  bw/rendering/geometry/weight_binding.hpp
  bw/rendering/geometry/bone_buffer.hpp
  bw/rendering/geometry/skinned_instances.hpp
  bw/rendering/materials/track_binding.hpp
  bw/animation/pose.hpp
  bw/animation/clip_asset.hpp
  bw/animation/sampling.hpp
  bw/animation/clip_set_asset.hpp
  bw/animation/weighted_set.hpp
  bw/animation/rig_asset.hpp
  bw/animation/bound_rig.hpp
  bw/animation/layers.hpp
  bw/animation/controls.hpp
  bw/animation/player.hpp
  bw/animation/secondary_motion.hpp
  bw/content_converter/rig_text.hpp
  bw/content_converter/clip_set_text.hpp
)
# The shader_compiler tool's headers exist as a target only with the shader
# toolchain configured (tools/shader_compiler is added under it).
if(BW_SHADER_TOOLCHAIN)
  list(APPEND BW_PUBLIC_HEADERS
    bw/shader_compiler/logic.hpp
    bw/shader_compiler/enumeration.hpp
    bw/shader_compiler/toolchain.hpp)
endif()
list(APPEND BW_PUBLIC_HEADERS
  bw/platform/input/device_input.hpp
  bw/platform/input/pad.hpp
  bw/platform/input/scripted_device.hpp
  bw/platform/os/macos/pad.hpp
  bw/runtime/step.hpp
  bw/camera/pose.hpp
  bw/camera/rig.hpp
  bw/camera/evaluator.hpp
  bw/world/object.hpp
  bw/world/secondary_rig.hpp
  bw/world/clocks.hpp
  bw/world/tick_function.hpp
  bw/world/world.hpp
  bw/input/keys.hpp
  bw/input/key_state.hpp
  bw/input/modifiers.hpp
  bw/input/triggers.hpp
  bw/input/player_input.hpp
  bw/characters/player_controller.hpp
  bw/characters/character_movement.hpp
  bw/game/input/actions.hpp
  bw/game/characters/alicia/view.hpp
  bw/game/characters/alicia/movement.hpp
  bw/game/characters/alicia/locomotion.hpp)
list(APPEND BW_PUBLIC_HEADERS
  bw/physics/channels.hpp
  bw/physics/hit.hpp
  bw/physics/description.hpp
  bw/physics/query.hpp
  bw/physics/scene.hpp
  bw/physics/collision_asset.hpp
  bw/physics/secondary_asset.hpp
  bw/physics/wind.hpp
  bw/content/collision_payload.hpp
  bw/content_converter/hit_reader.hpp
  bw/camera/scene_sweep.hpp
  bw/game/physics/stage_collision.hpp
  bw/content/stage_asset.hpp
  bw/content_converter/stage_import.hpp
  bw/rendering/stage_scene.hpp
  bw/game/stage/gimmicks.hpp
  bw/game/stage/stage_package.hpp
  bw/game/wind/wind_driver.hpp)
set(BW_INTERNAL_HEADERS
  src/platform/cpu/arm64/math/simd/register_types.hpp
  src/engine/core/memory/allocator_checks.hpp
  src/engine/core/memory/crash_allocator.hpp
  src/engine/core/tasks/public/bw/tasks/detail/task_queue.hpp
  src/engine/core/tasks/task_storage.hpp
  src/engine/core/memory/binned/binned_allocator.hpp
  src/engine/core/memory/binned/binned_bit_tree.hpp
  src/engine/core/memory/binned/binned_size_classes.hpp
  src/engine/core/memory/binned/binned_thread_cache.hpp
  src/platform/os/macos/memory/public/bw/platform/os/macos/allocator_sync.hpp
  src/engine/content/file_bytes.hpp
)
# Each unit sits at its header's own path with the extension changed, so an
# editor that borrows a compile command by path similarity (clangd, for a
# header or an .inl that has none of its own) picks the unit that sees every
# public include root.
foreach(header IN LISTS BW_PUBLIC_HEADERS)
  string(REGEX REPLACE "\\.hpp$" "" unit "${header}")
  file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/contracts/public/${unit}.cpp"
    CONTENT "#include \"${header}\"\n")
  list(APPEND BW_PUBLIC_HEADER_UNITS "${CMAKE_BINARY_DIR}/contracts/public/${unit}.cpp")
endforeach()
foreach(header IN LISTS BW_INTERNAL_HEADERS)
  string(REPLACE "/" "_" unit "${header}")
  file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/contracts/internal/${unit}.cpp"
    CONTENT "#include \"${PROJECT_SOURCE_DIR}/${header}\"\n")
  list(APPEND BW_INTERNAL_HEADER_UNITS "${CMAKE_BINARY_DIR}/contracts/internal/${unit}.cpp")
endforeach()
add_library(public_header_contracts OBJECT ${BW_PUBLIC_HEADER_UNITS})
add_library(internal_header_contracts OBJECT ${BW_INTERNAL_HEADER_UNITS})
foreach(check IN ITEMS public_header_contracts internal_header_contracts)
  target_link_libraries(${check} PRIVATE bw_math bw_runtime_headers bw_memory_headers
    bw_tasks_headers bw_concurrency_headers bw_platform_memory_headers
    bw_platform_time_headers bw_macos_time_headers bw_platform_tasks_headers
    bw_platform_diagnostics_headers bw_platform_process_headers bw_shaders_headers bw_rhi_headers
    bw_platform_window_headers bw_macos_window_headers bw_geometry_headers
    bw_game_host_options_headers bw_content_headers bw_animation_headers
    bw_texture_asset_headers bw_materials_headers bw_content_converter_headers
    bw_scene_headers bw_graph_headers bw_capture_headers
    bw_postprocess_headers
    $<$<BOOL:${BW_SHADER_TOOLCHAIN}>:bw_shader_compiler_headers>)
endforeach()
foreach(check IN ITEMS public_header_contracts internal_header_contracts)
  target_link_libraries(${check} PRIVATE bw_platform_input_headers bw_macos_input_headers
    bw_camera_headers bw_world_headers bw_input_headers bw_characters_headers
    bw_game_input_headers bw_game_alicia_headers)
endforeach()
foreach(check IN ITEMS public_header_contracts internal_header_contracts)
  target_link_libraries(${check} PRIVATE bw_physics_headers bw_game_physics_headers
    bw_game_stage_headers bw_game_wind_headers)
endforeach()
target_include_directories(internal_header_contracts PRIVATE
  "${PROJECT_SOURCE_DIR}/src/engine/core/memory"
  "${PROJECT_SOURCE_DIR}/src/engine/core/tasks")
add_custom_target(header_contracts ALL DEPENDS public_header_contracts internal_header_contracts)

# The development headers (CMakeLists.txt, BW_DEVELOPMENT), absent with the
# components: each compiles alone against its own interface target and
# nothing else, so a header that includes outside its target's declared
# dependencies (the registry naming the world or a game, the preview naming
# a window, a game, a host or a tool) fails the build. A multi-configuration
# build compiles them only in the configurations that hold the components.
if(BW_DEVELOPMENT_ENABLED)
  set(BW_DEVELOPMENT_HEADER_CHECKS
    "bw_development_headers|bw/development/console.hpp"
    "bw_preview_headers|bw/development/preview/character.hpp"
    "bw_preview_headers|bw/development/preview/camera.hpp"
    "bw_preview_headers|bw/development/preview/scene.hpp"
    "bw_dev_viewer_headers|bw/dev_viewer/viewer_options.hpp"
    "bw_dev_viewer_headers|bw/dev_viewer/script.hpp")
  set(bw_development_check_targets)
  foreach(entry IN LISTS BW_DEVELOPMENT_HEADER_CHECKS)
    string(REPLACE "|" ";" parts "${entry}")
    list(GET parts 0 interface)
    list(GET parts 1 header)
    string(REGEX REPLACE "\\.hpp$" "" unit "${header}")
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/contracts/development/${unit}.cpp"
      CONTENT "#include \"${header}\"\n")
    list(APPEND bw_development_units_${interface}
      "${CMAKE_BINARY_DIR}/contracts/development/${unit}.cpp")
    list(APPEND bw_development_check_targets ${interface})
  endforeach()
  list(REMOVE_DUPLICATES bw_development_check_targets)
  foreach(interface IN LISTS bw_development_check_targets)
    if(BW_MULTI_CONFIG)
      add_library(${interface}_contracts OBJECT
        "$<${BW_DEVELOPMENT_CONFIG}:${bw_development_units_${interface}}>")
    else()
      add_library(${interface}_contracts OBJECT ${bw_development_units_${interface}})
    endif()
    target_link_libraries(${interface}_contracts PRIVATE ${interface})
    add_dependencies(header_contracts ${interface}_contracts)
  endforeach()
endif()

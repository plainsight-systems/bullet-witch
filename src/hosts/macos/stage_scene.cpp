#include "stage_scene.hpp"

#include "model_scene.hpp"

#include "bw/content/asset_id.hpp"
#include "bw/content/layers.hpp"
#include "bw/content/loader.hpp"
#include "bw/hosts/game_host_options.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/graph/access.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/model_draw.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/post_chain.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/scene/cpu_order.hpp"
#include "bw/rendering/scene/culling.hpp"
#include "bw/rendering/scene/depth_hierarchy.hpp"
#include "bw/rendering/scene/depth_pass.hpp"
#include "bw/rendering/scene/draw_records.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/frame_views.hpp"
#include "bw/rendering/scene/instance_set.hpp"
#include "bw/rendering/scene/scene_geometry.hpp"
#include "bw/rendering/scene/view.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace bw::hosts {
namespace {

// A grid of one copy: the model at its own place (model_scene.hpp, 1e).
constexpr std::uint32_t kOneCopy = 1;

bool scene_failed(std::string_view asset, std::string_view step, std::string_view detail) {
  std::cerr << "game_host: the stage scene's " << step << " of " << asset << " failed: " << detail
            << '\n';
  return false;
}

// One model scene's part of a frame before the shared depth texture, in
// the engine scene's order (model_scene.hpp, contract 2): the scene blocks,
// the instances' frame start and their move when the transform changed, the
// main view, the geometry upload, the hierarchy's frame start, the CPU
// order and its record buffer, and the instance records' upload.
bool prepare(rendering::ModelScene& scene, std::string_view asset, rhi::Device& device,
             graph::FrameGraph& graph, rhi::Extent2 size, const bw::scene::PerspectiveView& view,
             const math::Matrix4f& object_to_world, bool camera_cut, double seconds,
             const postprocess::FramePreExposure& pre_exposure) {
  scene.pre_exposure = pre_exposure;
  const float aspect = static_cast<float>(size.width) / static_cast<float>(size.height);
  const math::Matrix4f world_to_clip = bw::scene::world_to_clip(view, aspect);
  const bw::scene::View view_block = bw::scene::make_view(
      world_to_clip, view.eye, static_cast<float>(size.width), static_cast<float>(size.height));
  const rhi::Status<rhi::ResourceError> updated =
      rendering::update_scene_blocks(device, view_block, bw::scene::fixture_light(), scene.blocks);
  if (!updated.ok()) {
    return scene_failed(asset, "scene blocks", updated.detail());
  }
  scene.instances.begin_frame();
  if (!scene.placed || scene.placed_object_to_world.m != object_to_world.m) {
    for (std::size_t i = 0; i < scene.instance_ids.size(); ++i) {
      if (!scene.instance_ids[i].valid()) {
        continue; // A hidden draw (model_scene.hpp, contract 1g).
      }
      const std::size_t copy = i / std::max<std::size_t>(scene.mesh.draws.size(), 1U);
      if (scene.instances.move(scene.instance_ids[i], object_to_world * scene.copy_offsets[copy]) !=
          bw::scene::InstanceError::None) {
        return scene_failed(asset, "instances", "an instance's move was refused");
      }
    }
    scene.placed_object_to_world = object_to_world;
    scene.placed = true;
  }
  bw::scene::SceneViewDescription main{};
  main.world_to_clip = world_to_clip;
  main.view_to_clip =
      math::Matrix4f::perspective(view.vertical_fov, aspect, view.near_plane, view.far_plane);
  main.eye = view.eye;
  main.viewport_width = static_cast<float>(size.width);
  main.viewport_height = static_cast<float>(size.height);
  main.purpose = bw::scene::ViewPurpose::Main;
  scene.views.begin_frame(bw::scene::make_scene_view(main), camera_cut, seconds);
  const bw::scene::GeometryUploadFailure geometry =
      bw::scene::upload_geometry(device, scene.geometry, scene.geometry_buffers);
  if (!geometry.ok()) {
    return scene_failed(asset, "mesh tables", geometry.detail);
  }
  const bw::scene::DepthHierarchyFailure begun = scene.hierarchy.begin_frame(device, size);
  if (!begun.ok()) {
    return scene_failed(asset, "depth hierarchy", begun.detail);
  }
  bw::scene::order_cpu_draws(scene.views.main(), scene.instances.records(), scene.geometry.levels(),
                             scene.order);
  scene.cpu_record_data.assign(scene.order.blended.size(), bw::scene::DrawRecord{});
  for (std::size_t k = 0; k < scene.order.blended.size(); ++k) {
    scene.cpu_record_data[k].instance = scene.order.blended[k].instance;
    scene.cpu_record_data[k].detail_level = scene.order.blended[k].detail_level;
  }
  scene.cpu_records = {};
  scene.cpu_records_view = {};
  if (!scene.cpu_record_data.empty()) {
    rhi::BufferDescription records{};
    records.size = scene.cpu_record_data.size() * sizeof(bw::scene::DrawRecord);
    records.usage = rhi::BufferUsage::ShaderResource;
    records.initial_access = rhi::kShaderResourceMask;
    records.debug_name = "stage scene cpu records";
    rhi::BufferResult made = device.create_buffer(
        records, std::as_bytes(std::span<const bw::scene::DrawRecord>(scene.cpu_record_data)));
    if (!made.ok()) {
      return scene_failed(asset, "CPU records", made.detail());
    }
    rhi::ShaderResourceViewResult viewed =
        device.create_shader_resource_view(made.value(), rhi::BufferViewDescription{});
    if (!viewed.ok()) {
      return scene_failed(asset, "CPU records", viewed.detail());
    }
    scene.cpu_records = std::move(made.value());
    scene.cpu_records_view = std::move(viewed.value());
  }
  const bw::scene::InstanceUploadFailure instances =
      bw::scene::declare_instance_upload(device, scene.instances, scene.instance_buffer, graph);
  if (!instances.ok()) {
    return scene_failed(asset, "instance records", instances.detail);
  }
  return true;
}

// One model scene's culling and depth draws onto the shared depth texture:
// culling phase one, the first depth draw (clearing when `first`), the
// hierarchy's first build, culling phase two, the second depth draw and the
// hierarchy's second build (model_scene.hpp, contract 2).
bool declare_depth(rendering::ModelScene& scene, std::string_view asset, rhi::Device& device,
                   graph::FrameGraph& graph, graph::TextureHandle depth, bool first) {
  const bw::scene::DepthHierarchyFrame hierarchy =
      bw::scene::declare_depth_hierarchy(scene.hierarchy, graph);
  const bw::scene::CullingInputs inputs{
      &scene.views,     &scene.instances,        &scene.instance_buffer,
      &scene.geometry,  &scene.geometry_buffers, &scene.hierarchy,
      hierarchy.history};
  const bw::scene::CullingFailure culled = bw::scene::declare_culling_phase_one(
      scene.culling, device, graph, inputs, scene.culling_frame);
  if (!culled.ok()) {
    return scene_failed(asset, "culling dispatch", culled.detail);
  }
  bw::scene::DepthDrawInputs draw{depth,
                                  first ? graph::Contents::Clear : graph::Contents::Keep,
                                  &scene.culling_frame,
                                  bw::scene::DrawPhase::PhaseOne,
                                  &scene.instance_buffer,
                                  &scene.geometry_buffers,
                                  scene.blocks.view.get()};
  bw::scene::declare_depth_draw(scene.depth_pass, graph, draw);
  bw::scene::declare_depth_hierarchy_build(scene.hierarchy, graph, hierarchy, depth,
                                           bw::scene::DepthHierarchyBuild::First);
  bw::scene::declare_culling_phase_two(scene.culling, graph, scene.culling_frame,
                                       hierarchy.first_build);
  draw.contents = graph::Contents::Keep;
  draw.phase = bw::scene::DrawPhase::PhaseTwo;
  bw::scene::declare_depth_draw(scene.depth_pass, graph, draw);
  bw::scene::declare_depth_hierarchy_build(scene.hierarchy, graph, hierarchy, depth,
                                           bw::scene::DepthHierarchyBuild::Second);
  return true;
}

// One model scene's forward pass into scene colour, tested against the
// shared depth (model_scene.hpp, contract 2: the Raster pass and its uses).
void declare_forward(rendering::ModelScene& scene, graph::FrameGraph& graph,
                     graph::TextureHandle target, graph::TextureHandle depth, bool first,
                     const char* name) {
  const std::array<graph::TextureUse, 3> uses{
      graph::TextureUse{target, graph::Access::Attachment,
                        first ? graph::Contents::Clear : graph::Contents::Keep, 0},
      graph::TextureUse{depth, graph::Access::DepthTest, graph::Contents::Keep, 0},
      graph::TextureUse{scene.pre_exposure.factor, graph::Access::Sampled, graph::Contents::Keep,
                        0}};
  const std::array<graph::BufferUse, 3> lists{
      graph::BufferUse{scene.culling_frame.records, graph::Access::Arguments},
      graph::BufferUse{scene.culling_frame.counts, graph::Access::Arguments},
      graph::BufferUse{scene.instance_buffer.handle, graph::Access::Sampled}};
  graph.add_pass(graph::PassDeclaration{name, graph::PassKind::Raster, uses, lists, scene.record});
}

bool build_model(rhi::Device& device, const content::Loader& loader, const std::string& asset,
                 const std::filesystem::path& shaders, rendering::ModelScene& out) {
  const content::AssetIdResult id = content::make_asset_id(asset);
  if (!id.ok()) {
    std::cerr << "game_host: the asset id " << asset << " does not validate: error "
              << static_cast<unsigned>(id.error) << '\n';
    return false;
  }
  const rendering::ModelSceneFailure built = rendering::build_model_scene(
      device, loader, id.id, postprocess::kSceneColorFormat, shaders, kOneCopy, out);
  if (!built.ok()) {
    std::cerr << "game_host: " << rendering::model_scene_failure_text(built, asset) << '\n';
    return false;
  }
  return true;
}

} // namespace

bool build_stage_scene(rhi::Device& device, const GameHostOptions& options,
                       rhi::Format target_format, StageScene& scene) {
  scene.asset = options.asset;
  scene.stage_asset = options.stage;
  const std::optional<content::LayerDirectories> layers = open_asset_layers(options);
  if (!layers.has_value()) {
    return false;
  }
  const content::Loader loader(*layers);
  if (!build_model(device, loader, options.stage, options.shaders, *scene.stage) ||
      !build_model(device, loader, options.asset, options.shaders, *scene.scene)) {
    return false;
  }
  const postprocess::PostChainFailure chain =
      postprocess::build_post_chain(device, options.shaders, target_format, scene.chain);
  if (!chain.ok()) {
    std::cerr << "game_host: " << postprocess::post_chain_failure_text(chain) << '\n';
    return false;
  }
  return true;
}

// The post chain's frame, scene colour, the two scenes into one depth and
// one colour, and the chain onto `target` (AssetScene::declare's chain
// inputs). False after a failure line.
bool StageScene::declare(rhi::Device& device, graph::FrameGraph& graph, graph::TextureHandle target,
                         rhi::Extent2 size, const HostFrame& frame) {
  postprocess::PostFrame post{};
  const postprocess::PostChainFailure begun =
      postprocess::begin_post_frame(chain, device, graph, post);
  if (!begun.ok()) {
    std::cerr << "game_host: " << postprocess::post_chain_failure_text(begun) << '\n';
    return false;
  }
  const graph::TextureHandle scene_color =
      graph.create_texture(postprocess::scene_color_description(size));
  const math::Matrix4f at_its_place = math::Matrix4f::translation(math::Vector3f{0.0F, 0.0F, 0.0F});
  if (!prepare(*stage, stage_asset, device, graph, size, view, at_its_place, camera_cut,
               world_seconds, post.exposure.pre_exposure) ||
      !prepare(*scene, asset, device, graph, size, view, object_to_world, camera_cut, world_seconds,
               post.exposure.pre_exposure)) {
    return false;
  }
  // Cleared to the far plane (the default clear depth, 1).
  const graph::TextureHandle depth = graph.create_texture(
      graph::FrameTextureDescription{size, rendering::kModelDepthFormat, {}, "stage scene depth"});
  if (!declare_depth(*stage, stage_asset, device, graph, depth, true) ||
      !declare_depth(*scene, asset, device, graph, depth, false)) {
    return false;
  }
  declare_forward(*stage, graph, scene_color, depth, true, "stage scene piece");
  declare_forward(*scene, graph, scene_color, depth, false, "stage scene model");
  postprocess::PostFrameInputs inputs{};
  inputs.grade = rendering::model_scene_grade();
  inputs.display = frame.display;
  inputs.delta_seconds = step_seconds;
  inputs.reset = frame.first;
  inputs.frame_index = frame.frame_index;
  const postprocess::PostChainFailure chained = postprocess::declare_post_chain(
      chain, device, graph, post, scene_color, target, size, inputs);
  if (!chained.ok()) {
    std::cerr << "game_host: " << postprocess::post_chain_failure_text(chained) << '\n';
    return false;
  }
  return true;
}

void StageScene::frame_dropped() {
  stage->hierarchy.invalidate();
  AssetScene::frame_dropped();
}

} // namespace bw::hosts

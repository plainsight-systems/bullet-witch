#include "stage_scene.hpp"

#if BW_CAPTURE_TRACE
#include "light_trace.hpp"
#endif // BW_CAPTURE_TRACE
#include "model_scene.hpp"

#include "bw/content/asset_id.hpp"
#include "bw/content/layers.hpp"
#include "bw/content/loader.hpp"
#include "bw/game/stage/stage_package.hpp"
#include "bw/hosts/game_host_options.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/graph/access.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/model_draw.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/grade.hpp"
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
#include "bw/rendering/stage_scene.hpp"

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

// One scene's culling and depth draws onto the shared depth texture:
// culling phase one, the first depth draw (clearing when `first`), the
// hierarchy's first build, culling phase two, the second depth draw and the
// hierarchy's second build (model_scene.hpp, contract 2). A model scene and
// the stage's scene hold the same members for it.
template <class Scene>
bool declare_depth(Scene& scene, std::string_view asset, rhi::Device& device,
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

// One scene's forward pass into scene colour, tested against the shared
// depth (model_scene.hpp, contract 2: the Raster pass and its uses).
template <class Scene>
void declare_forward(Scene& scene, graph::FrameGraph& graph, graph::TextureHandle target,
                     graph::TextureHandle depth, bool first, const char* name) {
  const std::array<graph::TextureUse, 3> uses{
      graph::TextureUse{target, graph::Access::Attachment,
                        first ? graph::Contents::Clear : graph::Contents::Keep, 0},
      graph::TextureUse{depth, graph::Access::DepthTest, graph::Contents::Keep, 0},
      graph::TextureUse{scene.pre_exposure.factor, graph::Access::Sampled, graph::Contents::Keep,
                        0}};
  // The material blocks, when this frame copies changed ones
  // (stage_scene.hpp, contract 3).
  const std::array<graph::BufferUse, 4> lists{
      graph::BufferUse{scene.culling_frame.records, graph::Access::Arguments},
      graph::BufferUse{scene.culling_frame.counts, graph::Access::Arguments},
      graph::BufferUse{scene.instance_buffer.handle, graph::Access::Sampled},
      graph::BufferUse{scene.material_upload.handle, graph::Access::Sampled}};
  const std::size_t used = scene.material_upload.handle.valid() ? 4U : 3U;
  graph.add_pass(graph::PassDeclaration{name, graph::PassKind::Raster, uses,
                                        std::span(lists).first(used), scene.record});
}

// The grade of an environment set (bw/content/stage_asset.hpp): its
// exposure compensation and range, and its gamma and bloom intensity, over
// the default grade.
postprocess::Grade stage_grade(const content::StageEnvironmentRecord& environment) {
  postprocess::Grade grade = postprocess::default_grade();
  grade.exposure_compensation = environment.exposure_compensation;
  grade.exposure_min_ev100 = environment.exposure_min_ev100;
  grade.exposure_max_ev100 = environment.exposure_max_ev100;
  grade.whole.gamma = postprocess::Rgb{environment.colour_gamma, environment.colour_gamma,
                                       environment.colour_gamma};
  grade.bloom_intensity = environment.bloom_intensity;
  return grade;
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
#if BW_CAPTURE_TRACE
  scene.declares_feed = false;
#endif // BW_CAPTURE_TRACE
  const std::optional<content::LayerDirectories> layers = open_asset_layers(options);
  if (!layers.has_value()) {
    return false;
  }
  const content::Loader loader(*layers);
  const game::StagePackageFailure loaded =
      game::load_stage_package(loader, options.stage, scene.package);
  if (!loaded.ok()) {
    std::cerr << "game_host: the stage package " << options.stage << " did not load: error "
              << static_cast<unsigned>(loaded.error) << " " << loaded.detail << '\n';
    return false;
  }
  const rendering::StageSceneFailure stage =
      rendering::build_stage_scene(device, loader, scene.package.view,
                                   postprocess::kSceneColorFormat, options.shaders, *scene.stage);
  if (!stage.ok()) {
    std::cerr << "game_host: " << rendering::stage_scene_failure_text(stage, options.stage) << '\n';
    return false;
  }
  if (!build_model(device, loader, options.asset, options.shaders, *scene.scene) ||
      !give_character(loader, options, scene)) {
    return false;
  }
  const postprocess::PostChainFailure chain =
      postprocess::build_post_chain(device, options.shaders, target_format, scene.chain);
  if (!chain.ok()) {
    std::cerr << "game_host: " << postprocess::post_chain_failure_text(chain) << '\n';
    return false;
  }
#if BW_CAPTURE_TRACE
  // --fixed-exposure, --light-components and --character-components
  // (game_host_options.hpp).
  if (options.fixed_exposure) {
    const postprocess::ExposureFailure fixed = postprocess::create_fixed_exposure(
        device, options.shaders, *options.fixed_exposure, scene.chain.exposure);
    if (!fixed.ok()) {
      std::cerr << "game_host: the fixed exposure failed: error "
                << static_cast<unsigned>(fixed.error) << ": " << fixed.detail << '\n';
      return false;
    }
    scene.light_frame.fixed_exposure = true;
  }
  if (options.light_components) {
    rendering::set_stage_light_components(*scene.stage,
                                          light_components_of(*options.light_components));
  }
  if (options.character_components) {
    scene.character_components = light_components_of(*options.character_components);
  }
#endif // BW_CAPTURE_TRACE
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
  // The environment set of the capture the camera is in (none for a
  // package with none), its far plane, and the camera's class cutoffs.
  rendering::StageFrameInputs stage_inputs{};
  stage_inputs.environment =
      game::stage_environment(package, rendering::stage_capture_at(package.view, view.eye));
  scene::PerspectiveView stage_view = view;
  if (stage_inputs.environment.has_value()) {
    stage_view.far_plane = stage_inputs.environment->camera_far;
  }
  stage_inputs.class_cutoffs = game::stage_class_cutoffs(package, stage_view.far_plane);
  const rendering::StageSceneFailure prepared =
      rendering::prepare_stage_frame(*stage, device, graph, size, stage_view, camera_cut,
                                     world_seconds, post.exposure.pre_exposure, stage_inputs);
  if (!prepared.ok()) {
    std::cerr << "game_host: " << rendering::stage_scene_failure_text(prepared, stage_asset)
              << '\n';
    return false;
  }

  // Cleared to the far plane (the default clear depth, 1).
  const graph::TextureHandle depth = graph.create_texture(
      graph::FrameTextureDescription{size, rendering::kModelDepthFormat, {}, "stage scene depth"});
  if (!declare_depth(*stage, stage_asset, device, graph, depth, true)) {
    return false;
  }
  declare_forward(*stage, graph, scene_color, depth, true, "stage scene");
  // Her model through its own frame (its geometry feed included), onto the
  // stage's colour and depth, under the stage's light (model_scene.hpp,
  // contract 2d).
  const scene::FixtureLight* her_light = &stage->blocks.fixture_light_value;
#if BW_CAPTURE_TRACE
  // --character-components: the stage's block with her own scales.
  light_frame.character_light = stage->blocks.fixture_light_value;
  if (character_components) {
    rendering::apply_light_components(light_frame.character_light, *character_components);
    her_light = &light_frame.character_light;
  }
#endif // BW_CAPTURE_TRACE
  const rendering::ModelSceneFailure drawn = rendering::declare_model_scene_onto(
      *scene, device, graph,
      rendering::ModelSceneTargets{scene_color, depth, false, false, her_light}, size, stage_view,
      object_to_world, camera_cut, world_seconds, post.exposure.pre_exposure);
  if (!drawn.ok()) {
    std::cerr << "game_host: " << rendering::model_scene_failure_text(drawn, asset) << '\n';
    return false;
  }
  postprocess::PostFrameInputs inputs{};
  inputs.grade = stage_inputs.environment.has_value() ? stage_grade(*stage_inputs.environment)
                                                      : rendering::model_scene_grade();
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
#if BW_CAPTURE_TRACE
  light_frame.scene_color = scene_color;
  light_frame.post = post;
  light_frame.capture = rendering::stage_capture_at(package.view, view.eye);
  light_frame.inputs = stage_inputs;
  light_frame.grade = inputs.grade;
  light_frame.size = size;
  light_frame.delta_seconds = inputs.delta_seconds;
  light_frame.reset = inputs.reset;
#endif // BW_CAPTURE_TRACE
  return true;
}

void StageScene::frame_dropped() {
  stage->hierarchy.invalidate();
  AssetScene::frame_dropped();
}

} // namespace bw::hosts

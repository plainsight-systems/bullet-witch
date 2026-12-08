#include "model_scene.hpp"

#if BW_CAPTURE_TRACE
#include "scene_support.hpp"

#include "bw/rendering/geometry/pulled_mesh_fixture.hpp"
#endif // BW_CAPTURE_TRACE

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/layers.hpp"
#include "bw/content/loader.hpp"
#include "bw/game/characters/alicia/aim.hpp"
#include "bw/hosts/game_host_options.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/post_chain.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace bw::hosts {

// The layers over --cache and --overrides, with no published cache; prints
// the failure and, for every failure of the converted layer (the directory
// absent, its record missing, unreadable, invalid or of another format
// version), the converter command that makes one from the exported
// characters. LayerDirectoryUnreadable
// gets no pointer: it may name the overrides directory, which the converter
// does not make; its detail names the path.
std::optional<content::LayerDirectories> open_asset_layers(const GameHostOptions& options) {
  std::optional<std::filesystem::path> overrides;
  if (!options.overrides.empty()) {
    overrides = options.overrides;
  }
  const content::OpenLayersResult opened =
      content::open_layers(overrides, std::nullopt, options.cache);
  if (opened.ok()) {
    return opened.layers;
  }
  std::cerr << "game_host: opening the content layers failed: error "
            << static_cast<unsigned>(opened.error) << " " << content::layer_error_name(opened.error)
            << ": " << opened.detail << '\n';
  if (opened.error == content::LayerError::ConvertedNotADirectory ||
      opened.error == content::LayerError::ConvertedRecordMissing ||
      opened.error == content::LayerError::ConvertedRecordUnreadable ||
      opened.error == content::LayerError::ConvertedRecordInvalid ||
      opened.error == content::LayerError::ConvertedRecordVersionMismatch ||
      opened.error == content::LayerError::ConvertedRecordUntransacted ||
      opened.error == content::LayerError::ConvertedRecordNotAdmitted) {
    std::cerr << "game_host: " << options.cache.string()
              << " is not a converted-originals cache this game_host can read; make it with: "
                 "content_converter import-characters --exports <export root> --install "
                 "<install directory> --out "
              << options.cache.string() << '\n';
  }
  return std::nullopt;
}

namespace {

// --clip: the clip given to the player and requested on the base layer
// from time 0, looping as it states (game_host_options.hpp, a played
// clip). False after a failure line.
bool play_clip(const content::Loader& loader, const GameHostOptions& options, AssetScene& scene) {
  const auto fail = [&options](std::string_view what) {
    std::cerr << "game_host: --clip " << options.clip << ": " << what << '\n';
    return false;
  };
  rendering::ModelScene& model = *scene.scene;
  if (!model.has_player) {
    return fail("the asset " + options.asset + " has no player");
  }
  const content::AssetIdResult id = content::make_asset_id(options.clip);
  if (!id.ok()) {
    return fail("not an asset id");
  }
  const content::LoadResult loaded = loader.load(id.id, content::AssetKind::AnimationClip);
  if (!loaded.ok()) {
    return fail(content::load_failure_text(loaded.failure));
  }
  animation::ClipAssetView clip;
  const animation::ClipAssetFailure decoded =
      animation::decode_clip_asset(loaded.handle.payload(), clip);
  if (decoded.error != animation::ClipAssetError::None) {
    return fail("the clip does not decode: error " +
                std::to_string(static_cast<unsigned>(decoded.error)));
  }
  if (!clip.has_loop()) {
    return fail("the clip does not state whether it loops");
  }
  std::optional<std::uint32_t> base;
  for (std::uint32_t layer = 0; layer < model.bound_rig.view.layer_count(); ++layer) {
    if (model.bound_rig.view.layer(layer).kind ==
        static_cast<std::uint32_t>(animation::LayerKind::Base)) {
      base = layer;
      break;
    }
  }
  if (!base.has_value()) {
    return fail("the rig has no base layer");
  }
  animation::SourceId source{};
  const rendering::ModelSceneFailure given =
      rendering::model_scene_source(model, loader, id.id, source);
  if (!given.ok()) {
    return fail(rendering::model_scene_failure_text(given, options.asset));
  }
  animation::PlayRequest play{};
  play.layer = *base;
  play.source = source;
  play.start.kind = animation::StartKind::Time;
  play.start.value = 0.0F;
  play.looping = clip.loops();
  if ((clip.header().flags & animation::kClipHasBlendIn) != 0U) {
    play.blend_seconds = clip.header().blend_in_seconds;
  }
  const animation::PlayResult requested = model.player.request(play);
  if (!requested.ok()) {
    return fail("the play request is refused: error " +
                std::to_string(static_cast<unsigned>(requested.error)));
  }
  scene.animating = true;
  return true;
}

// A played clip on a rig with her aim: the player is given her posture
// clips (bw/game/characters/alicia/aim.hpp, contract 3). False after a
// failure line.
bool give_posture(const content::Loader& loader, const GameHostOptions& options,
                  AssetScene& scene) {
  rendering::ModelScene& model = *scene.scene;
  if (!model.bound_rig.view.find_aim(game::alicia::kAimName)) {
    return true;
  }
  for (std::size_t k = 0; k < game::alicia::kPostureClips.size(); ++k) {
    const content::AssetIdResult id = content::make_asset_id(game::alicia::kPostureClips.at(k));
    const rendering::ModelSceneFailure given =
        id.ok() ? rendering::model_scene_source(model, loader, id.id, scene.posture.at(k))
                : rendering::ModelSceneFailure{};
    if (!id.ok() || !given.ok()) {
      std::cerr << "game_host: the posture clip " << game::alicia::kPostureClips.at(k) << ": "
                << (id.ok() ? rendering::model_scene_failure_text(given, options.asset)
                            : std::string("not an asset id"))
                << '\n';
      return false;
    }
  }
  return true;
}

} // namespace

bool build_asset_scene(rhi::Device& device, const GameHostOptions& options,
                       rhi::Format target_format, AssetScene& scene) {
  scene.asset = options.asset;
  const std::optional<content::LayerDirectories> layers = open_asset_layers(options);
  if (!layers.has_value()) {
    return false;
  }
  const content::Loader loader(*layers);
  const content::AssetIdResult id = content::make_asset_id(options.asset);
  if (!id.ok()) {
    std::cerr << "game_host: the asset id " << options.asset << " does not validate: error "
              << static_cast<unsigned>(id.error) << '\n';
    return false;
  }
  // --trace-view draws the model once (game_host_options.hpp).
  std::uint32_t grid = kModelGrid;
#if BW_CAPTURE_TRACE
  grid = options.trace_view ? 1U : kModelGrid;
#endif // BW_CAPTURE_TRACE
  const rendering::ModelSceneFailure built = rendering::build_model_scene(
      device, loader, id.id, postprocess::kSceneColorFormat, options.shaders, grid, *scene.scene);
  if (!built.ok()) {
    std::cerr << "game_host: " << rendering::model_scene_failure_text(built, options.asset) << '\n';
    return false;
  }
  const postprocess::PostChainFailure chain =
      postprocess::build_post_chain(device, options.shaders, target_format, scene.chain);
  if (!chain.ok()) {
    std::cerr << "game_host: " << postprocess::post_chain_failure_text(chain) << '\n';
    return false;
  }
#if BW_CAPTURE_TRACE
  if (options.trace_fixture) {
    if (!load_shader(options.shaders, geometry::kPulledMeshShader, scene.fixture_vertex) ||
        !load_shader(options.shaders, geometry::kVertexColorShader, scene.fixture_pixel)) {
      return false;
    }
    const rendering::PulledCubeFailure cube = rendering::create_pulled_cube(
        device, scene.fixture_vertex.artifact, scene.fixture_pixel.artifact, target_format,
        scene.fixture_cube);
    if (!cube.ok()) {
      std::cerr << "game_host: the trace fixture's cube failed: " << cube.detail << '\n';
      return false;
    }
    scene.fixture = true;
  }
#endif // BW_CAPTURE_TRACE
  return give_character(loader, options, scene);
}

bool give_character(const content::Loader& loader, const GameHostOptions& options,
                    AssetScene& scene) {
  // Her face slots take their clips from her model's shape clips,
  // `model.<model>.shape.nocompress.<clip>` (content.md, "Identity"), so
  // her clips' FAC events play them (animation/player.hpp, contract 9).
  constexpr std::string_view kMeshSuffix = ".mesh";
  if (scene.scene->has_player && options.asset.ends_with(kMeshSuffix)) {
    const std::string prefix =
        options.asset.substr(0, options.asset.size() - kMeshSuffix.size()) + ".shape.nocompress";
    const rendering::ModelSceneFailure faces =
        rendering::model_scene_face_sources(*scene.scene, loader, prefix);
    if (!faces.ok()) {
      std::cerr << "game_host: " << rendering::model_scene_failure_text(faces, options.asset)
                << '\n';
      return false;
    }
  }
  if (scene.scene->has_player) {
    const world::SecondaryRigFailure loaded = world::SecondaryRig::load(
        loader, scene.scene->model.skeleton, scene.scene->skeleton, scene.secondary);
    if (!loaded.ok()) {
      std::cerr << "game_host: " << options.asset << ": " << loaded.text << '\n';
      return false;
    }
  }
  if (!options.clip.empty() && !play_clip(loader, options, scene)) {
    return false;
  }
  return !scene.animating || give_posture(loader, options, scene);
}

#if BW_CAPTURE_TRACE
void AssetScene::FixtureRecord::operator()(graph::RecordContext& context) const {
  rendering::record_pulled_cube(context.list(), scene->fixture_cube, scene->fixture_to_clip);
}
#endif // BW_CAPTURE_TRACE

// The shell's view and model place, handed to the model scene, whose light
// the chain takes to `target`. False after a failure line.
bool AssetScene::declare(rhi::Device& device, graph::FrameGraph& graph, graph::TextureHandle target,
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
  const rendering::ModelSceneFailure declared = rendering::declare_model_scene(
      *scene, device, graph, scene_color, size, view, object_to_world, camera_cut, world_seconds,
      post.exposure.pre_exposure);
  if (!declared.ok()) {
    std::cerr << "game_host: " << rendering::model_scene_failure_text(declared, asset) << '\n';
    return false;
  }
  postprocess::PostFrameInputs inputs{};
  inputs.grade = rendering::model_scene_grade();
  inputs.display = frame.display;
  inputs.delta_seconds = step_seconds;
  // The exposure resets on the first frame only, not on a camera cut or a
  // large turn: the model scene's exposure is pinned (model_scene_grade),
  // so a reset changes nothing it shows.
  inputs.reset = frame.first;
  inputs.frame_index = frame.frame_index;
  const postprocess::PostChainFailure chained = postprocess::declare_post_chain(
      chain, device, graph, post, scene_color, target, size, inputs);
  if (!chained.ok()) {
    std::cerr << "game_host: " << postprocess::post_chain_failure_text(chained) << '\n';
    return false;
  }
#if BW_CAPTURE_TRACE
  if (fixture) {
    // The unit cube scaled to a quarter metre a side at its place, under
    // the frame's view, drawn over the chain's output.
    const std::array<float, 3> at = kTraceFixturePlace;
    const math::Matrix4f place{math::Matrix4f::Rows{{{0.125F, 0.0F, 0.0F, 0.0F},
                                                     {0.0F, 0.125F, 0.0F, 0.0F},
                                                     {0.0F, 0.0F, 0.125F, 0.0F},
                                                     {at[0], at[1], at[2], 1.0F}}}};
    fixture_to_clip = place * bw::scene::world_to_clip(view, aspect_of(size));
    const std::array<graph::TextureUse, 1> uses{
        graph::TextureUse{target, graph::Access::Attachment, graph::Contents::Keep, 0}};
    graph.add_pass(graph::PassDeclaration{
        "game_host trace fixture", graph::PassKind::Raster, uses, {}, fixture_record});
  }
#endif // BW_CAPTURE_TRACE
  return true;
}

bool AssetScene::frame_recorded() {
  const postprocess::PostChainFailure recorded = postprocess::end_post_frame(chain);
  if (recorded.ok()) {
    return true;
  }
  std::cerr << "game_host: " << postprocess::post_chain_failure_text(recorded) << '\n';
  frame_dropped();
  return false;
}

void AssetScene::frame_dropped() {
  scene->hierarchy.invalidate();
  postprocess::post_frame_dropped(chain);
}

} // namespace bw::hosts

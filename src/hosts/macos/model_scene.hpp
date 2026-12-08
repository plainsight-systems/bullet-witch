#ifndef BW_HOSTS_MACOS_MODEL_SCENE_HPP
#define BW_HOSTS_MACOS_MODEL_SCENE_HPP

#include "host_scene.hpp"

#include "bw/animation/layers.hpp"
#include "bw/content/layers.hpp"
#include "bw/content/loader.hpp"
#include "bw/hosts/game_host_options.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/postprocess/post_chain.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/world/secondary_rig.hpp"

#if BW_CAPTURE_TRACE
#include "bw/rendering/pulled_cube_fixture.hpp"
#include "bw/rendering/shaders/artifact_file.hpp"
#endif // BW_CAPTURE_TRACE

#include <array>
#include <memory>
#include <optional>
#include <string>

// Responsibility: game_host's draw with --cache and --asset: an adapter over
// the engine's model scene (bw/rendering/model_scene.hpp), which loads the
// model of that id, makes its materials and pipelines and declares its one
// raster pass under the fixture light. What the adapter adds is game_host's:
// the layers opened from its options, the post chain
// (bw/rendering/postprocess/post_chain.hpp) that takes the scene's light to
// the back buffer, and the program name on every failure line. The view,
// the model's place, the cut flag and the clock of each frame are the
// shell's, from the world's publication (game_host.cpp), set on the scene
// before each frame is declared.
//
// A frame, in the chain's order (post_chain.hpp, contract 2): the chain's
// frame begins, scene colour of the target's size is created, the model
// scene is declared into it with the frame's pre-exposure, and the chain is
// declared from scene colour into the back buffer under the model scene's
// grade (bw/rendering/model_scene.hpp, model_scene_grade: a model has no
// stage, and its exposure is pinned at the fixture light's camera), the
// viewport's display report, the world's step, a reset on the first frame
// and the count of frames drawn. The model scene is built for scene
// colour's format with a grid of kModelGrid copies a side
// (bw/hosts/game_host_options.hpp) and the chain for the back buffer's.
// After the graph is recorded the chain is asked whether a pass recorded
// less than it declared (end_post_frame); such a frame is dropped, never
// executed. Every failure is one line and ends the run; no frame is drawn
// without the chain.
//
// The layers are opened over --cache as the converted originals and
// --overrides when given, with no published cache (bw/content/layers.hpp,
// open_layers).
//
// Host-private: a source of the game_host target, included by no test.
namespace bw::hosts {

// The model scene, the post chain and the --asset id the failure lines
// name. None is moved: the scene's record function points at it
// (model_scene.hpp, contract 3), and HostScene is not movable.
struct AssetScene : HostScene {
  // Behind a unique_ptr, as model_scene.hpp contract 3 asks of a holder
  // of several.
  std::unique_ptr<rendering::ModelScene> scene{std::make_unique<rendering::ModelScene>()};
  postprocess::PostChain chain{};
  std::string asset{};
  // The next frame's inputs, set by the shell from the world's publication:
  // the camera's view, the model's object-to-world transform, the cut flag,
  // the world's seconds and the tick's step.
  bw::scene::PerspectiveView view{};
  math::Matrix4f object_to_world{math::Matrix4f::translation(math::Vector3f{0.0F, 0.0F, 0.0F})};
  bool camera_cut{};
  double world_seconds{};
  float step_seconds{};
  // Set when --clip plays: the shell ticks the model scene once each world
  // tick (game_host_options.hpp, a played clip).
  bool animating{};
  // For a played clip on a rig with her aim: the player's sources of her
  // posture clips (bw/game/characters/alicia/aim.hpp, contract 3), by
  // PostureClip.
  std::array<animation::SourceId, 4> posture{};
  // Her secondary rig, when her skeleton names one (bw/world/secondary_rig.hpp);
  // the shell joins it to the world's physics scene.
  world::SecondaryRig secondary{};
#if BW_CAPTURE_TRACE
  // --trace-fixture (game_host_options.hpp): the fixture cube's shaders and
  // draw, made for the back buffer's format, and its record function.
  struct FixtureRecord {
    AssetScene* scene;
    void operator()(graph::RecordContext& context) const;
  };
  bool fixture{};
  shaders::ArtifactFile fixture_vertex{};
  shaders::ArtifactFile fixture_pixel{};
  rendering::PulledCube fixture_cube{};
  math::Matrix4f fixture_to_clip{};
  FixtureRecord fixture_record{this};
  // Whether its frames declare the model scene's geometry feed, so the
  // model is drawn from its deformation copies and bones; a stage scene's
  // frames do not, and it is drawn from the cooked streams.
  bool declares_feed{true};
#endif // BW_CAPTURE_TRACE

  // The model under the shell's view, declared through the model scene
  // into scene colour and through the chain onto `target`. False after a
  // failure line.
  [[nodiscard]] bool declare(rhi::Device& device, graph::FrameGraph& graph,
                             graph::TextureHandle target, rhi::Extent2 size,
                             const HostFrame& frame) override;
  // The chain's end_post_frame (post_chain.hpp, contract 2d); on a failure
  // its line, then frame_dropped, and false.
  [[nodiscard]] bool frame_recorded() override;
  // The depth hierarchy's history and the exposure texels are not the
  // dropped frame's (model_scene.hpp, contract 2; post_chain.hpp,
  // contract 3).
  void frame_dropped() override;
};

// The content layers over --cache and --overrides, with no published
// cache. Prints the failure line, and for a converted layer that is not a
// cache the converter command that makes one, and gives no value on a
// failure.
[[nodiscard]] std::optional<content::LayerDirectories>
open_asset_layers(const GameHostOptions& options);

// Her character on a built model scene: her face slots' shape clips, her
// secondary rig when her skeleton names one, and with --clip the clip given
// and requested with her posture clips (game_host_options.hpp, a played
// clip). The asset scene and the stage scene each call it after building
// her model. Prints the failure line and returns false on any failure.
bool give_character(const content::Loader& loader, const GameHostOptions& options,
                    AssetScene& scene);

// Opens the layers over --cache and --overrides, checks the --asset id,
// builds the model scene for scene colour and the post chain for
// `target_format` from the artifacts in --shaders, and with --clip gives
// the clip to the scene's player and requests it (game_host_options.hpp,
// a played clip). Prints the failure line and returns false on any
// failure.
bool build_asset_scene(rhi::Device& device, const GameHostOptions& options,
                       rhi::Format target_format, AssetScene& scene);

} // namespace bw::hosts

#endif

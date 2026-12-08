#ifndef BW_HOSTS_MACOS_STAGE_SCENE_HPP
#define BW_HOSTS_MACOS_STAGE_SCENE_HPP

#include "host_scene.hpp"
#include "model_scene.hpp"

#include "bw/game/stage/stage_package.hpp"
#include "bw/hosts/game_host_options.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/stage_scene.hpp"
#if BW_CAPTURE_TRACE
#include "bw/rendering/postprocess/grade.hpp"
#include "bw/rendering/postprocess/post_chain.hpp"
#include "bw/rendering/rhi/viewport.hpp"
#include "bw/rendering/scene/fixture_light.hpp"

#include <cstdint>
#include <optional>
#endif // BW_CAPTURE_TRACE

#include <memory>
#include <string>

// Responsibility: game_host's draw with --stage (bw/hosts/game_host_options.hpp):
// the stage piece at its own coordinates and her model at her place, in one
// frame, so each hides what is behind it. Each is an engine model scene
// (bw/rendering/model_scene.hpp) built whole by build_model_scene with a
// grid of one, so each keeps its own materials, pipeline table, instances,
// culling, depth hierarchy and depth pass; this declares both into one
// depth texture and one scene colour, in the engine scene's own order per
// scene: the stage's culling and depth draws first (its first depth draw
// clears), then hers onto the same depth (kept), then the stage's forward
// pass (clearing scene colour) and hers (keeping it), each tested Equal
// against the shared depth. Her depth draws and her second culling phase
// read a hierarchy built from the stage's depth too, so the stage occludes
// her clusters as well as her pixels. The post chain then takes scene
// colour to the back buffer as the asset scene does.
//
// What the composition gives up beside the engine's one-model scene: each
// model's blended draws are ordered far to near among its own, and the
// stage's are drawn before her opaque draws, so a translucent part of the
// stage in front of her is drawn over by her. Nothing of the engine's
// rendering directory changes.
//
// Host-private: a source of the game_host target, included by no test.
namespace bw::hosts {

// The shell sets the inherited inputs each frame (her view, her
// transform, the cut flag, the clock); `scene` is her model and `stage`
// the piece, drawn at the identity. Neither is moved.
// --stage: the stage package drawn as one scene beside her model, into one
// depth and one colour (bw/rendering/stage_scene.hpp).
struct StageScene final : AssetScene {
  game::StagePackage package{};
  std::unique_ptr<rendering::StagePackageScene> stage{
      std::make_unique<rendering::StagePackageScene>()};
  std::string stage_asset{};
#if BW_CAPTURE_TRACE
  // What the last declare drew with, for the light trace (light_trace.hpp):
  // the frame's scene colour and post frame, the capture the camera's eye
  // selected, the stage's frame inputs, the grade, the size, the chain's
  // time step and reset, and the block her draws took.
  struct LightFrame {
    graph::TextureHandle scene_color{};
    postprocess::PostFrame post{};
    std::uint32_t capture{};
    rendering::StageFrameInputs inputs{};
    postprocess::Grade grade{};
    rhi::Extent2 size{};
    float delta_seconds{};
    bool reset{};
    scene::FixtureLight character_light{};
    // --fixed-exposure was given (set at build, kept across frames).
    bool fixed_exposure{};
  };
  LightFrame light_frame{};
  // --character-components: her draws' scales; empty to take the stage's.
  std::optional<rendering::LightComponents> character_components{};
#endif // BW_CAPTURE_TRACE

  [[nodiscard]] bool declare(rhi::Device& device, graph::FrameGraph& graph,
                             graph::TextureHandle target, rhi::Extent2 size,
                             const HostFrame& frame) override;
  void frame_dropped() override;
};

// Opens the layers over --cache and --overrides, builds the stage piece's
// model scene and hers, each with a grid of one, for scene colour, and the
// post chain for `target_format`. Prints the failure line and returns false
// on any failure.
bool build_stage_scene(rhi::Device& device, const GameHostOptions& options,
                       rhi::Format target_format, StageScene& scene);

} // namespace bw::hosts

#endif

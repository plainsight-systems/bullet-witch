#ifndef BW_DEVELOPMENT_PREVIEW_SCENE_HPP
#define BW_DEVELOPMENT_PREVIEW_SCENE_HPP

#include "bw/camera/evaluator.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/loader.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/wind.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/grade.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/world/clocks.hpp"
#include "bw/world/object.hpp"
#include "bw/world/secondary_rig.hpp"
#include "bw/world/tick_function.hpp"
#include "bw/world/world.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

// Responsibility: the preview scene, a development composition's world
// (docs/architecture/source-layout.md, src/engine/development/preview): it
// owns one world, one physics scene with a static floor, the wind sources
// its participants drive, one character (bw/development/preview/
// character.hpp), the preview light and fixed exposure, and the floor's and
// the character's renderer resources; it runs one coherent frame of them
// in a fixed order and publishes what it completed. A tool composes it with
// a window, a camera (bw/development/preview/camera.hpp), its controls and
// its captures; the game's parts reach it through the generic hooks below.
// It reads no wall time, no window, no option and no game name.
//
// Contract.
//   1. Ownership and lifetime. build(backend, device, loader, description)
//      makes the scene into a unique_ptr, neither copied nor moved. The
//      backend, device and loader are observed and outlive it; the
//      participants (3) outlive their registration. A failed build gives no
//      scene, only its failure, naming the failing owner (PreviewError and
//      `owner`: the world, the physics scene, the floor, the character's
//      model, movement or rig) and its own detail; nothing usable is left
//      half made.
//   2. The build, in order: the physics scene; the floor body, a static box
//      kFloorExtent by kFloorExtent metres centred on the origin, its top
//      at z = 0 and kFloorThickness thick, through a profile that blocks
//      the character's and the camera's query channels (the character's
//      sweeps meet it; it is not a height lookup); the floor's model scene
//      from description.floor_mesh (a plane at z = 0 with a grid texture and
//      an opaque lit material, made by the content converter's preview
//      assets); the character (7); the world, its tick functions in the
//      order of 4, and the participants attached (3). The secondary rig
//      keeps its own local floor (bw/physics/scene.hpp, contract 10): the
//      floor body is not one of its contacts twice.
//   3. Participants. add_participant(participant) registers a
//      PreviewParticipant before the first frame. On every build of the
//      world (the first, a reset, a replacement) each participant's
//      attach(attachment) is called once, in registration order, with the
//      new world, the character's object, the movement's tick function id
//      and the physics scene, so it registers its own tick functions (a
//      player's controller, a game camera through World::set_camera) on
//      that world; at a reset its reset(sources) is called before attach.
//      Each admitted tick its before_secondary(context, sources) runs
//      after the character's evaluate and before the rig's drive, with the
//      scene's wind sources (a game's wind driver). A participant failure
//      ends the frame or the build with ParticipantFailed and its text.
//   4. One frame, frame(real_delta, controls), in this order:
//      a. the pending options (set_options), teleports, rig resets,
//         a pending replacement and a reset (controls.reset) are applied,
//         reset last, whether or not the frame then admits a tick (a
//         paused frame included): the rig's options through
//         SecondaryRig::set_options (bw/world/secondary_rig.hpp, contract
//         6), so a rig turned off shows the animation alone in that very
//         frame and a rig turned on is reset there; then
//      b. the world's frame (bw/world/world.hpp, contract 9) with
//         controls.playback. On an admitted simulation tick, in stages: the
//         participants' own functions where they registered them; the
//         character's movement (DuringSimulation); the character's
//         animation tick after it (the policy's request, one advance, one
//         evaluate at the moved transform with the mesh offset); the
//         participants' before_secondary; the rig attached, reset or
//         driven with the scene's wind sources (none when options.wind is
//         false); the physics scene stepped once by the
//         tick's step; the rig finished into the palette; the preview
//         envelope computed (6); then the world's camera (a game camera a
//         participant set) and the publication. A paused frame runs none of
//         these: the camera is evaluated with the real delta and the
//         publication made again with the transforms as they were (no
//         tick function is called with a step of 0).
//      c. the snapshot (5) is made.
//      ControlsInvalid and StepRequiresPause are the world's (contract 9),
//      nothing changed; a failure inside the tick (the policy, the rig,
//      the physics step, a participant) names its owner and the frame is
//      not published as completed; a prerequisite cycle the world reports
//      is WorldFailed naming both functions.
//   5. snapshot() is the last frame's facts: the four clocks and the step,
//      whether a simulation tick ran and its step, the ticks admitted since
//      the last reset, the effective options and controls, the character's
//      state (character.hpp, contract 5), the world camera's evaluation
//      error of the frame (bw/world/world.hpp, TickReport; None when no
//      camera is set or it evaluated), and whether the camera and the
//      exposure history are to be reset (true for the first frame and the
//      frame after a reset or replacement). It is read-only and valid
//      until the next frame, reset or destruction; no writable world, actor
//      or solver handle is part of it.
//   6. The preview envelope, the character's bounds the camera frames: the
//      mesh's cooked local box, united with the finite box of each draw
//      bound whole to one bone (bone_bound_box over its clusters) moved by
//      that bone's completed palette transform, taken to the world by the
//      object's transform with the mesh offset, united with each secondary
//      body's capsule at its read place. It is a preview envelope, not the
//      exact bounds of the skinned vertices, and never the renderer's
//      unbounded extent for a blended draw. No GPU readback makes it.
//   7. The character. character() is the one character, made from the
//      description's character; replace_character(description) makes
//      another at the next frame boundary (4a), the old one's rig removed
//      from the physics scene first, the world built again and the
//      participants attached again; it keeps the effective options. A
//      replacement that fails leaves no character usable and is named as a
//      build failure is; the composition ends the run.
//   8. Reset (controls.reset): the world and the character's
//      registrations are built again at the description's spawn; the
//      movement's velocity and floor, the animation, the wind (participant
//      reset), the rig and the clocks start again; the animation policy is
//      attached again (character.hpp, contract 6), the character's pose
//      evaluated at the spawn with no positive step and the rig attached
//      at rest at it; the loaded renderer resources and the effective
//      options (wind, rig options) are kept. No hidden simulation step is
//      taken.
//   9. Drawing. declare(device, graph, color, size, view, camera_cut,
//      seconds, pre_exposure) declares the floor's model scene and then the
//      character's onto `color` and one depth texture of `size`
//      (model_scene.hpp, contract 2d): the floor clears both, the
//      character loads them, both under preview_light(), so the depth test
//      gives each pixel the nearer of the two surfaces. The floor's grid is
//      texels of its texture. The post chain after it is the composition's,
//      under preview_grade(). A failure is RenderFailed with the model
//      scene's text, and the caller does not execute the graph.
//      frame_dropped() is the caller's word that a declared graph did not
//      run to its end (not executed, or stopped before its passes): both
//      model scenes' depth hierarchies are invalidated, as model_scene.hpp,
//      contract 2 asks of the owner.
//  10. preview_light(): a white directional light whose surface-to-light
//      direction is the negated local +x of the rotation pitch
//      kLightPitchDegrees, yaw kLightYawDegrees, roll 0 in the engine's
//      frame (about (-0.293153, 0.707733, 0.642788)), illuminance
//      kLightIlluminance lux; a uniform sky of kSkyLuminance cd/m2 in the
//      ambient environment mode; no fog and no captures; every component
//      scale 1; content luminance kContentLuminance, the fixture's white
//      content at this light. preview_grade(): the default grade with the
//      exposure range pinned at kPreviewEv100, so the exposure never adapts
//      to the camera, the skirt or the background.
//
// The values: the floor is a workspace of our own, not game content; the
// light's rotation and intensity are the reference preview's defaults
// (Unreal's 1 lux of brightness pi, read as pi lux white, and a sky of 1);
// the exposure is log2(2 / 1.2) EV100 from the fixture's incident-light
// convention for a key of pi plus a sky of 1. This is a uniform sky, not
// the reference's panorama cube map.
//
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Public/PreviewScene.h:24-35
// (ConstructionValues: light rotation (-40, -67.5, 0), sky brightness 1, light brightness pi,
// a physics scene), 92 (the preview owns its world).
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/PreviewScene.cpp:38-54
// (the preview's own world and physics scene), 82-95 (the directional light at the light
// rotation and brightness, and the sky light).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/AdvancedPreviewScene/Public/AdvancedPreviewScene.h:30,137-142,
// Engine/Source/Editor/AdvancedPreviewScene/Private/AdvancedPreviewScene.cpp:88-104 (a floor
// mesh with a grid material and a post process added to the preview),
// Engine/Source/Editor/AdvancedPreviewScene/Public/AssetViewerSettings.h:55-69 (the floor
// mesh and grid material, the light rotation, the auto exposure bounds).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Private/AnimationEditorPreviewScene.cpp:1320-1332 (the preview
// scene's tick: its world ticks once a frame).
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/Character.cpp:152-156
// (animation after movement).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:524-529
// (the rigid body evaluation once a frame on the evaluated pose).
// Omitted: the advanced preview's environment cube map, sky sphere and profile switching,
// its bounded auto exposure (narrowed here to a fixed exposure, AssetViewerSettings.h:66-69
// pins it to a range of its own), and the editor's object hierarchy and tickable-object
// registration: a development tool reaches none of them. Departure: the advanced profile's
// directional intensity 1 (AssetViewerSettings.h:45) is not taken; the base preview's pi is.
namespace bw::development::preview {

// Metres.
inline constexpr float kFloorExtent = 200.0F;
inline constexpr float kFloorThickness = 1.0F;
// Contract 10.
inline constexpr float kLightPitchDegrees = -40.0F;
inline constexpr float kLightYawDegrees = -67.5F;
inline constexpr float kLightIlluminance = 3.14159265358979F;
inline constexpr float kSkyLuminance = 1.0F;
inline constexpr float kContentLuminance = 2.0F;
inline constexpr float kPreviewEv100 = 0.736965594F;

enum class PreviewError : std::uint8_t {
  None,
  PhysicsFailed,
  FloorFailed,
  CharacterFailed,
  RigFailed,
  WorldFailed,
  ParticipantFailed,
  PolicyFailed,
  ControlsInvalid,
  StepRequiresPause,
  RenderFailed,
};

// The error's name, as its enumerator is spelled.
[[nodiscard]] std::string_view preview_error_name(PreviewError error) noexcept;

struct PreviewFailure {
  PreviewError error{PreviewError::None};
  // The failing owner, by name, and its own failure's text.
  std::string owner{};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == PreviewError::None; }
};

// Contract 3: what a participant registers against, valid until the next
// build of the world.
struct PreviewAttachment {
  world::World* world{};
  world::ObjectId character{};
  world::TickFunctionId movement{};
  const physics::Scene* physics{};
};

class PreviewParticipant {
public:
  [[nodiscard]] virtual PreviewPolicyFailure attach(const PreviewAttachment& attachment) = 0;
  [[nodiscard]] virtual PreviewPolicyFailure before_secondary(const world::TickContext& context,
                                                              physics::WindSources& sources) = 0;
  [[nodiscard]] virtual PreviewPolicyFailure reset(physics::WindSources& sources) = 0;

protected:
  PreviewParticipant() = default;
  PreviewParticipant(const PreviewParticipant&) = default;
  PreviewParticipant& operator=(const PreviewParticipant&) = default;
  ~PreviewParticipant() = default;
};

struct PreviewSceneDescription {
  // The floor plane's mesh (contract 2).
  content::AssetId floor_mesh{};
  std::filesystem::path shader_directory{};
  // The format of the scene colour the frame is declared into.
  rhi::Format color_format{postprocess::kSceneColorFormat};
  PreviewCharacterDescription character{};
  // The solver bodies the character's rig may take (physics scene.hpp,
  // SceneDescription::max_secondary_bodies).
  std::uint32_t max_secondary_bodies{};
  // The wind sources' capacity (bw/physics/wind.hpp).
  std::uint32_t max_wind_sources{1};
};

// The runtime options, typed (a registry's values become these in the
// composition); effective from the next frame boundary.
struct PreviewOptions {
  bool wind{true};
  world::RigOptions rig{};
};

struct PreviewControls {
  world::PlaybackControls playback{};
  bool reset{};
};

// Contract 5.
struct PreviewSnapshot {
  world::Clocks clocks{};
  bool simulated{};
  double simulation_step{};
  std::uint64_t ticks{};
  PreviewOptions options{};
  world::PlaybackControls playback{};
  PreviewCharacterState character{};
  camera::CameraError camera_error{camera::CameraError::None};
  bool camera_reset{};
  bool exposure_reset{};
};

class PreviewScene;
struct PreviewSceneResult {
  std::unique_ptr<PreviewScene> scene{};
  PreviewFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};

class PreviewScene {
public:
  // Contracts 1 and 2.
  [[nodiscard]] static PreviewSceneResult build(physics::Backend& backend, rhi::Device& device,
                                                const content::Loader& loader,
                                                const PreviewSceneDescription& description);
  PreviewScene(const PreviewScene&) = delete;
  PreviewScene& operator=(const PreviewScene&) = delete;
  PreviewScene(PreviewScene&&) = delete;
  PreviewScene& operator=(PreviewScene&&) = delete;
  ~PreviewScene();

  // Contract 3.
  [[nodiscard]] PreviewFailure add_participant(PreviewParticipant& participant);
  void set_options(const PreviewOptions& options) noexcept;
  // Contract 4.
  [[nodiscard]] PreviewFailure frame(double real_delta, const PreviewControls& controls);
  // Contract 5.
  [[nodiscard]] const PreviewSnapshot& snapshot() const noexcept;
  // The world's publication as of the last frame (world.hpp, contract 6):
  // the game camera's pose when a participant set one.
  [[nodiscard]] world::Publication publication() const noexcept;
  void clear_camera_cut() noexcept;
  // Contract 7.
  [[nodiscard]] PreviewCharacter& character() noexcept;
  [[nodiscard]] const PreviewCharacter& character() const noexcept;
  void replace_character(const PreviewCharacterDescription& description);
  // Contract 9.
  [[nodiscard]] PreviewFailure declare(rhi::Device& device, graph::FrameGraph& graph,
                                       graph::TextureHandle color, rhi::Extent2 size,
                                       const scene::PerspectiveView& view, bool camera_cut,
                                       double seconds,
                                       const postprocess::FramePreExposure& pre_exposure);
  void frame_dropped() noexcept;

private:
  PreviewScene();
  struct State;
  std::unique_ptr<State> state_;
};

// Contract 10.
[[nodiscard]] scene::FixtureLight preview_light() noexcept;
[[nodiscard]] postprocess::Grade preview_grade() noexcept;

} // namespace bw::development::preview
#endif

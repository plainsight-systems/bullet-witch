#ifndef BW_DEVELOPMENT_PREVIEW_CHARACTER_HPP
#define BW_DEVELOPMENT_PREVIEW_CHARACTER_HPP

#include "bw/characters/character_movement.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/world/object.hpp"
#include "bw/world/secondary_rig.hpp"

#include <cstdint>
#include <memory>
#include <string>

// Responsibility: the one character of a preview scene
// (bw/development/preview/scene.hpp): a loaded model scene and its player
// (bw/rendering/model_scene.hpp), a character movement
// (bw/characters/character_movement.hpp) and the model's secondary rig
// (bw/world/secondary_rig.hpp), attached to the preview's world and
// physics scene. Everything game-specific is injected by the composition:
// the mesh id, the spawn place, the mesh's offset, the movement's
// settings, the intent source that steers it and the animation policy
// that requests its base layer. It names no game, character or clip.
//
// Contract.
//   1. The preview scene makes the character from a
//      PreviewCharacterDescription (scene.hpp, contracts 2 and 7) and owns
//      it: its model scene, player, movement, rig, retained assets and
//      registrations. A reference to it, and every reference or pointer it
//      hands out, is valid until the scene's next reset, replacement or
//      destruction; a reset or replacement makes the character again and
//      registers it again before another tick. The description's intent
//      source and animation policy are observed and outlive the scene's
//      use of them.
//   2. Motion modes. Steered (the default): the movement's intent is the
//      description's intent source, taken once a tick; the animation
//      policy, when there is one, requests the base layer (3). Manual: the
//      policy is suspended (set_manual(true)) and makes no request; the
//      composition makes the player's requests through manual_model();
//      the movement's intent is the character's own kinematic motion, in
//      root translation mode: turn(degrees, seconds) spreads a turn over
//      the next seconds of admitted ticks (positive from +x toward +y),
//      advance(speed) moves the character along its facing at speed metres
//      a second each admitted tick until the next advance; both take no
//      root motion from the animation. set_mode(Steered) clears the
//      kinematic motion and resumes the policy (set_manual(false)).
//      manual_model() is null while Steered: no manual request can race
//      the policy. TurnTimeInvalid for a turn whose seconds are not above
//      0; ModeInvalid for turn or advance while Steered. The mode survives
//      a reset and a replacement (scene.hpp, contracts 7 and 8): after the
//      policy's attach (6) a Manual character's policy is suspended again
//      (set_manual(true)), so the layer stays to manual requests.
//   3. Each admitted simulation tick, in the scene's order (scene.hpp,
//      contract 4): the movement moves the character's object; then the
//      policy's before_advance is given the completed movement facts (the
//      transform the movement returned, its velocity() and falling()) and
//      requests the layer; then the player advances once by the tick's
//      step and evaluates once at the new transform with the mesh offset;
//      then the rig is attached, reset or driven as its contract states
//      and, after the scene's one physics step, finished into the palette.
//      The animation's extracted root motion moves nothing in steered
//      mode.
//   4. teleport(location, yaw_degrees) and reset_rig(), Manual or Steered,
//      take effect at the next frame boundary, a paused one included: the
//      object is put at the place (the movement's velocity and floor
//      reset) and its pose evaluated there with no positive step, and the
//      rig is reset at the evaluated pose (secondary_rig.hpp, contract 2),
//      shown in that frame. The next admitted tick publishes a teleported
//      object at its place, its movement not integrated, and resets the
//      rig again at that tick's evaluated pose, out of its step.
//   5. state() is the last completed frame's facts (PreviewCharacterState)
//      and rig() the rig as the last frame left it, both read-only; the
//      bounds are the preview envelope of scene.hpp, contract 6.
//   6. At each build of the character (the scene's build, a reset, a
//      replacement), once its model scene is ready and before that build's
//      first evaluate, the policy's attach(model) is called with the model
//      scene, mutable for the policy: it gives the player its sources
//      (rendering::model_scene_source with the composition's own loader:
//      content resolution stays the composition's) and makes its first
//      request, so the first pose evaluated is the one it asked for. The
//      reference is valid until the next attach; before_advance and
//      set_manual request on that model's player. A failure ends the build
//      or the reset with PolicyFailed and the policy's text.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Public/IPersonaPreviewScene.h:92,259-277
// (the preview scene's mesh component and the actor it is attached to,
// which the preview scene owns and replaces).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Character.cpp:152-156
// (the mesh ticks after the character's movement).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Private/AnimationEditorPreviewScene.cpp:1326-1332
// (the preview world ticks, then the preview takes the actor's root motion).
// Departure: Persona's preview takes the clip's root motion onto the actor and clamps it to
// the floor's bounds; here steered motion is the movement's input velocity and manual motion
// the kinematic turn and advance, and nothing wraps the character to the floor.
namespace bw::development::preview {

// What the movement completed this tick (contract 3).
struct PreviewMovementFacts {
  world::Transform transform{};
  // Metres a second, world axes (character_movement.hpp, contract 10).
  math::Vector3f velocity{math::zero_init};
  bool falling{};
  // The admitted tick's step, seconds.
  double step{};
};

struct PreviewPolicyFailure {
  // Empty on success; the policy's own failure, for the composition's
  // line.
  std::string text{};
  [[nodiscard]] bool ok() const noexcept { return text.empty(); }
};

// The animation policy the composition injects: the one requester of the
// character's base layer while Steered.
class PreviewAnimationPolicy {
public:
  // Contract 6.
  [[nodiscard]] virtual PreviewPolicyFailure attach(rendering::ModelScene& model) = 0;
  // After the movement and before the player's advance (contract 3).
  [[nodiscard]] virtual PreviewPolicyFailure before_advance(const PreviewMovementFacts& facts) = 0;
  // Contract 2: true suspends it, false resumes it and requests again.
  [[nodiscard]] virtual PreviewPolicyFailure set_manual(bool manual) = 0;

protected:
  PreviewAnimationPolicy() = default;
  PreviewAnimationPolicy(const PreviewAnimationPolicy&) = default;
  PreviewAnimationPolicy& operator=(const PreviewAnimationPolicy&) = default;
  ~PreviewAnimationPolicy() = default;
};

struct PreviewCharacterDescription {
  content::AssetId mesh{};
  // The object's place at spawn and after a reset: the movement's place,
  // the centre of the capsule's lower hemisphere (character_movement.hpp).
  world::Transform spawn{};
  // The mesh is drawn this far from the object, in the object's axes.
  math::Vector3f mesh_offset{math::zero_init};
  characters::CharacterMovementSettings movement{};
  // Observed (contract 1); the intent source is required.
  characters::MovementIntentSource* intent{};
  // Observed; null leaves the layer to manual requests alone.
  PreviewAnimationPolicy* animation{};
};

enum class PreviewMotionMode : std::uint8_t { Steered, Manual };

enum class PreviewCharacterError : std::uint8_t {
  None,
  ModeInvalid,
  TurnTimeInvalid,
  PolicyFailed,
};

struct PreviewCharacterFailure {
  PreviewCharacterError error{PreviewCharacterError::None};
  // PolicyFailed: the policy's text.
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == PreviewCharacterError::None; }
};

// The preview envelope (scene.hpp, contract 6), world axes, metres.
struct PreviewEnvelope {
  math::Vector3f min{math::zero_init};
  math::Vector3f max{math::zero_init};
};

// Contract 5.
struct PreviewCharacterState {
  world::Transform transform{};
  math::Vector3f velocity{math::zero_init};
  bool falling{};
  PreviewMotionMode mode{PreviewMotionMode::Steered};
  PreviewEnvelope bounds{};
  // Whether the model has a secondary rig, whether it is simulated
  // (RigOptions::simulation_enabled), and whether the most recent of these
  // events attached or reset the rig: an admitted tick, or a frame boundary
  // that teleported, reset the rig (contract 4) or switched the simulation
  // (on again: a reset; off: false; scene.hpp, contract 4a). It is kept
  // across later frames with neither, a paused frame's included.
  bool rig_present{};
  bool rig_simulated{};
  bool rig_reset{};
};

class PreviewCharacter {
public:
  PreviewCharacter(const PreviewCharacter&) = delete;
  PreviewCharacter& operator=(const PreviewCharacter&) = delete;
  PreviewCharacter(PreviewCharacter&&) = delete;
  PreviewCharacter& operator=(PreviewCharacter&&) = delete;
  ~PreviewCharacter();

  // Contract 2.
  [[nodiscard]] PreviewCharacterFailure set_mode(PreviewMotionMode mode);
  [[nodiscard]] PreviewMotionMode mode() const noexcept;
  [[nodiscard]] PreviewCharacterFailure turn(float degrees, float seconds);
  [[nodiscard]] PreviewCharacterFailure advance(float speed);
  [[nodiscard]] rendering::ModelScene* manual_model() noexcept;
  // Contract 4.
  void teleport(const math::Vector3f& location, float yaw_degrees) noexcept;
  void reset_rig() noexcept;
  // Contract 5.
  [[nodiscard]] const PreviewCharacterState& state() const noexcept;
  [[nodiscard]] const world::SecondaryRig& rig() const noexcept;
  [[nodiscard]] const rendering::ModelScene& model() const noexcept;

private:
  friend class PreviewScene;
  PreviewCharacter();
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace bw::development::preview
#endif

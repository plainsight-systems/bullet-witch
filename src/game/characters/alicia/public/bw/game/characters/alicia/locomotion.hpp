#ifndef BW_GAME_CHARACTERS_ALICIA_LOCOMOTION_HPP
#define BW_GAME_CHARACTERS_ALICIA_LOCOMOTION_HPP

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/characters/character_movement.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>

// Responsibility: Alicia's locomotion (docs/architecture/characters.md, "A
// kind of character's values and controller | src/game/characters";
// animation.md): what she asks her movement for when steered, and what
// her base animation layer plays while she moves. Two parts, each driven
// by its caller in the order the world ticks them:
//   - LocomotionIntent, her movement's intent source
//     (bw/characters/character_movement.hpp): input velocity mode, its
//     input the processed move action turned into the world through a
//     camera yaw the caller supplies.
//   - LocomotionAnimation, the one requester of her base layer while
//     locomotion is on: a looping 1D speed set of stand, walk and dash
//     driven by the speed her movement achieved.
// It holds no content lookup: the composition resolves the clips and the
// set, keeps their assets alive, gives their views and the set's source to
// setup, and outlives this object's use of them.
//
// Contract.
//   1. camera_relative_input(right, forward, yaw_degrees), the processed
//      move action (x to the right, y forward, its length clamped to 1 and
//      its direction kept) turned through the yaw: forward(yaw) * forward
//      + right(yaw) * right, forward(yaw) = (cos yaw, sin yaw, 0) and
//      right(yaw) = (-sin yaw, cos yaw, 0) in the engine's frame (+x
//      forward, +y right, +z up), so z is 0 and its length is the clamped
//      action's. No pitch is read.
//   2. LocomotionIntent. set_move(right, forward) and set_yaw(degrees) set
//      what the next intent() reads; both persist until set again (a
//      script's drive, the hand's move action and the camera's yaw are
//      the caller's to supply, the yaw sampled before this tick's
//      movement: the last completed camera, never the one evaluated after
//      it). intent(context, current) is mode InputVelocity with input
//      camera_relative_input(move, yaw), root_translation zero and no yaw;
//      it reads no animation root motion.
//   3. LocomotionAnimation::setup(player, layer, set_source, clips): checks
//      the clips (4), then requests set_source on `layer` looping at
//      coordinate 0, rate 1, from time 0 with no blend, the stand alone
//      before the first visible frame. Called at each build of the
//      character's player (a preview's reset or replacement included),
//      before that build's first evaluate; a failure leaves no request
//      made. The player is observed until the next setup and outlives this
//      object's use of it.
//   4. Setup's check, each a named LocomotionError naming the id in
//      `failure.id`: ClipMissing for a clip view that holds no decoded clip
//      (no track);
//      SetMismatch when the set's samples are not the three clips' ids in
//      the order stand, walk, dash at coordinates 0, kWalkSpeed and
//      kRunSpeed; ClipIncompatible for a clip that does not loop or has no
//      track on bone 0 (the skeleton's root); ClipSpeedMismatch when the
//      planar distance between bone 0's translation sampled at frame 0 and
//      at frame end (not wrapped to 0), divided by end / rate computed in
//      double, is not within kClipSpeedTolerance of the clip's named speed
//      (0 for stand, kWalkSpeed, kRunSpeed), `failure.speed` holding the
//      measured value; RequestRefused with the player's RequestError. No
//      failure falls back to another clip or to the bind pose.
//   5. LocomotionAnimation::request(speed), each tick after her movement
//      and before the player's advance, with `speed` the planar speed her
//      movement achieved (CharacterMovement::velocity(), not the asked
//      one): the coordinate is clamp(speed, 0, kRunSpeed). The set's
//      weights are the player's for that coordinate after its weight
//      pruning (bw/animation/weighted_set.hpp): for 0 < s < kWalkSpeed,
//      stand 1 - s / kWalkSpeed and walk s / kWalkSpeed; from kWalkSpeed
//      to kRunSpeed, walk 1 - f and dash f, f = (s - kWalkSpeed) /
//      (kRunSpeed - kWalkSpeed); stand alone at 0 and dash alone at the
//      cap. With T_i each clip's duration and D_i = v_i T_i its root
//      distance, the set's duration is T = 1 / sum(w_i / T_i) and its
//      nominal speed at rate 1 is v_set = sum(w_i D_i) / T; the rate
//      requested is s / v_set, and 1 when v_set is 0 (stand alone, or only
//      stand left after pruning). The coordinate and the rate are
//      requested on the playing source, which is neither restarted nor
//      replaced: its phase continues. No rate clamp, threshold or
//      hysteresis of ours.
//   6. The set's extracted root motion moves nothing: her movement takes
//      no root motion in input velocity mode (character_movement.hpp,
//      contract 7) and the player's root locking keeps her pose's root in
//      place.
//   7. set_manual(true) suspends request: it makes no request until
//      set_manual(false), which requests the set again as setup does,
//      replacing what the manual requester left on the layer. manual()
//      says which holds. While manual, another requester owns the layer.
//   8. state() is the last request's coordinate, rate, the three weights
//      (stand, walk, dash) and the manual flag, for the caller's state
//      dump.
//
// The values: kWalkSpeed and kRunSpeed are the walk and dash clips' root
// displacement over their durations, 1.40876162 m over 1 s and 3.0065124 m
// over 0.6 s, measured through the content decoder and the track sampler
// from the cooked clips; stand moves 0 m over 3 s. They are the clips'
// nominal speeds, not recovered controller constants.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/Animation/AnimationLocomotionLibrary/Source/Runtime/Private/AnimDistanceMatchingLibrary.cpp:240-263
// (SetPlayrateToMatchSpeed: the sequence's root distance from its start to its end, planar,
// over its length is its speed; the play rate is the speed to match over it).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:2063-2093
// (GetAnimationLengthFromSampleData: the weighted harmonic length of the samples), 539-542,
// 753-755, 860-861 (one normalized time shared by the samples, each sample's time that times
// its length), 1469-1490 (weights below the threshold pruned and the rest renormalized).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/AnimNodes/AnimNode_BlendSpacePlayer.cpp:79-100
// (the blend space player ticks one record at its position and play rate, 96-98; it starts
// again only when its blend space changes, which a fixed set never does).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:202,
// Engine/Source/Runtime/Engine/Classes/Animation/AnimEnums.h:27-43 (root motion from montages
// only by default: a locomotion graph's root motion moves nothing).
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/Pawn.cpp:820-831,
// 859-865 (movement input added toward a world direction and consumed by the movement).
// Omitted: the blend space's smoothing and target weight interpolation (the set's smoothing
// fields are 0), marker-based sync and a second axis: one axis of three looping clips sharing
// one phase reaches none of them; the speed matching's optional rate clamp (no clamp is asked).
namespace bw::game::alicia {

inline constexpr std::string_view kStandClip = "model.pw0.motion.compress.pw0_stand_l";
inline constexpr std::string_view kWalkClip = "model.pw0.motion.compress.pw0_walk_l";
inline constexpr std::string_view kDashClip = "model.pw0.motion.compress.pw0_dash_l";
inline constexpr std::string_view kLocomotionSet = "remaster.chara.pw0.set.locomotion";
// Metres a second, measured (see above).
inline constexpr float kWalkSpeed = 1.40876162F;
inline constexpr float kRunSpeed = 5.01085401F;
// Metres a second: contract 4's check.
inline constexpr double kClipSpeedTolerance = 1.0e-4;

// Contract 1.
[[nodiscard]] math::Vector3f camera_relative_input(float right, float forward,
                                                   float yaw_degrees) noexcept;

// Contract 2.
class LocomotionIntent final : public characters::MovementIntentSource {
public:
  void set_move(float right, float forward) noexcept;
  void set_yaw(float yaw_degrees) noexcept;
  [[nodiscard]] characters::MovementIntent intent(const world::TickContext& context,
                                                  const world::Transform& current) override;

private:
  float right_{};
  float forward_{};
  float yaw_degrees_{};
};

enum class LocomotionError : std::uint8_t {
  None,
  ClipMissing,
  SetMismatch,
  ClipIncompatible,
  ClipSpeedMismatch,
  RequestRefused,
};

struct LocomotionFailure {
  LocomotionError error{LocomotionError::None};
  // The clip or set concerned.
  std::string id{};
  // ClipSpeedMismatch: the measured speed, metres a second.
  double speed{};
  // RequestRefused.
  animation::RequestError request{animation::RequestError::None};
  [[nodiscard]] bool ok() const noexcept { return error == LocomotionError::None; }
};

// The views setup checks; each outlives the controller's use of it.
struct LocomotionClips {
  animation::ClipAssetView stand{};
  animation::ClipAssetView walk{};
  animation::ClipAssetView dash{};
  animation::ClipSetAssetView set{};
};

// Contract 8.
struct LocomotionState {
  float coordinate{};
  float rate{1.0F};
  // Stand, walk, dash.
  std::array<float, 3> weights{};
  bool manual{};
};

class LocomotionAnimation {
public:
  [[nodiscard]] LocomotionFailure setup(animation::Player& player, std::uint32_t layer,
                                        animation::SourceId set_source,
                                        const LocomotionClips& clips);
  [[nodiscard]] LocomotionFailure request(float speed);
  [[nodiscard]] LocomotionFailure set_manual(bool manual);
  [[nodiscard]] bool manual() const noexcept;
  [[nodiscard]] LocomotionState state() const noexcept;

private:
  animation::Player* player_{};
  std::uint32_t layer_{};
  animation::SourceId set_{};
  LocomotionClips clips_{};
  // Each clip's duration and root distance, from setup's check.
  std::array<double, 3> seconds_{};
  std::array<double, 3> distances_{};
  LocomotionState state_{};
};

} // namespace bw::game::alicia
#endif

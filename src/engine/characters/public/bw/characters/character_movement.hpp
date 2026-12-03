#ifndef BW_CHARACTERS_CHARACTER_MOVEMENT_HPP
#define BW_CHARACTERS_CHARACTER_MOVEMENT_HPP

#include "bw/math/vector/vector3.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/hit.hpp"
#include "bw/physics/scene.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <cstdint>
#include <optional>

// Responsibility: a character's movement over the static collision of a
// physics scene (docs/architecture/world.md, invariant 7: a character's
// controller, then its movement, then its skeleton; physics.md, queries).
// A movement part of the world (bw/world/tick_function.hpp,
// MovementFunction): each tick it takes one intent, either what the
// character's animation moved its root and the direction the player asks
// to face (root translation) or an input acceleration it integrates into a
// velocity (input velocity), turns the character, and walks its capsule
// along the floor, sliding along what blocks it, or lets it fall under
// gravity and land. The world writes the transform it returns (world.hpp,
// contract 8).
//
// The object's location is the centre of the capsule's lower hemisphere
// (the character's place); the capsule stands along +z, its centre
// half_height - radius above the place.
//
// Contract.
//   1. move(context, current), with h = context.clocks.step: the intent
//      source's intent(context, current) is taken once, whatever its mode.
//      In root translation mode (MovementMode::RootTranslation, the default)
//      the yaw turns from current's facing yaw (bw/camera/pose.hpp,
//      facing_yaw_degrees) toward the intent's yaw by at most
//      turn_rate_degrees * h, the shorter way; the rotation returned is
//      that yaw about +z. The root translation, in the character's model
//      axes, is turned to the world by that rotation: the move this tick.
//      Input velocity mode is 7 to 10; the two modes never add.
//   2. Walking. With the move's horizontal part zero the floor found
//      before stands and the location is kept; on the first tick, before
//      any floor was found, it is found (4) and kept at the middle
//      distance below, or the character starts falling with none.
//      Otherwise the floor under the capsule is found (4); a
//      floor nearer than kMinFloorDistance or farther than
//      kMaxFloorDistance moves the capsule up or down, swept, to the
//      middle of the two; the horizontal move is laid along a walkable
//      floor that is not level (its z the one that keeps the move on the
//      floor's plane) and swept; a blocking hit on a walkable ramp that is
//      not at the start sweeps the rest along that ramp; a blocking hit
//      that is not walkable is stepped up (2a) or, when the step is
//      refused, slides the rest along the hit's normal with
//      its z dropped, and a second blocking hit slides along the crease
//      of the two normals (or the second plane when they face apart). Then
//      the floor is found again: a walkable one is kept at the middle
//      distance as above; none starts falling with no vertical speed.
//   2a. Step up: refused when max_step_height is not above 0, when the
//      hit's point is above the capsule's lower hemisphere's top or at or
//      below its floor's base. Otherwise the capsule is swept up by
//      max_step_height less its floor distance, then by the move (a block
//      slides as 2 does; a block at its start that slides nothing is
//      refused), then down by max_step_height plus twice
//      kMaxFloorDistance; refused when any sweep starts in penetration,
//      or the surface met lies more than max_step_height above the floor's
//      point, or is not walkable and faces the move or lies above the
//      start, or lies outside the capsule's edge tolerance. A refused
//      step puts the capsule back where it was.
//   3. Falling. The vertical speed gains -gravity * h; the move is the
//      root's horizontal part plus the mean of the old and new vertical
//      speeds times h, swept. A blocking hit whose surface is walkable,
//      whose contact is below the capsule's lower hemisphere centre and
//      under which a walkable floor is found lands: walking, vertical
//      speed 0. Another blocking hit slides the rest along its normal.
//   4. The floor: the capsule, its height shrunk by a tenth of its
//      cylinder, swept down by the reach, the larger of kMaxFloorDistance
//      and max_step_height plus kMaxFloorDistance (walking) or less it
//      (falling); a hit
//      whose contact lies outside the capsule's edge tolerance is swept
//      again with a radius kSweepEdgeReject smaller. A blocking hit whose
//      surface normal's z is at least walkable_floor_z is a walkable
//      floor at its distance below the capsule. With none, a line from
//      the capsule's centre down by half_height plus the reach that meets
//      a walkable face is one.
//   5. Every sweep asks `ask` reading simple collision, starting overlaps
//      not reported, and stops at the first blocking hit's location; a
//      blocking start in penetration first moves the capsule out along
//      the hit's normal by its depth (kPullback when the solver gives
//      none) plus kPullback, and the sweep is asked once more from there.
//   6. falling() says whether the character is falling; the scene, the
//      source and the settings are observed and outlive the ticks. Not
//      copied or moved once registered.
//   7. Modes. In input velocity mode (MovementMode::InputVelocity) the
//      intent's root_translation and yaw_degrees are not read: the move
//      this tick is the velocity of 8 times h, horizontal, walked as 2
//      (or, falling, 3 with that horizontal move), and the rotation is 9's.
//      An ordinary tick whose root translation is zero stays in root
//      translation mode: only the intent's mode selects. A tick whose mode
//      differs from the last tick's sets the velocity to 0 before anything
//      else, so no velocity of one mode is carried into the other.
//   8. Velocity, walking, in this order, for h above 0 (with h 0 the
//      velocity is unchanged, nothing turns and the horizontal move is 0;
//      the first tick's floor find of 2 still runs): i is the intent's
//      input with its z dropped and its length clamped to 1, m its length;
//      the acceleration a = i * max_acceleration and the analog maximum
//      v_max = max_walk_speed * m. (a) With a zero, or with the velocity's
//      squared length above 1.01 * v_max^2, the velocity brakes (8b); then,
//      when it was over v_max before braking, braking left it below v_max
//      and a points along the velocity before braking (positive dot), it is
//      that velocity's direction times v_max: aligned input never brakes
//      from above the cap to below it in one tick. (b) Braking: friction
//      f = ground_friction * braking_friction_factor and deceleration
//      d = braking_deceleration, both taken as 0 when negative; nothing
//      when both are 0. The tick is cut into substeps, each the lesser of
//      clamp(braking_substep_seconds, 1/75, 1/20) and half the time left
//      while more than that clamp is left and f is not 0, else the time
//      left; each adds (-f v - d u) times its length, u the velocity's
//      direction before braking; a substep whose velocity no longer points
//      along the velocity before braking (dot not above 0) leaves the
//      velocity 0 and ends braking. After the substeps a velocity whose
//      squared length is at most 1e-4, or whose length is at most
//      kBrakeToStopSpeed while d is not 0, is 0. (c) Otherwise (a not
//      zero, not over v_max) the velocity turns toward a's direction
//      keeping its length: v - (v - dir(a) |v|) * min(h * ground_friction,
//      1). (d) With a not zero, the velocity gains a * h and is clamped to
//      length v_max, or to its own length before the gain when its squared
//      length then was above 1.01 * v_max^2, so an overspeed decays and is
//      not cut to v_max. Falling, the horizontal velocity is kept and gravity acts
//      as 3; no acceleration is applied while falling.
//   9. Facing, input velocity mode: with orient_to_movement and a not
//      zero, the yaw turns from current's facing yaw toward a's direction
//      by at most min(turn_rate_degrees * h, 360), the shorter way; with a
//      zero, or without orient_to_movement, the facing is kept. The move
//      of 7 is along the velocity in the world, never along the facing.
//  10. velocity() is the velocity the last move achieved, metres a second,
//      world axes, z 0: the horizontal part of the place after the move
//      less the place before it, over h. The depenetration of 5 is counted
//      and the floor-height adjustment of 2, being vertical, is not, so a
//      blocked character, pushed out and swept back each tick, reports the
//      speed it moved, its push-out included, and not the speed it asked
//      for; the next tick of 8 starts from it. In root translation
//      mode it is that tick's horizontal displacement over h the same way.
//      It is 0 before the first move; a step of 0 leaves it as it was.
//      reset() sets the velocity and the vertical speed to 0, falling to
//      false and forgets the floor found, so the next move finds the floor
//      as the first tick does (2); the object's transform is the world's
//      to set.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:5653-5890
// (PhysWalking: move along the floor, find the floor, adjust its height or start falling),
// 5552-5632 (MoveAlongFloor), 5489-5511 (ComputeGroundMovementDelta), 6295-6360
// (AdjustFloorHeight), 7058-7206 (ComputeFloorDist), 7209-7310 (FindFloor), 6983-7024
// (IsWalkable), 7050-7055 (IsWithinEdgeTolerance), 4887-5255 (PhysFalling), 3782-3804
// (NewFallVelocity), 7374-7425 (IsValidLandingSpot), 3649-3686 (SlideAlongSurface on the
// ground), 97-101 (MIN_FLOOR_DIST, MAX_FLOOR_DIST, SWEEP_EDGE_REJECT_DISTANCE).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/MovementComponent.cpp:711-811
// (ComputeSlideVector, SlideAlongSurface, TwoWallAdjust).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:7561-7776
// (StepUp), 7224-7227 (the floor sweep's reach), 689 (MaxStepHeight 45, the default the game's
// own step height stands in for: no value of the game's was found, the read ending at the
// recovered player-collision boundary's slope and step policy, 0x6030d0), 6630-6760
// (PhysicsRotation: the yaw turned toward the desired one by FixedTurn at the rotation rate).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:3863-3957
// (CalcVelocity: the analog maximum, braking with no acceleration or over the maximum, the
// over-maximum rule, the turn toward the acceleration by friction, the acceleration and the
// clamp that keeps a decaying overspeed), 4377-4427 (ApplyVelocityBraking: the friction factor,
// the substep clamp, the no-reversal rule, the stop speed), 5714-5716 (walking passes ground
// friction and the walking braking deceleration), 6451-6452 and 8121-8137 (the input scaled by
// the maximum acceleration after its length is clamped to 1), 6606-6622 and 6595-6599
// (orientation to the acceleration's direction, kept with none; the yaw step at most 360),
// 97-100 (BRAKE_TO_STOP_VELOCITY 10).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/MovementComponent.cpp:406-414
// (IsExceedingMaxSpeed: the 1 % tolerance on the squared speed).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:5870-5874
// (the velocity from the achieved move). Differs: the source skips that update on a tick
// whose depenetration set its teleport flag (3644, 6352), because its sweeps stop short of
// contact and such a tick is rare; ours stop at contact, so a capsule pressed on a wall is
// depenetrated every tick, and contract 10 counts the push-out so that the velocity is the
// motion actually achieved.
// Omitted: in CalcVelocity, path following and requested velocity (no AI moves the
// character here), fluid friction (no water volume), the separate braking friction (off by
// default, bUseSeparateBrakingFriction, 788) and the minimum analog speed (0 for walking);
// RVO avoidance, networking and root-motion sources, swimming and flying: the walking player
// reaches none of them. Falling keeps its horizontal velocity and takes no air control: the
// phase's flat floor reaches no airborne steering, and 3 is not a port of PhysFalling's air
// control or its velocity integration. Also not reached by the game's walking player: based
// movement, physics volumes, crouch, jump and perching (PerchRadiusThreshold 0 makes it a
// no-op, 7471).
//
// Core guidelines read: C.128, R.3, I.1. Performance guidelines read:
// MEM.9 (a tick allocates nothing).
namespace bw::characters {

// Metres (Unreal's 1.9, 2.4 and 0.15 units of a centimetre).
inline constexpr float kMinFloorDistance = 0.019F;
inline constexpr float kMaxFloorDistance = 0.024F;
inline constexpr float kSweepEdgeReject = 0.0015F;
inline constexpr float kPullback = 0.00125F;
// Metres a second (Unreal's BRAKE_TO_STOP_VELOCITY, 10 units): contract 8b.
inline constexpr float kBrakeToStopSpeed = 0.1F;

struct CharacterMovementSettings {
  float radius{};
  // Half the capsule's whole length, caps included.
  float half_height{};
  // The least z of a walkable surface's unit normal.
  float walkable_floor_z{};
  // Metres per second squared, downward.
  float gravity{};
  // The highest rise the capsule steps up onto, metres; the floor is
  // sought this far below the band (contract 4).
  float max_step_height{};
  // Degrees a second: the turn toward the intent's yaw (contract 1) and,
  // in input velocity mode, toward the acceleration (contract 9).
  float turn_rate_degrees{};
  // Contract 8, input velocity mode only; root translation reads none.
  // Metres a second: the speed full input reaches.
  float max_walk_speed{};
  // Metres a second squared: full input's acceleration and the braking's
  // constant deceleration.
  float max_acceleration{};
  float braking_deceleration{};
  // Per second, and its multiplier while braking.
  float ground_friction{};
  float braking_friction_factor{};
  // Seconds: the longest braking substep asked, clamped to [1/75, 1/20].
  float braking_substep_seconds{};
  // Contract 9.
  bool orient_to_movement{};
};

enum class MovementMode : std::uint8_t {
  RootTranslation,
  InputVelocity,
};

struct MovementIntent {
  // What the animation moved the root this tick, in the model's axes.
  math::Vector3f root_translation{math::zero_init};
  // The yaw the player asks the character to face; none keeps it.
  std::optional<float> yaw_degrees{};
  // Contract 7: which of the two the movement reads.
  MovementMode mode{MovementMode::RootTranslation};
  // Input velocity mode: the requested acceleration's direction and
  // fraction, world axes; z is dropped and the length clamped to 1
  // (contract 8).
  math::Vector3f input{math::zero_init};
};

class MovementIntentSource {
public:
  [[nodiscard]] virtual MovementIntent intent(const world::TickContext& context,
                                              const world::Transform& current) = 0;

protected:
  MovementIntentSource() = default;
  MovementIntentSource(const MovementIntentSource&) = default;
  MovementIntentSource& operator=(const MovementIntentSource&) = default;
  ~MovementIntentSource() = default;
};

class CharacterMovement final : public world::MovementFunction {
public:
  CharacterMovement(const physics::Scene& scene, const CharacterMovementSettings& settings,
                    MovementIntentSource& source, physics::Ask ask) noexcept;

  [[nodiscard]] world::Transform move(const world::TickContext& context,
                                      const world::Transform& current) override;
  [[nodiscard]] bool falling() const noexcept { return falling_; }
  // Contract 10.
  [[nodiscard]] math::Vector3f velocity() const noexcept;
  void reset() noexcept;

private:
  struct Floor {
    bool walkable{};
    // Found by the line, not the sweep.
    bool line{};
    float distance{};
    math::Vector3f normal{math::zero_init};
    math::Vector3f point{math::zero_init};
  };
  [[nodiscard]] math::Vector3f centre(const math::Vector3f& place) const noexcept;
  // Sweeps the capsule by `delta`; moves `place` to the first blocking
  // hit, or the whole way. The hit when one blocked.
  std::optional<physics::Hit> sweep(math::Vector3f& place, const math::Vector3f& delta) const;
  [[nodiscard]] Floor find_floor(const math::Vector3f& place) const;
  void keep_floor_distance(math::Vector3f& place, const Floor& floor) const;
  void slide(math::Vector3f& place, const math::Vector3f& delta, float time,
             const physics::Hit& hit) const;
  // Contract 2a: true when the capsule stepped up and over; `place`
  // unchanged otherwise.
  bool step_up(math::Vector3f& place, const math::Vector3f& delta, const physics::Hit& hit,
               const Floor& floor) const;
  void walk(math::Vector3f& place, const math::Vector3f& move);
  void fall(math::Vector3f& place, const math::Vector3f& move, float step);
  [[nodiscard]] bool walkable(const math::Vector3f& surface_normal) const noexcept;

  const physics::Scene* scene_;
  CharacterMovementSettings settings_;
  MovementIntentSource* source_;
  physics::Ask ask_;
  // Contract 8: the velocity of input velocity mode before the move.
  void input_velocity(const math::Vector3f& input, float step);
  void brake(float step);

  bool falling_{};
  bool floor_found_{};
  float vertical_speed_{};
  // Contract 10, and the mode of the last tick (contract 7).
  math::Vector3f velocity_{math::zero_init};
  MovementMode mode_{MovementMode::RootTranslation};
};

} // namespace bw::characters
#endif

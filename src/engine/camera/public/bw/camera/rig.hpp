#ifndef BW_CAMERA_RIG_HPP
#define BW_CAMERA_RIG_HPP

#include "bw/physics/channels.hpp"

#include <cstdint>
#include <span>
#include <string_view>

// Responsibility: a rig as data (docs/architecture/camera.md, Node, Rig,
// Transition, Blend, Input slot): an ordered list of nodes that makes one
// pose, and the transitions that say with which blend the view goes from
// one rig to another. The game writes rigs as tables of these; the
// evaluator (bw/camera/evaluator.hpp) loads and runs them. The node and
// blend kinds are the ones the game's rigs use.
//
// Contract.
//   1. A rig's nodes run in order, each on the pose the one before left:
//      Attach  sets the pose's location to the owner's location, and with
//              `rotation` its yaw to the owner's facing yaw and its pitch
//              to 0 (invariant 9).
//      Offset  moves the location by `offset`: in World space along the
//              world's axes; in Pose space x along the pose's forward, y
//              along its right, z along its up (pose.hpp, contract 3), the
//              world's axes turned with the pose.
//      Boom    sets the pose's yaw and pitch to its input slot's value,
//              then moves the location from where it was, the pivot, by
//              `offset` in that rotated frame: x forward, y to the right,
//              z up, so a camera behind the pivot has a negative x
//              (invariant 10).
//      Lens    sets the field of view, the sensor, near and far.
//      CollisionPush  sweeps a sphere of its radius from its safe
//              position to the pose's location, on its channel against
//              simple collision, and moves the location toward the safe
//              position by a factor: location + (safe - location) *
//              factor (invariant 13). The safe position is the pivot,
//              which is where the rig's Boom rotated about in this
//              evaluation, or the owner's location when the node says so
//              or no Boom has run before it. How the factor is made and
//              kept is the evaluator's (evaluator.hpp, contract 9).
//   2. A boom's input slot accumulates a look action (invariant 12): each
//      evaluation it adds, per axis, the action's value times the slot's
//      speed times the step, the action's x to the yaw and its y to the
//      pitch; then brings an axis whose `wrap` is above 0 into [0, wrap);
//      then holds an axis to its clamp's lowest and highest where each is
//      on. The speed is in degrees a second for an action value of 1. How
//      a slot starts, and the speed while two rigs blend, are the
//      evaluator's (evaluator.hpp, contract 5).
//   3. blend_factor(blend, fraction), fraction the blend's elapsed time
//      over its time held to [0, 1]: Pop is 1 at every fraction; Easing
//      with CubicOut is 1 - (1 - fraction)^3. A blend whose time is 0 or
//      less is at fraction 1 from its first frame.
//   4. A transition matches a change from rig `from` to rig `to` when its
//      `from` is empty or names the first and its `to` is empty or names
//      the second.
//   5. interpolate(interpolator, move, step) moves a value toward a
//      target over a step in seconds. With a step of 0 it is
//      move.current, whatever the kind. Otherwise Pop is move.target; and
//      Iir takes the step in parts of at most kInterpolationSubstep
//      seconds, each part moving the value toward move.target by the
//      share min(part * speed, 1) of what is left, so it never passes the
//      target; a value within kInterpolationDistanceEpsilon (squared) of
//      the target becomes the target, and a speed at or below 0 gives
//      the target, each inside a part: an Iir's step at or under
//      kInterpolationTimeEpsilon has no part and leaves the value as it
//      is. Precondition: step is not negative.
//   6. advance_push(last, node, sample, step) is one evaluation of a
//      CollisionPush node's factor. sample.factor is this evaluation's
//      factor from the sweep, 0 with no hit. With no hit and last.damped
//      under kPushFactorEpsilon the result is the new state, all zero and
//      not pulling. Otherwise the node is pulling when sample.factor is
//      under last.factor, not pulling when it is over, and as it was when
//      they are equal; damped is interpolate(the node's pull or push by
//      that, {last.damped, sample.factor}, step); factor is
//      sample.factor.
//
// Core guidelines read: Enum.3, I.1 (a rig is every input of its pose but
// the context and the action), Con.5 (the tables are plain data).
// Performance guidelines read: COPY.4 (nodes are small plain values run in
// order).
namespace bw::camera {

struct Offset3 {
  float x{};
  float y{};
  float z{};
};

// One axis's limits of an input slot: the lowest and highest value, each
// only when its switch is on.
struct AxisClamp {
  float lowest{};
  float highest{};
  bool clamp_lowest{};
  bool clamp_highest{};
};

struct InputSlot {
  // The look action's name: an Axis2D action whose x feeds the yaw and y
  // the pitch.
  std::string_view action{};
  // Degrees a second for an action value of 1.
  float speed_yaw{1.0F};
  float speed_pitch{1.0F};
  // Above 0, the value is brought into [0, wrap) before the clamp.
  float wrap_yaw{};
  float wrap_pitch{};
  AxisClamp clamp_yaw{};
  AxisClamp clamp_pitch{};
};

struct LensValues {
  // Horizontal, degrees, across the sensor (pose.hpp, contract 2).
  float field_of_view_degrees{};
  float sensor_width{};
  float sensor_height{};
  float near_plane{};
  float far_plane{};
};

// A Boom has no length interpolator easing it as its pivot moves, and no
// forward or backward limits: no rig of the game sets one, and the game's
// own view does not lag its pivot.
enum class NodeKind : std::uint8_t { Attach, Offset, Boom, Lens, CollisionPush };
enum class OffsetSpace : std::uint8_t { World, Pose };

// How a value is moved toward a target over a step (contract 5). An Iir
// carries no target or leftover time between frames: every caller resets
// the interpolator each frame, which makes the carried target the target.
enum class InterpolatorKind : std::uint8_t { Pop, Iir };

struct ValueInterpolator {
  InterpolatorKind kind{InterpolatorKind::Pop};
  // Iir: a second.
  float speed{};
};

// Iir (contract 5): the longest part of a step, seconds; the time left
// under which a step is over; the squared distance under which a value is
// at its target.
inline constexpr float kInterpolationSubstep = 1.0F / 120.0F;
inline constexpr float kInterpolationTimeEpsilon = 1.0e-4F;
inline constexpr float kInterpolationDistanceEpsilon = 1.0e-8F;

// A value and where it is headed.
struct ValueMove {
  float current{};
  float target{};
};

[[nodiscard]] constexpr float interpolate(const ValueInterpolator& interpolator, ValueMove move,
                                          float step) noexcept {
  if (step == 0.0F) {
    return move.current;
  }
  if (interpolator.kind == InterpolatorKind::Pop) {
    return move.target;
  }
  float current = move.current;
  float remaining = step;
  while (remaining > kInterpolationTimeEpsilon) {
    const float part = remaining < kInterpolationSubstep ? remaining : kInterpolationSubstep;
    remaining -= part;
    if (interpolator.speed <= 0.0F) {
      return move.target;
    }
    const float distance = move.target - current;
    if (distance * distance < kInterpolationDistanceEpsilon) {
      return move.target;
    }
    const float share = part * interpolator.speed;
    current += distance * (share < 1.0F ? share : 1.0F);
  }
  return current;
}

// Where a CollisionPush node sweeps from. The evaluator has one context,
// whose owner is the pawn, so Owner is both the context and the pawn.
enum class SafePosition : std::uint8_t { Pivot, Owner };

struct CollisionPushValues {
  SafePosition safe{SafePosition::Pivot};
  // Metres, above 0: a precondition of the node.
  float radius{};
  physics::Channel channel{physics::kChannelCamera};
  // Used while the factor rises, and while it falls.
  ValueInterpolator push{};
  ValueInterpolator pull{};
};

// A CollisionPush node's state from one evaluation to the next.
struct PushState {
  float factor{};
  float damped{};
  bool pulling{};
};

inline constexpr float kPushFactorEpsilon = 1.0e-8F;

// One evaluation's sweep, as the factor rule reads it.
struct PushSample {
  bool hit{};
  float factor{};
};

// Contract 6.
[[nodiscard]] constexpr PushState advance_push(const PushState& last,
                                               const CollisionPushValues& node, PushSample sample,
                                               float step) noexcept {
  if (!sample.hit && last.damped < kPushFactorEpsilon) {
    return PushState{};
  }
  PushState next{};
  next.pulling = last.pulling;
  if (last.factor < sample.factor) {
    next.pulling = false;
  } else if (last.factor > sample.factor) {
    next.pulling = true;
  }
  next.damped = interpolate(next.pulling ? node.pull : node.push,
                            ValueMove{last.damped, sample.factor}, step);
  next.factor = sample.factor;
  return next;
}

struct Node {
  NodeKind kind{NodeKind::Attach};
  // Attach.
  bool rotation{};
  // Offset and Boom.
  Offset3 offset{};
  // Offset.
  OffsetSpace space{OffsetSpace::World};
  // Boom.
  InputSlot slot{};
  // Lens.
  LensValues lens{};
  // CollisionPush.
  CollisionPushValues collision{};
};

[[nodiscard]] constexpr Node attach(bool rotation) noexcept {
  Node node{};
  node.kind = NodeKind::Attach;
  node.rotation = rotation;
  return node;
}
[[nodiscard]] constexpr Node offset(Offset3 by, OffsetSpace space) noexcept {
  Node node{};
  node.kind = NodeKind::Offset;
  node.offset = by;
  node.space = space;
  return node;
}
[[nodiscard]] constexpr Node boom(Offset3 by, const InputSlot& slot) noexcept {
  Node node{};
  node.kind = NodeKind::Boom;
  node.offset = by;
  node.slot = slot;
  return node;
}
[[nodiscard]] constexpr Node lens(LensValues values) noexcept {
  Node node{};
  node.kind = NodeKind::Lens;
  node.lens = values;
  return node;
}
[[nodiscard]] constexpr Node collision_push(const CollisionPushValues& values) noexcept {
  Node node{};
  node.kind = NodeKind::CollisionPush;
  node.collision = values;
  return node;
}

enum class BlendKind : std::uint8_t { Pop, Easing };
enum class EasingCurve : std::uint8_t { CubicOut };

struct Blend {
  BlendKind kind{BlendKind::Pop};
  EasingCurve curve{EasingCurve::CubicOut};
  // Seconds; unused by Pop.
  float time{};
};

// Precondition: 0 <= fraction <= 1.
[[nodiscard]] constexpr float blend_factor(const Blend& blend, float fraction) noexcept {
  if (blend.kind == BlendKind::Pop) {
    return 1.0F;
  }
  const float rest = 1.0F - fraction;
  return 1.0F - rest * rest * rest;
}

struct Transition {
  // Rig names; empty matches any rig.
  std::string_view from{};
  std::string_view to{};
  Blend blend{};
};

struct RigDescription {
  std::string_view name{};
  std::span<const Node> nodes{};
  std::span<const Transition> enter{};
  std::span<const Transition> exit{};
};

} // namespace bw::camera
#endif

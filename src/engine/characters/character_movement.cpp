// A character's movement over a physics scene's static collision
// (bw/characters/character_movement.hpp).
#include "bw/characters/character_movement.hpp"

#include "bw/camera/pose.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/physics/query.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace bw::characters {
namespace {

constexpr float kPi = 3.14159265358979F;
// Unreal's KINDA_SMALL_NUMBER.
constexpr float kSmall = 1.0e-4F;
// Contract 4: the shrink of the capsule's cylinder for the floor sweep.
constexpr float kFloorShrink = 0.9F;

// Unreal's MIN_TICK_TIME: the shortest braking substep (contract 8b).
constexpr float kMinTickTime = 1.0e-6F;
// Contract 8: a speed exceeds a maximum when its square is above this
// times the maximum's.
constexpr float kOverSpeedTolerance = 1.01F;

math::Vector3f horizontal(const math::Vector3f& v) noexcept { return {v.x, v.y, 0.0F}; }

// Contract 8: the input with its z dropped and its length clamped to 1.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:8121-8137
math::Vector3f clamped_input(const math::Vector3f& input) noexcept {
  const math::Vector3f level = horizontal(input);
  const float length = level.length();
  return length > 1.0F ? level / length : level;
}

// `v` scaled down to length `limit` when longer; zero for a limit below
// kSmall.
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Core/Public/Math/Vector.h:1902-1920
math::Vector3f clamped_to(const math::Vector3f& v, float limit) noexcept {
  if (limit < kSmall) {
    return math::Vector3f{math::zero_init};
  }
  const float squared = v.length_squared();
  return squared > limit * limit ? v * (limit / std::sqrt(squared)) : v;
}

// The shorter turn from `turn.from` toward `turn.to`, at most `turn.limit`
// degrees.
struct Turn {
  float from{};
  float to{};
  float limit{};
};
float turned(const Turn& turn) noexcept {
  const float from = turn.from;
  const float limit = turn.limit;
  float difference = std::fmod(turn.to - from, 360.0F);
  if (difference > 180.0F) {
    difference -= 360.0F;
  } else if (difference < -180.0F) {
    difference += 360.0F;
  }
  return from + std::clamp(difference, -limit, limit);
}

// Contract 2: the move laid along a floor that is not level.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:5489-5511
math::Vector3f along_floor(const math::Vector3f& delta, const math::Vector3f& normal) noexcept {
  if (normal.z < 1.0F - kSmall && normal.z > kSmall) {
    const float z = -((normal.x * delta.x) + (normal.y * delta.y)) / normal.z;
    return {delta.x, delta.y, z};
  }
  return delta;
}

// Whether `point` lies within a capsule of `radius` at `location`, less
// the edge reject distance, measured across the floor.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:7050-7055
bool within_edge(const math::Vector3f& location, const math::Vector3f& point,
                 float radius) noexcept {
  const float dx = point.x - location.x;
  const float dy = point.y - location.y;
  const float tolerance = std::max(kSweepEdgeReject + kSmall, radius - kSweepEdgeReject);
  return (dx * dx) + (dy * dy) <= tolerance * tolerance;
}

} // namespace

CharacterMovement::CharacterMovement(const physics::Scene& scene,
                                     const CharacterMovementSettings& settings,
                                     MovementIntentSource& source, physics::Ask ask) noexcept
    : scene_(&scene), settings_(settings), source_(&source), ask_(ask) {}

math::Vector3f CharacterMovement::centre(const math::Vector3f& place) const noexcept {
  return place + math::Vector3f{0.0F, 0.0F, settings_.half_height - settings_.radius};
}

bool CharacterMovement::walkable(const math::Vector3f& surface_normal) const noexcept {
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:6983-7024
  return surface_normal.z >= kSmall && surface_normal.z >= settings_.walkable_floor_z;
}

std::optional<physics::Hit> CharacterMovement::sweep(math::Vector3f& place,
                                                     const math::Vector3f& delta) const {
  if (delta.length_squared() <= 0.0F) {
    return std::nullopt;
  }
  physics::QueryOptions options{};
  options.complexity = physics::Complexity::Simple;
  options.find_initial_overlaps = false;
  std::array<physics::Hit, 1> out{};
  const auto attempt = [&]() {
    const math::Vector3f from = centre(place);
    return scene_->sweep(physics::capsule_shape({settings_.radius, settings_.half_height}), from,
                         from + delta, math::Quaternion4f::identity, ask_, options,
                         physics::QueryMode::Single, out);
  };
  physics::QueryResult result = attempt();
  // A start in penetration moves out along the hit's normal by its depth
  // and a pull-back, then the move is tried once more.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/MovementComponent.cpp:558-588, 593, 608-622
  if (result.count != 0U && out[0].blocking && out[0].start_penetrating) {
    const float depth = out[0].penetration_depth > 0.0F ? out[0].penetration_depth : kPullback;
    place = place + (out[0].normal * (depth + kPullback));
    result = attempt();
  }
  if (result.count == 0U || !out[0].blocking) {
    place = place + delta;
    return std::nullopt;
  }
  if (!out[0].start_penetrating) {
    place = place + (delta * out[0].fraction);
  }
  return out[0];
}

CharacterMovement::Floor CharacterMovement::find_floor(const math::Vector3f& place) const {
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:7114-7206
  Floor floor{};
  // Walking reaches a step down below the band; a falling capsule's
  // landing check reaches a step less the band.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:7224-7227
  const float adjust = falling_ ? -kMaxFloorDistance : kMaxFloorDistance + kSmall;
  const float reach = std::max(kMaxFloorDistance, settings_.max_step_height + adjust);
  physics::QueryOptions options{};
  options.complexity = physics::Complexity::Simple;
  options.find_initial_overlaps = false;
  const math::Vector3f from = centre(place);
  const auto try_sweep = [&](float radius, float shrink) -> std::optional<physics::Hit> {
    const float half = std::max(settings_.half_height - shrink, radius);
    const float distance = reach + shrink;
    std::array<physics::Hit, 1> out{};
    const physics::QueryResult result = scene_->sweep(
        physics::capsule_shape({radius, half}), from, from - math::Vector3f{0.0F, 0.0F, distance},
        math::Quaternion4f::identity, ask_, options, physics::QueryMode::Single, out);
    if (result.count == 0U || !out[0].blocking) {
      return std::nullopt;
    }
    return out[0];
  };
  const float cylinder = settings_.half_height - settings_.radius;
  float shrink = cylinder * (1.0F - kFloorShrink);
  float radius = settings_.radius;
  std::optional<physics::Hit> hit = try_sweep(radius, shrink);
  const auto within_edge = [&](const physics::Hit& h, float r) {
    const float dx = h.point.x - from.x;
    const float dy = h.point.y - from.y;
    const float tolerance = std::max(kSweepEdgeReject + kSmall, r - kSweepEdgeReject);
    return (dx * dx) + (dy * dy) < tolerance * tolerance;
  };
  if (hit && !within_edge(*hit, radius)) {
    radius = std::max(0.0F, radius - kSweepEdgeReject - kSmall);
    shrink = cylinder * (1.0F - 0.1F);
    hit = try_sweep(radius, shrink);
  }
  if (hit && walkable(hit->surface_normal)) {
    floor.walkable = true;
    floor.distance = std::max(-std::max(kMaxFloorDistance, settings_.radius),
                              (hit->fraction * (reach + shrink)) - shrink);
    floor.normal = hit->surface_normal;
    floor.point = hit->point;
    if (floor.distance <= reach) {
      return floor;
    }
  }
  // The line from the capsule's centre.
  std::array<physics::Hit, 1> out{};
  const float line = settings_.half_height + reach;
  const physics::QueryResult result = scene_->trace(from, from - math::Vector3f{0.0F, 0.0F, line},
                                                    ask_, options, physics::QueryMode::Single, out);
  floor = Floor{};
  if (result.count == 1U && out[0].blocking && out[0].fraction > 0.0F &&
      walkable(out[0].surface_normal)) {
    const float distance = (out[0].fraction * line) - settings_.half_height;
    if (distance <= reach) {
      floor.walkable = true;
      floor.distance = distance;
      floor.normal = out[0].surface_normal;
      floor.point = out[0].point;
      floor.line = true;
    }
  }
  return floor;
}

void CharacterMovement::keep_floor_distance(math::Vector3f& place, const Floor& floor) const {
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:6295-6360
  if (!floor.walkable ||
      (floor.distance >= kMinFloorDistance && floor.distance <= kMaxFloorDistance)) {
    return;
  }
  const float middle = (kMinFloorDistance + kMaxFloorDistance) * 0.5F;
  static_cast<void>(sweep(place, math::Vector3f{0.0F, 0.0F, middle - floor.distance}));
}

void CharacterMovement::slide(math::Vector3f& place, const math::Vector3f& delta, float time,
                              const physics::Hit& hit) const {
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/MovementComponent.cpp:711-811
  math::Vector3f normal = hit.normal;
  if (!falling_ && normal.z > 0.0F && !walkable(hit.surface_normal)) {
    normal = horizontal(normal);
    static_cast<void>(normal.normalize());
  }
  const auto project = [](const math::Vector3f& v, const math::Vector3f& n, float t) {
    return (v - (n * v.dot(n))) * t;
  };
  math::Vector3f slide_delta = project(delta, normal, time);
  if (slide_delta.dot(delta) <= 0.0F) {
    return;
  }
  const std::optional<physics::Hit> second = sweep(place, slide_delta);
  if (!second) {
    return;
  }
  const math::Vector3f second_normal = second->normal;
  if (second_normal.dot(normal) <= 0.0F) {
    math::Vector3f crease = second_normal.cross(normal);
    if (!crease.normalize()) {
      return;
    }
    slide_delta = crease * (slide_delta.dot(crease) * (1.0F - second->fraction));
  } else {
    slide_delta = project(slide_delta, second_normal, 1.0F - second->fraction);
  }
  // On the ground the two-wall result is kept level.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:3689-3731
  if (!falling_) {
    slide_delta = horizontal(slide_delta);
  }
  if (slide_delta.dot(delta) > 0.0F) {
    static_cast<void>(sweep(place, slide_delta));
  }
}

bool CharacterMovement::step_up(math::Vector3f& place, const math::Vector3f& delta,
                                const physics::Hit& hit, const Floor& floor) const {
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:7561-7776
  // Omitted: the step's movement base, impacts and the step-down floor result kept for the
  // caller (the walk finds the floor again after the move), the one-way ledge flag and
  // networking: the game's static stage has no movable base or impact listener.
  const float step = settings_.max_step_height;
  if (step <= 0.0F || !hit.blocking) {
    return false;
  }
  const math::Vector3f old = place;
  const float old_z = centre(place).z;
  const float cylinder = settings_.half_height - settings_.radius;
  if (hit.point.z > old_z + cylinder) {
    return false;
  }
  float up = step;
  float down = step;
  float base_z = old_z - settings_.half_height;
  float floor_point_z = base_z;
  if (floor.walkable) {
    const float distance = std::max(0.0F, floor.distance);
    base_z -= distance;
    up = std::max(step - distance, 0.0F);
    down = step + (kMaxFloorDistance * 2.0F);
    const bool vertical_face = !within_edge(hit.location, hit.point, settings_.radius);
    floor_point_z = !floor.line && !vertical_face ? floor.point.z : floor_point_z - floor.distance;
  }
  if (hit.point.z <= base_z) {
    return false;
  }
  const auto revert = [&]() {
    place = old;
    return false;
  };
  const std::optional<physics::Hit> raised = sweep(place, math::Vector3f{0.0F, 0.0F, up});
  if (raised && raised->start_penetrating) {
    return revert();
  }
  const std::optional<physics::Hit> forward = sweep(place, delta);
  if (forward) {
    if (forward->start_penetrating) {
      return revert();
    }
    const math::Vector3f before = place;
    slide(place, delta, 1.0F - forward->fraction, *forward);
    if (forward->fraction == 0.0F && (place - before).length_squared() <= 0.0F) {
      return revert();
    }
  }
  const std::optional<physics::Hit> lowered = sweep(place, math::Vector3f{0.0F, 0.0F, -down});
  if (lowered && lowered->start_penetrating) {
    return revert();
  }
  if (lowered) {
    const float rise = lowered->point.z - floor_point_z;
    if (rise > step) {
      return revert();
    }
    if (!walkable(lowered->surface_normal) &&
        (delta.dot(lowered->surface_normal) < 0.0F || lowered->location.z > old_z)) {
      return revert();
    }
    if (!within_edge(lowered->location, lowered->point, settings_.radius)) {
      return revert();
    }
  }
  return true;
}

void CharacterMovement::walk(math::Vector3f& place, const math::Vector3f& move) {
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:5552-5632
  const math::Vector3f delta = horizontal(move);
  if (delta.length_squared() <= 0.0F) {
    // With no move the floor found before stands; the first tick finds
    // it, as a placed character's forced floor check does.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:5736-5738,
    // 5768-5775, 5831-5832, 7235-7238
    if (!floor_found_) {
      floor_found_ = true;
      const Floor floor = find_floor(place);
      if (floor.walkable) {
        keep_floor_distance(place, floor);
      } else {
        falling_ = true;
        vertical_speed_ = 0.0F;
      }
    }
    return;
  }
  floor_found_ = true;
  Floor floor = find_floor(place);
  if (floor.walkable) {
    keep_floor_distance(place, floor);
    const math::Vector3f ramp = along_floor(delta, floor.normal);
    std::optional<physics::Hit> hit = sweep(place, ramp);
    float applied = hit ? hit->fraction : 1.0F;
    if (hit && hit->fraction > 0.0F && hit->normal.z > kSmall && walkable(hit->surface_normal)) {
      const math::Vector3f rest = along_floor(delta * (1.0F - applied), hit->surface_normal);
      hit = sweep(place, rest);
      applied = applied + ((1.0F - applied) * (hit ? hit->fraction : 1.0F));
    }
    if (hit && !step_up(place, delta * (1.0F - applied), *hit, floor)) {
      slide(place, delta, 1.0F - applied, *hit);
    }
  } else {
    static_cast<void>(sweep(place, delta));
  }
  floor = find_floor(place);
  if (floor.walkable) {
    keep_floor_distance(place, floor);
  } else {
    falling_ = true;
    vertical_speed_ = 0.0F;
  }
}

void CharacterMovement::fall(math::Vector3f& place, const math::Vector3f& move, float step) {
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:4887-5255
  const float old_speed = vertical_speed_;
  vertical_speed_ = old_speed - (settings_.gravity * step);
  const math::Vector3f delta =
      horizontal(move) + math::Vector3f{0.0F, 0.0F, 0.5F * (old_speed + vertical_speed_) * step};
  const std::optional<physics::Hit> hit = sweep(place, delta);
  if (!hit) {
    return;
  }
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:7374-7425
  if (walkable(hit->surface_normal) && hit->point.z < place.z && find_floor(place).walkable) {
    falling_ = false;
    vertical_speed_ = 0.0F;
    keep_floor_distance(place, find_floor(place));
    return;
  }
  slide(place, delta, 1.0F - hit->fraction, *hit);
}

void CharacterMovement::brake(float step) {
  // Contract 8b.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:4377-4427
  if (velocity_.length_squared() <= 0.0F) {
    return;
  }
  const float friction = std::max(0.0F, std::max(0.0F, settings_.ground_friction) *
                                            std::max(0.0F, settings_.braking_friction_factor));
  const float deceleration = std::max(0.0F, settings_.braking_deceleration);
  if (friction == 0.0F && deceleration == 0.0F) {
    return;
  }
  const math::Vector3f old = velocity_;
  const float max_substep =
      std::clamp(settings_.braking_substep_seconds, 1.0F / 75.0F, 1.0F / 20.0F);
  const math::Vector3f reverse =
      deceleration == 0.0F ? math::Vector3f{math::zero_init} : old.safe_normal() * -deceleration;
  float remaining = step;
  while (remaining >= kMinTickTime) {
    const float substep = remaining > max_substep && friction != 0.0F
                              ? std::min(max_substep, remaining * 0.5F)
                              : remaining;
    remaining -= substep;
    velocity_ = velocity_ + (((velocity_ * -friction) + reverse) * substep);
    // Braking never reverses the velocity.
    if (velocity_.dot(old) <= 0.0F) {
      velocity_ = math::Vector3f{math::zero_init};
      return;
    }
  }
  const float squared = velocity_.length_squared();
  if (squared <= kSmall ||
      (deceleration != 0.0F && squared <= kBrakeToStopSpeed * kBrakeToStopSpeed)) {
    velocity_ = math::Vector3f{math::zero_init};
  }
}

void CharacterMovement::input_velocity(const math::Vector3f& input, float step) {
  // Contract 8a, c and d; walking passes ground friction and the braking deceleration.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:3863-3957,
  // 5714-5716, 8121-8137
  // Omitted: path following's requested move, fluid friction, the minimum analog speed and RVO
  // avoidance (character_movement.hpp names why none is reached), and forced full acceleration
  // (bForceMaxAccel, 3884-3898): a flag this movement never sets; the player steers by its
  // input alone.
  const math::Vector3f clamped = clamped_input(input);
  const math::Vector3f acceleration = clamped * settings_.max_acceleration;
  const float max_speed = settings_.max_walk_speed * clamped.length();
  const bool zero_acceleration = acceleration.x == 0.0F && acceleration.y == 0.0F;
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/MovementComponent.cpp:406-414
  const auto exceeding = [this](float limit) {
    const float positive = std::max(0.0F, limit);
    return velocity_.length_squared() > positive * positive * kOverSpeedTolerance;
  };
  const bool over_max = exceeding(max_speed);
  if (zero_acceleration || over_max) {
    const math::Vector3f old = velocity_;
    brake(step);
    // Aligned input never brakes from above the maximum to below it.
    if (over_max && velocity_.length_squared() < max_speed * max_speed &&
        acceleration.dot(old) > 0.0F) {
      velocity_ = old.safe_normal() * max_speed;
    }
  } else {
    // Friction turns the velocity toward the acceleration, keeping its speed.
    const math::Vector3f direction = acceleration.safe_normal();
    const float speed = velocity_.length();
    const float turn = std::min(step * std::max(0.0F, settings_.ground_friction), 1.0F);
    velocity_ = velocity_ - ((velocity_ - (direction * speed)) * turn);
  }
  if (!zero_acceleration) {
    // An overspeed decays rather than being cut to the maximum.
    const float limit = exceeding(max_speed) ? velocity_.length() : max_speed;
    velocity_ = clamped_to(velocity_ + (acceleration * step), limit);
  }
}

world::Transform CharacterMovement::move(const world::TickContext& context,
                                         const world::Transform& current) {
  const MovementIntent intent = source_->intent(context, current);
  const auto step = static_cast<float>(context.clocks.step);
  // Contract 7: no velocity of one mode is carried into the other.
  if (intent.mode != mode_) {
    mode_ = intent.mode;
    velocity_ = math::Vector3f{math::zero_init};
  }
  world::Transform next = current;
  math::Vector3f move{math::zero_init};
  if (intent.mode == MovementMode::RootTranslation) {
    float yaw = camera::facing_yaw_degrees(current.rotation);
    if (intent.yaw_degrees.has_value()) {
      yaw = turned({yaw, *intent.yaw_degrees, settings_.turn_rate_degrees * step});
      next.rotation =
          math::Quaternion4f::from_axis_angle(math::Vector3f{0.0F, 0.0F, 1.0F}, yaw * kPi / 180.0F);
    }
    move = next.rotation.rotate(intent.root_translation);
  } else {
    // Contract 8: walking integrates the velocity; falling keeps it.
    if (step > 0.0F && !falling_) {
      input_velocity(intent.input, step);
    }
    // Contract 9: face the acceleration; with none, keep the facing.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:6595-6599,
    // 6606-6622
    const math::Vector3f acceleration = clamped_input(intent.input) * settings_.max_acceleration;
    if (settings_.orient_to_movement && step > 0.0F &&
        (acceleration.x != 0.0F || acceleration.y != 0.0F)) {
      const float limit = settings_.turn_rate_degrees >= 0.0F
                              ? std::min(settings_.turn_rate_degrees * step, 360.0F)
                              : 360.0F;
      const float target = std::atan2(acceleration.y, acceleration.x) * 180.0F / kPi;
      const float yaw = turned({camera::facing_yaw_degrees(current.rotation), target, limit});
      next.rotation =
          math::Quaternion4f::from_axis_angle(math::Vector3f{0.0F, 0.0F, 1.0F}, yaw * kPi / 180.0F);
    }
    // Along the velocity, never along the facing.
    move = velocity_ * step;
  }
  const math::Vector3f before = next.location;
  if (falling_) {
    fall(next.location, move, step);
  } else {
    walk(next.location, move);
  }
  // Contract 10: the speed the capsule moved, its push-out counted and the floor's vertical
  // adjustment left out.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:5870-5874
  // Differs: the source skips this update on a depenetration tick (3644, 6352); see the header.
  if (step > 0.0F) {
    velocity_ = horizontal(next.location - before) / step;
  }
  return next;
}

math::Vector3f CharacterMovement::velocity() const noexcept { return velocity_; }

void CharacterMovement::reset() noexcept {
  velocity_ = math::Vector3f{math::zero_init};
  vertical_speed_ = 0.0F;
  falling_ = false;
  floor_found_ = false;
}

} // namespace bw::characters

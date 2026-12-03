// The secondary-motion bridge (bw/animation/secondary_motion.hpp).
#include "bw/animation/secondary_motion.hpp"

#include "bw/animation/pose.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"
#include "transform_math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace bw::animation {
namespace {

using Rows = std::array<float, kTransformFloats>;
using Fixed = std::span<const float, kTransformFloats>;

Fixed at(std::span<const float> transforms, std::size_t index) {
  return Fixed(transforms.data() + (index * kTransformFloats), kTransformFloats);
}

Rows rows_of_frame(const physics::SecondaryFrameRecord& frame) {
  return math::rows_of(frame.rotation, frame.position, {1.0F, 1.0F, 1.0F});
}

Rows inverse_of(Fixed m) {
  Rows out{};
  static_cast<void>(math::invert(m, out));
  return out;
}

// The rotation of a transform whose three-by-three is a rotation times a
// scale per axis: its columns made unit, then read as a quaternion.
math::Quat rotation_of(Fixed m) {
  std::array<math::Vec3, 3> c{};
  for (std::size_t column = 0; column < 3; ++column) {
    c.at(column) = math::normalize3({m[column], m[4 + column], m[8 + column]});
  }
  const float trace = c[0][0] + c[1][1] + c[2][2];
  math::Quat q{};
  if (trace > 0.0F) {
    const float s = std::sqrt(trace + 1.0F) * 2.0F;
    q = {(c[1][2] - c[2][1]) / s, (c[2][0] - c[0][2]) / s, (c[0][1] - c[1][0]) / s, 0.25F * s};
  } else if (c[0][0] > c[1][1] && c[0][0] > c[2][2]) {
    const float s = std::sqrt(1.0F + c[0][0] - c[1][1] - c[2][2]) * 2.0F;
    q = {0.25F * s, (c[1][0] + c[0][1]) / s, (c[2][0] + c[0][2]) / s, (c[1][2] - c[2][1]) / s};
  } else if (c[1][1] > c[2][2]) {
    const float s = std::sqrt(1.0F + c[1][1] - c[0][0] - c[2][2]) * 2.0F;
    q = {(c[1][0] + c[0][1]) / s, 0.25F * s, (c[2][1] + c[1][2]) / s, (c[2][0] - c[0][2]) / s};
  } else {
    const float s = std::sqrt(1.0F + c[2][2] - c[0][0] - c[1][1]) * 2.0F;
    q = {(c[2][0] + c[0][2]) / s, (c[2][1] + c[1][2]) / s, 0.25F * s, (c[0][1] - c[1][0]) / s};
  }
  return math::normalize(q);
}

physics::SecondaryPlace place_of(Fixed m) {
  const math::Quat q = rotation_of(m);
  return {bw::math::Vector3f{m[3], m[7], m[11]}, bw::math::Quaternion4f{q[0], q[1], q[2], q[3]}};
}

Rows rows_of_place(const physics::SecondaryPlace& place) {
  const bw::math::Quaternion4f& q = place.rotation;
  return math::rows_of({q.x, q.y, q.z, q.w}, {place.position.x, place.position.y, place.position.z},
                       {1.0F, 1.0F, 1.0F});
}

// Contract 2, at the skinning transforms given; no value when the points
// make no frame.
// Source: recovered secondary motion,
// research/recovered-b8ec8c2/src/engine/animation/secondary_motion.cpp:74-77 (the locator
// weighted by the completed skin matrices, then an orthonormal frame)
std::optional<Rows> control_point_frame(const Skeleton::ControlPoint& point,
                                        std::span<const float> skinning) {
  std::array<math::Vec3, 3> p{};
  for (std::size_t i = 0; i < 3U; ++i) {
    const math::Vec3 bind{point.points.at(i * 3U), point.points.at((i * 3U) + 1U),
                          point.points.at((i * 3U) + 2U)};
    math::Vec3 sum{0.0F, 0.0F, 0.0F};
    for (std::uint32_t k = 0; k < point.influence_count; ++k) {
      sum = math::add(sum, math::scale(math::transform_point(at(skinning, point.bones.at(k)), bind),
                                       point.weights.at(k)));
    }
    p.at(i) = sum;
  }
  const math::Vec3 to_second = math::sub(p[1], p[0]);
  const math::Vec3 normal = math::cross(to_second, math::sub(p[2], p[0]));
  if (math::length(to_second) <= 0.0F || math::length(normal) <= 0.0F) {
    return std::nullopt;
  }
  const math::Vec3 x = math::normalize3(to_second);
  const math::Vec3 z = math::normalize3(normal);
  const math::Vec3 y = math::cross(z, x);
  return Rows{x[0], y[0], z[0], p[0][0], x[1], y[1], z[1], p[0][1], x[2], y[2], z[2], p[0][2]};
}

bw::math::Vector3f vector_of(const std::array<float, 3>& v) {
  return bw::math::Vector3f{v[0], v[1], v[2]};
}

// A vector all of whose components are within the source's small-number
// tolerance of 0.
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Core/Public/Math/Vector.h:1750-1757
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Core/Public/Math/UnrealMathUtility.h:131
bool nearly_zero(const std::array<float, 3>& v) noexcept {
  constexpr float kTolerance = 1.0e-4F;
  return std::abs(v[0]) <= kTolerance && std::abs(v[1]) <= kTolerance &&
         std::abs(v[2]) <= kTolerance;
}

// Contract 3's adaption hash: u in [0, 1) from the seed, the body and the
// drive count, the top 24 bits of a 64-bit finaliser of the three.
float adaption_unit(std::uint32_t seed, std::uint32_t body, std::uint64_t drives) noexcept {
  std::uint64_t z = ((std::uint64_t{seed} << 32U) | body) ^ (drives * 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
  z ^= z >> 31U;
  return static_cast<float>(z >> 40U) * (1.0F / 16777216.0F);
}

} // namespace

SecondaryBindFailure SecondaryMotion::bind(const Skeleton& skeleton,
                                           const physics::SecondaryAssetView& asset,
                                           SecondaryMotion& out) {
  using E = SecondaryBindError;
  if (asset.header().skeleton_names_hash != skeleton.names_hash) {
    return {E::SkeletonMismatch, 0};
  }
  SecondaryMotion made;
  made.skeleton_ = &skeleton;
  made.parameters_ = asset.header();
  const std::span<const float> bind(skeleton.bind);
  std::vector<float> identity(std::size_t{skeleton.bone_count()} * kTransformFloats, 0.0F);
  for (std::size_t b = 0; b < skeleton.bone_count(); ++b) {
    identity[(b * kTransformFloats) + 0U] = 1.0F;
    identity[(b * kTransformFloats) + 5U] = 1.0F;
    identity[(b * kTransformFloats) + 10U] = 1.0F;
  }
  for (std::uint32_t k = 0; k < asset.body_count(); ++k) {
    const physics::SecondaryBodyRecord r = asset.body(k);
    Body body;
    body.kind = r.kind;
    body.parent = r.parent;
    body.render_bone = (r.flags & physics::kSecondaryRenderBone) != 0U;
    body.output = (r.flags & physics::kSecondaryOutputBone) != 0U;
    body.mass = r.mass;
    body.wind_scale = r.wind_scale;
    body.wind = (r.flags & physics::kSecondaryWindEnabled) != 0U;
    const Rows body_bind = rows_of_frame(r.bind);
    if (r.kind == static_cast<std::uint32_t>(physics::SecondaryBodyKind::Root)) {
      if (r.control_point >= skeleton.control_points.size() ||
          !skeleton.control_points[r.control_point].present) {
        return {E::ControlPointInvalid, k};
      }
      const std::optional<Rows> frame =
          control_point_frame(skeleton.control_points[r.control_point], identity);
      if (!frame) {
        return {E::ControlPointInvalid, k};
      }
      body.driver = r.control_point;
      body.relation = math::compose(inverse_of(*frame), body_bind);
      // A root that is also an output bone writes its bone from this place.
      if (body.output) {
        const std::optional<std::uint32_t> bone = find_bone(skeleton, asset.body_name(k));
        if (!bone) {
          return {E::BoneUnknown, k};
        }
        made.output_bones_.push_back(*bone);
      }
    } else if (body.render_bone) {
      const std::optional<std::uint32_t> bone = find_bone(skeleton, asset.body_name(k));
      if (!bone) {
        return {E::BoneUnknown, k};
      }
      // Its rest place follows its parent's, as a helper's does; its bone
      // follows its motion (5).
      body.driver = *bone;
      const auto parent = static_cast<std::uint32_t>(r.parent);
      body.relation = math::compose(inverse_of(rows_of_frame(asset.body(parent).bind)), body_bind);
      if (body.output) {
        made.output_bones_.push_back(*bone);
      }
    } else {
      const auto parent = static_cast<std::uint32_t>(r.parent);
      body.relation = math::compose(inverse_of(rows_of_frame(asset.body(parent).bind)), body_bind);
    }
    made.bodies_.push_back(body);
  }
  for (std::uint32_t c = 0; c < asset.collider_count(); ++c) {
    const physics::SecondaryColliderRecord r = asset.collider(c);
    const std::optional<std::uint32_t> bone = find_bone(skeleton, asset.collider_name(c));
    if (!bone) {
      return {E::BoneUnknown, asset.body_count() + c};
    }
    made.colliders_.push_back(
        {*bone, math::compose(inverse_of(at(bind, *bone)), rows_of_frame(r.bind))});
  }
  made.space_ = static_cast<physics::SecondarySpace>(made.parameters_.simulation_space);
  if (made.space_ == physics::SecondarySpace::BaseBone) {
    const std::optional<std::uint32_t> bone = find_bone(skeleton, asset.base_bone_name());
    if (!bone) {
      return {E::BoneUnknown, asset.body_count() + asset.collider_count()};
    }
    made.base_bone_ = *bone;
  }
  made.body_rows_.resize(asset.body_count());
  made.places_.resize(asset.body_count());
  made.collider_places_.resize(asset.collider_count());
  made.accelerations_.assign(asset.body_count(), bw::math::Vector3f{bw::math::zero_init});
  made.pushes_.assign(asset.body_count(), SecondaryPush{});
  made.output_model_.assign(made.output_bones_.size() * kTransformFloats, 0.0F);
#if BW_CAPTURE_TRACE
  made.trace_.space = made.space_;
  made.trace_.control_points.assign(asset.body_count(), Rows{});
  made.trace_.control_points_previous.assign(asset.body_count(), Rows{});
  made.trace_.places_previous.assign(asset.body_count(), physics::SecondaryPlace{});
#endif
  out = std::move(made);
  return {};
}

// Contract 3's places.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void SecondaryMotion::place_all(std::span<const float> model, std::span<const float> skinning,
                                std::span<const float, kTransformFloats> world) {
  for (std::size_t k = 0; k < bodies_.size(); ++k) {
    const Body& body = bodies_[k];
    Rows driven{};
    if (body.kind == static_cast<std::uint32_t>(physics::SecondaryBodyKind::Root)) {
      const std::optional<Rows> frame =
          control_point_frame(skeleton_->control_points[body.driver], skinning);
      driven = math::compose(world, math::compose(frame.value_or(Rows{}), body.relation));
#if BW_CAPTURE_TRACE
      trace_.control_points[k] = math::compose(world, frame.value_or(Rows{}));
#endif
    } else {
      driven = math::compose(body_rows_[static_cast<std::size_t>(body.parent)], body.relation);
    }
    body_rows_[k] = driven;
    places_[k] = place_of(driven);
  }
  for (std::size_t c = 0; c < colliders_.size(); ++c) {
    collider_places_[c] = place_of(
        math::compose(world, math::compose(at(model, colliders_[c].bone), colliders_[c].relation)));
  }
  floor_ = world[11] + parameters_.floor_offset;
  // Contract 3's space: the character's, the world's, or the base bone's.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:823
  switch (space_) {
  case physics::SecondarySpace::Component:
    space_place_ = place_of(world);
    break;
  case physics::SecondarySpace::World:
    space_place_ = physics::SecondaryPlace{};
    break;
  case physics::SecondarySpace::BaseBone:
    space_place_ = place_of(math::compose(world, at(model, base_bone_)));
    break;
  }
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
physics::SecondaryDrive SecondaryMotion::drive(std::span<const float> model,
                                               std::span<const float> skinning,
                                               std::span<const float, kTransformFloats> world,
                                               float seconds,
                                               std::span<const physics::WindParameters> wind) {
  const physics::SecondaryPlace space_from = space_place_;
#if BW_CAPTURE_TRACE
  trace_.first = drives_ == 0U;
  trace_.reset = false;
  trace_.component_previous = trace_.component_current;
  std::copy(world.begin(), world.end(), trace_.component_current.begin());
  trace_.control_points_previous = trace_.control_points;
  std::copy(places_.begin(), places_.end(), trace_.places_previous.begin());
  trace_.space_push = false;
  trace_.velocity = trace_.acceleration = trace_.local_unclamped = trace_.local_clamped =
      trace_.push_unclamped = trace_.push_clamped = bw::math::Vector3f{bw::math::zero_init};
#endif
  place_all(model, skinning, world);
  // The space's motion felt by the bodies (contract 3): the character's
  // velocity over the step and its change, each turned into the space's axes
  // and scaled there, their sum clamped per axis, back in world axes.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:733-776
  // (the component's velocity from its translation, its acceleration from the last velocity, a drag
  // and an opposed acceleration, bound to the clamp's box, applied to every simulated body)
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:1606-1607
  // Omitted: that node's set of space settings beside these three vectors, whose world alpha is 0
  // by default (disabled, the early return at 414); no rig turns it on, so the space's turning and
  // its other motion never reach the bodies. Its transfer of bone velocities at a start is off by
  // default and no rig asks for it. Its console overrides are not part of the game.
  const bw::math::Vector3f component{world[3], world[7], world[11]};
  bw::math::Vector3f space_push{bw::math::zero_init};
  if (space_ != physics::SecondarySpace::World &&
      (!nearly_zero(parameters_.linear_velocity_scale) ||
       !nearly_zero(parameters_.linear_acceleration_scale))) {
    const bw::math::Vector3f velocity = (component - previous_component_) * (1.0F / seconds);
    const bw::math::Vector3f acceleration = (velocity - previous_velocity_) * (1.0F / seconds);
    previous_velocity_ = velocity;
#if BW_CAPTURE_TRACE
    trace_.velocity = velocity;
    trace_.acceleration = acceleration;
#endif
    // Contract 7: with the option off the velocity is still taken and kept
    // (above), so turning it on pushes by the velocity's change over that
    // drive alone; only the push is left out.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:69-73,733-760
    // Departure: the source also skips the velocity history while the option is off (749); the
    // header's contract 7 says why it is kept here.
    if (component_acceleration_) {
      const bw::math::Quaternion4f& turn = space_place_.rotation;
      bw::math::Vector3f local =
          (turn.unrotate(velocity * -1.0F) * vector_of(parameters_.linear_velocity_scale)) +
          (turn.unrotate(acceleration * -1.0F) * vector_of(parameters_.linear_acceleration_scale));
#if BW_CAPTURE_TRACE
      trace_.space_push = true;
      trace_.local_unclamped = local;
      trace_.push_unclamped = space_place_.rotation.rotate(local);
#endif
      const std::array<float, 3>& clamp = parameters_.applied_acceleration_clamp;
      if (!nearly_zero(clamp)) {
        local = bw::math::Vector3f{std::clamp(local.x, -clamp[0], clamp[0]),
                                   std::clamp(local.y, -clamp[1], clamp[1]),
                                   std::clamp(local.z, -clamp[2], clamp[2])};
      }
      space_push = space_place_.rotation.rotate(local);
#if BW_CAPTURE_TRACE
      trace_.local_clamped = local;
      trace_.push_clamped = space_push;
#endif
    }
  }
  previous_component_ = component;
  for (std::size_t k = 0; k < bodies_.size(); ++k) {
    const Body& body = bodies_[k];
    if (body.kind != static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic)) {
      accelerations_[k] = bw::math::Vector3f{bw::math::zero_init};
      pushes_[k] = SecondaryPush{};
      continue;
    }
    // The uniform external force, a push over the body's mass.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:1453-1462
    bw::math::Vector3f external{bw::math::zero_init};
    if (!nearly_zero(parameters_.external_force)) {
      external = vector_of(parameters_.external_force) * (1.0F / body.mass);
    }
    // The wind as a force on the body: the scene's wind at its position,
    // times the unit scale, its wind scale and its adaption, as a push over
    // its mass.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/Engine/Private/Animation/AnimPhysicsSolver.cpp:878-892
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_AnimDynamics.cpp:1406-1428
    // Omitted: that node's console switch. Its random adaption, drawn from the global stream each
    // update, is the seeded hash of contract 3, so a run is repeated bit for bit.
    bw::math::Vector3f wind_push{bw::math::zero_init};
    if (body.wind && !wind.empty()) {
      const physics::WindParameters& here = wind[k];
      const bw::math::Vector3f velocity =
          here.direction * (here.speed * physics::kWindUnitScale * body.wind_scale);
      if (velocity.length_squared() > 1.0e-12F) {
        const float adaption =
            2.0F * adaption_unit(parameters_.wind_seed, static_cast<std::uint32_t>(k), drives_);
        wind_push = velocity * (adaption / body.mass);
      }
    }
    pushes_[k] = SecondaryPush{space_push, external, wind_push};
    accelerations_[k] = pushes_[k].space + pushes_[k].external + pushes_[k].wind;
  }
  time_ += seconds;
  ++drives_;
#if BW_CAPTURE_TRACE
  trace_.space_from = space_from;
  trace_.space_to = space_place_;
#endif
  // No motor target: each joint's motor holds the animated rest frame.
  return {places_, collider_places_, accelerations_, floor_, {}, space_from, space_place_};
}

physics::SecondaryDrive SecondaryMotion::reset(std::span<const float> model,
                                               std::span<const float> skinning,
                                               std::span<const float, kTransformFloats> world) {
  place_all(model, skinning, world);
  // A reset starts the space's history over: its velocity 0, its last
  // place and translation where the reset finds them. The next drive's
  // acceleration is that drive's velocity over the step, clamped.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:697-699
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:742-756
  // Omitted: the original's bypass of its first update after a reset, which leaves a chain's
  // history unmoved by its head for that update (research/animation/reads/original-exe-chains.md,
  // 2026, lines 349-352); the space push keeps no per-chain history, so the first drive after a
  // reset takes the node's form above, with no bypass.
  previous_component_ = bw::math::Vector3f{world[3], world[7], world[11]};
  previous_velocity_ = bw::math::Vector3f{bw::math::zero_init};
  drives_ = 0U;
  std::fill(accelerations_.begin(), accelerations_.end(), bw::math::Vector3f{bw::math::zero_init});
  std::fill(pushes_.begin(), pushes_.end(), SecondaryPush{});
#if BW_CAPTURE_TRACE
  trace_.first = false;
  trace_.reset = true;
  std::copy(world.begin(), world.end(), trace_.component_current.begin());
  trace_.component_previous = trace_.component_current;
  trace_.control_points_previous = trace_.control_points;
  std::copy(places_.begin(), places_.end(), trace_.places_previous.begin());
  trace_.space_from = trace_.space_to = space_place_;
  trace_.space_push = false;
  trace_.velocity = trace_.acceleration = trace_.local_unclamped = trace_.local_clamped =
      trace_.push_unclamped = trace_.push_clamped = bw::math::Vector3f{bw::math::zero_init};
#endif
  return {places_, collider_places_, accelerations_, floor_};
}

// Contract 7: an option of the instance, kept across reset.
void SecondaryMotion::set_component_acceleration_enabled(bool enabled) noexcept {
  component_acceleration_ = enabled;
}

bool SecondaryMotion::component_acceleration_enabled() const noexcept {
  return component_acceleration_;
}

// Contract 5: each output bone takes its animated transform moved by its
// body's motion away from the place the last drive or reset gave it, so a
// rig at rest leaves every bone as animated.
void SecondaryMotion::output(std::span<const physics::SecondaryBodyState> states,
                             std::span<const float> model,
                             std::span<const float, kTransformFloats> world) {
  const Rows to_model = inverse_of(world);
  std::size_t written = 0;
  for (std::size_t k = 0; k < bodies_.size(); ++k) {
    if (!bodies_[k].output) {
      continue;
    }
    const Rows moved =
        math::compose(rows_of_place(states[k].place), inverse_of(rows_of_place(places_[k])));
    const Rows animated = math::compose(world, at(model, output_bones_[written]));
    const Rows bone = math::compose(to_model, math::compose(moved, animated));
    std::copy(bone.begin(), bone.end(),
              output_model_.begin() + static_cast<std::ptrdiff_t>(written * kTransformFloats));
    ++written;
  }
}

} // namespace bw::animation

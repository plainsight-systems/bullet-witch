#include "bw/animation/controls.hpp"

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/sampling.hpp"
#include "root_frame_math.hpp"
#include "transform_math.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

// Responsibility: the out-of-line part of bw/animation/controls.hpp.
//
// Readings of the header that the code encodes:
//   Model space. A bone's model-space rotation is the product of the local
//   rotations from the root down to it; its model position composes each
//   local transform with its scale, as local_to_model does (pose.hpp,
//   contract 6). Nothing here allocates: model transforms are found by
//   walking up a bone's parents, never stored.
//   The aim. Each listed bone's turn is taken in its parent's model frame
//   as given, so the bones are changed from the end bone up: a bone's
//   ancestors are still as given when it is turned. q_i is q's rotation
//   from identity along the arc by share_i * weight (sampling.hpp's arc
//   blend).
//   The chain. A node's movement in step b is its root node's current
//   position less its previous one after step a, found by walking up its
//   parents. A node's rest place in steps b and f is taken from its
//   parent's position and frame as this step has left them (parents
//   first). A root node's previous position becomes its position before
//   step a, so the output of contract 8 moves it as it moves every node.
//   A collider bit past 31 cannot be set (bound_rig.hpp, contract 4), so a
//   step reads at most 32 colliders of a chain. A capsule's centre and
//   axis are taken through the bone's model transform and then the
//   character's; the floor's height is the character transform's y
//   translation plus its offset. Gravity is turned into world space by the
//   character transform's three-by-three part; the wind is used as given.
//   A vector of zero length gives no direction: a link whose nodes meet, a
//   node on its capsule's segment and a zero wind direction move nothing; a
//   node on its parent takes its rest direction (contract 6g).
//   The output (contract 8). The interpolation factor is the accumulated
//   time over the interval, held within 0 to 1. A root node's output frame
//   is its root frame's rotation after the last step at its output
//   position; every other node's is made from its parent's output frame
//   and the two output positions as step g makes one, its position the
//   output position itself. Nodes that name bones are written in
//   increasing bone order, which is parents first in a skeleton.
namespace bw::animation {
namespace {

using math::Quat;
using math::Rows;
using math::Vec3;

Vec3 vec(std::span<const float, 3> v) noexcept { return Vec3{v[0], v[1], v[2]}; }

// The model-space rotation of `bone` under `pose`: local rotations
// composed from the root down.
Quat model_rotation(const Skeleton& skeleton, std::span<const LocalTransform> pose,
                    std::int32_t bone) noexcept {
  Quat rotation = math::kIdentityQuat;
  for (std::int32_t at = bone; at != kNoParent;
       at = skeleton.parents[static_cast<std::size_t>(at)]) {
    rotation = math::multiply(pose[static_cast<std::size_t>(at)].rotation, rotation);
  }
  return math::normalize(rotation);
}

// The model-space transform of `bone` under `pose`, as local_to_model
// composes it; identity for kNoParent.
Rows model_rows(const Skeleton& skeleton, std::span<const LocalTransform> pose,
                std::int32_t bone) noexcept {
  Rows rows = math::rows_of(math::kIdentityQuat, Vec3{}, Vec3{1.0F, 1.0F, 1.0F});
  for (std::int32_t at = bone; at != kNoParent;
       at = skeleton.parents[static_cast<std::size_t>(at)]) {
    const LocalTransform& t = pose[static_cast<std::size_t>(at)];
    rows = math::compose(math::rows_of(t.rotation, t.translation, t.scale), rows);
  }
  return rows;
}

std::span<const float, kTransformFloats> rows_at(std::span<const float> floats,
                                                 std::size_t index) noexcept {
  return floats.subspan(index * kTransformFloats).first<kTransformFloats>();
}

// sum over k = 1 to octaves of kOctaveWeight^k * sin(clock * frequency *
// kOctaveFrequency^k), over the sum of kOctaveWeight^k.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
float octave_sum(float clock, float frequency, std::uint32_t octaves) noexcept {
  float weight = 1.0F;
  float factor = 1.0F;
  float sum = 0.0F;
  float total = 0.0F;
  for (std::uint32_t k = 1; k <= octaves; ++k) {
    weight *= kOctaveWeight;
    factor *= kOctaveFrequency;
    sum += weight * std::sin(clock * frequency * factor);
    total += weight;
  }
  return sum / total;
}

bool has_parent(const BoundNodeRecord& node) noexcept { return node.parent != kNoRigIndex; }

// The chain-relative index of the node with no parent that `node`
// descends from.
std::uint32_t root_node_of(const BoundRigView& rig, std::uint32_t first, std::uint32_t node) {
  std::uint32_t at = node;
  for (BoundNodeRecord record = rig.node(first + at); has_parent(record);
       record = rig.node(first + at)) {
    at = static_cast<std::uint32_t>(record.parent);
  }
  return at;
}

// A node's direction from its parent and its frame, as step g makes them:
// `direction` the unit direction from the parent, the parent's frame
// turned by the shortest rotation from the rest offset's direction onto
// it, then the node's rest rotation.
Quat node_frame(const BoundNodeRecord& node, const Quat& parent_rotation,
                const Vec3& direction) noexcept {
  const Vec3 rest_direction =
      math::normalize3(math::rotate(parent_rotation, vec(node.rest_offset)));
  return math::normalize(math::multiply(
      math::multiply(math::shortest_rotation(rest_direction, direction), parent_rotation),
      node.rest_rotation));
}

// The unit direction from `from` to `to`, or `otherwise` when they meet.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Vec3 direction_or(const Vec3& from, const Vec3& to, const Vec3& otherwise) noexcept {
  const Vec3 d = math::sub(to, from);
  const float l = math::length(d);
  return l > 0.0F ? math::scale(d, 1.0F / l) : otherwise;
}

// The sine of the angle between `a` and `b`; 1 when either has no length.
float link_sine(const Vec3& a, const Vec3& b) noexcept {
  const float la = math::length(a);
  const float lb = math::length(b);
  if (la == 0.0F || lb == 0.0F) {
    return 1.0F;
  }
  return std::min(1.0F, math::length(math::cross(a, b)) / (la * lb));
}

struct CapsuleWorld {
  Vec3 center{};
  Vec3 axis{};
  float half_length{};
  float radius{};
};

// Step d for one node: each collider its mask enables, in table order,
// puts the node on its surface when it is inside.
// NOLINTBEGIN(bugprone-easily-swappable-parameters)
void apply_colliders(const BoundRigView& rig, const BoundChainRecord& c,
                     std::span<const CapsuleWorld> capsules, std::uint32_t collider_mask,
                     float ground, Vec3& p) noexcept {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  for (std::uint32_t k = 0; k < capsules.size(); ++k) {
    if ((collider_mask & (1U << k)) == 0U) {
      continue;
    }
    const BoundColliderRecord collider = rig.collider(c.first_collider + k);
    if (static_cast<ColliderKind>(collider.kind) == ColliderKind::Floor) {
      const float floor = ground + collider.offset;
      if (p[1] < floor) {
        p[1] = floor;
      }
      continue;
    }
    const CapsuleWorld& capsule = capsules[k];
    const float along = std::clamp(math::dot3(math::sub(p, capsule.center), capsule.axis),
                                   -capsule.half_length, capsule.half_length);
    const Vec3 nearest = math::add(capsule.center, math::scale(capsule.axis, along));
    const Vec3 out = math::sub(p, nearest);
    const float distance = math::length(out);
    if (distance > 0.0F && distance < capsule.radius) {
      p = math::add(nearest, math::scale(out, capsule.radius / distance));
    }
  }
}

void solve_links(const BoundRigView& rig, const BoundChainRecord& c, float h,
                 ChainState& state) noexcept {
  for (std::uint32_t l = 0; l < c.link_count; ++l) {
    const BoundLinkRecord link = rig.link(c.first_link + l);
    const float wa = has_parent(rig.node(c.first_node + link.first)) ? 1.0F : 0.0F;
    const float wb = has_parent(rig.node(c.first_node + link.second)) ? 1.0F : 0.0F;
    if (wa + wb == 0.0F) {
      continue;
    }
    Vec3& a = state.nodes[link.first].current;
    Vec3& b = state.nodes[link.second].current;
    const Vec3 d = math::sub(b, a);
    const float distance = math::length(d);
    if (distance == 0.0F) {
      continue;
    }
    const Vec3 n = math::scale(d, 1.0F / distance);
    const float error = distance - link.rest_length;
    const float alpha = link.compliance / (h * h);
    const float denominator = wa + wb + alpha;
    a = math::add(a, math::scale(n, wa * error / denominator));
    b = math::sub(b, math::scale(n, wb * error / denominator));
  }
}

} // namespace

float advance_aim_weight(float weight, bool has_point, float step, float blend_seconds) noexcept {
  const float target = has_point ? 1.0F : 0.0F;
  if (blend_seconds <= 0.0F) {
    return target;
  }
  const float rate = step / blend_seconds;
  return has_point ? std::min(weight + rate, 1.0F) : std::max(weight - rate, 0.0F);
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_LookAt.cpp:94-145
// Omitted: the look-up axis and the target's interpolation over a time
// (AnimNode_LookAt.cpp:116-130); the game's aim direction is limited and
// slewed by its character controller before it reaches the aim.
std::array<float, 4> aim_rotation(std::span<const float, 3> axis,
                                  std::span<const float, 3> direction,
                                  float clamp_radians) noexcept {
  const Quat q = math::shortest_rotation(vec(axis), vec(direction));
  const Vec3 v{q[0], q[1], q[2]};
  const float sine = math::length(v);
  const float angle = 2.0F * std::atan2(sine, q[3]);
  if (clamp_radians <= 0.0F || angle <= clamp_radians || sine == 0.0F) {
    return q;
  }
  const Vec3 about = math::scale(v, 1.0F / sine);
  const float half = 0.5F * clamp_radians;
  const float s = std::sin(half);
  return math::normalize(Quat{about[0] * s, about[1] * s, about[2] * s, std::cos(half)});
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/
// AnimNode_SkeletalControlBase.cpp:143-201 (a control's result blended with its input in local
// space by its weight). Sharing one rotation over a list of bones follows no source read: it is
// the form of the game's own binding.
void apply_aim(const Skeleton& skeleton, const BoundRigView& rig, std::uint32_t aim,
               std::span<const float, 3> point, float weight,
               std::span<LocalTransform> pose) noexcept {
  if (weight <= kWeightThreshold) {
    return;
  }
  const BoundAimRecord record = rig.aim(aim);
  const auto end = static_cast<std::int32_t>(record.end_bone);
  const Rows end_rows = model_rows(skeleton, pose, end);
  const Vec3 end_position{end_rows[3], end_rows[7], end_rows[11]};
  const Vec3 to = math::sub(vec(point), end_position);
  const float distance = math::length(to);
  if (distance == 0.0F) {
    return;
  }
  const Vec3 d = math::scale(to, 1.0F / distance);
  const Vec3 a =
      math::normalize3(math::rotate(model_rotation(skeleton, pose, end), vec(record.axis)));
  const Quat q = aim_rotation(a, d, record.clamp_radians);
  // From the end bone up, so each bone's parent is still as given.
  for (std::uint32_t k = record.bone_count; k-- > 0;) {
    const BoundAimBoneRecord listed = rig.aim_bone(record.first_bone + k);
    const Quat turn =
        math::arc_blend(math::kIdentityQuat, q, listed.share * weight, kArcBlendMaxCosine);
    const Quat parent = model_rotation(skeleton, pose, skeleton.parents[listed.bone]);
    LocalTransform& local = pose[listed.bone];
    local.rotation = math::normalize(math::multiply(
        math::multiply(math::multiply(math::conjugate(parent), turn), parent), local.rotation));
  }
}

namespace detail {

ChainFrame carried_frame(const std::array<float, 9>& points, const RootCarrier& carrier,
                         std::span<const float> skinning,
                         std::span<const float, kTransformFloats> character_to_world) noexcept {
  std::array<Vec3, 3> carried{};
  for (std::size_t k = 0; k < 3; ++k) {
    const Vec3 point{points[3 * k], points[(3 * k) + 1], points[(3 * k) + 2]};
    for (std::uint32_t i = 0; i < carrier.count; ++i) {
      carried[k] = math::add(
          carried[k], math::scale(math::transform_point(rows_at(skinning, carrier.bones[i]), point),
                                  carrier.weights[i]));
    }
  }
  // The converter mirrors the points in z, so the frame is taken with Z
  // from P1 to P0 and X as (P1 - P0) x (P2 - P0): that keeps it the frame
  // the bone at the point is bound with.
  const Vec3 along = math::sub(carried[1], carried[0]);
  const Vec3 z = math::normalize3(math::sub(carried[0], carried[1]));
  const Vec3 x = math::normalize3(math::cross(along, math::sub(carried[2], carried[0])));
  const Vec3 y = math::cross(z, x);
  ChainFrame frame{};
  frame.rotation = math::normalize(
      math::multiply(math::rotation_of(character_to_world), math::from_axes(x, y, z)));
  frame.position = math::transform_point(character_to_world, carried[0]);
  return frame;
}

} // namespace detail

ChainFrame root_frame(const BoundRigView& rig, std::uint32_t root, std::span<const float> skinning,
                      std::span<const float, kTransformFloats> character_to_world) noexcept {
  const BoundRootRecord record = rig.root(root);
  detail::RootCarrier carrier{};
  carrier.count = record.influence_count;
  for (std::uint32_t i = 0; i < record.influence_count; ++i) {
    const BoundRootInfluenceRecord influence = rig.root_influence(record.first_influence + i);
    carrier.bones[i] = influence.bone;
    carrier.weights[i] = influence.weight;
  }
  return detail::carried_frame(record.points, carrier, skinning, character_to_world);
}

// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/AnimGraphRuntime/Private/
// BoneControllers/AnimNode_AnimDynamics.cpp:1231, 1316-1362, 1406-1431
// Source: 14 CFR 25.341, fetched 2026-11-14, paragraph (a)(2) (the shape of a discrete gust:
// U = (U_ds / 2) * (1 - cos(pi * s / H)) for s from 0 to 2 H)
// Omitted: the per-body random wind factor of AnimNode_AnimDynamics.cpp:1427-1428; the game's
// wind varies by its own two sums.
std::array<float, 3> chain_wind(const BoundChainRecord& chain, const ChainGust& gust,
                                float clock) noexcept {
  const float n = octave_sum(clock, kGustFrequency, kGustOctaves);
  Vec3 direction = vec(chain.idle_wind_direction);
  float strength = chain.idle_wind_strength;
  if (gust.left > 0.0F && gust.duration > 0.0F) {
    // The gust rises from nothing, peaks at half its duration and falls
    // back to nothing.
    constexpr float kTwoPi = 6.2831855F;
    const float phase = kTwoPi * (gust.duration - gust.left) / gust.duration;
    direction = vec(gust.direction);
    // The gust's strength is the wind's speed in metres a second; the
    // chain's gust_scale puts it on the idle wind's scale.
    strength = gust.strength * chain.gust_scale * 0.5F * (1.0F - std::cos(phase));
  }
  const float g = std::max(0.0F, 0.5F * (n + 1.0F) * strength);
  return math::scale(math::normalize3(direction), g);
}

float chain_noise(float clock) noexcept {
  return 0.5F + (0.5F * octave_sum(clock, kNoiseFrequency, kNoiseOctaves));
}

// Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
// Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/
// AnimNode_KawaiiPhysicsSimulation.cpp:878-1190, 1263-1277, 1317-1525
// Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
// Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/
// AnimNode_KawaiiPhysicsCollision.cpp:1201-1227, 1379-1409, 1454-1486, 1546-1594
// Source: vrm-c/vrm-specification, 94e82dd346fa6cf0337c4421728640e5252dd38e,
// specification/VRMC_springBone-1.0/README.md:478-526, 547-588
// Source: vrm-c/vrm-specification, 94e82dd346fa6cf0337c4421728640e5252dd38e,
// specification/VRMC_springBone_limit-1.0/README.md:150-157, 295-302, 405-480
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimPhysicsSolver.cpp:879-893
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/VelocityField.h:228-257
// Source: NVIDIAGameWorks/NvCloth, fetched 2026-11-14, docs/documentation/Solver, "Wind simulation"
// Omitted: the lift term and the triangle's area of both; a chain has no surface, so a link stands
// for the strip of cloth along it and takes the drag by the sine of its angle to the wind.
// Omitted: the pose interpolated per sub-step and the root's movement divided across sub-steps
// (KawaiiPhysicsSimulation.cpp:813, 840-849); at the game's tick an evaluation takes at most one
// step.
// Omitted: the stiffness exponent that rescales the pull to a target frame rate
// (KawaiiPhysicsSimulation.cpp:926-928, 1522-1524); on the fixed path it is 1.
// Omitted: sphere, box and tapered colliders, the world sweep, the bridge and collision dummies,
// the external force objects and the warm-up (KawaiiPhysicsSimulation.cpp:723-752, 951-1023,
// 1086-1145); the game's chain has capsules and a floor and takes a wind.
// Omitted: more than one link iteration before or after the colliders
// (KawaiiPhysicsSimulation.cpp:1069-1083, 1148-1162).
// Omitted: a collider pass after the length. Measured on the player character: it took every node
// out of the colliders and changed nothing that shows (what shows through is the skin between
// bones), while it stretched links up to 15 percent and opened the hem.
void chain_step(const BoundRigView& rig, std::uint32_t chain, const ChainInputs& inputs,
                ChainState& state) noexcept {
  const BoundChainRecord c = rig.chain(chain);
  const float h = c.step_seconds;
  const std::span<const float, kTransformFloats> world = inputs.character_to_world;
  // a. Roots.
  for (std::uint32_t n = 0; n < c.node_count; ++n) {
    const BoundNodeRecord node = rig.node(c.first_node + n);
    if (has_parent(node)) {
      continue;
    }
    const ChainFrame& frame = inputs.roots[static_cast<std::size_t>(node.root)];
    ChainNodeState& s = state.nodes[n];
    s.previous = s.current;
    s.current = frame.position;
    s.rotation = frame.rotation;
  }
  // b. Motion, parents first.
  const float noise = chain_noise(state.clock);
  const float follow = (c.world_damping_noise_slope * noise) + c.world_damping_noise_offset;
  const Vec3 gravity = math::transform_direction(world, vec(c.gravity));
  const Vec3 wind = chain_wind(c, state.gust, state.clock);
  for (std::uint32_t n = 0; n < c.node_count; ++n) {
    const BoundNodeRecord node = rig.node(c.first_node + n);
    if (!has_parent(node)) {
      continue;
    }
    const ChainNodeState& root = state.nodes[root_node_of(rig, c.first_node, n)];
    const Vec3 movement = math::sub(root.current, root.previous);
    Vec3 shift{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
      shift[axis] = movement[axis] * (1.0F - (c.world_damping[axis] * follow));
    }
    ChainNodeState& s = state.nodes[n];
    const Vec3 current = math::add(s.current, shift);
    const Vec3 previous = math::add(s.previous, shift);
    const Vec3 velocity = math::sub(current, previous);
    Vec3 next = math::add(current, math::scale(velocity, 1.0F - node.damping));
    next = math::add(next, math::scale(gravity, h * h));
    const ChainNodeState& parent = state.nodes[static_cast<std::size_t>(node.parent)];
    // The wind as the moving node meets it, pushing with the square of its
    // speed, by the sine of its angle to the node's link (1 when either has
    // no length).
    const Vec3 air = math::sub(wind, math::scale(velocity, 1.0F / h));
    next =
        math::add(next, math::scale(air, kWindGain * math::length(air) * node.wind_scale * h *
                                             link_sine(air, math::sub(current, parent.current))));
    const Vec3 rest =
        math::add(parent.current, math::rotate(parent.rotation, vec(node.rest_offset)));
    next = math::add(next, math::scale(math::sub(rest, next), node.stiffness));
    s.previous = current;
    s.current = next;
  }
  // c. Links.
  solve_links(rig, c, h, state);
  // d. Colliders.
  std::array<CapsuleWorld, 32> capsules{};
  const std::uint32_t tested = std::min<std::uint32_t>(c.collider_count, 32U);
  for (std::uint32_t k = 0; k < tested; ++k) {
    const BoundColliderRecord collider = rig.collider(c.first_collider + k);
    if (static_cast<ColliderKind>(collider.kind) != ColliderKind::Capsule) {
      continue;
    }
    const Rows bone_world =
        math::compose(world, rows_at(inputs.bone_model, static_cast<std::size_t>(collider.bone)));
    capsules[k] =
        CapsuleWorld{math::transform_point(bone_world, vec(collider.center)),
                     math::normalize3(math::transform_direction(bone_world, vec(collider.axis))),
                     collider.half_length, collider.radius};
  }
  const float ground = world[7];
  const std::span<const CapsuleWorld> enabled =
      std::span<const CapsuleWorld>(capsules).first(tested);
  for (std::uint32_t n = 0; n < c.node_count; ++n) {
    const BoundNodeRecord node = rig.node(c.first_node + n);
    if (has_parent(node)) {
      apply_colliders(rig, c, enabled, node.collider_mask, ground, state.nodes[n].current);
    }
  }
  // e. Links again.
  solve_links(rig, c, h, state);
  // f and g. Cone and length, parents first.
  const float cone_cosine = std::cos(c.cone_radians);
  for (std::uint32_t n = 0; n < c.node_count; ++n) {
    const BoundNodeRecord node = rig.node(c.first_node + n);
    if (!has_parent(node)) {
      continue;
    }
    const ChainNodeState& parent = state.nodes[static_cast<std::size_t>(node.parent)];
    ChainNodeState& s = state.nodes[n];
    const Vec3 rest_direction =
        math::normalize3(math::rotate(parent.rotation, vec(node.rest_offset)));
    Vec3 direction = direction_or(parent.current, s.current, rest_direction);
    const float cosine = math::dot3(direction, rest_direction);
    if (cosine < cone_cosine) {
      // Onto the cone about the rest direction, the shortest way: the
      // plane of the two directions keeps the node.
      Vec3 across = math::sub(direction, math::scale(rest_direction, cosine));
      if (math::length(across) == 0.0F) {
        const Quat half_turn =
            math::shortest_rotation(rest_direction, math::scale(rest_direction, -1.0F));
        across = Vec3{half_turn[0], half_turn[1], half_turn[2]};
      }
      across = math::normalize3(across);
      direction = math::add(math::scale(rest_direction, cone_cosine),
                            math::scale(across, std::sin(c.cone_radians)));
    }
    s.current = math::add(parent.current, math::scale(direction, node.rest_length));
    s.rotation = node_frame(node, parent.rotation, direction);
  }
  state.clock += h;
  state.gust.left = std::max(0.0F, state.gust.left - h);
}

// Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
// Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/
// AnimNode_KawaiiPhysicsSimulation.cpp:791-868
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/
// AnimNode_AnimDynamics.cpp:255-260, 459-463, 996-1000 (a reset to the posed positions with no
// motion on the first evaluation and on a teleport request).
// Omitted: the reset when a node is farther from its target than a threshold
// (AnimNode_SpringBone.cpp); the cone and the rest length hold every node within reach of its
// parent.
void evaluate_chain(const BoundRigView& rig, std::uint32_t chain, const ChainInputs& inputs,
                    float seconds, ChainState& state) noexcept {
  const BoundChainRecord c = rig.chain(chain);
  if (state.restart) {
    for (std::uint32_t n = 0; n < c.node_count; ++n) {
      const BoundNodeRecord node = rig.node(c.first_node + n);
      ChainNodeState& s = state.nodes[n];
      if (has_parent(node)) {
        const ChainNodeState& parent = state.nodes[static_cast<std::size_t>(node.parent)];
        s.current = math::add(parent.current, math::rotate(parent.rotation, vec(node.rest_offset)));
        s.rotation = math::normalize(math::multiply(parent.rotation, node.rest_rotation));
      } else {
        const ChainFrame& frame = inputs.roots[static_cast<std::size_t>(node.root)];
        s.current = frame.position;
        s.rotation = frame.rotation;
      }
      s.previous = s.current;
    }
    state.accumulated = 0.0F;
    state.restart = false;
    return;
  }
  const float h = c.step_seconds;
  state.accumulated = std::min(state.accumulated + seconds, h * static_cast<float>(c.max_steps));
  for (std::uint32_t k = 0; k < c.max_steps && state.accumulated >= h; ++k) {
    chain_step(rig, chain, inputs, state);
    state.accumulated -= h;
  }
}

// Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
// Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/
// AnimNode_KawaiiPhysicsSimulation.cpp:1667-1803
void write_chain_pose(const Skeleton& skeleton, const BoundRigView& rig, std::uint32_t chain,
                      const ChainInputs& inputs, const ChainState& state,
                      std::span<LocalTransform> pose) noexcept {
  const BoundChainRecord c = rig.chain(chain);
  const float t = std::clamp(state.accumulated / c.step_seconds, 0.0F, 1.0F);
  const auto output_position = [&](std::uint32_t n) {
    const ChainNodeState& s = state.nodes[n];
    return math::add(s.previous, math::scale(math::sub(s.current, s.previous), t));
  };
  // The steps from node n up to the node with no parent it descends from.
  const auto depth_of = [&](std::uint32_t n) {
    std::uint32_t depth = 0;
    for (BoundNodeRecord at = rig.node(c.first_node + n); has_parent(at);
         at = rig.node(c.first_node + static_cast<std::uint32_t>(at.parent))) {
      ++depth;
    }
    return depth;
  };
  const auto ancestor = [&](std::uint32_t n, std::uint32_t steps) {
    std::uint32_t at = n;
    for (std::uint32_t k = 0; k < steps; ++k) {
      at = static_cast<std::uint32_t>(rig.node(c.first_node + at).parent);
    }
    return at;
  };
  // Contract 8's preconditions: the character's transform is rigid and no
  // bone has a scale of 0, so both have inverses.
  Rows to_character{};
  [[maybe_unused]] const bool character_invertible =
      math::invert(inputs.character_to_world, to_character);
  assert(character_invertible);
  const Quat world_rotation = math::rotation_of(inputs.character_to_world);
  std::int32_t written = -1;
  for (;;) {
    // The node naming the lowest bone above the last one written.
    std::uint32_t chosen = c.node_count;
    for (std::uint32_t n = 0; n < c.node_count; ++n) {
      const std::int32_t bone = rig.node(c.first_node + n).bone;
      if (bone > written &&
          (chosen == c.node_count || bone < rig.node(c.first_node + chosen).bone)) {
        chosen = n;
      }
    }
    if (chosen == c.node_count) {
      break;
    }
    // Its output frame, from the node with no parent down.
    const std::uint32_t depth = depth_of(chosen);
    const std::uint32_t top = ancestor(chosen, depth);
    Quat rotation = state.nodes[top].rotation;
    Vec3 position = output_position(top);
    for (std::uint32_t level = depth; level-- > 0;) {
      const std::uint32_t m = ancestor(chosen, level);
      const BoundNodeRecord node = rig.node(c.first_node + m);
      const Vec3 at = output_position(m);
      const Vec3 rest_direction = math::normalize3(math::rotate(rotation, vec(node.rest_offset)));
      rotation = node_frame(node, rotation, direction_or(position, at, rest_direction));
      position = at;
    }
    const BoundNodeRecord node = rig.node(c.first_node + chosen);
    written = node.bone;
    const Vec3 model_position = math::transform_point(to_character, position);
    const Quat model = math::multiply(math::conjugate(world_rotation), rotation);
    const std::int32_t parent_bone = skeleton.parents[static_cast<std::size_t>(written)];
    Rows parent_inverse{};
    [[maybe_unused]] const bool parent_invertible =
        math::invert(model_rows(skeleton, pose, parent_bone), parent_inverse);
    assert(parent_invertible);
    LocalTransform& local = pose[static_cast<std::size_t>(written)];
    local.translation = math::transform_point(parent_inverse, model_position);
    local.rotation = math::normalize(
        math::multiply(math::conjugate(model_rotation(skeleton, pose, parent_bone)), model));
  }
}

} // namespace bw::animation

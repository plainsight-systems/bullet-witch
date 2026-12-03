#include "bw/animation/controls.hpp"

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/sampling.hpp"
#include "root_frame_math.hpp"
#include "transform_math.hpp"

#include <algorithm>
#include <array>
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

} // namespace bw::animation

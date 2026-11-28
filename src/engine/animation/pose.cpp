#include "bw/animation/pose.hpp"

#include "bw/animation/sampling.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "transform_math.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/animation/pose.hpp.
//
// Model-space transforms are composed as affine matrices, three rows of
// four: a child's is its parent's rows after its own local rows. With unit
// or uniform scale this is the source's transform product; the content's
// bones carry unit scale.
namespace bw::animation {
namespace {

math::Rows local_rows(const LocalTransform& t) noexcept {
  return math::rows_of(t.rotation, t.translation, t.scale);
}

bool scale_zero(const LocalTransform& t) noexcept {
  return t.scale[0] == 0.0F || t.scale[1] == 0.0F || t.scale[2] == 0.0F;
}

std::span<float, kTransformFloats> rows_at(std::span<float> floats, std::size_t bone) noexcept {
  return floats.subspan(bone * kTransformFloats).first<kTransformFloats>();
}

std::span<const float, kTransformFloats> rows_at(std::span<const float> floats,
                                                 std::size_t bone) noexcept {
  return floats.subspan(bone * kTransformFloats).first<kTransformFloats>();
}

void store(const math::Rows& rows, std::span<float, kTransformFloats> out) noexcept {
  for (std::size_t i = 0; i < kTransformFloats; ++i) {
    out[i] = rows[i];
  }
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/SkeletalMesh.cpp:2547-2590
SkeletonFailure make_skeleton(const SkeletonAssetView& asset, Skeleton& out) {
  out = Skeleton{};
  const BindBlock bind = asset.bind_block();
  if (bind != BindBlock::A && bind != BindBlock::B) {
    return {SkeletonError::BindBlockUnknown, 0};
  }
  const std::uint32_t count = asset.bone_count();
  Skeleton built;
  built.names.reserve(count);
  built.parents.reserve(count);
  built.rest.reserve(count);
  built.inverse_bind.assign(std::size_t{count} * kTransformFloats, 0.0F);
  // Each bone's bind transform in model space: block B as stored, or block
  // A composed down from the root, parents first.
  built.bind.assign(std::size_t{count} * kTransformFloats, 0.0F);
  for (std::uint32_t b = 0; b < count; ++b) {
    const BoneRecord record = asset.bone(b);
    built.names.emplace_back(asset.name(b));
    built.parents.push_back(record.parent);
    built.rest.push_back(record.a);
    const LocalTransform& block = bind == BindBlock::B ? record.b : record.a;
    if (scale_zero(block)) {
      return {SkeletonError::BindNotInvertible, b};
    }
    math::Rows bind_rows = local_rows(block);
    if (bind == BindBlock::A && record.parent != kNoParent) {
      bind_rows = math::compose(
          rows_at(std::span<const float>(built.bind), static_cast<std::size_t>(record.parent)),
          bind_rows);
    }
    store(bind_rows, rows_at(std::span<float>(built.bind), b));
    math::Rows inverse{};
    if (!math::invert(bind_rows, inverse)) {
      return {SkeletonError::BindNotInvertible, b};
    }
    store(inverse, rows_at(std::span<float>(built.inverse_bind), b));
  }
  built.control_points.resize(asset.control_point_count());
  for (std::uint32_t c = 0; c < asset.control_point_count(); ++c) {
    const ControlPointRecord record = asset.control_point(c);
    Skeleton::ControlPoint& point = built.control_points[c];
    point.present = record.present != 0U;
    if (!point.present) {
      continue;
    }
    point.points = record.points;
    point.influence_count = record.influence_count;
    for (std::uint32_t i = 0; i < record.influence_count; ++i) {
      const ControlPointInfluenceRecord influence =
          asset.control_point_influence(record.first_influence + i);
      point.bones.at(i) = influence.bone;
      point.weights.at(i) = influence.weight;
    }
  }
  built.names_hash = bone_names_hash(asset);
  out = std::move(built);
  return {SkeletonError::None, 0};
}

std::optional<std::uint32_t> find_bone(const Skeleton& skeleton, std::string_view name) noexcept {
  for (std::uint32_t b = 0; b < skeleton.names.size(); ++b) {
    if (skeleton.names[b] == name) {
      return b;
    }
  }
  return std::nullopt;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:143-215, 364-395
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Core/Public/Math/TransformVectorized.h:1060-1070
void blend_poses(std::span<const std::span<const LocalTransform>> poses,
                 std::span<const float> weights, std::span<LocalTransform> out) noexcept {
  if (poses.size() == 1U && weights[0] == 1.0F) {
    if (poses[0].data() != out.data()) {
      for (std::size_t b = 0; b < out.size(); ++b) {
        out[b] = poses[0][b];
      }
    }
    return;
  }
  for (std::size_t b = 0; b < out.size(); ++b) {
    const math::Quat first = poses[0][b].rotation;
    math::Quat rotation{};
    math::Vec3 translation{};
    math::Vec3 scale{};
    for (std::size_t p = 0; p < poses.size(); ++p) {
      const LocalTransform& t = poses[p][b];
      const float w = weights[p];
      // Every rotation is taken in the hemisphere of the first pose's.
      const float signed_w = math::dot(t.rotation, first) < 0.0F ? -w : w;
      for (std::size_t k = 0; k < 4; ++k) {
        rotation[k] += signed_w * t.rotation[k];
      }
      for (std::size_t k = 0; k < 3; ++k) {
        translation[k] += w * t.translation[k];
        scale[k] += w * t.scale[k];
      }
    }
    // `out` may be one of the poses: every pose's bone b is read above.
    out[b] = LocalTransform{math::normalize(rotation), translation, scale};
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:1263-1330
void apply_additive(std::span<const LocalTransform> delta, float weight,
                    std::span<LocalTransform> pose) noexcept {
  for (std::size_t b = 0; b < pose.size(); ++b) {
    const LocalTransform& d = delta[b];
    LocalTransform& t = pose[b];
    const math::Quat scaled =
        math::arc_blend(math::kIdentityQuat, d.rotation, weight, kArcBlendMaxCosine);
    // The delta acts after the pose's own rotation, in the parent's frame.
    t.rotation = math::normalize(math::multiply(scaled, t.rotation));
    for (std::size_t k = 0; k < 3; ++k) {
      t.translation[k] += weight * d.translation[k];
      t.scale[k] *= 1.0F + (weight * (d.scale[k] - 1.0F));
    }
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:2421-2466
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Public/AnimNodes/AnimNode_LayeredBoneBlend.h:117-127
void apply_override(std::span<const LocalTransform> layer, std::span<const float> mask,
                    float weight, std::span<LocalTransform> pose) noexcept {
  for (std::size_t b = 0; b < pose.size(); ++b) {
    const float f = weight * mask[b];
    if (f <= kWeightThreshold) {
      continue;
    }
    if (f >= 1.0F) {
      pose[b] = layer[b];
      continue;
    }
    LocalTransform& t = pose[b];
    const LocalTransform& l = layer[b];
    t.rotation = math::arc_blend(t.rotation, l.rotation, f, kArcBlendMaxCosine);
    for (std::size_t k = 0; k < 3; ++k) {
      t.translation[k] += f * (l.translation[k] - t.translation[k]);
      t.scale[k] += f * (l.scale[k] - t.scale[k]);
    }
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/SkinnedAsset.cpp:460-540
// Omitted: the required-bones subset of SkinnedAsset.cpp and
// SkeletalMeshComponent.cpp:2198-2277; the game's meshes have one detail
// level, so every bone is required.
void local_to_model(const Skeleton& skeleton, std::span<const LocalTransform> pose,
                    std::span<float> model) noexcept {
  for (std::size_t b = 0; b < skeleton.parents.size(); ++b) {
    math::Rows rows = local_rows(pose[b]);
    const std::int32_t parent = skeleton.parents[b];
    if (parent != kNoParent) {
      rows = math::compose(rows_at(std::span<const float>(model), static_cast<std::size_t>(parent)),
                           rows);
    }
    store(rows, rows_at(model, b));
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/SkeletalRender.cpp:384-540
void skinning_transforms(const Skeleton& skeleton, std::span<const float> model,
                         std::span<float> out) noexcept {
  const std::span<const float> inverse(skeleton.inverse_bind);
  for (std::size_t b = 0; b < skeleton.parents.size(); ++b) {
    store(math::compose(rows_at(model, b), rows_at(inverse, b)), rows_at(out, b));
  }
}

} // namespace bw::animation

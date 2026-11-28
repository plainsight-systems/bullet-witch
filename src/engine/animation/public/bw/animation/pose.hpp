#ifndef BW_ANIMATION_POSE_HPP
#define BW_ANIMATION_POSE_HPP

#include "bw/animation/skeleton_asset.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: a skeleton as animation holds it, a pose, and the pure
// operations on poses (docs/architecture/animation.md, invariants 7, 11
// and 12 and the Publish row): the weighted blend, the additive and the
// override application, local to model space, and the skinning transforms.
// Nothing here keeps state, reads a clock or touches a device.
//
// A pose is one LocalTransform per bone in skeleton order, parents before
// children. Rotations are unit quaternions x y z w. A model-space or
// skinning transform is kTransformFloats floats, three rows of four, row r
// at floats 4r to 4r + 3: a position p becomes (dot(row0, (p, 1)),
// dot(row1, (p, 1)), dot(row2, (p, 1))).
//
// Contract.
//   1. make_skeleton(asset, out) copies the bone names and parents, takes
//      each bone's local rest transform from block A as stored, and
//      composes each bone's inverse bind once: when the asset's bind block
//      is B, the inverse of block B read as the bone's model-space bind
//      transform; when it is A, the inverse of block A composed down from
//      the root, parents first. BindBlockUnknown when the asset states
//      neither, and BindNotInvertible, index the bone, when a bind
//      transform has a zero scale; `out` is then empty. Nothing guesses a
//      bind pose. It also keeps each bone's bind transform in model space,
//      the asset's control points as the asset states them, and the hash
//      of the bone names (skeleton_asset.hpp, bone_names_hash): what a
//      rig is bound against (bound_rig.hpp) and what a clip is checked
//      against (player.hpp).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/SkeletalMesh.cpp:2547-2590
//      Omitted: the editor's retargeting base pose and virtual bones of the
//      reference skeleton; the content has neither.
//   2. find_bone(skeleton, name) is the position of the bone of that
//      name, bytewise, or no value.
//   3. blend_poses(poses, weights, out): for each bone, translation and
//      scale are the sums of weight times value; the rotation is the sum
//      of weight times each pose's rotation with its sign flipped where
//      its dot product with the first pose's rotation is negative, then
//      normalized once. One pose at weight 1 is copied. Preconditions:
//      poses.size() equals weights.size() and is at least 1; every pose
//      and `out` hold the same number of bones; `out` may be one of the
//      poses.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:143-215, 364-395
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Core/Public/Math/TransformVectorized.h:1060-1070
//      Omitted: the per-bone blend weights and the mesh-space rotation blend
//      of AnimationRuntime.cpp:1992-2335; no layer of the game's characters
//      blends in mesh space.
//   4. apply_additive(delta, weight, pose) applies a pose of deltas to
//      `pose` in place: translation plus weight times the delta's;
//      rotation multiplied by the delta's rotation taken from identity
//      toward it by `weight` along the shorter arc and normalized, the
//      delta applied after the pose's own rotation, in the parent's frame;
//      scale times (1 + weight * (delta scale - 1)). A delta of identity
//      rotation, zero translation and unit scale changes nothing at any
//      weight.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:1263-1330
//      Departs from that function in one step: it scales the delta's
//      rotation by blending linearly from identity and normalizing; here
//      it is taken along the arc, the one rotation blend of this module
//      (sampling.hpp, the arc blend rule), which the game's own key
//      interpolation uses.
//      Omitted: ConvertTransformToAdditive (AnimationRuntime.cpp: 1109-1119)
//      and the reference pose types of AnimSequence.cpp: 1925-1975. The
//      content's additive clips are stored as deltas and nothing subtracts a
//      reference pose when one plays.
//   5. apply_override(layer, mask, weight, pose) blends `pose` toward
//      `layer` in place, in local space, bone by bone, by weight times
//      the bone's mask weight: a bone whose product is at or under
//      kWeightThreshold keeps the pose beneath; a bone whose product is 1
//      or more takes the layer's transform; between, translation and scale
//      move linearly and the rotation along the shorter arc, normalized.
//      Precondition: mask holds one weight per bone.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:2421-2466
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/AnimGraphRuntime/Public/AnimNodes/AnimNode_LayeredBoneBlend.h:117-127
//   6. local_to_model(skeleton, pose, model) writes each bone's
//      model-space transform, parents before children: a root's is its
//      local transform, a child's its local transform under its parent's
//      model transform. skinning_transforms(skeleton, model, out) writes
//      model space times inverse bind per bone, in skeleton order: the
//      floats the geometry feed uploads.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/SkinnedAsset.cpp:460-540
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/SkeletalRender.cpp:384-540
//      Omitted: the required-bones subset of SkinnedAsset.cpp and
//      SkeletalMeshComponent.cpp:2198-2277; the game's meshes have one
//      detail level, so every bone is required.
//
// Core guidelines read: I.1, Con.5, F.20, R.14, C.131 (a pose is plain
// data), E.27. Performance guidelines read: CDSA.26 (bones stored
// parents first, one forward loop), CACHE.3 (contiguous arrays), MEM.9
// (the operations allocate nothing).
namespace bw::animation {
using LocalTransform = BoneTransformRecord;

inline constexpr std::uint32_t kTransformFloats = 12;
// A weight at or under this is no weight (animation.md, invariants 10 and
// 12).
inline constexpr float kWeightThreshold = 0.00001F;

[[nodiscard]] constexpr LocalTransform identity_transform() noexcept {
  return LocalTransform{{0.0F, 0.0F, 0.0F, 1.0F}, {0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}};
}

struct Skeleton {
  std::vector<std::string> names{};
  // kNoParent for the root.
  std::vector<std::int32_t> parents{};
  std::vector<LocalTransform> rest{};
  // kTransformFloats per bone.
  std::vector<float> inverse_bind{};
  // Each bone's bind transform in model space, kTransformFloats per bone.
  std::vector<float> bind{};
  // The model's control points, by index; an absent one has no influence.
  struct ControlPoint {
    bool present{};
    std::array<float, 9> points{};
    std::array<std::uint32_t, kMaxControlPointInfluences> bones{};
    std::array<float, kMaxControlPointInfluences> weights{};
    std::uint32_t influence_count{};
  };
  std::vector<ControlPoint> control_points{};
  std::uint64_t names_hash{};
  [[nodiscard]] std::uint32_t bone_count() const noexcept {
    return static_cast<std::uint32_t>(parents.size());
  }
};

enum class SkeletonError : std::uint8_t {
  None,
  BindBlockUnknown,
  BindNotInvertible,
};

struct SkeletonFailure {
  SkeletonError error{SkeletonError::None};
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == SkeletonError::None; }
};

// Precondition: `asset` came from a decode_skeleton_asset that returned
// None.
[[nodiscard]] SkeletonFailure make_skeleton(const SkeletonAssetView& asset, Skeleton& out);

[[nodiscard]] std::optional<std::uint32_t> find_bone(const Skeleton& skeleton,
                                                     std::string_view name) noexcept;

void blend_poses(std::span<const std::span<const LocalTransform>> poses,
                 std::span<const float> weights, std::span<LocalTransform> out) noexcept;

void apply_additive(std::span<const LocalTransform> delta, float weight,
                    std::span<LocalTransform> pose) noexcept;

void apply_override(std::span<const LocalTransform> layer, std::span<const float> mask,
                    float weight, std::span<LocalTransform> pose) noexcept;

// Preconditions of the two: pose holds bone_count transforms; model and
// out hold bone_count * kTransformFloats floats.
void local_to_model(const Skeleton& skeleton, std::span<const LocalTransform> pose,
                    std::span<float> model) noexcept;
void skinning_transforms(const Skeleton& skeleton, std::span<const float> model,
                         std::span<float> out) noexcept;

} // namespace bw::animation

#endif

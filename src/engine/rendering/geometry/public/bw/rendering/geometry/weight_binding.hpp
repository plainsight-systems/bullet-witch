#ifndef BW_RENDERING_GEOMETRY_WEIGHT_BINDING_HPP
#define BW_RENDERING_GEOMETRY_WEIGHT_BINDING_HPP

#include "bw/rendering/geometry/deformation_shaders.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

// Responsibility: the binding of animation's weight tracks to one group's
// shape targets (docs/architecture/geometry.md, invariants 5 and 6): which
// targets are active, their clamped weights, and whether they differ from
// the group's last dispatch. Pure: no device, no state.
//
// Contract.
//   1. bind_shape_weights(targets, track_names, track_values, max_weight)
//      gives, for target t of the group, the value of the first track whose
//      name equals the target's name, bytewise, and 0 when there is none.
//      A track that names no target is ignored. A target is active when
//      the absolute value of that number is above kShapeActiveThreshold;
//      an active weight is clamped to [-max_weight, max_weight]; an
//      inactive target's weight is 0 and its bit in `active` is clear.
//      Preconditions: targets.size() is at most kMaxShapeTargets;
//      track_names.size() equals track_values.size(); max_weight is above
//      0.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:2763-2842
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/SkeletalRender.cpp:24-46
//   2. shape_weights_differ(a, b) is true when the active sets differ or
//      an active target's weights differ by kShapeActiveThreshold or more.
//      The shape dispatch of a group runs when this is true of the frame's
//      binding and that of the group's last dispatch.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/SkeletalRenderGPUSkin.cpp:134-140, 863, 3141
//      Omitted: the two other causes of a dispatch at
//      SkeletalRenderGPUSkin.cpp:858-865, external morph weights and a
//      change of detail level; nothing in the tree gives a mesh weights
//      from outside its clips, and the game's meshes have one level.
//
// Core guidelines read: I.1, Con.5, F.20, R.14 (spans, never pointer and
// count). Performance guidelines read: MEM.9 (a fixed array per group; no
// allocation per frame).
namespace bw::geometry {
inline constexpr float kShapeActiveThreshold = 0.00000001F;
// The settings' maximum shape weight unless a caller sets another.
inline constexpr float kDefaultMaxShapeWeight = 5.0F;

struct ShapeWeights {
  std::array<float, kMaxShapeTargets> weights{};
  // Bit t set when target t is active.
  std::uint32_t active{};
  [[nodiscard]] friend constexpr bool operator==(const ShapeWeights&,
                                                 const ShapeWeights&) noexcept = default;
};

[[nodiscard]] ShapeWeights bind_shape_weights(std::span<const std::string_view> targets,
                                              std::span<const std::string_view> track_names,
                                              std::span<const float> track_values,
                                              float max_weight) noexcept;

[[nodiscard]] bool shape_weights_differ(const ShapeWeights& a, const ShapeWeights& b) noexcept;

} // namespace bw::geometry

#endif

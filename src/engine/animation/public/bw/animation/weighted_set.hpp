#ifndef BW_ANIMATION_WEIGHTED_SET_HPP
#define BW_ANIMATION_WEIGHTED_SET_HPP

#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/pose.hpp"

#include <array>
#include <cstdint>
#include <span>

// Responsibility: the lookup of a weighted set (docs/architecture/
// animation.md, invariant 10 and "Weighted sets"): which samples a
// coordinate falls among and at what weights, and the set's length from
// its clips' lengths. Pure.
//
// Contract.
//   1. lookup_set(set, coordinate): the coordinate is brought into the
//      axis's range, wrapped modulo the range's width on a wrapped axis
//      and clamped otherwise. A coordinate below the first sample's or
//      above the last's gives that end sample alone, at weight 1. On the
//      segment that holds it, between
//      samples a and b with f = (c - c_a) / (c_b - c_a), the weights are
//      1 - f for a and f for b; where two samples share a coordinate the
//      later segment answers. A weight at or under kWeightThreshold is
//      dropped; samples naming one clip are merged into the earlier with
//      their weights added; what is left is normalized to sum to one and
//      given heaviest first, the earlier sample first among equals. A set
//      of one sample gives it at weight 1. count is 1 or 2.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:1360-1492, 2097-2147,
//      2904-2980
//      Omitted: the cached segment index the search starts from
//      (BlendSpace.cpp:552, 2904-2980); a set has a handful of samples and
//      the lookup keeps no state.
//   2. set_length(clip_seconds, weights) is the inverse of the sum of
//      weight over length across the looked-up clips, in seconds, and 0
//      when that sum is 0. A set holds one normalized time, advanced
//      against this length, and each clip is sampled at that time times
//      its own length.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:539-542, 593, 753-755,
//      860-861, 2035-2094
//
// Core guidelines read: I.1, Con.5, F.20. Performance guidelines read:
// MEM.9.
namespace bw::animation {

inline constexpr std::uint32_t kMaxSetWeights = 2;

struct SetWeights {
  // Sample indices of the set and their weights; `count` are meaningful.
  std::array<std::uint32_t, kMaxSetWeights> samples{};
  std::array<float, kMaxSetWeights> weights{};
  std::uint32_t count{};
};

// Precondition: `set` came from a decode_clip_set_asset that returned
// None; coordinate is finite.
[[nodiscard]] SetWeights lookup_set(const ClipSetAssetView& set, float coordinate) noexcept;

// Precondition: the spans have one size; every length is above 0.
[[nodiscard]] float set_length(std::span<const float> clip_seconds,
                               std::span<const float> weights) noexcept;

} // namespace bw::animation

#endif

#include "bw/animation/weighted_set.hpp"

#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/pose.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>

// Responsibility: the out-of-line part of bw/animation/weighted_set.hpp.
//
// The set's segments join neighbouring samples in coordinate order
// (clip_set_asset.hpp, rule 4), so the segment that holds a coordinate is
// found by walking them; a set has a handful of samples and nothing is
// cached between lookups.
namespace bw::animation {
namespace {

// The coordinate brought into the axis's range (contract 1).
float into_range(const ClipSetAxisRecord& axis, float coordinate) noexcept {
  if (axis.wrap == 0U) {
    return coordinate < axis.minimum   ? axis.minimum
           : coordinate > axis.maximum ? axis.maximum
                                       : coordinate;
  }
  const float width = axis.maximum - axis.minimum;
  float offset = std::fmod(coordinate - axis.minimum, width);
  if (offset < 0.0F) {
    offset += width;
  }
  return axis.minimum + offset;
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:1360-1492, 2097-2147, 2904-2980
// Omitted: the cached segment index the search starts from
// (BlendSpace.cpp:552, 2904-2980); the lookup keeps no state.
SetWeights lookup_set(const ClipSetAssetView& set, float coordinate) noexcept {
  SetWeights out{};
  const std::uint32_t count = set.sample_count();
  const float c = into_range(set.header().axis, coordinate);
  const std::uint32_t last = count - 1U;
  if (count == 1U || c >= set.sample(last).coordinate) {
    // At or past the last sample, which answers before an earlier one at
    // the same coordinate.
    out.samples[0] = count == 1U ? 0U : last;
    out.weights[0] = 1.0F;
    out.count = 1;
    return out;
  }
  if (c < set.sample(0).coordinate) {
    out.samples[0] = 0;
    out.weights[0] = 1.0F;
    out.count = 1;
    return out;
  }
  // The last segment of non-zero width that holds c: where two samples
  // share a coordinate, the later segment answers.
  std::uint32_t a = 0;
  std::uint32_t b = 1;
  float f = 0.0F;
  for (std::uint32_t s = 0; s < set.header().segment_count; ++s) {
    const ClipSetSegmentRecord segment = set.segment(s);
    const float ca = set.sample(segment.first).coordinate;
    const float cb = set.sample(segment.second).coordinate;
    if (cb > ca && c >= ca && c <= cb) {
      a = segment.first;
      b = segment.second;
      f = (c - ca) / (cb - ca);
    }
  }
  std::array<std::uint32_t, kMaxSetWeights> samples{a, b};
  std::array<float, kMaxSetWeights> weights{1.0F - f, f};
  std::uint32_t kept = 0;
  for (std::uint32_t k = 0; k < kMaxSetWeights; ++k) {
    if (weights[k] <= kWeightThreshold) {
      continue;
    }
    // Samples naming one clip are merged into the earlier.
    if (kept == 1U && set.clip_id(out.samples[0]) == set.clip_id(samples[k])) {
      out.weights[0] += weights[k];
      continue;
    }
    out.samples[kept] = samples[k];
    out.weights[kept] = weights[k];
    ++kept;
  }
  out.count = kept;
  float sum = 0.0F;
  for (std::uint32_t k = 0; k < kept; ++k) {
    sum += out.weights[k];
  }
  for (std::uint32_t k = 0; k < kept; ++k) {
    out.weights[k] /= sum;
  }
  // Heaviest first, the earlier sample first among equals.
  if (kept == 2U && out.weights[1] > out.weights[0]) {
    std::swap(out.samples[0], out.samples[1]);
    std::swap(out.weights[0], out.weights[1]);
  }
  return out;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:539-542, 593, 753-755, 860-861,
// 2035-2094
float set_length(std::span<const float> clip_seconds, std::span<const float> weights) noexcept {
  float sum = 0.0F;
  for (std::size_t k = 0; k < clip_seconds.size(); ++k) {
    sum += weights[k] / clip_seconds[k];
  }
  return sum > 0.0F ? 1.0F / sum : 0.0F;
}

} // namespace bw::animation

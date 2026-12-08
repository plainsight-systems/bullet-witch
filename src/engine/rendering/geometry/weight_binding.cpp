#include "bw/rendering/geometry/weight_binding.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// Responsibility: the out-of-line part of
// bw/rendering/geometry/weight_binding.hpp: the binding of weight tracks to
// one group's targets and the comparison that decides a shape dispatch.
namespace bw::geometry {

ShapeWeights bind_shape_weights(std::span<const std::string_view> targets,
                                std::span<const std::string_view> track_names,
                                std::span<const float> track_values, float max_weight) noexcept {
  ShapeWeights out{};
  const std::size_t count = std::min<std::size_t>(targets.size(), kMaxShapeTargets);
  for (std::size_t t = 0; t < count; ++t) {
    float value = 0.0F;
    for (std::size_t k = 0; k < track_names.size(); ++k) {
      if (track_names[k] == targets[t]) {
        value = track_values[k];
        break;
      }
    }
    if (std::fabs(value) > kShapeActiveThreshold) {
      out.weights[t] = std::clamp(value, -max_weight, max_weight);
      out.active |= 1U << static_cast<std::uint32_t>(t);
    }
  }
  return out;
}

bool shape_weights_differ(const ShapeWeights& a, const ShapeWeights& b) noexcept {
  if (a.active != b.active) {
    return true;
  }
  for (std::uint32_t t = 0; t < kMaxShapeTargets; ++t) {
    if ((a.active & (1U << t)) != 0U &&
        std::fabs(a.weights[t] - b.weights[t]) >= kShapeActiveThreshold) {
      return true;
    }
  }
  return false;
}

} // namespace bw::geometry

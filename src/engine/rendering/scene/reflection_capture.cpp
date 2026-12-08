// Which reflection capture a point takes (bw/rendering/scene/reflection_capture.hpp).
#include "bw/rendering/scene/reflection_capture.hpp"

#include <cmath>
#include <cstddef>
#include <optional>
#include <span>

namespace bw::scene {
namespace {

float dot(const math::Vector3f& a, const math::Vector3f& b) noexcept {
  return (a.x * b.x) + (a.y * b.y) + (a.z * b.z);
}

} // namespace

bool capture_holds(const CaptureVolume& capture, const math::Vector3f& point) noexcept {
  const math::Vector3f offset{point.x - capture.centre.x, point.y - capture.centre.y,
                              point.z - capture.centre.z};
  if (capture.shape == CaptureShape::Sphere) {
    return std::sqrt(dot(offset, offset)) < capture.extent.x;
  }
  return std::fabs(dot(offset, capture.axes[0])) <= capture.extent.x &&
         std::fabs(dot(offset, capture.axes[1])) <= capture.extent.y &&
         std::fabs(dot(offset, capture.axes[2])) <= capture.extent.z;
}

std::optional<std::uint32_t> capture_at(std::span<const CaptureVolume> captures,
                                        const math::Vector3f& point) noexcept {
  for (std::size_t i = 0; i < captures.size(); ++i) {
    if (capture_holds(captures[i], point)) {
      return static_cast<std::uint32_t>(i);
    }
  }
  return std::nullopt;
}

} // namespace bw::scene

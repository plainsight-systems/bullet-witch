#include "bw/content_converter/control_point_reader.hpp"

#include "bytes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Responsibility: the out-of-line part of
// bw/content_converter/control_point_reader.hpp.
//
// Readings of the header that the code encodes:
//   Control points are read in index order and the first failure is
//   named. A record shorter than its three words, or whose offset table
//   runs past its end, is Truncated with index 0. Word 1 is not read.
namespace bw::content_converter {

namespace {

constexpr std::array<char, 4> kMagic{'_', 'C', 'P', 'B'};
constexpr std::size_t kTableAt = 12;
constexpr std::uint32_t kPointCount = 3;
constexpr std::uint32_t kMaxInfluences = 3;
constexpr std::size_t kPointFloats = 9;

} // namespace

ControlPointFailure read_control_points(std::span<const std::byte> payload,
                                        std::vector<ControlPointData>& out) {
  using E = ControlPointError;
  out.clear();
  if (payload.size() < 4U || bytes::tag(payload, 0) != kMagic) {
    return {E::BadMagic, 0};
  }
  if (payload.size() < kTableAt) {
    return {E::Truncated, 0};
  }
  const std::uint32_t count = bytes::u32(payload, 8);
  if (!bytes::within(kTableAt, std::uint64_t{count} * 4U, payload.size())) {
    return {E::Truncated, 0};
  }
  out.resize(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::uint32_t at = bytes::u32(payload, kTableAt + (std::size_t{i} * 4U));
    if (at == 0U) {
      continue;
    }
    if (!bytes::within(at, 8U + (kPointFloats * 4U), payload.size())) {
      return {E::Truncated, i};
    }
    if (bytes::u32(payload, at) != kPointCount) {
      return {E::PointCountUnsupported, i};
    }
    const std::uint32_t bones = bytes::u32(payload, at + 4U);
    if (bones == 0U || bones > kMaxInfluences) {
      return {E::InfluenceCountInvalid, i};
    }
    const std::size_t influences = at + 8U + (kPointFloats * 4U);
    if (!bytes::within(influences, std::uint64_t{bones} * 8U, payload.size())) {
      return {E::Truncated, i};
    }
    ControlPointData& point = out[i];
    point.present = true;
    for (std::size_t f = 0; f < kPointFloats; ++f) {
      point.points[f] = bytes::f32(payload, at + 8U + (f * 4U));
    }
    // Each point's z negated: the engine's space (conversion.hpp, "Space").
    for (std::size_t z = 2; z < kPointFloats; z += 3U) {
      point.points[z] = -point.points[z];
    }
    for (std::uint32_t b = 0; b < bones; ++b) {
      point.bones.push_back(bytes::u32(payload, influences + (std::size_t{b} * 4U)));
      point.weights.push_back(
          bytes::f32(payload, influences + (std::size_t{bones} * 4U) + (std::size_t{b} * 4U)));
    }
  }
  return {};
}

} // namespace bw::content_converter

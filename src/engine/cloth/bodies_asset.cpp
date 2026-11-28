#include "bw/cloth/bodies_asset.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

// Responsibility: the out-of-line part of bw/cloth/bodies_asset.hpp: the
// payload decoder and the view's record reads.
//
// Readings of the header that the checks encode:
//   The checks run in BodiesAssetError order, each a pass over every body,
//   collider vertex or collider triangle before the next runs; the three
//   sections are checked for alignment, then for bounds, in table order. Records are copied out of
//   the bytes; nothing is read before the bytes it lives in are known to be within the payload. A
//   unit vector is one whose length is within 0.0001 of 1, so an axis with a word that is not
//   finite is not one. A value that is not a number breaks every rule that bounds it.
namespace bw::cloth {

namespace {

constexpr std::uint64_t kAlignment = 16;
constexpr float kTolerance = 0.0001F;

BodyRecord read_body(std::span<const std::byte> payload, const BodiesPayloadHeader& h,
                     std::uint32_t index) noexcept {
  BodyRecord record{};
  std::memcpy(&record,
              payload.data() + h.bodies_offset +
                  (static_cast<std::uint64_t>(index) * sizeof(BodyRecord)),
              sizeof(BodyRecord));
  return record;
}

template <typename Record>
Record read_record(std::span<const std::byte> payload, std::uint32_t offset,
                   std::uint32_t index) noexcept {
  Record record{};
  std::memcpy(&record,
              payload.data() + offset + (static_cast<std::uint64_t>(index) * sizeof(Record)),
              sizeof(Record));
  return record;
}

bool finite(const std::array<float, 3>& v) noexcept {
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

bool unit(const std::array<float, 3>& v) noexcept {
  const float length = std::sqrt((v[0] * v[0]) + (v[1] * v[1]) + (v[2] * v[2]));
  return std::fabs(length - 1.0F) <= kTolerance;
}

} // namespace

BodyRecord BodiesAssetView::body(std::uint32_t index) const noexcept {
  return read_body(payload_, header_, index);
}

ColliderVertexRecord BodiesAssetView::collider_vertex(std::uint32_t index) const noexcept {
  return read_record<ColliderVertexRecord>(payload_, header_.collider_vertices_offset, index);
}

ColliderTriangleRecord BodiesAssetView::collider_triangle(std::uint32_t index) const noexcept {
  return read_record<ColliderTriangleRecord>(payload_, header_.collider_triangles_offset, index);
}

BodiesAssetFailure decode_bodies_asset(std::span<const std::byte> payload,
                                       BodiesAssetView& view) noexcept {
  using E = BodiesAssetError;
  const std::uint64_t size = payload.size();
  if (size < sizeof(BodiesPayloadHeader)) {
    return {E::HeaderTruncated, 0};
  }
  BodiesPayloadHeader h{};
  std::memcpy(&h, payload.data(), sizeof(h));
  struct Section {
    std::uint32_t offset;
    std::uint64_t bytes;
  };
  const std::array<Section, 3> sections{
      Section{h.bodies_offset, static_cast<std::uint64_t>(h.body_count) * sizeof(BodyRecord)},
      Section{h.collider_vertices_offset,
              static_cast<std::uint64_t>(h.collider_vertex_count) * sizeof(ColliderVertexRecord)},
      Section{h.collider_triangles_offset, static_cast<std::uint64_t>(h.collider_triangle_count) *
                                               sizeof(ColliderTriangleRecord)}};
  for (const Section& section : sections) {
    if (section.offset % kAlignment != 0U) {
      return {E::SectionMisaligned, 0};
    }
  }
  for (const Section& section : sections) {
    if (section.offset > size || section.bytes > size - section.offset) {
      return {E::SectionOutOfBounds, 0};
    }
  }
  if (h.body_count == 0U) {
    return {E::NoBodies, 0};
  }
  for (std::uint32_t i = 0; i < h.body_count; ++i) {
    if (!unit(read_body(payload, h, i).axis)) {
      return {E::AxisNotUnit, i};
    }
  }
  for (std::uint32_t i = 0; i < h.body_count; ++i) {
    const float radius = read_body(payload, h, i).radius;
    if (!std::isfinite(radius) || !(radius > 0.0F)) {
      return {E::RadiusInvalid, i};
    }
  }
  for (std::uint32_t i = 0; i < h.body_count; ++i) {
    const float length = read_body(payload, h, i).length;
    if (!std::isfinite(length) || !(length >= 0.0F)) {
      return {E::LengthInvalid, i};
    }
  }
  for (std::uint32_t i = 0; i < h.body_count; ++i) {
    const std::array<float, 3> centre = read_body(payload, h, i).centre;
    if (!std::isfinite(centre[0]) || !std::isfinite(centre[1]) || !std::isfinite(centre[2])) {
      return {E::CentreInvalid, i};
    }
  }
  const auto vertex = [&](std::uint32_t i) {
    return read_record<ColliderVertexRecord>(payload, h.collider_vertices_offset, i);
  };
  const auto triangle = [&](std::uint32_t i) {
    return read_record<ColliderTriangleRecord>(payload, h.collider_triangles_offset, i);
  };
  for (std::uint32_t i = 0; i < h.collider_vertex_count; ++i) {
    if (!finite(vertex(i).bind_position)) {
      return {E::ColliderPositionInvalid, i};
    }
  }
  for (std::uint32_t i = 0; i < h.collider_vertex_count; ++i) {
    float sum = 0.0F;
    bool valid = true;
    for (const float w : vertex(i).weights) {
      valid = valid && std::isfinite(w) && w >= 0.0F;
      sum += w;
    }
    if (!valid || !(std::fabs(sum - 1.0F) <= kTolerance)) {
      return {E::ColliderWeightsInvalid, i};
    }
  }
  for (std::uint32_t i = 0; i < h.collider_triangle_count; ++i) {
    for (const std::uint32_t v : triangle(i).vertices) {
      if (v >= h.collider_vertex_count) {
        return {E::ColliderIndexOutOfRange, i};
      }
    }
  }
  for (std::uint32_t i = 0; i < h.collider_triangle_count; ++i) {
    const auto [a, b, c] = triangle(i).vertices;
    if (a == b || b == c || a == c) {
      return {E::ColliderTriangleDegenerate, i};
    }
    const std::array<float, 3> pa = vertex(a).bind_position;
    const std::array<float, 3> pb = vertex(b).bind_position;
    const std::array<float, 3> pc = vertex(c).bind_position;
    const std::array<float, 3> u{pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
    const std::array<float, 3> w{pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
    const std::array<float, 3> n{(u[1] * w[2]) - (u[2] * w[1]), (u[2] * w[0]) - (u[0] * w[2]),
                                 (u[0] * w[1]) - (u[1] * w[0])};
    if (!(((n[0] * n[0]) + (n[1] * n[1]) + (n[2] * n[2])) > 0.0F)) {
      return {E::ColliderTriangleDegenerate, i};
    }
  }
  view.payload_ = payload;
  view.header_ = h;
  return {E::None, 0};
}

} // namespace bw::cloth

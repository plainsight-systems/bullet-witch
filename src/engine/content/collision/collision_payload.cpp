// The collision payload's decoder and its view's accessors
// (bw/content/collision_payload.hpp).
#include "bw/content/collision_payload.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

namespace bw::content {
namespace {

constexpr std::uint64_t kSectionAlignment = 16;
constexpr std::uint64_t kPositionBytes = 3U * sizeof(float);
constexpr std::uint64_t kIndexBytes = sizeof(std::uint32_t);

CollisionPayloadFailure failure(CollisionPayloadError error, std::uint32_t part = 0) {
  return CollisionPayloadFailure{error, part};
}

// A range [first, first + count) inside [0, total), in 64-bit arithmetic so
// no sum wraps.
bool inside(std::uint32_t first, std::uint32_t count, std::uint32_t total) noexcept {
  return std::uint64_t{first} + count <= total;
}

// Contract 3 for one mesh of a part.
bool range_valid(const CollisionMeshRange& range, const CollisionPayloadHeader& header) noexcept {
  if (!inside(range.first_vertex, range.vertex_count, header.vertex_count) ||
      !inside(range.first_index, range.index_count, header.index_count) ||
      !inside(range.first_surface, range.surface_count, header.surface_count)) {
    return false;
  }
  if (range.index_count % 3U != 0U) {
    return false;
  }
  return range.surface_count == 0U || range.surface_count == range.index_count / 3U;
}

} // namespace

CollisionPayloadFailure decode_collision_payload(std::span<const std::byte> payload,
                                                 CollisionPayloadView& view) noexcept {
  view = CollisionPayloadView{};
  if (reinterpret_cast<std::uintptr_t>(payload.data()) % alignof(std::uint32_t) != 0U) {
    return failure(CollisionPayloadError::PayloadMisaligned);
  }
  if (payload.size() < sizeof(CollisionPayloadHeader)) {
    return failure(CollisionPayloadError::HeaderTruncated);
  }
  CollisionPayloadHeader header{};
  std::memcpy(&header, payload.data(), sizeof(header));
  if (header.part_count < 1U || header.part_count > kMaxCollisionParts) {
    return failure(CollisionPayloadError::PartCountInvalid);
  }
  for (const std::uint32_t offset : {header.parts_offset, header.positions_offset,
                                     header.indices_offset, header.surfaces_offset}) {
    if (offset % kSectionAlignment != 0U) {
      return failure(CollisionPayloadError::SectionMisaligned);
    }
  }
  const std::uint64_t parts_end = std::uint64_t{header.parts_offset} +
                                  std::uint64_t{header.part_count} * sizeof(CollisionPartRecord);
  const std::uint64_t positions_end =
      std::uint64_t{header.positions_offset} + std::uint64_t{header.vertex_count} * kPositionBytes;
  const std::uint64_t indices_end =
      std::uint64_t{header.indices_offset} + std::uint64_t{header.index_count} * kIndexBytes;
  const std::uint64_t surfaces_end =
      std::uint64_t{header.surfaces_offset} + std::uint64_t{header.surface_count};
  if (header.parts_offset < sizeof(CollisionPayloadHeader) || header.positions_offset < parts_end ||
      header.indices_offset < positions_end || header.surfaces_offset < indices_end ||
      surfaces_end > payload.size()) {
    return failure(CollisionPayloadError::SectionOutOfBounds);
  }
  view.payload_ = payload;
  view.header_ = header;
  for (std::uint32_t index = 0; index < header.part_count; ++index) {
    const CollisionPartRecord part = view.part(index);
    if (!range_valid(part.simple, header) || !range_valid(part.complex, header)) {
      view = CollisionPayloadView{};
      return failure(CollisionPayloadError::RangeOutOfBounds, index);
    }
    if (part.use > 2U || part.double_sided > 1U || part.reserved != 0U) {
      view = CollisionPayloadView{};
      return failure(CollisionPayloadError::FieldInvalid, index);
    }
  }
  return CollisionPayloadFailure{};
}

CollisionPartRecord CollisionPayloadView::part(std::uint32_t index) const noexcept {
  CollisionPartRecord record{};
  std::memcpy(&record,
              payload_.data() + header_.parts_offset +
                  static_cast<std::size_t>(index) * sizeof(CollisionPartRecord),
              sizeof(record));
  return record;
}

// The sections are 16-aligned in a payload whose first byte is 4-aligned
// (contract 1), so floats and words are viewed where they are stored.
std::span<const float>
CollisionPayloadView::positions(const CollisionMeshRange& range) const noexcept {
  const std::byte* first = payload_.data() + header_.positions_offset +
                           static_cast<std::size_t>(range.first_vertex) * kPositionBytes;
  return {reinterpret_cast<const float*>(first), static_cast<std::size_t>(range.vertex_count) * 3U};
}

std::span<const std::uint32_t>
CollisionPayloadView::indices(const CollisionMeshRange& range) const noexcept {
  const std::byte* first = payload_.data() + header_.indices_offset +
                           static_cast<std::size_t>(range.first_index) * kIndexBytes;
  return {reinterpret_cast<const std::uint32_t*>(first), range.index_count};
}

std::span<const std::uint8_t>
CollisionPayloadView::surfaces(const CollisionMeshRange& range) const noexcept {
  const std::byte* first = payload_.data() + header_.surfaces_offset + range.first_surface;
  return {reinterpret_cast<const std::uint8_t*>(first), range.surface_count};
}

} // namespace bw::content

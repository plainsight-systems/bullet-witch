#include "bw/rendering/geometry/mesh_asset.hpp"

#include "bw/content/asset_id.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

// Responsibility: the out-of-line part of
// bw/rendering/geometry/mesh_asset.hpp: the payload decoder and the view's
// record reads.
//
// Contract (the header's): the first failure in MeshAssetError order is
// named, each check a pass over every group, draw or bone map before the
// next check runs, so a payload that breaks two rules reports the one
// earlier in the enumeration whichever record breaks it. Records are copied
// out of the bytes; nothing is read before the bytes it lives in are known
// to be within the payload. Index values are not read (contract 6).
//
// Readings of the header that the checks encode:
//   SectionMisaligned and SectionOutOfBounds cover the eight sections the
//   payload header names (groups, draws, bone maps, bone entries, strings,
//   clusters, levels, track bindings), reported with index 0. A group's stream or index range that
//   is not 16-aligned or runs past the payload is StreamOutOfBounds or IndexOutOfBounds for that
//   group, as contracts 3 and 4 place alignment. AttributeUnknown scans the first
//   min(attribute_count, kVertexAttributeCount) attribute records; a larger count is the layout
//   validator's TooManyAttributes, reported as LayoutInvalid.
//   "stream1 fields are zero when stream_count is 1" has no enumerator of
//   its own; stride1, stream1_offset or stream1_size non-zero on a
//   one-stream group is StreamSizeMismatch for that group.
//   A draw whose index_count is not a multiple of 3 or is below 3 is
//   DrawIndexRangeInvalid, the error for the draw's index range.
//   DrawRangeInvalid names the group whose first_draw breaks the sequence,
//   or the last group when the sequence ends short of or past draw_count.
//   An empty skeleton id is "no skeleton" whatever its offset; a present
//   one whose slice leaves the string table is SkeletonIdInvalid.
//   Rules 10 and 11 run after every earlier rule, so a cluster's draw
//   record is known valid when its range is compared with the draw's. A
//   level count of 0 or above kMaxMeshLevels is LevelRangeInvalid with
//   index 0; a level whose range does not start where the one before ends,
//   is empty, or leaves the table, and a last level that ends short of the
//   cluster count, is LevelRangeInvalid for that level. ClusterOrderInvalid
//   names the cluster whose draw is below the draw of the cluster before
//   it in the same level.
//   Rules 12 to 14 run after rule 11, in that order. Rule 12 reads "stream
//   0 holds Position, Normal and, when the layout has one, Tangent, and
//   nothing else" as: two streams; Position and Normal present and in
//   stream 0; every attribute of stream 0 one of the three; so Tangent,
//   when present, is in stream 0 and every other attribute in stream 1.
//   Their order inside stream 0 is not checked. Rule 13 compares each draw
//   of a group with every earlier draw of the same group and names the
//   first later draw that overlaps one; an empty range overlaps nothing.
//   A track binding whose draw has no material is TrackBindingDrawInvalid,
//   as one whose draw is out of range.
//   The cloth id (rule 8) is read like the skeleton id: empty is "no
//   garment" whatever its offset; a present one whose slice leaves the
//   string table, or that does not validate, is ClothIdInvalid. It and the
//   cloth binding sections (rule 15) run last, in that order; a binding
//   section that is not 16-aligned or runs past the payload is
//   ClothBindingOutOfBounds for that group.
namespace bw::geometry {

namespace {

constexpr std::uint64_t kAlignment = kMeshSectionAlignment;
constexpr std::uint64_t kIndexBytes = sizeof(std::uint16_t);

template <class Record>
Record read_record(std::span<const std::byte> payload, std::uint64_t offset) noexcept {
  Record record{};
  std::memcpy(&record, payload.data() + offset, sizeof(Record));
  return record;
}

bool within(std::uint64_t offset, std::uint64_t size, std::uint64_t limit) noexcept {
  return offset <= limit && size <= limit - offset;
}

bool aligned(std::uint64_t offset) noexcept { return offset % kAlignment == 0U; }

std::uint64_t element_offset(std::uint32_t base, std::uint32_t index,
                             std::uint64_t element_bytes) noexcept {
  return base + (static_cast<std::uint64_t>(index) * element_bytes);
}

MeshGroupRecord read_group(std::span<const std::byte> payload, const MeshPayloadHeader& header,
                           std::uint32_t index) noexcept {
  return read_record<MeshGroupRecord>(
      payload, element_offset(header.groups_offset, index, sizeof(MeshGroupRecord)));
}
MeshDrawRecord read_draw(std::span<const std::byte> payload, const MeshPayloadHeader& header,
                         std::uint32_t index) noexcept {
  return read_record<MeshDrawRecord>(
      payload, element_offset(header.draws_offset, index, sizeof(MeshDrawRecord)));
}
MeshBoneMapRecord read_bone_map(std::span<const std::byte> payload, const MeshPayloadHeader& header,
                                std::uint32_t index) noexcept {
  return read_record<MeshBoneMapRecord>(
      payload, element_offset(header.bone_maps_offset, index, sizeof(MeshBoneMapRecord)));
}
MeshClusterRecord read_cluster(std::span<const std::byte> payload, const MeshPayloadHeader& header,
                               std::uint32_t index) noexcept {
  return read_record<MeshClusterRecord>(
      payload, element_offset(header.clusters_offset, index, sizeof(MeshClusterRecord)));
}
MeshLevelRecord read_level(std::span<const std::byte> payload, const MeshPayloadHeader& header,
                           std::uint32_t index) noexcept {
  return read_record<MeshLevelRecord>(
      payload, element_offset(header.levels_offset, index, sizeof(MeshLevelRecord)));
}
MeshTrackBindingRecord read_track_binding(std::span<const std::byte> payload,
                                          const MeshPayloadHeader& header,
                                          std::uint32_t index) noexcept {
  return read_record<MeshTrackBindingRecord>(
      payload, element_offset(header.track_bindings_offset, index, sizeof(MeshTrackBindingRecord)));
}

// Precondition: the slice is within the string table.
std::string_view string_at(std::span<const std::byte> payload, const MeshPayloadHeader& header,
                           std::uint32_t offset, std::uint32_t length) noexcept {
  if (length == 0U) {
    return {};
  }
  const std::span<const std::byte> bytes =
      payload.subspan(static_cast<std::size_t>(header.strings_offset) + offset, length);
  // Viewing bytes as characters is the one cast the language allows for
  // this (char may alias any object).
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::uint32_t scanned_attributes(const MeshGroupRecord& group) noexcept {
  return group.attribute_count < kVertexAttributeCount ? group.attribute_count
                                                       : kVertexAttributeCount;
}

// Precondition: the scanned attribute and type bytes are enumerators
// (checked by the AttributeUnknown pass before any layout is built).
VertexStreamLayout layout_of(const MeshGroupRecord& group) noexcept {
  VertexStreamLayout layout{};
  const std::uint32_t count = scanned_attributes(group);
  for (std::uint32_t i = 0; i < count; ++i) {
    const MeshAttributeRecord& a = group.attributes[i];
    layout.attributes[i] =
        VertexAttributeDescription{static_cast<VertexAttribute>(a.attribute),
                                   static_cast<VertexElementType>(a.type), a.stream, a.offset};
  }
  layout.streams[0].stride = group.stride0;
  layout.streams[1].stride = group.stride1;
  layout.attribute_count = group.attribute_count;
  layout.stream_count = group.stream_count;
  return layout;
}

struct Section {
  std::uint32_t offset{};
  std::uint64_t bytes{};
};

MeshAssetFailure check_sections(const MeshPayloadHeader& h, std::uint64_t size) noexcept {
  const std::array<Section, 8> sections{
      Section{h.groups_offset, static_cast<std::uint64_t>(h.group_count) * sizeof(MeshGroupRecord)},
      Section{h.draws_offset, static_cast<std::uint64_t>(h.draw_count) * sizeof(MeshDrawRecord)},
      Section{h.bone_maps_offset,
              static_cast<std::uint64_t>(h.bone_map_count) * sizeof(MeshBoneMapRecord)},
      Section{h.bone_entries_offset,
              static_cast<std::uint64_t>(h.bone_entry_count) * sizeof(std::uint32_t)},
      Section{h.strings_offset, h.string_bytes},
      Section{h.clusters_offset,
              static_cast<std::uint64_t>(h.cluster_count) * sizeof(MeshClusterRecord)},
      Section{h.levels_offset, static_cast<std::uint64_t>(h.level_count) * sizeof(MeshLevelRecord)},
      Section{h.track_bindings_offset,
              static_cast<std::uint64_t>(h.track_binding_count) * sizeof(MeshTrackBindingRecord)},
  };
  for (const Section& s : sections) {
    if (!aligned(s.offset)) {
      return {MeshAssetError::SectionMisaligned, 0, VertexStreamError::None};
    }
  }
  for (const Section& s : sections) {
    if (!within(s.offset, s.bytes, size)) {
      return {MeshAssetError::SectionOutOfBounds, 0, VertexStreamError::None};
    }
  }
  return {};
}

// Contracts 2 to 4, one pass per error over every group.
MeshAssetFailure check_groups(std::span<const std::byte> payload,
                              const MeshPayloadHeader& h) noexcept {
  using E = MeshAssetError;
  const std::uint64_t size = payload.size();
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    for (std::uint32_t i = 0; i < scanned_attributes(group); ++i) {
      if (group.attributes[i].attribute >= kVertexAttributeCount ||
          group.attributes[i].type >= kVertexElementTypeCount) {
        return {E::AttributeUnknown, g, VertexStreamError::None};
      }
    }
  }
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const VertexStreamError error =
        validate_vertex_stream_layout(layout_of(read_group(payload, h, g)));
    if (error != VertexStreamError::None) {
      return {E::LayoutInvalid, g, error};
    }
  }
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    if (read_group(payload, h, g).vertex_count == 0U) {
      return {E::VertexCountZero, g, VertexStreamError::None};
    }
  }
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    const std::uint64_t vertices = group.vertex_count;
    const bool stream0_sized = group.stream0_size == vertices * group.stride0;
    const bool stream1_sized =
        group.stream_count == 1U
            ? (group.stride1 == 0U && group.stream1_offset == 0U && group.stream1_size == 0U)
            : group.stream1_size == vertices * group.stride1;
    if (!stream0_sized || !stream1_sized) {
      return {E::StreamSizeMismatch, g, VertexStreamError::None};
    }
  }
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    const bool stream0_placed =
        aligned(group.stream0_offset) && within(group.stream0_offset, group.stream0_size, size);
    const bool stream1_placed =
        group.stream_count == 1U ||
        (aligned(group.stream1_offset) && within(group.stream1_offset, group.stream1_size, size));
    if (!stream0_placed || !stream1_placed) {
      return {E::StreamOutOfBounds, g, VertexStreamError::None};
    }
  }
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const std::uint32_t count = read_group(payload, h, g).index_count;
    if (count < 3U || count % 3U != 0U) {
      return {E::IndexCountInvalid, g, VertexStreamError::None};
    }
  }
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    if (!aligned(group.index_offset) ||
        !within(group.index_offset, group.index_count * kIndexBytes, size)) {
      return {E::IndexOutOfBounds, g, VertexStreamError::None};
    }
  }
  return {};
}

// Contracts 5 and 6, one pass per error; the per-draw passes walk each
// group's draw range, which the first pass has proven consecutive.
MeshAssetFailure check_draws(std::span<const std::byte> payload,
                             const MeshPayloadHeader& h) noexcept {
  using E = MeshAssetError;
  std::uint64_t next = 0;
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    if (group.first_draw != next) {
      return {E::DrawRangeInvalid, g, VertexStreamError::None};
    }
    next += group.draw_count;
  }
  if (next != h.draw_count) {
    return {E::DrawRangeInvalid, h.group_count - 1U, VertexStreamError::None};
  }
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      const MeshDrawRecord draw = read_draw(payload, h, d);
      if (draw.index_count < 3U || draw.index_count % 3U != 0U ||
          static_cast<std::uint64_t>(draw.first_index) + draw.index_count > group.index_count) {
        return {E::DrawIndexRangeInvalid, d, VertexStreamError::None};
      }
    }
  }
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      const MeshDrawRecord draw = read_draw(payload, h, d);
      if (static_cast<std::uint64_t>(draw.base_vertex) + draw.min_index + draw.vertex_count >
          group.vertex_count) {
        return {E::DrawVertexRangeInvalid, d, VertexStreamError::None};
      }
    }
  }
  for (std::uint32_t d = 0; d < h.draw_count; ++d) {
    const std::uint32_t material = read_draw(payload, h, d).material;
    if (material != kNoMaterial && material >= h.material_count) {
      return {E::MaterialOutOfRange, d, VertexStreamError::None};
    }
  }
  for (std::uint32_t d = 0; d < h.draw_count; ++d) {
    const std::uint32_t map = read_draw(payload, h, d).bone_map;
    if (map != kNoBoneMap && map >= h.bone_map_count) {
      return {E::BoneMapOutOfRange, d, VertexStreamError::None};
    }
  }
  for (std::uint32_t d = 0; d < h.draw_count; ++d) {
    if (read_draw(payload, h, d).visibility >= kVisibilityNumbers) {
      return {E::DrawVisibilityInvalid, d, VertexStreamError::None};
    }
  }
  return {};
}

// Rule 10, one pass per error over every cluster. Runs after the draw
// checks, so every draw record a cluster names is valid.
MeshAssetFailure check_clusters(std::span<const std::byte> payload,
                                const MeshPayloadHeader& h) noexcept {
  using E = MeshAssetError;
  for (std::uint32_t c = 0; c < h.cluster_count; ++c) {
    if (read_cluster(payload, h, c).draw >= h.draw_count) {
      return {E::ClusterDrawOutOfRange, c, VertexStreamError::None};
    }
  }
  for (std::uint32_t c = 0; c < h.cluster_count; ++c) {
    const MeshClusterRecord cluster = read_cluster(payload, h, c);
    const MeshDrawRecord draw = read_draw(payload, h, cluster.draw);
    const bool counted = cluster.index_count >= 3U && cluster.index_count % 3U == 0U &&
                         cluster.index_count <= kMaxClusterIndices;
    const bool inside = cluster.first_index >= draw.first_index &&
                        static_cast<std::uint64_t>(cluster.first_index) + cluster.index_count <=
                            static_cast<std::uint64_t>(draw.first_index) + draw.index_count;
    if (!counted || !inside) {
      return {E::ClusterIndexRangeInvalid, c, VertexStreamError::None};
    }
  }
  for (std::uint32_t c = 0; c < h.cluster_count; ++c) {
    const MeshClusterRecord cluster = read_cluster(payload, h, c);
    if (cluster.bone != kNoClusterBone &&
        read_draw(payload, h, cluster.draw).bone_map == kNoBoneMap) {
      return {E::ClusterBoneWithoutMap, c, VertexStreamError::None};
    }
  }
  return {};
}

// Rule 11: the level ranges, then the draw order of the clusters within
// each level.
MeshAssetFailure check_levels(std::span<const std::byte> payload,
                              const MeshPayloadHeader& h) noexcept {
  using E = MeshAssetError;
  if (h.level_count == 0U || h.level_count > kMaxMeshLevels) {
    return {E::LevelRangeInvalid, 0, VertexStreamError::None};
  }
  std::uint64_t next = 0;
  for (std::uint32_t l = 0; l < h.level_count; ++l) {
    const MeshLevelRecord level = read_level(payload, h, l);
    if (level.first_cluster != next || level.cluster_count == 0U ||
        !within(level.first_cluster, level.cluster_count, h.cluster_count)) {
      return {E::LevelRangeInvalid, l, VertexStreamError::None};
    }
    next += level.cluster_count;
  }
  if (next != h.cluster_count) {
    return {E::LevelRangeInvalid, h.level_count - 1U, VertexStreamError::None};
  }
  for (std::uint32_t l = 0; l < h.level_count; ++l) {
    const MeshLevelRecord level = read_level(payload, h, l);
    for (std::uint32_t c = level.first_cluster + 1U; c < level.first_cluster + level.cluster_count;
         ++c) {
      if (read_cluster(payload, h, c).draw < read_cluster(payload, h, c - 1U).draw) {
        return {E::ClusterOrderInvalid, c, VertexStreamError::None};
      }
    }
  }
  return {};
}

bool has_attribute(const MeshGroupRecord& group, VertexAttribute attribute) noexcept {
  for (std::uint32_t i = 0; i < scanned_attributes(group); ++i) {
    if (group.attributes[i].attribute == static_cast<std::uint8_t>(attribute)) {
      return true;
    }
  }
  return false;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/GPUSkinCache.cpp:296-358
// Rule 12. Runs after rule 2, so every scanned attribute byte is an
// enumerator and the layout is valid.
MeshAssetFailure check_deformable_streams(std::span<const std::byte> payload,
                                          const MeshPayloadHeader& h) noexcept {
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    const bool deformable =
        has_attribute(group, VertexAttribute::BoneSlots) || group.morph_set != kNoMorphSet;
    if (!deformable) {
      continue;
    }
    bool valid = group.stream_count == 2U;
    bool position = false;
    bool normal = false;
    for (std::uint32_t i = 0; i < scanned_attributes(group); ++i) {
      const auto attribute = static_cast<VertexAttribute>(group.attributes[i].attribute);
      const bool moving = attribute == VertexAttribute::Position ||
                          attribute == VertexAttribute::Normal ||
                          attribute == VertexAttribute::Tangent;
      const bool in_stream0 = group.attributes[i].stream == 0U;
      valid = valid && moving == in_stream0;
      position = position || (attribute == VertexAttribute::Position && in_stream0);
      normal = normal || (attribute == VertexAttribute::Normal && in_stream0);
    }
    if (!valid || !position || !normal) {
      return {MeshAssetError::DeformableStreamsInvalid, g, VertexStreamError::None};
    }
  }
  return {};
}

// Rule 13. Runs after rule 6, so every draw's range is within its group.
MeshAssetFailure check_draw_vertex_ranges(std::span<const std::byte> payload,
                                          const MeshPayloadHeader& h) noexcept {
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    if (!has_attribute(group, VertexAttribute::BoneSlots)) {
      continue;
    }
    for (std::uint32_t d = group.first_draw + 1U; d < group.first_draw + group.draw_count; ++d) {
      const MeshDrawRecord later = read_draw(payload, h, d);
      const std::uint64_t later_first =
          static_cast<std::uint64_t>(later.base_vertex) + later.min_index;
      const std::uint64_t later_end = later_first + later.vertex_count;
      for (std::uint32_t e = group.first_draw; e < d; ++e) {
        const MeshDrawRecord earlier = read_draw(payload, h, e);
        const std::uint64_t earlier_first =
            static_cast<std::uint64_t>(earlier.base_vertex) + earlier.min_index;
        const std::uint64_t earlier_end = earlier_first + earlier.vertex_count;
        if (later_first < earlier_end && earlier_first < later_end) {
          return {MeshAssetError::DrawVertexRangesOverlap, d, VertexStreamError::None};
        }
      }
    }
  }
  return {};
}

// Rule 14, one pass per error over every binding.
MeshAssetFailure check_track_bindings(std::span<const std::byte> payload,
                                      const MeshPayloadHeader& h) noexcept {
  using E = MeshAssetError;
  for (std::uint32_t b = 0; b < h.track_binding_count; ++b) {
    const MeshTrackBindingRecord binding = read_track_binding(payload, h, b);
    if (binding.draw >= h.draw_count ||
        read_draw(payload, h, binding.draw).material == kNoMaterial) {
      return {E::TrackBindingDrawInvalid, b, VertexStreamError::None};
    }
  }
  for (std::uint32_t b = 0; b < h.track_binding_count; ++b) {
    const MeshTrackBindingRecord binding = read_track_binding(payload, h, b);
    const bool track = binding.track_length != 0U &&
                       within(binding.track_offset, binding.track_length, h.string_bytes);
    const bool parameter =
        binding.parameter_length != 0U &&
        within(binding.parameter_offset, binding.parameter_length, h.string_bytes);
    if (!track || !parameter) {
      return {E::TrackBindingNameInvalid, b, VertexStreamError::None};
    }
  }
  return {};
}

// Rule 8's cloth id: empty, or within the string table and a valid asset
// id.
bool cloth_id_valid(std::span<const std::byte> payload, const MeshPayloadHeader& h) noexcept {
  if (h.cloth_id_length == 0U) {
    return true;
  }
  return within(h.cloth_id_offset, h.cloth_id_length, h.string_bytes) &&
         content::validate_asset_id(payload.subspan(
             static_cast<std::size_t>(h.strings_offset) + h.cloth_id_offset, h.cloth_id_length)) ==
             content::AssetIdError::None;
}

// Rule 15, over every group.
MeshAssetFailure check_cloth_bindings(std::span<const std::byte> payload,
                                      const MeshPayloadHeader& h) noexcept {
  for (std::uint32_t g = 0; g < h.group_count; ++g) {
    const MeshGroupRecord group = read_group(payload, h, g);
    if (group.cloth_binding_offset == kNoClothBinding) {
      continue;
    }
    const std::uint64_t bytes =
        static_cast<std::uint64_t>(group.vertex_count) * sizeof(MeshClothBindingRecord);
    if (!aligned(group.cloth_binding_offset) ||
        !within(group.cloth_binding_offset, bytes, payload.size())) {
      return {MeshAssetError::ClothBindingOutOfBounds, g, VertexStreamError::None};
    }
  }
  return {};
}

} // namespace

MeshTrackBindingRecord MeshAssetView::track_binding(std::uint32_t index) const noexcept {
  return read_track_binding(payload_, header_, index);
}
std::string_view MeshAssetView::track_binding_track(std::uint32_t index) const noexcept {
  const MeshTrackBindingRecord binding = read_track_binding(payload_, header_, index);
  return string_at(payload_, header_, binding.track_offset, binding.track_length);
}
std::string_view MeshAssetView::track_binding_parameter(std::uint32_t index) const noexcept {
  const MeshTrackBindingRecord binding = read_track_binding(payload_, header_, index);
  return string_at(payload_, header_, binding.parameter_offset, binding.parameter_length);
}

MeshClusterRecord MeshAssetView::cluster(std::uint32_t index) const noexcept {
  return read_cluster(payload_, header_, index);
}
MeshLevelRecord MeshAssetView::level(std::uint32_t index) const noexcept {
  return read_level(payload_, header_, index);
}

MeshGroupRecord MeshAssetView::group(std::uint32_t index) const noexcept {
  return read_group(payload_, header_, index);
}
MeshDrawRecord MeshAssetView::draw(std::uint32_t index) const noexcept {
  return read_draw(payload_, header_, index);
}
MeshBoneMapRecord MeshAssetView::bone_map(std::uint32_t index) const noexcept {
  return read_bone_map(payload_, header_, index);
}
std::uint32_t MeshAssetView::bone_entry(std::uint32_t index) const noexcept {
  return read_record<std::uint32_t>(
      payload_, element_offset(header_.bone_entries_offset, index, sizeof(std::uint32_t)));
}

VertexStreamLayout MeshAssetView::layout(const MeshGroupRecord& group) const noexcept {
  return layout_of(group);
}

std::span<const std::byte> MeshAssetView::stream_bytes(const MeshGroupRecord& group,
                                                       std::uint32_t stream) const noexcept {
  return stream == 0U ? payload_.subspan(group.stream0_offset, group.stream0_size)
                      : payload_.subspan(group.stream1_offset, group.stream1_size);
}

std::span<const std::byte> MeshAssetView::index_bytes(const MeshGroupRecord& group) const noexcept {
  return payload_.subspan(group.index_offset, group.index_count * kIndexBytes);
}

std::string_view MeshAssetView::skeleton_id() const noexcept {
  return string_at(payload_, header_, header_.skeleton_id_offset, header_.skeleton_id_length);
}

std::string_view MeshAssetView::cloth_id() const noexcept {
  return string_at(payload_, header_, header_.cloth_id_offset, header_.cloth_id_length);
}

MeshClothBindingRecord MeshAssetView::cloth_binding(const MeshGroupRecord& group,
                                                    std::uint32_t vertex) const noexcept {
  return read_record<MeshClothBindingRecord>(
      payload_, element_offset(group.cloth_binding_offset, vertex, sizeof(MeshClothBindingRecord)));
}

MeshAssetFailure decode_mesh_asset(std::span<const std::byte> payload,
                                   MeshAssetView& view) noexcept {
  using E = MeshAssetError;
  const std::uint64_t size = payload.size();
  if (size < sizeof(MeshPayloadHeader)) {
    return {E::HeaderTruncated, 0, VertexStreamError::None};
  }
  const auto h = read_record<MeshPayloadHeader>(payload, 0);
  if (const MeshAssetFailure f = check_sections(h, size); f.error != E::None) {
    return f;
  }
  if (h.group_count == 0U) {
    return {E::NoGroups, 0, VertexStreamError::None};
  }
  if (const MeshAssetFailure f = check_groups(payload, h); f.error != E::None) {
    return f;
  }
  if (const MeshAssetFailure f = check_draws(payload, h); f.error != E::None) {
    return f;
  }
  for (std::uint32_t m = 0; m < h.bone_map_count; ++m) {
    const MeshBoneMapRecord map = read_bone_map(payload, h, m);
    if (!within(map.first_entry, map.entry_count, h.bone_entry_count)) {
      return {E::BoneEntriesOutOfRange, m, VertexStreamError::None};
    }
  }
  if (h.skeleton_id_length != 0U) {
    if (!within(h.skeleton_id_offset, h.skeleton_id_length, h.string_bytes) ||
        content::validate_asset_id(
            payload.subspan(static_cast<std::size_t>(h.strings_offset) + h.skeleton_id_offset,
                            h.skeleton_id_length)) != content::AssetIdError::None) {
      return {E::SkeletonIdInvalid, 0, VertexStreamError::None};
    }
  }
  if (const MeshAssetFailure f = check_clusters(payload, h); f.error != E::None) {
    return f;
  }
  if (const MeshAssetFailure f = check_levels(payload, h); f.error != E::None) {
    return f;
  }
  if (const MeshAssetFailure f = check_deformable_streams(payload, h); f.error != E::None) {
    return f;
  }
  if (const MeshAssetFailure f = check_draw_vertex_ranges(payload, h); f.error != E::None) {
    return f;
  }
  if (const MeshAssetFailure f = check_track_bindings(payload, h); f.error != E::None) {
    return f;
  }
  if (!cloth_id_valid(payload, h)) {
    return {E::ClothIdInvalid, 0, VertexStreamError::None};
  }
  if (const MeshAssetFailure f = check_cloth_bindings(payload, h); f.error != E::None) {
    return f;
  }
  view.payload_ = payload;
  view.header_ = h;
  return {E::None, 0, VertexStreamError::None};
}

} // namespace bw::geometry

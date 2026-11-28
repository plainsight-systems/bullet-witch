#include "bw/content_converter/asset_data.hpp"

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/texture_asset.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/content_converter/asset_data.hpp:
// the payload encoders and the cooked frame.
//
// Contract (the header's): each encoder lays the sections out in the order
// its layout header states, every section at the next 16-byte boundary with
// zero bytes between, and then runs the layout's own decoder over the bytes
// it built. A payload the decoder refuses is not returned: the vector comes
// back empty and the decoder's error and index are in `failure`. That makes
// "the same rules the decoder checks" true by construction, with one
// definition of each rule, the decoder's.
//
// Readings of the header that the encoders encode:
//   Data the layout cannot represent is refused before any byte is written,
//   with the decoder error that names the field: a payload or table larger
//   than a u32 offset can address is SectionOutOfBounds; a morph target
//   whose delta bytes are not vertex_count * kMorphDeltaBytes is
//   DeltaSizeMismatch for that target; a one-stream mesh group carrying
//   stream 1 bytes is StreamSizeMismatch for that group (the layout has no
//   place for them). The material decoder names a table and an index; the
//   failure carries both, the table as material_asset.hpp numbers them. The
//   other four layouts have no table and leave it 0.
//   encode_cooked_asset returns an empty vector for the empty id alone: a
//   non-empty AssetId has validated, and the buffer is sized by
//   cooked_payload_offset, so encode_cooked_header cannot refuse either
//   argument; a refusal would be a broken precondition, not an input, and
//   stops the process.
//   String tables hold each string once per use, in record order, with no
//   terminators and no sharing, so equal data gives equal bytes.
//   Clip: a keyed channel is one whose times are not empty; its values
//   must be times.size() * key_bytes(encoding) bytes, else the clip is
//   refused as KeysOutOfBounds for the bone track (or weight track) that
//   holds it, the layout having no place for the excess. The key block
//   holds, per keyed channel in record order (bone tracks' rotation,
//   translation and scale, then weight tracks), its times and then its
//   values, each at the next 4-byte boundary of the block. A blend time
//   that is present sets its flag.
//   Skeleton: a control point whose bones and weights differ in count, or
//   an absent one with influences, is refused as ControlPointInvalid for
//   that point, before any byte is written. The rig id is the last string
//   of the table.
//   Rig: names are added to the string table in section order (layers,
//   mask entries, nodes, colliders, aims' names and end bones, turns,
//   groups); an empty name is written as offset 0 and length 0.
//   Mesh: the string table holds the skeleton id, the cloth id, then the
//   track bindings' names; an empty id adds no byte. A group's cloth
//   binding records follow its index bytes. A group whose binding is not
//   empty and does not hold vertex_count records is refused as
//   ClothBindingOutOfBounds for that group, before any byte is written.
//   Cloth: a tether table that does not hold one record a particle is
//   refused as SectionOutOfBounds, the tether section's size being
//   particle_count records. The string table holds the bodies id alone.
namespace bw::content_converter {

namespace {

constexpr std::size_t kAlignment = 16;

// A payload under construction: sections appended at 16-byte boundaries,
// records copied in by memcpy (the layouts' records are trivially copyable
// with no padding).
class Builder {
public:
  // Reserves `bytes` zero bytes at the next boundary and returns the offset.
  std::size_t reserve(std::size_t bytes) {
    pad();
    const std::size_t offset = data_.size();
    data_.resize(offset + bytes);
    return offset;
  }
  std::size_t append(std::span<const std::byte> bytes) {
    const std::size_t offset = reserve(bytes.size());
    std::copy(bytes.begin(), bytes.end(), data_.begin() + static_cast<std::ptrdiff_t>(offset));
    return offset;
  }
  template <class Record> void write(std::size_t offset, const Record& record) {
    static_assert(std::is_trivially_copyable_v<Record>);
    std::memcpy(data_.data() + offset, &record, sizeof(Record));
  }
  void pad() { data_.resize((data_.size() + kAlignment - 1U) / kAlignment * kAlignment); }
  [[nodiscard]] std::size_t size() const noexcept { return data_.size(); }
  // The payload, its last section padded like every other.
  [[nodiscard]] std::vector<std::byte> take() {
    pad();
    return std::move(data_);
  }

private:
  std::vector<std::byte> data_{};
};

// A string table built in record order; offsets are from its start.
class Strings {
public:
  struct Slice {
    std::uint32_t offset{};
    std::uint32_t length{};
  };
  Slice add(std::string_view text) {
    const Slice slice{static_cast<std::uint32_t>(bytes_.size()),
                      static_cast<std::uint32_t>(text.size())};
    for (const char c : text) {
      bytes_.push_back(static_cast<std::byte>(c));
    }
    return slice;
  }
  [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return bytes_; }

private:
  std::vector<std::byte> bytes_{};
};

constexpr std::uint64_t kMaxPayloadBytes = std::numeric_limits<std::uint32_t>::max();

template <class Error>
EncodeFailure failure_of(Error error, std::uint32_t index, std::uint32_t table = 0) noexcept {
  return {static_cast<std::uint32_t>(error), index, table};
}

std::uint32_t u32(std::size_t value) noexcept { return static_cast<std::uint32_t>(value); }

std::vector<std::byte> u16_bytes(const std::vector<std::uint16_t>& values) {
  std::vector<std::byte> out(values.size() * 2U);
  for (std::size_t i = 0; i < values.size(); ++i) {
    out[2U * i] = static_cast<std::byte>(values[i] & 0xFFU);
    out[(2U * i) + 1U] = static_cast<std::byte>(values[i] >> 8U);
  }
  return out;
}

// The bytes a mesh needs, checked against the u32 offsets before building.
std::uint64_t mesh_bytes(const MeshAssetData& data) noexcept {
  std::uint64_t total = sizeof(geometry::MeshPayloadHeader) + kAlignment * 11U;
  total += data.groups.size() * sizeof(geometry::MeshGroupRecord);
  total += data.draws.size() * sizeof(geometry::MeshDrawRecord);
  total += data.bone_maps.size() * sizeof(geometry::MeshBoneMapRecord);
  for (const std::vector<std::uint32_t>& map : data.bone_maps) {
    total += map.size() * sizeof(std::uint32_t);
  }
  total += data.skeleton_id.size() + data.cloth_id.size();
  total += data.clusters.size() * sizeof(geometry::MeshClusterRecord);
  total += data.levels.size() * sizeof(geometry::MeshLevelRecord);
  for (const MeshTrackBindingData& b : data.track_bindings) {
    total += sizeof(geometry::MeshTrackBindingRecord) + b.track.size() + b.parameter.size();
  }
  for (const MeshGroupData& g : data.groups) {
    total += g.stream0.size() + g.stream1.size() + (g.indices.size() * 2U) +
             (g.cloth_binding.size() * sizeof(geometry::MeshClothBindingRecord)) +
             (kAlignment * 4U);
  }
  return total;
}

} // namespace

std::vector<std::byte> encode_mesh_asset(const MeshAssetData& data, EncodeFailure& failure) {
  using E = geometry::MeshAssetError;
  failure = {};
  if (mesh_bytes(data) > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  for (std::size_t g = 0; g < data.groups.size(); ++g) {
    if (data.groups[g].layout.stream_count <= 1U && !data.groups[g].stream1.empty()) {
      failure = failure_of(E::StreamSizeMismatch, u32(g));
      return {};
    }
    if (!data.groups[g].cloth_binding.empty() &&
        data.groups[g].cloth_binding.size() != data.groups[g].vertex_count) {
      failure = failure_of(E::ClothBindingOutOfBounds, u32(g));
      return {};
    }
  }
  geometry::MeshPayloadHeader h{};
  h.group_count = u32(data.groups.size());
  h.draw_count = u32(data.draws.size());
  h.material_count = data.material_count;
  h.bone_map_count = u32(data.bone_maps.size());
  std::vector<std::uint32_t> entries;
  std::vector<geometry::MeshBoneMapRecord> maps;
  for (const std::vector<std::uint32_t>& map : data.bone_maps) {
    maps.push_back({u32(entries.size()), u32(map.size())});
    entries.insert(entries.end(), map.begin(), map.end());
  }
  h.bone_entry_count = u32(entries.size());
  Strings strings;
  const Strings::Slice skeleton = strings.add(data.skeleton_id);
  const Strings::Slice cloth = strings.add(data.cloth_id);
  std::vector<geometry::MeshTrackBindingRecord> bindings;
  for (const MeshTrackBindingData& b : data.track_bindings) {
    const Strings::Slice track = strings.add(b.track);
    const Strings::Slice parameter = strings.add(b.parameter);
    bindings.push_back({track.offset, track.length, parameter.offset, parameter.length, b.draw, 0});
  }
  h.track_binding_count = u32(bindings.size());
  h.string_bytes = u32(strings.bytes().size());
  h.skeleton_id_offset = skeleton.offset;
  h.skeleton_id_length = skeleton.length;
  h.cloth_id_offset = cloth.length == 0U ? 0U : cloth.offset;
  h.cloth_id_length = cloth.length;
  h.bounds_max = data.bounds_max;
  h.bounds_min = data.bounds_min;
  h.center = data.center;
  h.radius = data.radius;
  h.cluster_count = u32(data.clusters.size());
  h.level_count = u32(data.levels.size());

  Builder out;
  const std::size_t header_at = out.reserve(sizeof(geometry::MeshPayloadHeader));
  h.groups_offset = u32(out.reserve(data.groups.size() * sizeof(geometry::MeshGroupRecord)));
  h.draws_offset = u32(out.append(std::as_bytes(std::span(data.draws))));
  h.bone_maps_offset = u32(out.append(std::as_bytes(std::span(maps))));
  h.bone_entries_offset = u32(out.append(std::as_bytes(std::span(entries))));
  h.strings_offset = u32(out.append(strings.bytes()));
  h.clusters_offset = u32(out.append(std::as_bytes(std::span(data.clusters))));
  h.levels_offset = u32(out.append(std::as_bytes(std::span(data.levels))));
  h.track_bindings_offset = u32(out.append(std::as_bytes(std::span(bindings))));
  for (std::size_t g = 0; g < data.groups.size(); ++g) {
    const MeshGroupData& group = data.groups[g];
    const geometry::VertexStreamLayout& layout = group.layout;
    geometry::MeshGroupRecord record{};
    const std::size_t attributes =
        std::min<std::size_t>(layout.attribute_count, geometry::kVertexAttributeCount);
    for (std::size_t i = 0; i < attributes; ++i) {
      const geometry::VertexAttributeDescription& a = layout.attributes[i];
      record.attributes[i] = {static_cast<std::uint8_t>(a.attribute),
                              static_cast<std::uint8_t>(a.type), a.stream, 0, a.offset};
    }
    record.attribute_count = layout.attribute_count;
    record.stream_count = layout.stream_count;
    record.stride0 = layout.streams[0].stride;
    record.stride1 = layout.stream_count > 1U ? layout.streams[1].stride : 0U;
    record.vertex_count = group.vertex_count;
    record.stream0_offset = u32(out.append(group.stream0));
    record.stream0_size = u32(group.stream0.size());
    if (layout.stream_count > 1U) {
      record.stream1_offset = u32(out.append(group.stream1));
      record.stream1_size = u32(group.stream1.size());
    }
    record.index_offset = u32(out.append(u16_bytes(group.indices)));
    record.index_count = u32(group.indices.size());
    record.first_draw = group.first_draw;
    record.draw_count = group.draw_count;
    record.morph_set = group.morph_set;
    if (!group.cloth_binding.empty()) {
      record.cloth_binding_offset = u32(out.append(std::as_bytes(std::span(group.cloth_binding))));
    }
    out.write(h.groups_offset + (g * sizeof(geometry::MeshGroupRecord)), record);
  }
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  geometry::MeshAssetView view;
  const geometry::MeshAssetFailure decoded = geometry::decode_mesh_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_morph_targets(const MorphTargetsData& data, EncodeFailure& failure) {
  using E = geometry::MorphTargetsError;
  failure = {};
  const std::uint64_t target_bytes =
      static_cast<std::uint64_t>(data.vertex_count) * geometry::kMorphDeltaBytes;
  std::uint64_t total = sizeof(geometry::MorphTargetsPayloadHeader) + (kAlignment * 4U);
  for (std::size_t t = 0; t < data.targets.size(); ++t) {
    if (data.targets[t].deltas.size() != target_bytes) {
      failure = failure_of(E::DeltaSizeMismatch, u32(t));
      return {};
    }
    total += sizeof(geometry::MorphTargetRecord) + target_bytes + data.targets[t].name.size();
  }
  if (total > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  geometry::MorphTargetsPayloadHeader h{};
  h.group = data.group;
  h.vertex_count = data.vertex_count;
  h.target_count = u32(data.targets.size());
  Strings strings;
  std::vector<geometry::MorphTargetRecord> records;
  std::vector<std::byte> deltas;
  for (const MorphTargetData& target : data.targets) {
    const Strings::Slice name = strings.add(target.name);
    records.push_back({name.offset, name.length, 0, 0});
    deltas.insert(deltas.end(), target.deltas.begin(), target.deltas.end());
  }
  h.string_bytes = u32(strings.bytes().size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.targets_offset = u32(out.append(std::as_bytes(std::span(records))));
  h.deltas_offset = u32(out.append(deltas));
  h.strings_offset = u32(out.append(strings.bytes()));
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  geometry::MorphTargetsView view;
  const geometry::MorphTargetsFailure decoded = geometry::decode_morph_targets(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_skeleton_asset(const SkeletonAssetData& data,
                                             EncodeFailure& failure) {
  using E = animation::SkeletonAssetError;
  failure = {};
  for (std::size_t c = 0; c < data.control_points.size(); ++c) {
    const ControlPointAssetData& point = data.control_points[c];
    if (point.bones.size() != point.weights.size() || (!point.present && !point.bones.empty())) {
      failure = failure_of(E::ControlPointInvalid, u32(c));
      return {};
    }
  }
  std::uint64_t total = sizeof(animation::SkeletonPayloadHeader) + (kAlignment * 5U);
  for (const BoneData& bone : data.bones) {
    total += sizeof(animation::BoneRecord) + bone.name.size();
  }
  for (const ControlPointAssetData& point : data.control_points) {
    total += sizeof(animation::ControlPointRecord) +
             (point.bones.size() * sizeof(animation::ControlPointInfluenceRecord));
  }
  total += data.rig_id.size();
  if (total > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  animation::SkeletonPayloadHeader h{};
  h.bone_count = u32(data.bones.size());
  h.bind_block = static_cast<std::uint32_t>(data.bind_block);
  Strings strings;
  std::vector<animation::BoneRecord> records;
  for (const BoneData& bone : data.bones) {
    const Strings::Slice name = strings.add(bone.name);
    animation::BoneRecord r{};
    r.name_offset = name.offset;
    r.name_length = name.length;
    r.id = bone.id;
    r.parent = bone.parent;
    r.field_12 = bone.field_12;
    r.field_20 = bone.field_20;
    r.a = bone.a;
    r.b = bone.b;
    records.push_back(r);
  }
  std::vector<animation::ControlPointRecord> points;
  points.reserve(data.control_points.size());
  std::vector<animation::ControlPointInfluenceRecord> influences;
  for (const ControlPointAssetData& point : data.control_points) {
    animation::ControlPointRecord r{};
    r.present = point.present ? 1U : 0U;
    if (point.present) {
      r.points = point.points;
      r.first_influence = u32(influences.size());
      r.influence_count = u32(point.bones.size());
      for (std::size_t i = 0; i < point.bones.size(); ++i) {
        influences.push_back({point.bones[i], point.weights[i]});
      }
    }
    points.push_back(r);
  }
  const Strings::Slice rig = strings.add(data.rig_id);
  h.rig_id_offset = rig.length == 0U ? 0U : rig.offset;
  h.rig_id_length = rig.length;
  h.control_point_count = u32(points.size());
  h.control_point_influence_count = u32(influences.size());
  h.string_bytes = u32(strings.bytes().size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.bones_offset = u32(out.append(std::as_bytes(std::span(records))));
  h.control_points_offset = u32(out.append(std::as_bytes(std::span(points))));
  h.control_point_influences_offset = u32(out.append(std::as_bytes(std::span(influences))));
  h.strings_offset = u32(out.append(strings.bytes()));
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  animation::SkeletonAssetView view;
  const animation::SkeletonAssetFailure decoded = animation::decode_skeleton_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_texture_asset(const TextureAssetData& data, EncodeFailure& failure) {
  using E = rendering::TextureAssetError;
  failure = {};
  std::uint64_t total = sizeof(rendering::TexturePayloadHeader) + (kAlignment * 2U);
  for (const SubresourceData& s : data.subresources) {
    total += sizeof(rendering::SubresourceRecord) + s.bytes.size() + kAlignment;
  }
  if (total > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  rendering::TexturePayloadHeader h{};
  h.width = data.width;
  h.height = data.height;
  h.faces = data.faces;
  h.mip_levels = data.mip_levels;
  h.format = static_cast<std::uint32_t>(data.format);
  h.dimension = static_cast<std::uint32_t>(data.dimension);
  h.flags = data.flags;
  h.subresource_count = u32(data.subresources.size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.subresources_offset =
      u32(out.reserve(data.subresources.size() * sizeof(rendering::SubresourceRecord)));
  for (std::size_t i = 0; i < data.subresources.size(); ++i) {
    const SubresourceData& s = data.subresources[i];
    const rendering::SubresourceRecord record{u32(out.append(s.bytes)), u32(s.bytes.size()),
                                              s.row_pitch, 0};
    out.write(h.subresources_offset + (i * sizeof(rendering::SubresourceRecord)), record);
  }
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  rendering::TextureAssetView view;
  const rendering::TextureAssetFailure decoded = rendering::decode_texture_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_material_asset(const MaterialAssetData& data,
                                             EncodeFailure& failure) {
  using E = materials::MaterialAssetError;
  failure = {};
  std::uint64_t total =
      sizeof(materials::MaterialPayloadHeader) + (kAlignment * 6U) + data.template_name.size();
  for (const NamedSwitch& s : data.switches) {
    total += sizeof(materials::SwitchRecord) + s.name.size();
  }
  for (const NamedScalar& s : data.scalars) {
    total += sizeof(materials::ScalarRecord) + s.name.size();
  }
  for (const NamedVector& v : data.vectors) {
    total += sizeof(materials::VectorRecord) + v.name.size();
  }
  for (const NamedTexture& t : data.textures) {
    total += sizeof(materials::TextureRecord) + t.name.size() + t.id.size();
  }
  if (total > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  materials::MaterialPayloadHeader h{};
  Strings strings;
  const Strings::Slice template_name = strings.add(data.template_name);
  h.template_name_offset = template_name.offset;
  h.template_name_length = template_name.length;
  std::vector<materials::SwitchRecord> switches;
  for (const NamedSwitch& s : data.switches) {
    const Strings::Slice name = strings.add(s.name);
    switches.push_back({name.offset, name.length, s.value ? 1U : 0U, 0});
  }
  std::vector<materials::ScalarRecord> scalars;
  for (const NamedScalar& s : data.scalars) {
    const Strings::Slice name = strings.add(s.name);
    scalars.push_back({name.offset, name.length, s.value, 0});
  }
  std::vector<materials::VectorRecord> vectors;
  for (const NamedVector& v : data.vectors) {
    const Strings::Slice name = strings.add(v.name);
    vectors.push_back({name.offset, name.length, v.value, 0, 0});
  }
  std::vector<materials::TextureRecord> textures;
  for (const NamedTexture& t : data.textures) {
    const Strings::Slice name = strings.add(t.name);
    const Strings::Slice id = strings.add(t.id);
    textures.push_back({name.offset, name.length, id.offset, id.length});
  }
  h.switch_count = u32(switches.size());
  h.scalar_count = u32(scalars.size());
  h.vector_count = u32(vectors.size());
  h.texture_count = u32(textures.size());
  h.string_bytes = u32(strings.bytes().size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.switches_offset = u32(out.append(std::as_bytes(std::span(switches))));
  h.scalars_offset = u32(out.append(std::as_bytes(std::span(scalars))));
  h.vectors_offset = u32(out.append(std::as_bytes(std::span(vectors))));
  h.textures_offset = u32(out.append(std::as_bytes(std::span(textures))));
  h.strings_offset = u32(out.append(strings.bytes()));
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  materials::MaterialAssetView view;
  const materials::MaterialAssetFailure decoded = materials::decode_material_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index, decoded.table);
    return {};
  }
  return payload;
}

namespace {

// A key block under construction: each array at the next 4-byte boundary,
// offsets relative to the block's start until the block is placed.
class KeyBlock {
public:
  std::uint32_t append(std::span<const std::byte> bytes) {
    data_.resize((data_.size() + 3U) / 4U * 4U);
    const auto at = static_cast<std::uint32_t>(data_.size());
    data_.insert(data_.end(), bytes.begin(), bytes.end());
    return at;
  }
  [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return data_; }

private:
  std::vector<std::byte> data_{};
};

// The channel's record, its offsets relative to the key block; false when
// its values do not fit its key count.
bool channel_record(const ClipChannelData& data, KeyBlock& keys,
                    animation::ClipChannelRecord& out) {
  out = {};
  out.constant = data.constant;
  if (data.times.empty()) {
    return true;
  }
  out.key_count = u32(data.times.size());
  out.encoding = static_cast<std::uint32_t>(data.encoding);
  if (data.values.size() != data.times.size() * animation::key_bytes(data.encoding)) {
    return false;
  }
  out.times_offset = keys.append(std::as_bytes(std::span(data.times)));
  out.values_offset = keys.append(data.values);
  return true;
}

void place_channel(animation::ClipChannelRecord& record, std::uint32_t keys_offset) noexcept {
  if (record.key_count != 0U) {
    record.times_offset += keys_offset;
    record.values_offset += keys_offset;
  }
}

std::uint64_t channel_bytes(const ClipChannelData& c) noexcept {
  return (c.times.size() * sizeof(float)) + c.values.size() + 8U;
}

} // namespace

std::vector<std::byte> encode_clip_asset(const ClipAssetData& data, EncodeFailure& failure) {
  using E = animation::ClipAssetError;
  failure = {};
  std::uint64_t total = sizeof(animation::ClipPayloadHeader) + (kAlignment * 6U);
  total += data.tracks.size() * sizeof(animation::ClipTrackRecord);
  total += data.weight_tracks.size() * sizeof(animation::ClipWeightTrackRecord);
  total += data.events.size() * sizeof(animation::ClipEventRecord);
  for (const ClipTrackData& t : data.tracks) {
    total += channel_bytes(t.rotation) + channel_bytes(t.translation) + channel_bytes(t.scale);
  }
  for (const ClipWeightTrackData& w : data.weight_tracks) {
    total += channel_bytes(w.channel) + w.name.size();
  }
  if (total > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  KeyBlock keys;
  std::vector<animation::ClipTrackRecord> tracks;
  for (std::size_t t = 0; t < data.tracks.size(); ++t) {
    const ClipTrackData& track = data.tracks[t];
    animation::ClipTrackRecord record{};
    record.bone = track.bone;
    if (!channel_record(track.rotation, keys, record.rotation) ||
        !channel_record(track.translation, keys, record.translation) ||
        !channel_record(track.scale, keys, record.scale)) {
      failure = failure_of(E::KeysOutOfBounds, u32(t));
      return {};
    }
    tracks.push_back(record);
  }
  Strings strings;
  std::vector<animation::ClipWeightTrackRecord> weights;
  for (std::size_t w = 0; w < data.weight_tracks.size(); ++w) {
    const ClipWeightTrackData& track = data.weight_tracks[w];
    animation::ClipWeightTrackRecord record{};
    const Strings::Slice name = strings.add(track.name);
    record.name_offset = name.offset;
    record.name_length = name.length;
    if (!channel_record(track.channel, keys, record.channel)) {
      failure = failure_of(E::KeysOutOfBounds, u32(w));
      return {};
    }
    weights.push_back(record);
  }
  animation::ClipPayloadHeader h{};
  h.bone_count = data.bone_count;
  h.track_count = u32(tracks.size());
  h.weight_track_count = u32(weights.size());
  h.event_count = u32(data.events.size());
  h.end = data.end;
  h.rate = data.rate;
  h.interpolation = static_cast<std::uint32_t>(data.interpolation);
  h.flags = (data.loops ? animation::kClipLoops : 0U) |
            (data.blend_in_seconds ? animation::kClipHasBlendIn : 0U) |
            (data.blend_out_seconds ? animation::kClipHasBlendOut : 0U);
  h.blend_in_seconds = data.blend_in_seconds.value_or(0.0F);
  h.blend_out_seconds = data.blend_out_seconds.value_or(0.0F);
  h.skeleton_names_hash_low = static_cast<std::uint32_t>(data.skeleton_names_hash & 0xFFFFFFFFU);
  h.skeleton_names_hash_high = static_cast<std::uint32_t>(data.skeleton_names_hash >> 32U);
  h.string_bytes = u32(strings.bytes().size());
  h.keys_bytes = u32(keys.bytes().size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.tracks_offset = u32(out.reserve(tracks.size() * sizeof(animation::ClipTrackRecord)));
  h.weight_tracks_offset =
      u32(out.reserve(weights.size() * sizeof(animation::ClipWeightTrackRecord)));
  h.events_offset = u32(out.append(std::as_bytes(std::span(data.events))));
  h.strings_offset = u32(out.append(strings.bytes()));
  h.keys_offset = u32(out.append(keys.bytes()));
  for (std::size_t t = 0; t < tracks.size(); ++t) {
    place_channel(tracks[t].rotation, h.keys_offset);
    place_channel(tracks[t].translation, h.keys_offset);
    place_channel(tracks[t].scale, h.keys_offset);
    out.write(h.tracks_offset + (t * sizeof(animation::ClipTrackRecord)), tracks[t]);
  }
  for (std::size_t w = 0; w < weights.size(); ++w) {
    place_channel(weights[w].channel, h.keys_offset);
    out.write(h.weight_tracks_offset + (w * sizeof(animation::ClipWeightTrackRecord)), weights[w]);
  }
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  animation::ClipAssetView view;
  const animation::ClipAssetFailure decoded = animation::decode_clip_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_clip_set_asset(const ClipSetData& data, EncodeFailure& failure) {
  using E = animation::ClipSetAssetError;
  failure = {};
  std::uint64_t total = sizeof(animation::ClipSetPayloadHeader) + (kAlignment * 4U);
  for (const ClipSetSampleData& sample : data.samples) {
    total += sizeof(animation::ClipSetSampleRecord) + sizeof(animation::ClipSetSegmentRecord) +
             sample.clip_id.size();
  }
  if (total > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  animation::ClipSetPayloadHeader h{};
  h.axis_count = 1;
  h.axis = {data.minimum, data.maximum, data.wrap ? 1U : 0U, data.smoothing_time};
  h.weight_speed = data.weight_speed;
  Strings strings;
  std::vector<animation::ClipSetSampleRecord> samples;
  for (const ClipSetSampleData& sample : data.samples) {
    const Strings::Slice id = strings.add(sample.clip_id);
    samples.push_back({id.offset, id.length, sample.coordinate, 0});
  }
  std::vector<animation::ClipSetSegmentRecord> segments;
  for (std::size_t i = 0; i + 1U < samples.size(); ++i) {
    segments.push_back({u32(i), u32(i + 1U)});
  }
  h.sample_count = u32(samples.size());
  h.segment_count = u32(segments.size());
  h.string_bytes = u32(strings.bytes().size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.samples_offset = u32(out.append(std::as_bytes(std::span(samples))));
  h.segments_offset = u32(out.append(std::as_bytes(std::span(segments))));
  h.strings_offset = u32(out.append(strings.bytes()));
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  animation::ClipSetAssetView view;
  const animation::ClipSetAssetFailure decoded = animation::decode_clip_set_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_rig_asset(const RigData& data, EncodeFailure& failure) {
  using E = animation::RigAssetError;
  failure = {};
  std::uint64_t total = sizeof(animation::RigPayloadHeader) + (kAlignment * 13U);
  total += data.layers.size() * sizeof(animation::RigLayerRecord);
  total += data.masks.size() * sizeof(animation::RigMaskRecord);
  total += data.chains.size() * sizeof(animation::RigChainRecord);
  total += data.nodes.size() * sizeof(animation::RigNodeRecord);
  total += data.links.size() * sizeof(animation::RigLinkRecord);
  total += data.colliders.size() * sizeof(animation::RigColliderRecord);
  total += data.roots.size() * sizeof(animation::RigRootRecord);
  total += data.aims.size() * sizeof(animation::RigAimRecord);
  for (const std::string& group : data.groups) {
    total += sizeof(animation::RigGroupRecord) + group.size();
  }
  for (const RigLayerData& layer : data.layers) {
    total += layer.name.size();
  }
  for (const std::vector<RigMaskEntryData>& mask : data.masks) {
    for (const RigMaskEntryData& entry : mask) {
      total += sizeof(animation::RigMaskEntryRecord) + entry.bone.size();
    }
  }
  for (const RigNodeData& node : data.nodes) {
    total += node.bone.size();
  }
  for (const RigColliderData& collider : data.colliders) {
    total += collider.bone.size();
  }
  for (const RigAimData& aim : data.aims) {
    total += aim.name.size() + aim.end_bone.size();
    for (const RigAimTurnData& turn : aim.turns) {
      total += sizeof(animation::RigAimTurnRecord) + turn.bone.size();
    }
  }
  if (total > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  Strings strings;
  const auto name = [&strings](std::string_view text) {
    const Strings::Slice slice = strings.add(text);
    // An empty name is no name: offset and length 0.
    return animation::RigName{slice.length == 0U ? 0U : slice.offset, slice.length};
  };
  std::vector<animation::RigLayerRecord> layers;
  layers.reserve(data.layers.size());
  for (const RigLayerData& layer : data.layers) {
    layers.push_back(
        {name(layer.name), static_cast<std::uint32_t>(layer.kind), layer.mask, layer.group, 0U});
  }
  std::vector<animation::RigMaskRecord> masks;
  masks.reserve(data.masks.size());
  std::vector<animation::RigMaskEntryRecord> entries;
  for (const std::vector<RigMaskEntryData>& mask : data.masks) {
    masks.push_back({u32(entries.size()), u32(mask.size())});
    for (const RigMaskEntryData& entry : mask) {
      entries.push_back({name(entry.bone), static_cast<std::uint32_t>(entry.kind), entry.value});
    }
  }
  std::vector<animation::RigNodeRecord> nodes;
  nodes.reserve(data.nodes.size());
  for (const RigNodeData& node : data.nodes) {
    animation::RigNodeRecord r{};
    r.parent = node.parent;
    r.place = static_cast<std::uint32_t>(node.place);
    r.a = node.a;
    r.b = node.b;
    r.bone = name(node.bone);
    r.collider_mask = node.collider_mask;
    nodes.push_back(r);
  }
  std::vector<animation::RigColliderRecord> colliders;
  colliders.reserve(data.colliders.size());
  for (const RigColliderData& collider : data.colliders) {
    animation::RigColliderRecord r = collider.record;
    r.bone = name(collider.bone);
    colliders.push_back(r);
  }
  std::vector<animation::RigAimRecord> aims;
  aims.reserve(data.aims.size());
  std::vector<animation::RigAimTurnRecord> turns;
  for (const RigAimData& aim : data.aims) {
    animation::RigAimRecord r{};
    r.name = name(aim.name);
    r.end_bone = name(aim.end_bone);
    r.first_turn = u32(turns.size());
    r.turn_count = u32(aim.turns.size());
    r.axis = aim.axis;
    r.blend_seconds = aim.blend_seconds;
    r.clamp_radians = aim.clamp_radians;
    for (const RigAimTurnData& turn : aim.turns) {
      turns.push_back({name(turn.bone), turn.share, 0});
    }
    aims.push_back(r);
  }
  std::vector<animation::RigGroupRecord> groups;
  groups.reserve(data.groups.size());
  for (const std::string& group : data.groups) {
    groups.push_back({name(group)});
  }
  animation::RigPayloadHeader h{};
  h.layer_count = u32(layers.size());
  h.mask_count = u32(masks.size());
  h.mask_entry_count = u32(entries.size());
  h.chain_count = u32(data.chains.size());
  h.node_count = u32(nodes.size());
  h.link_count = u32(data.links.size());
  h.collider_count = u32(colliders.size());
  h.root_count = u32(data.roots.size());
  h.aim_count = u32(aims.size());
  h.aim_turn_count = u32(turns.size());
  h.group_count = u32(groups.size());
  h.string_bytes = u32(strings.bytes().size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.layers_offset = u32(out.append(std::as_bytes(std::span(layers))));
  h.masks_offset = u32(out.append(std::as_bytes(std::span(masks))));
  h.mask_entries_offset = u32(out.append(std::as_bytes(std::span(entries))));
  h.chains_offset = u32(out.append(std::as_bytes(std::span(data.chains))));
  h.nodes_offset = u32(out.append(std::as_bytes(std::span(nodes))));
  h.links_offset = u32(out.append(std::as_bytes(std::span(data.links))));
  h.colliders_offset = u32(out.append(std::as_bytes(std::span(colliders))));
  h.roots_offset = u32(out.append(std::as_bytes(std::span(data.roots))));
  h.aims_offset = u32(out.append(std::as_bytes(std::span(aims))));
  h.aim_turns_offset = u32(out.append(std::as_bytes(std::span(turns))));
  h.groups_offset = u32(out.append(std::as_bytes(std::span(groups))));
  h.strings_offset = u32(out.append(strings.bytes()));
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  animation::RigAssetView view;
  const animation::RigAssetFailure decoded = animation::decode_rig_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_cloth_asset(const ClothAssetData& data, EncodeFailure& failure) {
  using E = cloth::ClothAssetError;
  failure = {};
  const std::uint64_t total = sizeof(cloth::ClothPayloadHeader) + (kAlignment * 5U) +
                              (data.particles.size() * sizeof(cloth::ClothParticleRecord)) +
                              (data.triangles.size() * sizeof(cloth::ClothTriangleRecord)) +
                              (data.tethers.size() * sizeof(cloth::ClothTetherRecord)) +
                              data.bodies_id.size();
  if (total > kMaxPayloadBytes || data.tethers.size() != data.particles.size()) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  cloth::ClothPayloadHeader h{};
  h.constants = data.constants;
  h.particle_count = u32(data.particles.size());
  h.triangle_count = u32(data.triangles.size());
  Strings strings;
  const Strings::Slice bodies = strings.add(data.bodies_id);
  h.string_bytes = u32(strings.bytes().size());
  h.bodies_id_offset = bodies.offset;
  h.bodies_id_length = bodies.length;
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.particles_offset = u32(out.append(std::as_bytes(std::span(data.particles))));
  h.triangles_offset = u32(out.append(std::as_bytes(std::span(data.triangles))));
  h.tethers_offset = u32(out.append(std::as_bytes(std::span(data.tethers))));
  h.strings_offset = u32(out.append(strings.bytes()));
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  cloth::ClothAssetView view;
  const cloth::ClothAssetFailure decoded = cloth::decode_cloth_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_bodies_asset(const BodiesAssetData& data, EncodeFailure& failure) {
  using E = cloth::BodiesAssetError;
  failure = {};
  const std::uint64_t total =
      sizeof(cloth::BodiesPayloadHeader) + (kAlignment * 4U) +
      (data.bodies.size() * sizeof(cloth::BodyRecord)) +
      (data.collider_vertices.size() * sizeof(cloth::ColliderVertexRecord)) +
      (data.collider_triangles.size() * sizeof(cloth::ColliderTriangleRecord));
  if (total > kMaxPayloadBytes) {
    failure = failure_of(E::SectionOutOfBounds, 0);
    return {};
  }
  cloth::BodiesPayloadHeader h{};
  h.body_count = u32(data.bodies.size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.bodies_offset = u32(out.append(std::as_bytes(std::span(data.bodies))));
  h.collider_vertex_count = u32(data.collider_vertices.size());
  h.collider_vertices_offset = u32(out.append(std::as_bytes(std::span(data.collider_vertices))));
  h.collider_triangle_count = u32(data.collider_triangles.size());
  h.collider_triangles_offset = u32(out.append(std::as_bytes(std::span(data.collider_triangles))));
  out.write(header_at, h);
  std::vector<std::byte> payload = out.take();
  cloth::BodiesAssetView view;
  const cloth::BodiesAssetFailure decoded = cloth::decode_bodies_asset(payload, view);
  if (decoded.error != E::None) {
    failure = failure_of(decoded.error, decoded.index);
    return {};
  }
  return payload;
}

std::vector<std::byte> encode_cooked_asset(content::AssetKind kind, const content::AssetId& id,
                                           const content::Hash& input_hash,
                                           std::span<const std::byte> payload) {
  // The default-constructed id is valid for nothing (asset_id.hpp); the
  // frame cannot be written without one, and the result is empty.
  if (id.empty()) {
    return {};
  }
  content::CookedHeaderFields fields{};
  fields.kind = kind;
  fields.payload_size = payload.size();
  fields.input_hash = input_hash;
  fields.payload_hash = content::hash_bytes(payload);
  fields.id = id.view();
  const std::size_t header_bytes = content::cooked_payload_offset(id.view().size());
  std::vector<std::byte> file(header_bytes + payload.size());
  if (content::encode_cooked_header(fields, std::span(file).first(header_bytes)) != header_bytes) {
    std::abort();
  }
  std::copy(payload.begin(), payload.end(),
            file.begin() + static_cast<std::ptrdiff_t>(header_bytes));
  return file;
}

} // namespace bw::content_converter

// The reader of a stage piece's hit records and the collision payload's
// writer (bw/content_converter/hit_reader.hpp).
#include "bw/content_converter/hit_reader.hpp"

#include "bw/content/collision_payload.hpp"
#include "bw/content_converter/cpr_container.hpp"
#include "bw/content_converter/source_bases.hpp"
#include "bw/math/frame/basis.hpp"

#include "bytes.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bw::content_converter {
namespace {

// The record's framing (the header's), offsets from the record's start.
constexpr std::size_t kShapeCountAt = 0x24;
constexpr std::size_t kShapeTableAt = 0x28;
constexpr std::size_t kRecordHeaderBytes = 0x2C;
// A shape block's fields, offsets from the block.
constexpr std::size_t kVertexCountAt = 0x24;
constexpr std::size_t kVertexDataAt = 0x28;
constexpr std::size_t kTriangleCountAt = 0x2C;
constexpr std::size_t kTriangleDataAt = 0x30;
constexpr std::size_t kFlagsAt = 0x34;
constexpr std::size_t kNameAt = 0x40;
constexpr std::size_t kNameBytes = 32;
constexpr std::size_t kBlockBytes = kNameAt + kNameBytes;
constexpr std::size_t kVertexBytes = 12;
constexpr std::size_t kTriangleBytes = 8;
// Bits 2 to 4 of the flags select the vertex layout; 1 is 12 bytes a vertex.
constexpr std::uint32_t kLayoutShift = 2;
constexpr std::uint32_t kLayoutMask = 0x7U;
constexpr std::uint32_t kTwelveByteLayout = 1;
// The bits of the flags word that say whether the game's queries read a
// shape (contract 4).
constexpr std::uint32_t kOutOfSetBit = 0x20U;
constexpr std::uint32_t kInSetBit = 0x40U;

constexpr std::string_view kChitRecord = "chit.bin";
constexpr std::string_view kEhitRecord = "ehit.bin";
constexpr std::size_t kSectionAlignment = 16;

HitReadFailure failed(HitReadError error, std::uint32_t shape) {
  return HitReadFailure{error, 0, shape};
}

bool equal_ignoring_case(std::string_view a, std::string_view b) noexcept {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           const auto lower = [](char c) {
             return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
           };
           return lower(x) == lower(y);
         });
}

// One shape block at `block` (contract 1); `out` is filled only when the
// shape reads.
HitReadFailure read_shape(std::span<const std::byte> record, std::size_t block, std::uint32_t index,
                          HitShape& out) {
  if (!bytes::within(block, kBlockBytes, record.size())) {
    return failed(HitReadError::ShapeOutOfBounds, index);
  }
  const std::uint32_t vertex_count = bytes::u32(record, block + kVertexCountAt);
  const std::uint64_t vertex_data =
      std::uint64_t{block} + bytes::u32(record, block + kVertexDataAt);
  const std::uint32_t triangle_count = bytes::u32(record, block + kTriangleCountAt);
  const std::uint64_t triangle_data =
      std::uint64_t{block} + bytes::u32(record, block + kTriangleDataAt);
  out.flags = bytes::u32(record, block + kFlagsAt);
  if (((out.flags >> kLayoutShift) & kLayoutMask) != kTwelveByteLayout) {
    return failed(HitReadError::VertexLayoutUnread, index);
  }
  if (!bytes::within(vertex_data, std::uint64_t{vertex_count} * kVertexBytes, record.size()) ||
      !bytes::within(triangle_data, std::uint64_t{triangle_count} * kTriangleBytes,
                     record.size())) {
    return failed(HitReadError::ShapeOutOfBounds, index);
  }
  const std::span<const std::byte> name = record.subspan(block + kNameAt, kNameBytes);
  const bytes::CString text = bytes::c_string(name, 0);
  if (!text.found) {
    return failed(HitReadError::NameInvalid, index);
  }
  out.name = std::string(text.text);
  out.positions.resize(static_cast<std::size_t>(vertex_count) * 3U);
  for (std::size_t vertex = 0; vertex < vertex_count; ++vertex) {
    const std::size_t at = static_cast<std::size_t>(vertex_data) + (vertex * 12U);
    const math::Vector3f engine = math::to_engine_point(
        kOriginalBasis, math::Vector3f{bytes::f32(record, at), bytes::f32(record, at + 4U),
                                       bytes::f32(record, at + 8U)});
    out.positions[vertex * 3U] = engine.x;
    out.positions[(vertex * 3U) + 1U] = engine.y;
    out.positions[(vertex * 3U) + 2U] = engine.z;
  }
  out.indices.resize(static_cast<std::size_t>(triangle_count) * 3U);
  out.attributes.resize(triangle_count);
  for (std::size_t triangle = 0; triangle < triangle_count; ++triangle) {
    const std::size_t at = static_cast<std::size_t>(triangle_data) + triangle * kTriangleBytes;
    for (std::size_t corner = 0; corner < 3U; ++corner) {
      const std::uint32_t vertex = bytes::u16(record, at + corner * 2U);
      if (vertex >= vertex_count) {
        return failed(HitReadError::IndexOutOfRange, index);
      }
      out.indices[triangle * 3U + corner] = vertex;
    }
    out.attributes[triangle] = static_cast<std::uint16_t>(bytes::u16(record, at + 6U));
  }
  return HitReadFailure{};
}

// One mesh of a part, its shapes joined (contract 5).
void join(const HitShape& shape, CollisionMeshData& mesh) {
  const auto base = static_cast<std::uint32_t>(mesh.positions.size() / 3U);
  mesh.positions.insert(mesh.positions.end(), shape.positions.begin(), shape.positions.end());
  for (const std::uint32_t index : shape.indices) {
    mesh.indices.push_back(index + base);
  }
  for (const std::uint16_t attribute : shape.attributes) {
    mesh.surfaces.push_back(static_cast<std::uint8_t>(attribute >> 8U));
  }
}

std::size_t aligned(std::size_t offset) {
  return (offset + kSectionAlignment - 1U) / kSectionAlignment * kSectionAlignment;
}

void put_u32(std::vector<std::byte>& out, std::size_t at, std::uint32_t value) {
  for (std::size_t byte = 0; byte < 4U; ++byte) {
    out[at + byte] = static_cast<std::byte>((value >> (8U * byte)) & 0xFFU);
  }
}

// The range a mesh takes in the payload's arrays, from the totals so far.
content::CollisionMeshRange range_of(const CollisionMeshData& mesh,
                                     const content::CollisionPayloadHeader& totals) {
  content::CollisionMeshRange range{};
  range.first_vertex = totals.vertex_count;
  range.vertex_count = static_cast<std::uint32_t>(mesh.positions.size() / 3U);
  range.first_index = totals.index_count;
  range.index_count = static_cast<std::uint32_t>(mesh.indices.size());
  range.first_surface = totals.surface_count;
  range.surface_count = static_cast<std::uint32_t>(mesh.surfaces.size());
  return range;
}

void put_range(std::vector<std::byte>& out, std::size_t at,
               const content::CollisionMeshRange& range) {
  put_u32(out, at, range.first_vertex);
  put_u32(out, at + 4U, range.vertex_count);
  put_u32(out, at + 8U, range.first_index);
  put_u32(out, at + 12U, range.index_count);
  put_u32(out, at + 16U, range.first_surface);
  put_u32(out, at + 20U, range.surface_count);
}

} // namespace

HitReadFailure read_hit_record(std::span<const std::byte> record, HitRecord& out) {
  out.shapes.clear();
  if (record.size() < kRecordHeaderBytes) {
    return failed(HitReadError::RecordTruncated, 0);
  }
  const std::uint32_t count = bytes::u32(record, kShapeCountAt);
  const std::uint32_t table = bytes::u32(record, kShapeTableAt);
  if (!bytes::within(table, std::uint64_t{count} * 4U, record.size())) {
    return failed(HitReadError::RecordTruncated, 0);
  }
  out.shapes.resize(count);
  for (std::uint32_t shape = 0; shape < count; ++shape) {
    const std::uint32_t block = bytes::u32(record, std::size_t{table} + std::size_t{shape} * 4U);
    const HitReadFailure read = read_shape(record, block, shape, out.shapes[shape]);
    if (!read.ok()) {
      return read;
    }
  }
  return HitReadFailure{};
}

HitReadFailure read_hit_container(const CprContainer& container, HitRecord& chit, HitRecord& ehit) {
  chit.shapes.clear();
  ehit.shapes.clear();
  const std::array<std::string_view, 2> names{kChitRecord, kEhitRecord};
  const std::array<HitRecord*, 2> outs{&chit, &ehit};
  bool found = false;
  for (std::uint32_t which = 0; which < names.size(); ++which) {
    for (const CprRecord& record : container.records()) {
      if (record.tag != RecordTag::User || !equal_ignoring_case(record.short_name, names[which])) {
        continue;
      }
      found = true;
      HitReadFailure read = read_hit_record(record.payload, *outs[which]);
      if (!read.ok()) {
        read.record = which;
        return read;
      }
      break;
    }
  }
  if (!found) {
    return failed(HitReadError::NoHitRecord, 0);
  }
  return HitReadFailure{};
}

namespace {

// Whether `name` begins with the three characters `prefix` (lower-case),
// case ignored, as the game's loader compares them: every prefix test of its
// stage-shape loader is a three-character case-insensitive compare.
bool has_prefix(std::string_view name, std::string_view prefix) noexcept {
  if (name.size() < prefix.size()) {
    return false;
  }
  for (std::size_t index = 0; index < prefix.size(); ++index) {
    const char c = name[index];
    const char lower = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    if (lower != prefix[index]) {
      return false;
    }
  }
  return true;
}

} // namespace

std::uint32_t shape_category(std::string_view name) noexcept {
  struct Prefix {
    std::string_view text;
    std::uint32_t category;
  };
  constexpr std::array kPrefixes{Prefix{"pw_", 0x1200U}, Prefix{"pc_", 0x3200U},
                                 Prefix{"np_", 0x200U},  Prefix{"ne_", 0x2100U},
                                 Prefix{"nc_", 0x2200U}, Prefix{"cc_", 0x2200U}};
  for (const Prefix& prefix : kPrefixes) {
    if (has_prefix(name, prefix.text)) {
      return prefix.category;
    }
  }
  return 0;
}

ShapeClass shape_class(std::string_view name, std::uint32_t flags) noexcept {
  if (has_prefix(name, "wa_") || has_prefix(name, "de_")) {
    return ShapeClass::Region;
  }
  if (has_prefix(name, "pp_") || has_prefix(name, "hp_") ||
      ((flags & kOutOfSetBit) != 0U && (flags & kInSetBit) == 0U)) {
    return ShapeClass::OtherSet;
  }
  return ShapeClass::Queried;
}

CollisionBuildError build_collision(const HitRecord& chit, const HitRecord& ehit,
                                    CollisionAssetData& out, SkippedShapes& skipped) {
  out.parts.clear();
  skipped = SkippedShapes{};
  std::vector<std::uint32_t> categories;
  for (const HitRecord* record : {&chit, &ehit}) {
    for (const HitShape& shape : record->shapes) {
      switch (shape_class(shape.name, shape.flags)) {
      case ShapeClass::Region:
        ++skipped.region;
        break;
      case ShapeClass::OtherSet:
        ++skipped.other_set;
        break;
      case ShapeClass::Queried:
        categories.push_back(shape_category(shape.name));
        break;
      }
    }
  }
  if (categories.empty()) {
    return CollisionBuildError::NoQueriedShape;
  }
  std::sort(categories.begin(), categories.end());
  categories.erase(std::unique(categories.begin(), categories.end()), categories.end());
  out.parts.resize(categories.size());
  for (std::size_t part = 0; part < categories.size(); ++part) {
    out.parts[part].category = categories[part];
  }
  const auto part_of = [&](const HitShape& shape) -> CollisionPartData& {
    const auto found =
        std::lower_bound(categories.begin(), categories.end(), shape_category(shape.name));
    return out.parts[static_cast<std::size_t>(found - categories.begin())];
  };
  for (const HitShape& shape : chit.shapes) {
    if (shape_class(shape.name, shape.flags) == ShapeClass::Queried) {
      join(shape, part_of(shape).simple);
    }
  }
  for (const HitShape& shape : ehit.shapes) {
    if (shape_class(shape.name, shape.flags) == ShapeClass::Queried) {
      join(shape, part_of(shape).complex);
    }
  }
  return CollisionBuildError::None;
}

std::vector<std::byte> encode_collision_payload(const CollisionAssetData& data,
                                                content::CollisionPayloadFailure& failure) {
  // Contract 6: a mesh the payload cannot state whole is refused before a
  // byte is written.
  for (std::size_t part = 0; part < data.parts.size(); ++part) {
    for (const CollisionMeshData* mesh : {&data.parts[part].simple, &data.parts[part].complex}) {
      const std::size_t triangles = mesh->indices.size() / 3U;
      if (mesh->positions.size() % 3U != 0U || mesh->indices.size() % 3U != 0U ||
          (!mesh->surfaces.empty() && mesh->surfaces.size() != triangles)) {
        failure = content::CollisionPayloadFailure{content::CollisionPayloadError::FieldInvalid,
                                                   static_cast<std::uint32_t>(part)};
        return {};
      }
    }
  }
  // Counts and offsets are 32-bit words. A part count past the layout's
  // limit is refused as the decoder names it (PartCountInvalid), before
  // the count could wrap in its word. A total or an offset past 2^32 - 1
  // would wrap in its word to a value that puts its section before the one
  // it follows or past the payload's end, the rule the decoder names
  // SectionOutOfBounds, so it is refused as that, before a byte is written.
  if (data.parts.empty() || data.parts.size() > content::kMaxCollisionParts) {
    failure = content::CollisionPayloadFailure{content::CollisionPayloadError::PartCountInvalid, 0};
    return {};
  }
  std::uint64_t vertices = 0;
  std::uint64_t index_total = 0;
  std::uint64_t surface_total = 0;
  for (const CollisionPartData& part : data.parts) {
    for (const CollisionMeshData* mesh : {&part.simple, &part.complex}) {
      vertices += mesh->positions.size() / 3U;
      index_total += mesh->indices.size();
      surface_total += mesh->surfaces.size();
    }
  }
  const std::uint64_t end =
      aligned(aligned(aligned(aligned(sizeof(content::CollisionPayloadHeader)) +
                              data.parts.size() * sizeof(content::CollisionPartRecord)) +
                      vertices * 12U) +
              index_total * 4U) +
      surface_total;
  if (end > std::numeric_limits<std::uint32_t>::max()) {
    failure =
        content::CollisionPayloadFailure{content::CollisionPayloadError::SectionOutOfBounds, 0};
    return {};
  }
  content::CollisionPayloadHeader header{};
  header.part_count = static_cast<std::uint32_t>(data.parts.size());
  std::vector<content::CollisionPartRecord> records(data.parts.size());
  for (std::size_t part = 0; part < data.parts.size(); ++part) {
    const CollisionPartData& source = data.parts[part];
    content::CollisionPartRecord& record = records[part];
    record.category = source.category;
    record.use = source.use;
    record.double_sided = source.double_sided;
    record.simple = range_of(source.simple, header);
    header.vertex_count += record.simple.vertex_count;
    header.index_count += record.simple.index_count;
    header.surface_count += record.simple.surface_count;
    record.complex = range_of(source.complex, header);
    header.vertex_count += record.complex.vertex_count;
    header.index_count += record.complex.index_count;
    header.surface_count += record.complex.surface_count;
  }
  header.parts_offset =
      static_cast<std::uint32_t>(aligned(sizeof(content::CollisionPayloadHeader)));
  header.positions_offset = static_cast<std::uint32_t>(
      aligned(header.parts_offset + records.size() * sizeof(content::CollisionPartRecord)));
  header.indices_offset = static_cast<std::uint32_t>(
      aligned(header.positions_offset + std::size_t{header.vertex_count} * 12U));
  header.surfaces_offset = static_cast<std::uint32_t>(
      aligned(header.indices_offset + std::size_t{header.index_count} * 4U));
  std::vector<std::byte> out(aligned(header.surfaces_offset + std::size_t{header.surface_count}),
                             std::byte{0});
  const std::array header_words{
      header.part_count,   header.vertex_count,     header.index_count,    header.surface_count,
      header.parts_offset, header.positions_offset, header.indices_offset, header.surfaces_offset};
  for (std::size_t word = 0; word < header_words.size(); ++word) {
    put_u32(out, word * 4U, header_words[word]);
  }
  std::size_t positions = header.positions_offset;
  std::size_t indices = header.indices_offset;
  std::size_t surfaces = header.surfaces_offset;
  for (std::size_t part = 0; part < records.size(); ++part) {
    const content::CollisionPartRecord& record = records[part];
    const std::size_t at = header.parts_offset + part * sizeof(content::CollisionPartRecord);
    put_u32(out, at, record.category);
    put_u32(out, at + 4U, record.use);
    put_u32(out, at + 8U, record.double_sided);
    put_u32(out, at + 12U, record.reserved);
    put_range(out, at + 16U, record.simple);
    put_range(out, at + 40U, record.complex);
    for (const CollisionMeshData* mesh : {&data.parts[part].simple, &data.parts[part].complex}) {
      for (const float value : mesh->positions) {
        put_u32(out, positions, std::bit_cast<std::uint32_t>(value));
        positions += 4U;
      }
      for (const std::uint32_t value : mesh->indices) {
        put_u32(out, indices, value);
        indices += 4U;
      }
      for (const std::uint8_t value : mesh->surfaces) {
        out[surfaces] = static_cast<std::byte>(value);
        ++surfaces;
      }
    }
  }
  content::CollisionPayloadView view;
  failure = content::decode_collision_payload(out, view);
  if (!failure.ok()) {
    return {};
  }
  return out;
}

} // namespace bw::content_converter

#ifndef BW_CONTENT_CONVERTER_HIT_READER_HPP
#define BW_CONTENT_CONVERTER_HIT_READER_HPP
#include "bw/content/collision_payload.hpp"
#include "bw/content_converter/cpr_container.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: reading the `chit.bin` and `ehit.bin` records of a stage
// piece's `hit/cpe_hit.cpr` into collision data, and writing that data as
// the collision payload (bw/content/collision_payload.hpp). `chit.bin` is
// the piece's coarser mesh, the one the game's own movement and camera
// queries read; `ehit.bin` is its finer mesh, with a surface id on every
// triangle.
//
// Framing of one record, little-endian, offsets from the record's start:
// 0x24 u32 shape count; 0x28 u32 offset of the shape table (0x30); the
// table holds one u32 offset per shape. A shape block, offsets from the
// block: 0x24 u32 vertex count; 0x28 u32 vertex data offset; 0x2c u32
// triangle count; 0x30 u32 triangle data offset; 0x34 u32 flags; 0x40 a
// 32-byte NUL-padded name; vertices are f32 x, y, z; triangles are 8
// bytes: three u16 vertex indices and a u16 attribute whose high byte is
// the surface id. Bits 2 to 4 of the flags select the vertex layout; 1 is
// 12 bytes a vertex, the layout of every shape that has an `ehit.bin`
// beside it.
//
// Contract.
//   1. read_hit_record(record, out) fills `out` with the record's shapes
//      in table order: each shape's name, flags, positions (three floats a
//      vertex, stored in the original's numbers and changed to the
//      engine's frame by kOriginalBasis, source_bases.hpp: (-z, -x, y);
//      that change is a rotation, so nothing is mirrored or scaled and a
//      triangle's front stays its front), triangles as stored (three
//      indices each, in the stored order) and one attribute per triangle. A record of zero shapes
//      reads as no shapes. The first rule broken names the failure and
//      its shape, and `out` is then not meaningful; with several broken,
//      which is named is not promised:
//        RecordTruncated     the record is shorter than its header or its
//                            shape table;
//        ShapeOutOfBounds    a shape's block, vertices or triangles reach
//                            past the record;
//        VertexLayoutUnread  a shape whose flags select a vertex layout
//                            other than 12 bytes a vertex;
//        IndexOutOfRange     a triangle index at or past the shape's
//                            vertex count;
//        NameInvalid         a name with no NUL in its 32 bytes.
//   2. read_hit_container(container, chit, ehit) reads the container's
//      USER records named `chit.bin` and `ehit.bin` (case ignored) with
//      read_hit_record. Either may be absent, and its shapes are then
//      none; NoHitRecord when both are. A failure carries the record (0
//      `chit.bin`, 1 `ehit.bin`).
//   3. shape_category(name) is the word the game's loader gives a shape
//      by the first three characters of its name, case ignored:
//      `pw_` 0x1200, `pc_` 0x3200, `np_` 0x200, `ne_` 0x2100, `nc_` and
//      `cc_` 0x2200, anything else 0.
//   4. shape_class(name, flags) says what a shape is to the game's own
//      queries, a name's first three characters read with case ignored:
//        Region     a name beginning `wa_` or `de_`: a volume, not
//                   collision;
//        OtherSet   a name beginning `pp_` or `hp_`, or flags with bit
//                   0x20 set and bit 0x40 clear: a shape the game keeps
//                   out of the set its queries read;
//        Queried    every other shape.
//   5. build_collision(chit, ehit, out, skipped) makes the asset's data:
//      one part per distinct category among the Queried shapes of both
//      records, parts in ascending category. A part's simple mesh is its
//      `chit.bin` shapes joined in table order and its complex mesh its
//      `ehit.bin` shapes joined in table order: positions appended as
//      stored, each triangle's indices raised by the count of vertices
//      joined before its shape, one surface per triangle, the attribute's
//      high byte. Every part's use is 0 (each mesh answers its own
//      queries) and double_sided 0 (the game's camera and movement casts meet a
//      triangle from its front only). Nothing is welded, removed or reordered, so
//      a triangle stored twice is two faces. `skipped` counts the shapes
//      of each class that are not Queried. NoQueriedShape when no shape
//      is Queried.
//   6. encode_collision_payload(data, failure) writes the payload the
//      layout header states, sections in its order, each padded with zero
//      bytes to the next 16-byte boundary, so equal data gives equal
//      bytes; decode_collision_payload accepts the bytes and gives every
//      field back. Data the decoder would refuse is not written: the
//      result is empty and `failure` holds the decoder's failure. A mesh
//      whose positions are not three floats a vertex, whose indices are
//      not three a triangle or whose surfaces are neither none nor one a
//      triangle is refused the same way, as FieldInvalid.
//
// Core guidelines read: SL.con.3 (every offset is checked before a read),
// C.183 (bytes are assembled, never type-punned), E.27, I.1 (each function
// reads its arguments and nothing else). Performance guidelines read:
// CDSA.32 (this is the one place the records become the consumer's
// layout).
namespace bw::content_converter {

struct HitShape {
  std::string name{};
  std::uint32_t flags{};
  // Three floats a vertex.
  std::vector<float> positions{};
  // Three indices a triangle.
  std::vector<std::uint32_t> indices{};
  // One a triangle.
  std::vector<std::uint16_t> attributes{};
};

struct HitRecord {
  std::vector<HitShape> shapes{};
};

enum class HitReadError : std::uint8_t {
  None,
  NoHitRecord,
  RecordTruncated,
  ShapeOutOfBounds,
  VertexLayoutUnread,
  IndexOutOfRange,
  NameInvalid,
};

struct HitReadFailure {
  HitReadError error{HitReadError::None};
  // 0 `chit.bin`, 1 `ehit.bin`; set by read_hit_container.
  std::uint32_t record{};
  std::uint32_t shape{};
  [[nodiscard]] bool ok() const noexcept { return error == HitReadError::None; }
};

[[nodiscard]] HitReadFailure read_hit_record(std::span<const std::byte> record, HitRecord& out);

[[nodiscard]] HitReadFailure read_hit_container(const CprContainer& container, HitRecord& chit,
                                                HitRecord& ehit);

[[nodiscard]] std::uint32_t shape_category(std::string_view name) noexcept;

enum class ShapeClass : std::uint8_t { Queried, Region, OtherSet };

[[nodiscard]] ShapeClass shape_class(std::string_view name, std::uint32_t flags) noexcept;

struct CollisionMeshData {
  std::vector<float> positions{};
  std::vector<std::uint32_t> indices{};
  std::vector<std::uint8_t> surfaces{};
};

struct CollisionPartData {
  std::uint32_t category{};
  std::uint32_t use{};
  std::uint32_t double_sided{};
  CollisionMeshData simple{};
  CollisionMeshData complex{};
};

struct CollisionAssetData {
  std::vector<CollisionPartData> parts{};
};

// Shapes build_collision left out, by class, over both records.
struct SkippedShapes {
  std::uint32_t region{};
  std::uint32_t other_set{};
};

enum class CollisionBuildError : std::uint8_t {
  None,
  NoQueriedShape,
};

[[nodiscard]] CollisionBuildError build_collision(const HitRecord& chit, const HitRecord& ehit,
                                                  CollisionAssetData& out, SkippedShapes& skipped);

[[nodiscard]] std::vector<std::byte>
encode_collision_payload(const CollisionAssetData& data, content::CollisionPayloadFailure& failure);

} // namespace bw::content_converter

#endif

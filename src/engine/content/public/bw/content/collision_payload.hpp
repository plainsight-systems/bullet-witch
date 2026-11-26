#ifndef BW_CONTENT_COLLISION_PAYLOAD_HPP
#define BW_CONTENT_COLLISION_PAYLOAD_HPP

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

// Responsibility: the collision payload of a cooked asset
// (docs/architecture/content.md, "Asset kinds", Collision: one stage
// piece's description: a coarser triangle mesh as its simple collision, a
// complex triangle mesh with a surface per face, and the flag saying which
// answers simple and complex queries; docs/architecture/physics.md,
// "Payload layouts ... | src/engine/content"). The converter writes it;
// physics reads it (bw/physics/collision_asset.hpp). The payload is cut
// into parts, each of which becomes one body: the shapes of the piece that
// share a category.
//
// Layout, little-endian. CollisionPayloadHeader at 0; then four sections,
// each at an offset that is a multiple of 16 from the payload's start, in
// this order: the part records, the positions (three floats a vertex), the
// indices (u32, three a triangle, each relative to its mesh's first
// vertex), the surfaces (one byte a triangle). Padding is zero.
//
// Contract (decode refuses a payload that breaks a rule below and names a
// broken rule; with several broken, which one is named is not promised):
//   1. The payload's first byte is at an address that is a multiple of 4,
//      the header fits, and every section is 16-aligned, in the order
//      above and inside the payload.
//   2. part_count is at least 1 and at most kMaxCollisionParts.
//   3. Every mesh range of every part lies inside its section: vertices
//      inside the positions, indices inside the indices with a count that
//      is a multiple of three, surfaces inside the surfaces with a count
//      of 0 or one per triangle.
//   4. Every part's `use` is 0, 1 or 2 and its `double_sided` 0 or 1;
//      every part's reserved word is 0.
//   A category is a word the converter gives a part and the game reads;
//   this layout gives it no meaning. Whether an index names a vertex of
//   its mesh, and whether a coordinate is finite, is checked by physics
//   when the part is added to a scene, not here.
//   The accessors of a decoded view view the payload's bytes, which
//   outlive the view.
//
// Core guidelines read: SL.con.3 (every range is checked before a view is
// handed out), C.183 (records are read by copy), E.27, I.1.
// Performance guidelines read: CDSA.32 (the arrays are in the layout
// physics hands its solver, viewed without a copy), CACHE.5 (positions,
// indices and surfaces are each one contiguous array).
namespace bw::content {

static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint32_t kMaxCollisionParts = 64;

struct CollisionPayloadHeader {
  std::uint32_t part_count{};
  // Totals of the three arrays: vertices, indices, surfaces.
  std::uint32_t vertex_count{};
  std::uint32_t index_count{};
  std::uint32_t surface_count{};
  std::uint32_t parts_offset{};
  std::uint32_t positions_offset{};
  std::uint32_t indices_offset{};
  std::uint32_t surfaces_offset{};
};
static_assert(sizeof(CollisionPayloadHeader) == 32);
static_assert(std::is_trivially_copyable_v<CollisionPayloadHeader>);

// One mesh of a part, as ranges of the payload's arrays. A mesh a part
// does not hold has every count 0.
struct CollisionMeshRange {
  std::uint32_t first_vertex{};
  std::uint32_t vertex_count{};
  std::uint32_t first_index{};
  std::uint32_t index_count{};
  std::uint32_t first_surface{};
  std::uint32_t surface_count{};
};
static_assert(sizeof(CollisionMeshRange) == 24);

struct CollisionPartRecord {
  std::uint32_t category{};
  // 0 each answers its own queries, 1 the simple mesh answers both, 2 the
  // complex mesh answers both.
  std::uint32_t use{};
  std::uint32_t double_sided{};
  std::uint32_t reserved{};
  CollisionMeshRange simple{};
  CollisionMeshRange complex{};
};
static_assert(sizeof(CollisionPartRecord) == 64);
static_assert(std::is_trivially_copyable_v<CollisionPartRecord>);

enum class CollisionPayloadError : std::uint8_t {
  None,
  PayloadMisaligned,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  PartCountInvalid,
  RangeOutOfBounds,
  FieldInvalid,
};

struct CollisionPayloadFailure {
  CollisionPayloadError error{CollisionPayloadError::None};
  // The part, for RangeOutOfBounds and FieldInvalid.
  std::uint32_t part{};
  [[nodiscard]] bool ok() const noexcept { return error == CollisionPayloadError::None; }
};

class CollisionPayloadView {
public:
  CollisionPayloadView() = default;
  [[nodiscard]] std::uint32_t part_count() const noexcept { return header_.part_count; }
  // Precondition: index below part_count.
  [[nodiscard]] CollisionPartRecord part(std::uint32_t index) const noexcept;
  // The arrays of one mesh range of a decoded part: three floats a vertex,
  // three indices a triangle, one byte a triangle.
  [[nodiscard]] std::span<const float> positions(const CollisionMeshRange& range) const noexcept;
  [[nodiscard]] std::span<const std::uint32_t>
  indices(const CollisionMeshRange& range) const noexcept;
  [[nodiscard]] std::span<const std::uint8_t>
  surfaces(const CollisionMeshRange& range) const noexcept;

private:
  friend CollisionPayloadFailure decode_collision_payload(std::span<const std::byte>,
                                                          CollisionPayloadView&) noexcept;
  std::span<const std::byte> payload_{};
  CollisionPayloadHeader header_{};
};

[[nodiscard]] CollisionPayloadFailure decode_collision_payload(std::span<const std::byte> payload,
                                                               CollisionPayloadView& view) noexcept;

} // namespace bw::content

#endif

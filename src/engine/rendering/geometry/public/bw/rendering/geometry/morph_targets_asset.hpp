#ifndef BW_RENDERING_GEOMETRY_MORPH_TARGETS_ASSET_HPP
#define BW_RENDERING_GEOMETRY_MORPH_TARGETS_ASSET_HPP

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the morph target payload of a cooked asset and its reader
// (docs/architecture/content.md, "Identity": `model.pw0.mesh.shapes.<n>`
// is its own asset). A set of named shapes over one mesh group's vertices:
// per vertex per target a position delta and a normal delta, each three
// IEEE single-precision floats x y z (docs/architecture/content.md, "Asset
// kinds", Morph set).
// Animation's weight tracks weight the targets by name; the geometry
// feed's shape dispatch reads the deltas in this layout
// (bw/rendering/geometry/deformation_shaders.hpp, ShapeDispatch).
// The normal delta of a vertex is the normal computed from the shaped
// positions less the normal computed from the rest positions, both by one
// function over the same faces; the writer establishes it
// (bw/content_converter/conversion.hpp) and decode does not read it.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Developer/SkeletalMeshUtilitiesCommon/Private/LODUtilities.cpp:3118-3158
// Omitted: the vertex-instance normal delta attribute of
// LODUtilities.cpp:2962-2970, 3128-3142; the original stores positions
// alone, so there is no authored delta to take.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Animation/MorphTarget.h:16-25 (a
// delta is a float position change and a float tangent-Z change).
// Omitted: the delta's source vertex index of MorphTarget.h:24-25; a set
// here is dense, one delta a vertex in the group's vertex order, so the
// index is the delta's place.
//
// Layout, little-endian, read by copy: MorphTargetsPayloadHeader at 0;
// target records at targets_offset; the delta block at deltas_offset,
// target-major then vertex-minor, kMorphDeltaBytes per vertex, the
// position delta then the normal delta; the string table at
// strings_offset. Offsets are multiples of 16 from the payload start.
//
// Contract (decode refuses a payload that breaks a rule below and names a
// broken rule; with several broken, which one is named is not promised):
//   1. The header fits; sections are 16-aligned and within the payload.
//   2. vertex_count and target_count are at least 1; the delta block,
//      target_count * vertex_count * kMorphDeltaBytes bytes from deltas_offset, ends at or
//      before strings_offset (DeltaSizeMismatch otherwise). No size is
//      stored for it.
//   3. Every target name is a non-empty slice of the string table; names
//      are unique within the asset.
//   4. group is the mesh group this set belongs to; the mesh group's
//      vertex_count equals this vertex_count. The mesh is not available
//      here, so the consumer that pairs them checks that.
//   deltas(target) is the target's bytes; the floats are not decoded
//   here.
//
// Core guidelines read: SL.con.3, C.183, Con.5 (as mesh_asset.hpp).
// Performance guidelines read: CDSA.32 (deltas stay in the layout the
// consumer reads), GDSA.18 was read and found not applicable (full-precision
// floats, no block-scaled code: a model's deltas reach hundreds of metres).
namespace bw::geometry {

static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint32_t kMorphDeltaBytes = 24;

struct MorphTargetsPayloadHeader {
  std::uint32_t group{};
  std::uint32_t vertex_count{};
  std::uint32_t target_count{};
  std::uint32_t string_bytes{};
  std::uint32_t targets_offset{};
  std::uint32_t deltas_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t reserved{};
};
static_assert(sizeof(MorphTargetsPayloadHeader) == 32);
static_assert(std::is_trivially_copyable_v<MorphTargetsPayloadHeader>);

struct MorphTargetRecord {
  std::uint32_t name_offset{};
  std::uint32_t name_length{};
  std::uint32_t reserved0{};
  std::uint32_t reserved1{};
};
static_assert(sizeof(MorphTargetRecord) == 16);

enum class MorphTargetsError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  CountZero,
  DeltaSizeMismatch,
  NameInvalid,
  NameDuplicate,
};

struct MorphTargetsFailure {
  MorphTargetsError error{MorphTargetsError::None};
  std::uint32_t index{};
};

class MorphTargetsView {
public:
  MorphTargetsView() = default;
  [[nodiscard]] const MorphTargetsPayloadHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t target_count() const noexcept { return header_.target_count; }
  // Preconditions: target below target_count.
  [[nodiscard]] std::string_view name(std::uint32_t target) const noexcept;
  [[nodiscard]] std::span<const std::byte> deltas(std::uint32_t target) const noexcept;

private:
  friend MorphTargetsFailure decode_morph_targets(std::span<const std::byte>,
                                                  MorphTargetsView&) noexcept;
  std::span<const std::byte> payload_{};
  MorphTargetsPayloadHeader header_{};
};

[[nodiscard]] MorphTargetsFailure decode_morph_targets(std::span<const std::byte> payload,
                                                       MorphTargetsView& view) noexcept;

} // namespace bw::geometry

#endif

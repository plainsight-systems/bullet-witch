#ifndef BW_ANIMATION_SKELETON_ASSET_HPP
#define BW_ANIMATION_SKELETON_ASSET_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the skeleton payload of a cooked asset and its reader
// (docs/architecture/content.md, "Asset kinds": bone hierarchy; the mesh
// names the skeleton id it binds to). A skeleton is the content's bone
// list: names, parent indices, each bone's local rest transform and its
// inverse bind matrix, the model's control points, the id of the rig the
// model is played with and the id of its secondary motion rig.
// The animation slice adds clips and bone maps' use; this header is what
// a mesh binds to and what the converter writes.
//
// Layout, little-endian, read by copy: SkeletonPayloadHeader at 0; bone
// records at bones_offset; control point records and their influence
// records; the string table at strings_offset; every offset a multiple
// of 16 from the payload start.
//
// Contract (decode refuses a payload that breaks a rule below and names a
// broken rule; with several broken, which one is named is not promised):
//   1. The header fits; sections are 16-aligned and within the payload.
//   2. bone_count is at least 1 and at most kMaxBones.
//   3. Bone k's parent is -1 for exactly one bone, and otherwise a value
//      below k (parents precede children; every shipped skeleton holds
//      this). A bone's index is its position in the table; no index is
//      stored.
//   4. Every name is a non-empty slice of the string table of at most 31
//      bytes.
//   5. Each bone's local_rest has finite components and a rotation of
//      unit length within kUnitRotationTolerance; its inverse_bind is
//      twelve finite floats, an affine matrix of three rows of four (the
//      fourth row 0 0 0 1 is implied), whose three-by-three part has a
//      finite, non-zero determinant (TransformInvalid, index the bone).
//   6. Control points (docs/architecture/animation.md, "Controls"): a
//      model's own points that a rig's chain roots stand on. Each record
//      is present or absent; a present one holds three points in the
//      model's bind space and 1 to kMaxControlPointInfluences influences
//      within the influence table, each a bone below bone_count with a
//      weight above 0; every float is finite (ControlPointInvalid, index
//      the point). A model with none has a count of 0.
//   7. rig_id: empty for a model no rig is written for, or an asset id:
//      the rig asset the model is played with (RigIdInvalid). The
//      converter states it; nothing derives it from the model's name.
//   8. secondary_id: empty for a model no secondary motion rig is cooked
//      with in this cache, or an asset id: the secondary payload
//      (bw/physics/secondary_asset.hpp) the model's bones are simulated
//      with (SecondaryIdInvalid). Its offset and length occupy the two
//      words a writer before it zeroed, so a payload that predates it
//      states none. The converter states it; nothing derives it from the
//      model's name.
//   bone_names_hash(view) is a 64-bit FNV-1a hash over the bone names in
//   bone order, each followed by one zero byte: two skeletons with the
//   same names in the same order have the same hash, and a clip states
//   the hash of the skeleton it was written against (clip_asset.hpp).
//   Rotations are quaternions x y z w. local_rest is each bone's rest
//   transform relative to its parent: what a bone a clip has no track for
//   takes. inverse_bind takes a model-space position to the bone's space
//   at the pose the mesh's vertices were bound against; row r is floats 4r
//   to 4r + 3, translation in the fourth column. The two are stored apart
//   and neither is derived from the other: the bind pose need not be the
//   rest composed down the hierarchy, and the matrix is kept as written,
//   shear included.
//
// Core guidelines read: SL.con.3, C.183, Con.5 (as mesh_asset.hpp), I.1
// (the bind is explicit data, never a pose guessed at load).
// Performance guidelines read: CACHE.5 (floats grouped by block as the
// consumer reads them), CDSA.32.
namespace bw::animation {

static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint32_t kMaxBones = 1024;
inline constexpr std::uint32_t kMaxBoneNameBytes = 31;
inline constexpr std::int32_t kNoParent = -1;
inline constexpr std::uint32_t kMaxControlPointInfluences = 3;
// Rule 5: how far a rest rotation's length may be from 1.
inline constexpr float kUnitRotationTolerance = 1.0e-4F;
inline constexpr std::size_t kInverseBindFloats = 12;

struct SkeletonPayloadHeader {
  std::uint32_t bone_count{};
  // The secondary id's offset in the string table (rule 8).
  std::uint32_t secondary_id_offset{};
  std::uint32_t string_bytes{};
  std::uint32_t control_point_count{};
  std::uint32_t bones_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t control_points_offset{};
  std::uint32_t control_point_influence_count{};
  std::uint32_t control_point_influences_offset{};
  // The rig id, a slice of the string table; length 0 for none.
  std::uint32_t rig_id_offset{};
  std::uint32_t rig_id_length{};
  // The secondary id's length; 0 for none (rule 8).
  std::uint32_t secondary_id_length{};
};
static_assert(sizeof(SkeletonPayloadHeader) == 48);
static_assert(std::is_trivially_copyable_v<SkeletonPayloadHeader>);

struct BoneTransformRecord {
  std::array<float, 4> rotation{};
  std::array<float, 3> translation{};
  std::array<float, 3> scale{};
};
static_assert(sizeof(BoneTransformRecord) == 40);

struct BoneRecord {
  std::uint32_t name_offset{};
  std::uint32_t name_length{};
  std::int32_t parent{};
  BoneTransformRecord local_rest{};
  std::array<float, kInverseBindFloats> inverse_bind{};
};
static_assert(sizeof(BoneRecord) == 100);
static_assert(std::is_trivially_copyable_v<BoneRecord>);

// One control point: three points in the model's bind space, carried by
// up to three bones at weights.
struct ControlPointRecord {
  std::uint32_t present{};
  std::array<float, 9> points{};
  std::uint32_t first_influence{};
  std::uint32_t influence_count{};
};
static_assert(sizeof(ControlPointRecord) == 48);

struct ControlPointInfluenceRecord {
  std::uint32_t bone{};
  float weight{};
};
static_assert(sizeof(ControlPointInfluenceRecord) == 8);

enum class SkeletonAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  BoneCountInvalid,
  // Not exactly one root.
  RootCountInvalid,
  // A parent at or above the bone's own index.
  ParentOrderInvalid,
  NameInvalid,
  TransformInvalid,
  ControlPointInvalid,
  RigIdInvalid,
  SecondaryIdInvalid,
};

struct SkeletonAssetFailure {
  SkeletonAssetError error{SkeletonAssetError::None};
  std::uint32_t index{};
};

class SkeletonAssetView {
public:
  SkeletonAssetView() = default;
  [[nodiscard]] const SkeletonPayloadHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t bone_count() const noexcept { return header_.bone_count; }
  // Precondition: index below bone_count.
  [[nodiscard]] BoneRecord bone(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view name(std::uint32_t index) const noexcept;
  [[nodiscard]] std::uint32_t control_point_count() const noexcept {
    return header_.control_point_count;
  }
  // Preconditions: each index is below its table's count.
  [[nodiscard]] ControlPointRecord control_point(std::uint32_t index) const noexcept;
  [[nodiscard]] ControlPointInfluenceRecord
  control_point_influence(std::uint32_t index) const noexcept;
  // Empty when the model has no rig.
  [[nodiscard]] std::string_view rig_id() const noexcept;
  // Empty when the model has no secondary motion rig in this cache.
  [[nodiscard]] std::string_view secondary_id() const noexcept;

private:
  friend SkeletonAssetFailure decode_skeleton_asset(std::span<const std::byte>,
                                                    SkeletonAssetView&) noexcept;
  std::span<const std::byte> payload_{};
  SkeletonPayloadHeader header_{};
};

[[nodiscard]] SkeletonAssetFailure decode_skeleton_asset(std::span<const std::byte> payload,
                                                         SkeletonAssetView& view) noexcept;

// Rule 7's hash. Precondition: `view` came from a decode that returned
// None.
[[nodiscard]] std::uint64_t bone_names_hash(const SkeletonAssetView& view) noexcept;

} // namespace bw::animation

#endif

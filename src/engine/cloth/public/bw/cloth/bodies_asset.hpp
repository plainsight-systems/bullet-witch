#ifndef BW_CLOTH_BODIES_ASSET_HPP
#define BW_CLOTH_BODIES_ASSET_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

// Responsibility: the bodies payload of a cooked asset and its reader
// (docs/architecture/cloth.md, "Content cloth reads"; docs/architecture/
// content.md, "Asset kinds", Bodies): one model's collision shapes, which
// the model's cloth collides with (simulation.hpp, step 7): capsules, each
// on one bone of the model's skeleton, and the collider, the model's body
// surface as skinned triangles. The converter fits the capsules to the
// model's body geometry and makes the collider from the body surface
// (bw/content_converter/cloth_conversion.hpp, rules 10, 13, 14 and 16); the
// cloth asset names the bodies asset it collides with (cloth_asset.hpp,
// rule 7).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
// ChaosClothingSimulationCollider.cpp:539-568 (one physics asset holds the shapes and the
// skinned triangle mesh, and every element of it collides)
//
// Units are metres. A body's space is its bone's own; the collider's is the
// model's at the bind pose. y up.
//
// Layout, little-endian, every record trivially copyable with no padding,
// read by copy: BodiesPayloadHeader at 0; then, at the offsets it names,
// each a multiple of 16 from the payload start, body_count body records,
// collider_vertex_count collider vertex records and
// collider_triangle_count collider triangle records.
//   BodyRecord, 40 bytes:
//   0   u32       bone: the skeleton bone the body is on
//   4   f32[3]    centre, in the bone's space
//   16  f32[3]    axis, a unit vector in the bone's space
//   28  f32       radius
//   32  f32       length: the segment between the two cap centres, so the
//                 capsule is every point within `radius` of the segment
//                 from centre - axis * length / 2 to centre + axis *
//                 length / 2
//   36  u32       reserved, 0
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Classes/PhysicsEngine/
// SphylElem.h:34-40 (a capsule's length is the segment between its cap centres)
// Source: Unreal Engine, f45729c0b6f0, Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/
// ChaosCloth/ChaosClothingSimulationCollider.cpp:575-609, 622-675 (cloth takes a capsule as
// spheres of its radius at centre +- length / 2 and their connection)
//   ColliderVertexRecord, 48 bytes:
//   0   f32[3]    bind position, model space at the bind pose
//   12  u32[4]    bones: skeleton bones
//   28  f32[4]    weights; a slot of weight 0 is unused
//   44  u32       reserved, 0
//   ColliderTriangleRecord, 12 bytes: three collider vertex indices u32,
//   in the mesh's winding, whose (B - A) x (C - A) looks out of the body
//   for a triangle drawn once; of a twin pair the converter keeps the
//   member it judges outward, and drops both where it cannot judge, which
//   leaves a hole only a capsule covers (cloth_conversion.hpp, rule 16b).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Developer/PhysicsUtilities/Private/PhysicsAssetUtils.cpp:1297-1479 (a skinned
// triangle mesh: welded positions, each with up to twelve bone influences, and triangles)
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Public/GPUSkinPublicDefs.h:12
// Difference: the source's vertex holds twelve influences, its vertex
// format's count; here four, this vertex format's count
// (bw/rendering/geometry/mesh_asset.hpp).
//
// Contract (decode_bodies_asset refuses a payload that breaks a rule below
// and names a broken rule; with several broken, which one is named is not
// promised; a payload that decodes satisfies all of these):
//   1. The header fits; each section is 16-aligned and ends within the
//      payload (HeaderTruncated, SectionMisaligned, SectionOutOfBounds).
//   2. There is at least one body (NoBodies).
//   Every float of a body is finite; a float that is not breaks the rule of
//   its field below.
//   3. Each body's axis is a finite unit vector, its length within 0.0001
//      of 1 (AxisNotUnit, index the body).
//   4. Each body's radius is finite and above 0 (RadiusInvalid, index the
//      body).
//   5. Each body's length is finite and at least 0 (LengthInvalid, index
//      the body).
//   6. Each body's centre is finite (CentreInvalid, index the body).
//   7. Each collider vertex's bind position is finite
//      (ColliderPositionInvalid, index the vertex).
//   8. Each collider vertex's four weights are each finite and at least
//      0 and sum to 1 within 0.0001 (ColliderWeightsInvalid, index the
//      vertex).
//   9. Every index of a collider triangle is below collider_vertex_count
//      (ColliderIndexOutOfRange, index the triangle); no triangle names one
//      vertex twice or has an area of 0 at the bind positions, |(B - A) x
//      (C - A)| = 0 (ColliderTriangleDegenerate, index the triangle).
//   A collider of no vertex and no triangle is valid: nothing is skinned
//   and no particle meets it.
//   Whether a body's or a collider weight's bone exists in a skeleton is
//   not a rule of the asset: the scene checks it against the model's
//   skeleton (bw/rendering/model_scene.hpp, contract 1f).
//
// Core guidelines read: SL.con.3 (every offset and count checked before a
// read), I.1 (the view is a function of the bytes alone).
namespace bw::cloth {
static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint32_t kMaxColliderInfluences = 4;

struct BodiesPayloadHeader {
  std::uint32_t body_count{};
  std::uint32_t bodies_offset{};
  std::uint32_t collider_vertex_count{};
  std::uint32_t collider_vertices_offset{};
  std::uint32_t collider_triangle_count{};
  std::uint32_t collider_triangles_offset{};
  std::uint32_t reserved0{};
  std::uint32_t reserved1{};
};
static_assert(sizeof(BodiesPayloadHeader) == 32);
static_assert(std::is_trivially_copyable_v<BodiesPayloadHeader>);

struct BodyRecord {
  std::uint32_t bone{};
  std::array<float, 3> centre{};
  std::array<float, 3> axis{};
  float radius{};
  float length{};
  std::uint32_t reserved{};
};
static_assert(sizeof(BodyRecord) == 40);
static_assert(std::is_trivially_copyable_v<BodyRecord>);

struct ColliderVertexRecord {
  std::array<float, 3> bind_position{};
  std::array<std::uint32_t, kMaxColliderInfluences> bones{};
  std::array<float, kMaxColliderInfluences> weights{};
  std::uint32_t reserved{};
};
static_assert(sizeof(ColliderVertexRecord) == 48);
static_assert(std::is_trivially_copyable_v<ColliderVertexRecord>);

struct ColliderTriangleRecord {
  std::array<std::uint32_t, 3> vertices{};
};
static_assert(sizeof(ColliderTriangleRecord) == 12);
static_assert(std::is_trivially_copyable_v<ColliderTriangleRecord>);

enum class BodiesAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  NoBodies,
  AxisNotUnit,
  RadiusInvalid,
  LengthInvalid,
  CentreInvalid,
  ColliderPositionInvalid,
  ColliderWeightsInvalid,
  ColliderIndexOutOfRange,
  ColliderTriangleDegenerate,
};

struct BodiesAssetFailure {
  BodiesAssetError error{BodiesAssetError::None};
  // The body, collider vertex or collider triangle concerned, or 0.
  std::uint32_t index{};
};

// A validated view over payload bytes the caller keeps alive.
class BodiesAssetView {
public:
  BodiesAssetView() = default;
  [[nodiscard]] std::uint32_t body_count() const noexcept { return header_.body_count; }
  // Precondition: index below body_count.
  [[nodiscard]] BodyRecord body(std::uint32_t index) const noexcept;
  [[nodiscard]] std::uint32_t collider_vertex_count() const noexcept {
    return header_.collider_vertex_count;
  }
  [[nodiscard]] std::uint32_t collider_triangle_count() const noexcept {
    return header_.collider_triangle_count;
  }
  // Preconditions: the index is below the matching count.
  [[nodiscard]] ColliderVertexRecord collider_vertex(std::uint32_t index) const noexcept;
  [[nodiscard]] ColliderTriangleRecord collider_triangle(std::uint32_t index) const noexcept;

private:
  friend BodiesAssetFailure decode_bodies_asset(std::span<const std::byte>,
                                                BodiesAssetView&) noexcept;
  std::span<const std::byte> payload_{};
  BodiesPayloadHeader header_{};
};

// Fills `view` and returns None, or returns a failure and leaves `view`
// unspecified.
[[nodiscard]] BodiesAssetFailure decode_bodies_asset(std::span<const std::byte> payload,
                                                     BodiesAssetView& view) noexcept;

} // namespace bw::cloth

#endif

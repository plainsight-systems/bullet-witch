#ifndef BW_RENDERING_GEOMETRY_MESH_ASSET_HPP
#define BW_RENDERING_GEOMETRY_MESH_ASSET_HPP
#include "bw/rendering/geometry/vertex_streams.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the mesh payload of a cooked asset and its reader
// (docs/architecture/content.md, "Asset kinds": vertex streams in the
// vertex-pulling layout, a 16-bit index buffer, a draw list with base vertex
// and material ids, clusters as index ranges each with a box, detail levels
// as cluster ranges each with a screen size, bounds, the skeleton id it
// binds to; readers of a payload live with the consuming system). The converter writes this
// layout; the renderer uploads the stream and index bytes as they are and
// pulls vertices with vertex_streams.hpp.
//
// What a mesh is: one or more groups, each with its own vertex layout, one
// or two vertex streams and one index buffer; draws under a group, each a
// triangle-list range with a base vertex, a material and the number it is
// shown or hidden by; a bone map per
// skinned draw listing skeleton bone positions; an axis-aligned box, a
// center and a radius; morph targets for some groups; clusters, each a run
// of whole triangles of one draw with the box of its vertices and, when
// its draw is bound whole to one bone, that bone; detail levels, each a run
// of clusters with the screen size it is chosen at. A Tangent
// attribute's w is the bitangent's sign, -1 or +1, equal over the vertices
// of each triangle; the writer establishes it and decode does not read it.
//
// Layout, little-endian, every record trivially copyable with no padding,
// read by copy (memcpy) from the payload bytes, never by pointer cast:
//   MeshPayloadHeader at 0; then at the offsets it names, each a multiple
//   of 16 from the payload start: group records, draw records, bone map
//   records, bone entries (u32 skeleton bone positions), the string table
//   (bytes, no terminators), cluster records, level records, track
//   binding records, and each
//   group's stream and index bytes and, when it has one, its cloth binding
//   records at the offsets its record names. Offsets are from the payload
//   start.
//
// Contract (decode_mesh_asset refuses a payload that breaks a rule below and
// names a broken rule; with several broken, which one is named is not
// promised; a payload that decodes satisfies all of these):
//   1. The header fits, every section offset is a multiple of 16 and every
//      section ends within the payload.
//   2. Each group's attribute and stream fields form a VertexStreamLayout
//      that validate_vertex_stream_layout accepts; attribute and element
//      type bytes are enumerators of VertexAttribute and VertexElementType.
//   3. Each group's stream s has size vertex_count * stride(s), lies within
//      the payload at a 16-aligned offset, and stream1 fields are zero when
//      stream_count is 1; vertex_count is at least 1.
//   4. Each group's index range holds index_count 16-bit indices, a
//      multiple of 3 and at least 3, within the payload at a 16-aligned
//      offset.
//   5. The groups' draw ranges [first_draw, first_draw + draw_count) are
//      consecutive, in group order, and cover every draw once.
//   6. Each draw: index_count is a multiple of 3 and at least 3;
//      first_index + index_count is within its group's index_count;
//      base_vertex + min_index + vertex_count is within its group's
//      vertex_count; material is below material_count or kNoMaterial;
//      bone_map is below bone_map_count or kNoBoneMap; visibility is
//      below kVisibilityNumbers (DrawVisibilityInvalid). The indices
//      themselves are not read: the shader adds base_vertex, and the draw's
//      vertex range is what validate_vertex_range checks at draw time.
//      A draw's visibility number is the key a placed mesh shows and hides
//      its draws by: the draws of one number are shown or hidden together,
//      and a hidden draw is given to no pass (bw/rendering/model_scene.hpp,
//      contract 1g). Several draws may carry one number; most carry 0.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Components/SkinnedMeshComponent.cpp:4035-4083
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/SkeletalMeshSceneProxy.cpp:608-612, 700-704
//      Omitted: the per-detail-level hidden list and the asset's own
//      disabled flag of those files; a mesh here has one detail level and
//      the content disables nothing by itself.
//   7. Bone map entry ranges are within bone_entry_count. Entries are
//      skeleton bone positions and are not checked against the skeleton
//      here; the consumer that binds the skeleton checks them.
//   8. skeleton id: the string table slice, empty when the mesh has no
//      skeleton; when present it validates as an asset id. Material ids are
//      not stored: draw.material i names "<mesh id>.material.<i>"
//      (content asset_id.hpp, split_asset_id).
//      cloth id: the string table slice, empty when the model has no
//      garment; when present it validates as an asset id
//      (ClothIdInvalid): the cloth asset of the model
//      (bw/cloth/cloth_asset.hpp), which names the model's bodies. The
//      converter states it; nothing derives it from the model's name.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Classes/Engine/SkeletalMesh.h:2290-2297 (the mesh holds its
//      clothing assets; the skeleton holds none)
//   9. morph_set: kNoMorphSet, or n for the asset "<mesh id>.shapes.<n>";
//      the shapes asset names this group and its vertex count.
//  10. Each cluster: draw is below draw_count
//      (ClusterDrawOutOfRange); index_count is a multiple of 3, at least 3
//      and at most kMaxClusterIndices, and [first_index, first_index +
//      index_count) lies within its draw's index range, first_index in the
//      draw's group's index buffer as the draw's is
//      (ClusterIndexRangeInvalid); bone is kNoClusterBone unless its draw
//      has a bone map (ClusterBoneWithoutMap). The box is not checked
//      against the vertices.
//  11. Levels: level_count is 1 to kMaxMeshLevels; the levels' cluster
//      ranges [first_cluster, first_cluster + cluster_count) are
//      consecutive, in level order, each at least one cluster, and cover
//      every cluster once (LevelRangeInvalid); within a level the
//      clusters' draw indices do not decrease, so a draw's clusters at a
//      level are one run (ClusterOrderInvalid). Level 0 is the most
//      detailed. screen_size is not checked.
//  12. A deformable group, one whose layout has BoneSlots or whose
//      morph_set is not kNoMorphSet, has two streams: stream 0 holds
//      Position, Normal and, when the layout has one, Tangent, and nothing
//      else; stream 1 holds every other attribute
//      (DeformableStreamsInvalid; docs/architecture/geometry.md, invariant
//      2). A group that is neither keeps its streams as authored.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/GPUSkinCache.cpp:296-358 (the dispatch's output is a
//      position and tangent stream of its own, beside the mesh's other attributes).
//      Omitted: the separate position buffer and two-entry tangent buffer of
//      that file; the copy keeps stream 0's own layout so the vertex fetch
//      reads it with the mesh's attribute table.
//  13. In a group whose layout has BoneSlots the draws' vertex ranges
//      [base_vertex + min_index, base_vertex + min_index + vertex_count)
//      are pairwise disjoint (DrawVertexRangesOverlap, index the later
//      draw): each vertex is skinned once, through the bone map of the one
//      draw that holds it (geometry.md, invariant 7).
//  14. Track bindings (docs/architecture/materials.md, invariant 10): each
//      names a draw below draw_count that has a material
//      (TrackBindingDrawInvalid) and carries a track name and a parameter
//      name, each a non-empty slice of the string table
//      (TrackBindingNameInvalid). Whether the parameter is a scalar of the
//      draw's material's template is not checked here; the material
//      system checks it when it binds
//      (bw/rendering/materials/track_binding.hpp).
//  15. Cloth binding (docs/architecture/geometry.md, invariant 14): a
//      group's cloth_binding_offset is kNoClothBinding, or the offset of
//      vertex_count MeshClothBindingRecord records, one a vertex of the
//      group in vertex order, 16-aligned and within the payload
//      (ClothBindingOutOfBounds, index the group). Whether a record's
//      particle indices name particles of the model's cloth is not checked
//      here; the geometry feed checks them when the model is placed
//      (skinned_instances.hpp, contract 2a). No other field is checked.
//      A record: the three particles of the simulated triangle the vertex
//      follows; for the position, for the tip of the normal and for the
//      tip of the tangent, three barycentric weights over those particles
//      and a distance along their interpolated normal; and a blend, 0
//      simulated to 1 skinned. What the dispatch does with it is
//      skinned_instances.hpp's contract 5.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Public/SkeletalMeshTypes.h:90-131
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/ChaosClothAsset/Source/ChaosClothAsset/Public/ChaosClothAsset/
//      CollectionClothFacade.h:111-124, 204-221
//      Omitted: up to five weighted triangles a vertex (ProxyDeformerNode.h:183-192,
//      227-252, the multiple-influence option). Off by default; the converter binds each
//      vertex to one triangle.
//   Omitted: the rest box per bone (content.md, Mesh row). Its one reader is
//   the rebuild signal of a traced target (geometry.md, invariant 11), and
//   no target of the tree traces rays. Bounds: max, min, center, radius.
//   They are not checked against the vertices; a mesh may carry zeros.
//
// A cluster is the unit culling tests and a draw record draws
// (docs/architecture/scene.md, invariant 6). The 128-triangle ceiling is
// the converter's rule and this reader's bound.
// A cluster record carries a plain box and no backface or visibility data:
// the dispatch tests a box against a frustum and a hierarchy and nothing
// else.
//
// Core guidelines read: SL.con.3 (every offset and count is checked before
// use), C.183 (records are copied out of the bytes, no punning), I.1 and
// Con.5 (the view is a pure function of the bytes), ES.46 (every field has
// an explicit width). Performance guidelines read: CDSA.32 (buffers are in
// the GPU's layout and are handed over without a copy), CACHE.2 and
// CACHE.5 (records are declared with their byte layout stated and
// asserted), GDSA.12 (draws, groups and maps are indexed directly).
namespace bw::geometry {

static_assert(std::endian::native == std::endian::little,
              "cooked payloads are little-endian and are read on little-endian targets");

inline constexpr std::uint32_t kMeshSectionAlignment = 16;
inline constexpr std::uint32_t kNoMaterial = 0xFFFFFFFFU;
inline constexpr std::uint32_t kNoBoneMap = 0xFFFFFFFFU;
inline constexpr std::uint32_t kNoMorphSet = 0xFFFFFFFFU;
inline constexpr std::uint32_t kNoClusterBone = 0xFFFFFFFFU;
// A group with no cloth binding (rule 15): no section starts at 0, where the
// header is.
inline constexpr std::uint32_t kNoClothBinding = 0;
// 128 triangles.
inline constexpr std::uint32_t kMaxClusterIndices = 384;
inline constexpr std::uint32_t kMaxMeshLevels = 8;
// A draw's visibility number is below this (rule 6).
inline constexpr std::uint32_t kVisibilityNumbers = 256;

struct MeshPayloadHeader {
  std::uint32_t group_count{};
  std::uint32_t draw_count{};
  std::uint32_t material_count{};
  std::uint32_t bone_map_count{};
  std::uint32_t bone_entry_count{};
  std::uint32_t string_bytes{};
  std::uint32_t skeleton_id_offset{};
  std::uint32_t skeleton_id_length{};
  std::array<float, 3> bounds_max{};
  std::array<float, 3> bounds_min{};
  std::array<float, 3> center{};
  float radius{};
  std::uint32_t groups_offset{};
  std::uint32_t draws_offset{};
  std::uint32_t bone_maps_offset{};
  std::uint32_t bone_entries_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t cluster_count{};
  std::uint32_t level_count{};
  std::uint32_t clusters_offset{};
  std::uint32_t levels_offset{};
  std::uint32_t track_binding_count{};
  std::uint32_t track_bindings_offset{};
  // Rule 8: the cloth id, a slice of the string table; length 0 for none.
  std::uint32_t cloth_id_offset{};
  std::uint32_t cloth_id_length{};
};
static_assert(sizeof(MeshPayloadHeader) == 124);
static_assert(std::is_trivially_copyable_v<MeshPayloadHeader>);

struct MeshAttributeRecord {
  std::uint8_t attribute{};
  std::uint8_t type{};
  std::uint8_t stream{};
  std::uint8_t reserved{};
  std::uint32_t offset{};
};
static_assert(sizeof(MeshAttributeRecord) == 8);

struct MeshGroupRecord {
  std::array<MeshAttributeRecord, kVertexAttributeCount> attributes{};
  std::uint32_t stride0{};
  std::uint32_t stride1{};
  std::uint8_t attribute_count{};
  std::uint8_t stream_count{};
  std::uint8_t reserved0{};
  std::uint8_t reserved1{};
  std::uint32_t vertex_count{};
  std::uint32_t stream0_offset{};
  std::uint32_t stream0_size{};
  std::uint32_t stream1_offset{};
  std::uint32_t stream1_size{};
  std::uint32_t index_offset{};
  std::uint32_t index_count{};
  std::uint32_t first_draw{};
  std::uint32_t draw_count{};
  std::uint32_t morph_set{};
  // Rule 15: kNoClothBinding, or the offset of the group's binding records.
  std::uint32_t cloth_binding_offset{kNoClothBinding};
};
static_assert(sizeof(MeshGroupRecord) == 152);
static_assert(std::is_trivially_copyable_v<MeshGroupRecord>);

struct MeshDrawRecord {
  std::uint32_t base_vertex{};
  std::uint32_t min_index{};
  std::uint32_t vertex_count{};
  std::uint32_t first_index{};
  std::uint32_t index_count{};
  std::uint32_t material{};
  std::uint32_t bone_map{};
  // Rule 6: the number its placed mesh shows or hides it by.
  std::uint32_t visibility{};
};
static_assert(sizeof(MeshDrawRecord) == 32);

struct MeshBoneMapRecord {
  std::uint32_t first_entry{};
  std::uint32_t entry_count{};
};
static_assert(sizeof(MeshBoneMapRecord) == 8);

// One cluster: a run of whole triangles of one draw. first_index is in the
// draw's group's index buffer; the box is in the mesh's space; bone is the
// skeleton bone position every vertex of the draw is bound to at full
// weight, or kNoClusterBone.
struct MeshClusterRecord {
  std::uint32_t first_index{};
  std::uint32_t index_count{};
  std::uint32_t draw{};
  std::uint32_t bone{kNoClusterBone};
  std::array<float, 3> box_min{};
  std::array<float, 3> box_max{};
};
static_assert(sizeof(MeshClusterRecord) == 40);

// One detail level: a run of clusters and the screen size it is chosen at
// (bw/rendering/scene/detail_level.hpp).
struct MeshLevelRecord {
  std::uint32_t first_cluster{};
  std::uint32_t cluster_count{};
  float screen_size{};
  std::uint32_t reserved{};
};
static_assert(sizeof(MeshLevelRecord) == 16);

// One track binding: the value animation publishes for the track of this
// name is written into this scalar parameter of the draw's material.
struct MeshTrackBindingRecord {
  std::uint32_t track_offset{};
  std::uint32_t track_length{};
  std::uint32_t parameter_offset{};
  std::uint32_t parameter_length{};
  std::uint32_t draw{};
  std::uint32_t reserved{};
};
static_assert(sizeof(MeshTrackBindingRecord) == 24);

// One vertex's cloth binding (rule 15), 64 bytes:
//   0  particles u32[3]
//   12 position: barycentrics f32[3], distance f32
//   28 normal tip: barycentrics f32[3], distance f32
//   44 tangent tip: barycentrics f32[3], distance f32
//   60 blend f32, 0 simulated to 1 skinned
struct MeshClothBindingRecord {
  std::array<std::uint32_t, 3> particles{};
  std::array<float, 3> position_barycentrics{};
  float position_distance{};
  std::array<float, 3> normal_barycentrics{};
  float normal_distance{};
  std::array<float, 3> tangent_barycentrics{};
  float tangent_distance{};
  float blend{};
};
static_assert(sizeof(MeshClothBindingRecord) == 64);
static_assert(std::is_trivially_copyable_v<MeshClothBindingRecord>);

// Named failures; the index of the group, draw, map, cluster, level or
// binding concerned is reported beside it.
enum class MeshAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  NoGroups,
  AttributeUnknown,
  // validate_vertex_stream_layout refused the group's layout; the
  // VertexStreamError is reported beside it.
  LayoutInvalid,
  VertexCountZero,
  StreamSizeMismatch,
  StreamOutOfBounds,
  IndexCountInvalid,
  IndexOutOfBounds,
  DrawRangeInvalid,
  DrawIndexRangeInvalid,
  DrawVertexRangeInvalid,
  MaterialOutOfRange,
  BoneMapOutOfRange,
  BoneEntriesOutOfRange,
  SkeletonIdInvalid,
  ClusterDrawOutOfRange,
  ClusterIndexRangeInvalid,
  ClusterBoneWithoutMap,
  LevelRangeInvalid,
  ClusterOrderInvalid,
  DeformableStreamsInvalid,
  DrawVertexRangesOverlap,
  TrackBindingDrawInvalid,
  TrackBindingNameInvalid,
  DrawVisibilityInvalid,
  ClothIdInvalid,
  ClothBindingOutOfBounds,
};

struct MeshAssetFailure {
  MeshAssetError error{MeshAssetError::None};
  // The group, draw, bone map, cluster or level index concerned, or 0.
  std::uint32_t index{};
  VertexStreamError layout_error{VertexStreamError::None};
};

// A validated view over payload bytes the caller keeps alive.
class MeshAssetView {
public:
  MeshAssetView() = default;
  [[nodiscard]] const MeshPayloadHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t group_count() const noexcept { return header_.group_count; }
  [[nodiscard]] std::uint32_t draw_count() const noexcept { return header_.draw_count; }
  [[nodiscard]] std::uint32_t bone_map_count() const noexcept { return header_.bone_map_count; }
  [[nodiscard]] std::uint32_t cluster_count() const noexcept { return header_.cluster_count; }
  [[nodiscard]] std::uint32_t level_count() const noexcept { return header_.level_count; }
  [[nodiscard]] std::uint32_t track_binding_count() const noexcept {
    return header_.track_binding_count;
  }
  // Preconditions: the index is below the matching count.
  [[nodiscard]] MeshGroupRecord group(std::uint32_t index) const noexcept;
  [[nodiscard]] MeshDrawRecord draw(std::uint32_t index) const noexcept;
  [[nodiscard]] MeshBoneMapRecord bone_map(std::uint32_t index) const noexcept;
  [[nodiscard]] std::uint32_t bone_entry(std::uint32_t index) const noexcept;
  [[nodiscard]] MeshClusterRecord cluster(std::uint32_t index) const noexcept;
  [[nodiscard]] MeshLevelRecord level(std::uint32_t index) const noexcept;
  [[nodiscard]] MeshTrackBindingRecord track_binding(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view track_binding_track(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view track_binding_parameter(std::uint32_t index) const noexcept;
  // The VertexStreamLayout the group's record states; validated by decode.
  [[nodiscard]] VertexStreamLayout layout(const MeshGroupRecord& group) const noexcept;
  // stream is 0 or 1 and below the group's stream_count.
  [[nodiscard]] std::span<const std::byte> stream_bytes(const MeshGroupRecord& group,
                                                        std::uint32_t stream) const noexcept;
  [[nodiscard]] std::span<const std::byte> index_bytes(const MeshGroupRecord& group) const noexcept;
  [[nodiscard]] std::string_view skeleton_id() const noexcept;
  // Rule 8: empty when the model has no garment.
  [[nodiscard]] std::string_view cloth_id() const noexcept;
  // Rule 15. Preconditions: the group's cloth_binding_offset is not
  // kNoClothBinding and vertex is below its vertex_count.
  [[nodiscard]] MeshClothBindingRecord cloth_binding(const MeshGroupRecord& group,
                                                     std::uint32_t vertex) const noexcept;
  [[nodiscard]] std::span<const std::byte> payload() const noexcept { return payload_; }

private:
  friend struct MeshAssetDecode;
  friend MeshAssetFailure decode_mesh_asset(std::span<const std::byte>, MeshAssetView&) noexcept;
  std::span<const std::byte> payload_{};
  MeshPayloadHeader header_{};
};

// Fills `view` and returns None, or returns a failure and leaves
// `view` unspecified.
[[nodiscard]] MeshAssetFailure decode_mesh_asset(std::span<const std::byte> payload,
                                                 MeshAssetView& view) noexcept;

} // namespace bw::geometry

#endif

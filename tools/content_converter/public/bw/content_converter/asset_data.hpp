#ifndef BW_CONTENT_CONVERTER_ASSET_DATA_HPP
#define BW_CONTENT_CONVERTER_ASSET_DATA_HPP
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/texture_asset.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Responsibility: the owning, in-memory form of each asset kind the
// converter builds, and the encoders that write each into the payload
// layout its consuming system's header declares (mesh_asset.hpp,
// morph_targets_asset.hpp, skeleton_asset.hpp, texture_asset.hpp,
// material_asset.hpp, clip_asset.hpp, clip_set_asset.hpp, rig_asset.hpp, cloth_asset.hpp,
// bodies_asset.hpp) and into the cooked frame
// (cooked_asset.hpp). The runtime never encodes, so the encoders live in the tool; the layouts live
// with the readers, so there is one definition of each (docs/architecture/content.md, "Boundaries":
// the converter shares the format and id code with the runtime and nothing else).
//
// Contract.
//   Each encode_* produces bytes that the matching decode_* accepts and
//   that round-trip every field; sections are laid out in the order the
//   layout header states, each padded with zero bytes to the next 16-byte
//   boundary, so equal data gives equal bytes on every host.
//   encode_* validates its input against the same rules the decoder
//   checks and returns the decoder's error instead of writing bytes that
//   would not load.
//   encode_cooked_asset frames a payload: the header with the given kind,
//   id and input hash, payload_hash computed here, then the payload.
//
// Core guidelines read: R.1 (vectors own every buffer), I.1 (an encoder is
// a pure function of its data), E.27 (the decoder's named error is the
// encoder's). Performance guidelines read: CDSA.32 (this is the one place
// content is transformed into the consumer's layout).
namespace bw::content_converter {

struct MeshGroupData {
  geometry::VertexStreamLayout layout{};
  std::uint32_t vertex_count{};
  std::vector<std::byte> stream0{};
  std::vector<std::byte> stream1{};
  std::vector<std::uint16_t> indices{};
  std::uint32_t first_draw{};
  std::uint32_t draw_count{};
  std::uint32_t morph_set{geometry::kNoMorphSet};
  // Empty, or one record a vertex (mesh_asset.hpp, rule 15); the encoder
  // writes the section and the offset.
  std::vector<geometry::MeshClothBindingRecord> cloth_binding{};
};

struct MeshTrackBindingData {
  std::string track{};
  std::string parameter{};
  std::uint32_t draw{};
};
struct MeshAssetData {
  std::vector<MeshGroupData> groups{};
  std::vector<geometry::MeshDrawRecord> draws{};
  std::uint32_t material_count{};
  std::vector<std::vector<std::uint32_t>> bone_maps{};
  // The cluster and level tables of mesh_asset.hpp, rules 10 and 11;
  // build_clusters (clusters.hpp) fills both.
  std::vector<geometry::MeshClusterRecord> clusters{};
  std::vector<geometry::MeshLevelRecord> levels{};
  // The track bindings of mesh_asset.hpp, rule 14.
  std::vector<MeshTrackBindingData> track_bindings{};
  std::array<float, 3> bounds_max{};
  std::array<float, 3> bounds_min{};
  std::array<float, 3> center{};
  float radius{};
  std::string skeleton_id{};
  // mesh_asset.hpp, rule 8; empty for a model with no garment.
  std::string cloth_id{};
};

struct MorphTargetData {
  std::string name{};
  // vertex_count * kMorphDeltaBytes: the stored position delta, then the
  // normal delta the conversion computes (conversion.hpp).
  std::vector<std::byte> deltas{};
};
struct MorphTargetsData {
  std::uint32_t group{};
  std::uint32_t vertex_count{};
  std::vector<MorphTargetData> targets{};
};

struct BoneData {
  std::string name{};
  std::uint32_t id{};
  std::int32_t parent{};
  std::uint32_t field_12{};
  std::int32_t field_20{};
  animation::BoneTransformRecord a{};
  animation::BoneTransformRecord b{};
};
struct ControlPointAssetData {
  bool present{};
  std::array<float, 9> points{};
  std::vector<std::uint32_t> bones{};
  std::vector<float> weights{};
};
struct SkeletonAssetData {
  animation::BindBlock bind_block{animation::BindBlock::Unknown};
  std::vector<BoneData> bones{};
  // The model's control points, by index, and the rig it is played with
  // (skeleton_asset.hpp, rules 6 and 7); none and empty for a model with
  // neither.
  std::vector<ControlPointAssetData> control_points{};
  std::string rig_id{};
};

// One channel of a clip: its constant, or keys with their times in frames
// and their values as bytes in `encoding`.
struct ClipChannelData {
  animation::ClipKeyEncoding encoding{animation::ClipKeyEncoding::Float3};
  std::array<float, 4> constant{};
  std::vector<float> times{};
  std::vector<std::byte> values{};
};
struct ClipTrackData {
  std::uint32_t bone{};
  ClipChannelData rotation{};
  ClipChannelData translation{};
  ClipChannelData scale{};
};
struct ClipWeightTrackData {
  std::string name{};
  ClipChannelData channel{};
};
struct ClipAssetData {
  std::uint32_t bone_count{};
  // bone_names_hash of the skeleton the bone tracks are of; 0 with none.
  std::uint64_t skeleton_names_hash{};
  float end{};
  float rate{};
  animation::ClipInterpolation interpolation{animation::ClipInterpolation::Linear};
  bool loops{};
  std::optional<float> blend_in_seconds{};
  std::optional<float> blend_out_seconds{};
  std::vector<ClipTrackData> tracks{};
  std::vector<ClipWeightTrackData> weight_tracks{};
  std::vector<animation::ClipEventRecord> events{};
};
struct ClipSetSampleData {
  std::string clip_id{};
  float coordinate{};
};
struct ClipSetData {
  float minimum{};
  float maximum{};
  bool wrap{};
  float smoothing_time{};
  float weight_speed{};
  std::vector<ClipSetSampleData> samples{};
};
// The tables of rig_asset.hpp, with each name as text; the encoder writes
// the string table and the name slices.
struct RigLayerData {
  std::string name{};
  animation::LayerKind kind{animation::LayerKind::Base};
  std::uint32_t mask{animation::kNoMask};
  // An index into RigData::groups, or kNoGroup.
  std::uint32_t group{animation::kNoGroup};
};
struct RigMaskEntryData {
  animation::MaskEntryKind kind{animation::MaskEntryKind::Bone};
  std::string bone{};
  float value{};
};
struct RigNodeData {
  std::int32_t parent{animation::kNoRigIndex};
  animation::NodePlace place{animation::NodePlace::Bone};
  std::uint32_t a{};
  std::uint32_t b{};
  // Empty for a node that names no bone.
  std::string bone{};
  std::uint32_t collider_mask{};
};
struct RigColliderData {
  // Empty for a floor.
  std::string bone{};
  // kind, center, axis, half_length, radius and offset are read; `bone`
  // is the encoder's to fill.
  animation::RigColliderRecord record{};
};
struct RigAimTurnData {
  std::string bone{};
  float share{};
};
struct RigAimData {
  std::string name{};
  std::string end_bone{};
  std::array<float, 3> axis{};
  float blend_seconds{};
  float clamp_radians{};
  std::vector<RigAimTurnData> turns{};
};
struct RigData {
  std::vector<RigLayerData> layers{};
  // One list of entries per mask, in the description's order.
  std::vector<std::vector<RigMaskEntryData>> masks{};
  // Ranges and parameters are read; the tables below are in chain order.
  std::vector<animation::RigChainRecord> chains{};
  std::vector<RigNodeData> nodes{};
  std::vector<animation::RigLinkRecord> links{};
  std::vector<RigColliderData> colliders{};
  std::vector<animation::RigRootRecord> roots{};
  std::vector<RigAimData> aims{};
  // The groups' names, in the description's order.
  std::vector<std::string> groups{};
};
// The tables of cloth_asset.hpp; tethers holds one record a particle.
struct ClothAssetData {
  cloth::ClothConstantsRecord constants{};
  std::vector<cloth::ClothParticleRecord> particles{};
  std::vector<cloth::ClothTriangleRecord> triangles{};
  std::vector<cloth::ClothTetherRecord> tethers{};
  std::string bodies_id{};
};
// The tables of bodies_asset.hpp: the bodies and the collider.
struct BodiesAssetData {
  std::vector<cloth::BodyRecord> bodies{};
  std::vector<cloth::ColliderVertexRecord> collider_vertices{};
  std::vector<cloth::ColliderTriangleRecord> collider_triangles{};
};
struct SubresourceData {
  std::uint32_t row_pitch{};
  std::vector<std::byte> bytes{};
};
struct TextureAssetData {
  std::uint32_t width{};
  std::uint32_t height{};
  std::uint32_t faces{1};
  std::uint32_t mip_levels{};
  rendering::TextureFormat format{};
  rendering::TextureAssetDimension dimension{rendering::TextureAssetDimension::Texture2D};
  std::uint32_t flags{};
  // RHI subresource order: slice-major, mip-minor.
  std::vector<SubresourceData> subresources{};
};

struct NamedSwitch {
  std::string name{};
  bool value{};
};
struct NamedScalar {
  std::string name{};
  float value{};
};
struct NamedVector {
  std::string name{};
  std::array<float, 4> value{};
};
struct NamedTexture {
  std::string name{};
  std::string id{};
};
struct MaterialAssetData {
  std::string template_name{};
  std::vector<NamedSwitch> switches{};
  std::vector<NamedScalar> scalars{};
  std::vector<NamedVector> vectors{};
  std::vector<NamedTexture> textures{};
};

// Each returns the payload bytes, or an empty vector with the decoder's
// error set in `error` (the error type of the matching layout header,
// carried as its numeric value, the failing index and, for a material,
// the table as material_asset.hpp numbers them; 0 otherwise).
struct EncodeFailure {
  std::uint32_t error{};
  std::uint32_t index{};
  std::uint32_t table{};
  [[nodiscard]] bool ok() const noexcept { return error == 0U; }
};

[[nodiscard]] std::vector<std::byte> encode_mesh_asset(const MeshAssetData& data,
                                                       EncodeFailure& failure);
[[nodiscard]] std::vector<std::byte> encode_morph_targets(const MorphTargetsData& data,
                                                          EncodeFailure& failure);
[[nodiscard]] std::vector<std::byte> encode_skeleton_asset(const SkeletonAssetData& data,
                                                           EncodeFailure& failure);
[[nodiscard]] std::vector<std::byte> encode_texture_asset(const TextureAssetData& data,
                                                          EncodeFailure& failure);
[[nodiscard]] std::vector<std::byte> encode_material_asset(const MaterialAssetData& data,
                                                           EncodeFailure& failure);
// encode_clip_set_asset writes the segments between neighbouring samples
// (clip_set_asset.hpp, rule 4).
[[nodiscard]] std::vector<std::byte> encode_clip_asset(const ClipAssetData& data,
                                                       EncodeFailure& failure);
[[nodiscard]] std::vector<std::byte> encode_clip_set_asset(const ClipSetData& data,
                                                           EncodeFailure& failure);
[[nodiscard]] std::vector<std::byte> encode_rig_asset(const RigData& data, EncodeFailure& failure);
[[nodiscard]] std::vector<std::byte> encode_cloth_asset(const ClothAssetData& data,
                                                        EncodeFailure& failure);
[[nodiscard]] std::vector<std::byte> encode_bodies_asset(const BodiesAssetData& data,
                                                         EncodeFailure& failure);

// The whole file: cooked header, id, padding, payload. An AssetId is
// validated at construction, so the frame always encodes for a non-empty
// id; the empty (default-constructed) id is the one input that cannot be
// framed and yields an empty vector.
[[nodiscard]] std::vector<std::byte> encode_cooked_asset(content::AssetKind kind,
                                                         const content::AssetId& id,
                                                         const content::Hash& input_hash,
                                                         std::span<const std::byte> payload);

} // namespace bw::content_converter

#endif

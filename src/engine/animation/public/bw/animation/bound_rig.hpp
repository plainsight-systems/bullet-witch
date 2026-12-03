#ifndef BW_ANIMATION_BOUND_RIG_HPP
#define BW_ANIMATION_BOUND_RIG_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"

// Responsibility: a rig bound to one model: the form the layers and the
// controls read (layers.hpp, controls.hpp, player.hpp). A rig asset
// (rig_asset.hpp) names bones and holds what its author stated; binding
// it to a model's skeleton resolves each name to that skeleton's bone and
// takes every root's points from that model's own control points. One rig
// asset therefore serves every
// model whose skeleton has the bones it names, and nothing here or in any
// consumer names a model or a bone.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BoneReference.cpp:10-37 (a bone in node data is
// a name, resolved to an index at initialisation against the mesh in use).
// Omitted: re-binding when the set of required bones changes
// (AnimNode_SkeletalControlBase.cpp:36-44); a model here has one detail
// level and its bones do not change.
//
// Layout of the bound bytes, which bind_rig writes and a BoundRigView
// reads: little-endian, every record trivially copyable with no padding,
// read by copy: BoundRigHeader at 0; then, at the offsets it names, each
// a multiple of 16 from the payload start: layer records, mask weights
// (mask_count * bone_count 32-bit floats, mask-major), root records, root
// influence records, aim records, aim bone records, face slot records and
// the string table. A group is
// carried as each layer's group index and the group count: the player
// needs which layers share a group, and no caller addresses a group by
// name, so the bound form holds no group name (rig_asset.hpp holds them).
//
// Contract of the bound form (decode_bound_rig refuses bytes that break a
// rule below and names a broken rule; with several broken, which one is
// named is not promised; bind_rig's output satisfies all of them):
//   1. The header fits; sections are 16-aligned and within the payload;
//      bone_count is at least 1.
//   2. Layers: at least one; layer 0 is Base and no other is; kind is an
//      enumerator of LayerKind; an Override layer names a mask below
//      mask_count and no other layer names one; names are non-empty
//      slices of the string table, unique; a layer's group is kNoGroup or
//      below group_count, and layer 0's is kNoGroup (LayerInvalid, index
//      the layer). Every mask weight is finite and from 0 to 1
//      (MaskInvalid).
//   3. Roots: each has 1 to kMaxRootInfluences influences within the
//      influence table, each a bone below bone_count with a weight above
//      0 (RootInvalid).
//   4. Aims: the end bone and every listed bone are below bone_count; the
//      axis is a unit vector; the list is not empty and its shares, each
//      above 0, sum to one within 0.0001; blend_seconds and clamp_radians
//      are at least 0 (AimInvalid, index the aim). Whether the listed
//      bones are ancestors of the end bone is the player's check, which
//      has the skeleton (player.hpp).
//   5. Face slots and flags as the rig asset's rules 7 and 8: a slot with
//      no clip has an empty name and layer kNoFaceLayer, one with a clip an
//      Additive layer below layer_count (FaceSlotInvalid, index the slot);
//      flags has no bit but kRigHasPitchLimits, and without it the pitch
//      limits and their bound are 0 (FlagsInvalid). pitch_limits() is the
//      four limits and the bound when the flag is set.
//   Every float is finite (FloatNotFinite). Names are for callers that
//   address a layer or an aim by name; find_layer and find_aim give its
//   index.
//
// Core guidelines read: SL.con.3, C.183, Con.5, Enum.3, E.27. Performance
// guidelines read: CDSA.32, CACHE.2.
namespace bw::animation {
static_assert(std::endian::native == std::endian::little);

struct BoundRigHeader {
  std::uint32_t bone_count{};
  std::uint32_t layer_count{};
  std::uint32_t mask_count{};
  std::uint32_t root_count{};
  std::uint32_t root_influence_count{};
  std::uint32_t aim_count{};
  std::uint32_t aim_bone_count{};
  std::uint32_t string_bytes{};
  std::uint32_t layers_offset{};
  std::uint32_t masks_offset{};
  std::uint32_t roots_offset{};
  std::uint32_t root_influences_offset{};
  std::uint32_t aims_offset{};
  std::uint32_t aim_bones_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t group_count{};
  std::uint32_t face_slot_count{};
  std::uint32_t face_slots_offset{};
  std::uint32_t flags{};
  float pitch_no_clamp_degrees{};
  std::array<float, 4> pitch_limits_degrees{};
};
static_assert(sizeof(BoundRigHeader) == 96);
static_assert(std::is_trivially_copyable_v<BoundRigHeader>);

struct BoundLayerRecord {
  std::uint32_t name_offset{};
  std::uint32_t name_length{};
  std::uint32_t kind{};
  // kNoMask unless the layer is an Override layer.
  std::uint32_t mask{kNoMask};
  // The rig's group of the layer; kNoGroup for none.
  std::uint32_t group{kNoGroup};
  std::uint32_t reserved{};
};
static_assert(sizeof(BoundLayerRecord) == 24);

// A root: three points in the character's bind space, carried by up to
// three bones at weights, that give a frame (controls.hpp, root_frame).
struct BoundRootRecord {
  std::array<float, 9> points{};
  std::uint32_t first_influence{};
  std::uint32_t influence_count{};
  std::uint32_t reserved{};
};
static_assert(sizeof(BoundRootRecord) == 48);

struct BoundRootInfluenceRecord {
  std::uint32_t bone{};
  float weight{};
};
static_assert(sizeof(BoundRootInfluenceRecord) == 8);

struct BoundAimRecord {
  std::uint32_t name_offset{};
  std::uint32_t name_length{};
  std::uint32_t end_bone{};
  std::uint32_t first_bone{};
  std::uint32_t bone_count{};
  // The aimed axis, in the end bone's own space.
  std::array<float, 3> axis{};
  float blend_seconds{};
  // 0 is no clamp.
  float clamp_radians{};
  std::uint32_t reserved0{};
  std::uint32_t reserved1{};
};
static_assert(sizeof(BoundAimRecord) == 48);

struct BoundAimBoneRecord {
  std::uint32_t bone{};
  float share{};
};
static_assert(sizeof(BoundAimBoneRecord) == 8);

// A face slot (rule 5): the clip of face expression k and its layer.
struct BoundFaceSlotRecord {
  std::uint32_t clip_offset{};
  std::uint32_t clip_length{};
  std::uint32_t layer{kNoFaceLayer};
  std::uint32_t reserved{};
};
static_assert(sizeof(BoundFaceSlotRecord) == 16);

// Rule 5: the aim pitch limits of the character's controller.
struct PitchLimits {
  std::array<float, 4> degrees{};
  float no_clamp_degrees{};
};

enum class BoundRigError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  BoneCountZero,
  LayerInvalid,
  MaskInvalid,
  RootInvalid,
  AimInvalid,
  FloatNotFinite,
  FaceSlotInvalid,
  FlagsInvalid,
};

struct BoundRigFailure {
  BoundRigError error{BoundRigError::None};
  // The layer, mask, root or aim concerned,
  // in its table, or 0.
  std::uint32_t index{};
};

class BoundRigView {
public:
  BoundRigView() = default;
  [[nodiscard]] const BoundRigHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t layer_count() const noexcept { return header_.layer_count; }
  [[nodiscard]] std::uint32_t aim_count() const noexcept { return header_.aim_count; }
  [[nodiscard]] std::uint32_t group_count() const noexcept { return header_.group_count; }
  // Preconditions: the index is below the matching count of the header.
  [[nodiscard]] BoundLayerRecord layer(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view layer_name(std::uint32_t index) const noexcept;
  // Weight of `bone` in mask `mask`.
  [[nodiscard]] float mask_weight(std::uint32_t mask, std::uint32_t bone) const noexcept;
  // The next two index their whole tables.
  [[nodiscard]] BoundRootRecord root(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundRootInfluenceRecord root_influence(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundAimRecord aim(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view aim_name(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundAimBoneRecord aim_bone(std::uint32_t index) const noexcept;
  [[nodiscard]] std::optional<std::uint32_t> find_layer(std::string_view name) const noexcept;
  [[nodiscard]] std::optional<std::uint32_t> find_aim(std::string_view name) const noexcept;
  [[nodiscard]] std::uint32_t face_slot_count() const noexcept { return header_.face_slot_count; }
  // Preconditions: index below face_slot_count().
  [[nodiscard]] BoundFaceSlotRecord face_slot(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view face_slot_clip(std::uint32_t index) const noexcept;
  [[nodiscard]] std::optional<PitchLimits> pitch_limits() const noexcept;

private:
  friend BoundRigFailure decode_bound_rig(std::span<const std::byte>, BoundRigView&) noexcept;
  std::span<const std::byte> payload_{};
  BoundRigHeader header_{};
};

[[nodiscard]] BoundRigFailure decode_bound_rig(std::span<const std::byte> payload,
                                               BoundRigView& view) noexcept;

// A bound rig and the bytes its view reads. Moving it keeps the view
// valid; it is not copied.
struct BoundRig {
  std::vector<std::byte> bytes{};
  BoundRigView view{};
  BoundRig() = default;
  BoundRig(const BoundRig&) = delete;
  BoundRig& operator=(const BoundRig&) = delete;
  BoundRig(BoundRig&&) noexcept = default;
  BoundRig& operator=(BoundRig&&) noexcept = default;
  ~BoundRig() = default;
};

// Binding (contract 9).
//   9. bind_rig(rig, skeleton, out) binds a rig asset to a model's
//      skeleton, a pure function of the two:
//      a. every bone name of the rig (a mask entry, an aim's end bone and
//         turned bones) resolves bytewise against the skeleton's names
//         (BoneUnknown, `name` the bone's, index the record); a root's
//         control point is one the skeleton holds and marks present
//         (ControlPointInvalid, index the root);
//      b. a mask's weights are its entries applied in order, a later one
//         replacing an earlier one's bones: a `Bone` entry sets one bone;
//         a `Branch` entry of depth D sets the bone and every bone under
//         it, a bone d levels under it getting min((d + 1) / D, 1);
//      c. a root's three points and influences are the control point's,
//         as the skeleton holds them;
//      d. each layer keeps the rig's group index and the group count is
//         the rig's;
//      e. the face slots, their layers, the flags and the pitch limits
//         are the rig's.
//      The result passes decode_bound_rig; bytes it would refuse fail
//      here as BoundInvalid with its failure. On a failure `out` is left
//      empty.
enum class RigBindError : std::uint8_t {
  None,
  BoneUnknown,
  ControlPointInvalid,
  BoundInvalid,
};

struct RigBindFailure {
  RigBindError error{RigBindError::None};
  // The mask entry, root or aim concerned, in its
  // table of the rig asset, or 0.
  std::uint32_t index{};
  // BoneUnknown: the name the skeleton lacks.
  std::string name{};
  BoundRigFailure bound{};
  [[nodiscard]] bool ok() const noexcept { return error == RigBindError::None; }
};

// Preconditions: `rig` came from a decode_rig_asset that returned None and
// `skeleton` from a make_skeleton that returned None.
[[nodiscard]] RigBindFailure bind_rig(const RigAssetView& rig, const Skeleton& skeleton,
                                      BoundRig& out);

} // namespace bw::animation

#endif

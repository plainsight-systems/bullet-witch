#ifndef BW_ANIMATION_RIG_ASSET_HPP
#define BW_ANIMATION_RIG_ASSET_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the rig configuration payload of a cooked asset and its
// reader (docs/architecture/content.md, "Asset kinds", Rig configuration;
// docs/architecture/animation.md, "Content animation reads"): what a rig's
// author states, with every bone given by name: the layer stack with a
// mask for each override layer and the group each layer is in, the
// groups, the roots, the aim bindings, the face slots and the aim pitch
// limits of the character's controller. It holds no bone index, no rest
// place and no value that depends on a model's proportions: those are
// made when the rig is bound to a model's skeleton (bound_rig.hpp), so one
// rig asset serves every model whose skeleton has the bones it names. The
// converter writes it from a description in the tree
// (bw/content_converter/rig_text.hpp); what each part does is layers.hpp's
// and controls.hpp's.
//
// Layout, little-endian, every record trivially copyable with no padding,
// read by copy: RigPayloadHeader at 0; then, at the offsets it names, each
// a multiple of 16 from the payload start: layer records, mask records,
// mask entry records, root records, aim records, aim turn records, group
// records, face slot records and the string table. A name is a slice of the string table, an offset
// and a length.
//
// Contract (decode refuses a payload that breaks a rule below and names a
// broken rule; with several broken, which one is named is not promised):
//   1. The header fits; sections are 16-aligned and within the payload.
//   2. Layers: at least one; layer 0 is Base and no other is; kind is an
//      enumerator of LayerKind; an Override layer names a mask below
//      mask_count and no other layer names one; names are non-empty
//      slices of the string table, unique; a layer's group is kNoGroup or
//      below group_count, and layer 0's is kNoGroup (LayerInvalid, index
//      the layer).
//   3. Masks: each mask's entry range lies within the entry table, the
//      ranges consecutive in mask order and covering it; an entry's kind
//      is an enumerator of MaskEntryKind and its bone name is not empty;
//      a Bone entry's value is from 0 to 1 and a Branch entry's value, its
//      depth, is above 0 (MaskInvalid, index the mask).
//   4. Roots: each names a control point by its index; whether the
//      skeleton holds it is binding's check.
//   5. Aims: the end bone and every turned bone are named; the axis is a
//      unit vector; the turn list is not empty and its shares, each above
//      0, sum to one within 0.0001; blend_seconds and clamp_radians are
//      at least 0; names are non-empty and unique (AimInvalid, index the
//      aim).
//   6. Groups: names are non-empty and unique (GroupInvalid, index the
//      group). A group may have no layer. A layer is in at most one group,
//      since a layer record names one. The base layer is in none: a play
//      in a group stops the group's other layers (player.hpp, contract
//      3d), and the base layer is never stopped (animation.md, invariants
//      8 and 21). A layer no group names is not a layer abilities' clips
//      play on and takes no group stop.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Classes/Animation/Skeleton.h:218-242, 546-549 (a slot group
//      is a name and its slots, held by the skeleton).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/Skeleton.cpp:1628-1659, 1661-1674 (a slot
//      is in one group; a group may be empty).
//      Difference: the reference puts a slot that no group names in a
//      default group (Skeleton.cpp:1616-1626, 1676-1686). Here a layer no
//      group names is in none, because this stack's layers also carry the
//      animation controller's continuous motion, which the reference keeps
//      in its graph, in no slot group (AnimNode_Slot.h:11-21).
//   7. Face slots: slot k is face expression k. A slot with no clip has an
//      empty clip name and layer kNoFaceLayer; a slot with one names the
//      clip, the last component of its id in the model's shape clips, and
//      the layer its expression plays on, an Additive layer below
//      layer_count (FaceSlotInvalid, index the slot). The layer is where
//      the expression's source bank plays: source bank b in face pool
//      b - 1, the face layers in pool order.
//   8. Pitch limits: flags has no bit but kRigHasPitchLimits. With it,
//      pitch_limits_degrees are the aim's pitch limits of the character's
//      controller, indexed (target below the aim origin ? 1 : 0) + 2 *
//      (crouching), and a limit above pitch_no_clamp_degrees, compared
//      signed (so -90 is a limit and +90 is none), is none; without it the
//      four and the bound are 0 (FlagsInvalid).
//      Which side of the limit a pitch is held on is its controller's.
//   Every float is finite (FloatNotFinite). Whether a named bone exists is
//   not a rule of the asset: binding checks it against a skeleton.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/Animation/BoneReference.h:12-29 (node data serialises a
// bone's name; the index is found against the mesh in use).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Animation/AnimData/BoneMaskFilter.h:16-37 (a mask as a list
// of branches, each a bone and a depth).
// Core guidelines read: SL.con.3, C.183, Con.5, Enum.3, E.27. Performance
// guidelines read: CDSA.32, CACHE.2.
namespace bw::animation {
static_assert(std::endian::native == std::endian::little);

inline constexpr std::int32_t kNoRigIndex = -1;
inline constexpr std::uint32_t kMaxRootInfluences = 3;
inline constexpr std::uint32_t kNoMask = 0xFFFFFFFFU;
inline constexpr std::uint32_t kNoGroup = 0xFFFFFFFFU;
inline constexpr std::uint32_t kNoFaceLayer = 0xFFFFFFFFU;
// RigPayloadHeader::flags.
inline constexpr std::uint32_t kRigHasPitchLimits = 1U << 0U;

// A u32 in the file.
enum class LayerKind : std::uint8_t {
  Base = 0,
  Additive = 1,
  Override = 2,
};

// A u32 in the file.
enum class MaskEntryKind : std::uint8_t {
  // One bone takes `value` as its weight.
  Bone = 0,
  // The bone and every bone under it: `value` is the depth D, and a bone d
  // levels under the named one takes min((d + 1) / D, 1).
  Branch = 1,
};

// A slice of the string table; length 0 is no name.
struct RigName {
  std::uint32_t offset{};
  std::uint32_t length{};
};
static_assert(sizeof(RigName) == 8);

struct RigPayloadHeader {
  std::uint32_t layer_count{};
  std::uint32_t mask_count{};
  std::uint32_t mask_entry_count{};
  std::uint32_t root_count{};
  std::uint32_t aim_count{};
  std::uint32_t aim_turn_count{};
  std::uint32_t string_bytes{};
  std::uint32_t layers_offset{};
  std::uint32_t masks_offset{};
  std::uint32_t mask_entries_offset{};
  std::uint32_t roots_offset{};
  std::uint32_t aims_offset{};
  std::uint32_t aim_turns_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t group_count{};
  std::uint32_t groups_offset{};
  std::uint32_t face_slot_count{};
  std::uint32_t face_slots_offset{};
  std::uint32_t flags{};
  float pitch_no_clamp_degrees{};
  std::array<float, 4> pitch_limits_degrees{};
};
static_assert(sizeof(RigPayloadHeader) == 96);
static_assert(std::is_trivially_copyable_v<RigPayloadHeader>);

struct RigLayerRecord {
  RigName name{};
  std::uint32_t kind{};
  // kNoMask unless the layer is an Override layer.
  std::uint32_t mask{kNoMask};
  // The group the layer is in; kNoGroup for none.
  std::uint32_t group{kNoGroup};
  std::uint32_t reserved{};
};
static_assert(sizeof(RigLayerRecord) == 24);

struct RigMaskRecord {
  std::uint32_t first_entry{};
  std::uint32_t entry_count{};
};
static_assert(sizeof(RigMaskRecord) == 8);

struct RigMaskEntryRecord {
  RigName bone{};
  std::uint32_t kind{};
  // A Bone entry's weight; a Branch entry's depth.
  float value{};
};
static_assert(sizeof(RigMaskEntryRecord) == 16);

// A root: the control point of the bound model's skeleton whose three
// points give its frame (controls.hpp, root_frame).
struct RigRootRecord {
  std::uint32_t control_point{};
};
static_assert(sizeof(RigRootRecord) == 4);

struct RigAimRecord {
  RigName name{};
  RigName end_bone{};
  std::uint32_t first_turn{};
  std::uint32_t turn_count{};
  // The aimed axis, in the end bone's own space.
  std::array<float, 3> axis{};
  float blend_seconds{};
  // 0 is no clamp.
  float clamp_radians{};
  std::uint32_t reserved{};
};
static_assert(sizeof(RigAimRecord) == 48);

struct RigAimTurnRecord {
  RigName bone{};
  float share{};
  std::uint32_t reserved{};
};
static_assert(sizeof(RigAimTurnRecord) == 16);

// A group: a named set of layers on which abilities' clips play one at a
// time (animation.md, the Group term). Its layers are those whose record
// names it.
struct RigGroupRecord {
  RigName name{};
};
static_assert(sizeof(RigGroupRecord) == 8);

// A face slot (rule 7).
struct RigFaceSlotRecord {
  RigName clip{};
  std::uint32_t layer{kNoFaceLayer};
  std::uint32_t reserved{};
};
static_assert(sizeof(RigFaceSlotRecord) == 16);

enum class RigAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  LayerInvalid,
  MaskInvalid,
  AimInvalid,
  NameInvalid,
  FloatNotFinite,
  GroupInvalid,
  FaceSlotInvalid,
  FlagsInvalid,
};

struct RigAssetFailure {
  RigAssetError error{RigAssetError::None};
  // The layer, mask, aim or group concerned,
  // in its table, or 0.
  std::uint32_t index{};
};

class RigAssetView {
public:
  RigAssetView() = default;
  [[nodiscard]] const RigPayloadHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t layer_count() const noexcept { return header_.layer_count; }
  [[nodiscard]] std::uint32_t mask_count() const noexcept { return header_.mask_count; }
  [[nodiscard]] std::uint32_t aim_count() const noexcept { return header_.aim_count; }
  [[nodiscard]] std::uint32_t group_count() const noexcept { return header_.group_count; }
  [[nodiscard]] std::uint32_t face_slot_count() const noexcept { return header_.face_slot_count; }
  // Preconditions: the index is below the matching count of the header;
  // each indexes its whole table.
  [[nodiscard]] RigLayerRecord layer(std::uint32_t index) const noexcept;
  [[nodiscard]] RigMaskRecord mask(std::uint32_t index) const noexcept;
  [[nodiscard]] RigMaskEntryRecord mask_entry(std::uint32_t index) const noexcept;
  [[nodiscard]] RigRootRecord root(std::uint32_t index) const noexcept;
  [[nodiscard]] RigAimRecord aim(std::uint32_t index) const noexcept;
  [[nodiscard]] RigAimTurnRecord aim_turn(std::uint32_t index) const noexcept;
  [[nodiscard]] RigGroupRecord group(std::uint32_t index) const noexcept;
  [[nodiscard]] RigFaceSlotRecord face_slot(std::uint32_t index) const noexcept;
  // The bytes a name slices; empty for a name of length 0.
  [[nodiscard]] std::string_view text(RigName name) const noexcept;

private:
  friend RigAssetFailure decode_rig_asset(std::span<const std::byte>, RigAssetView&) noexcept;
  std::span<const std::byte> payload_{};
  RigPayloadHeader header_{};
};

[[nodiscard]] RigAssetFailure decode_rig_asset(std::span<const std::byte> payload,
                                               RigAssetView& view) noexcept;

} // namespace bw::animation

#endif

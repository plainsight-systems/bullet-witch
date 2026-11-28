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
// groups, the chains with their nodes, roots, links and colliders, and the
// aim bindings. It holds no bone index, no rest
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
// mask entry records, chain records, node records, link records, collider
// records, root records, aim records, aim turn records, group records and
// the string table. A name is a slice of the string table, an offset and
// a length.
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
//   4. Chains: each chain's node, link, collider and root ranges lie
//      within their tables, the chains' ranges of each table are
//      consecutive in chain order and cover it; step_seconds is above 0
//      and max_steps at least 1; cone_radians is from 0 to pi; damping is
//      from 0 to 1; stiffness_per_length, wind_per_length and
//      link_per_length are at least 0; gust_scale is finite and above 0
//      (ChainInvalid, index the chain).
//   5. Nodes, indexed within their chain: a node's parent is -1 or a node
//      of the chain before it, so parents precede children
//      (NodeParentInvalid); place is an enumerator of NodePlace; a node
//      with no parent is placed at a root of its chain (`a` below the
//      chain's root count) and no other node is placed at a root, and no
//      two nodes name one root (NodeRootInvalid); a Bone node names a
//      bone; a Mid node's `a` and `b` are two different nodes of the
//      chain (NodePlaceInvalid); collider_mask has no bit at or past the
//      chain's collider count (NodeFieldInvalid).
//   6. A link joins two different nodes of its chain (LinkInvalid).
//   7. Colliders: kind is an enumerator of ColliderKind; a capsule names
//      a bone and has a radius above 0 and a half_length at least 0 with
//      a unit axis; a floor names none (ColliderInvalid).
//   8. Aims: the end bone and every turned bone are named; the axis is a
//      unit vector; the turn list is not empty and its shares, each above
//      0, sum to one within 0.0001; blend_seconds and clamp_radians are
//      at least 0; names are non-empty and unique (AimInvalid, index the
//      aim).
//   9. Groups: names are non-empty and unique (GroupInvalid, index the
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
//   Every float is finite (FloatNotFinite). Whether a named bone exists is
//   not a rule of the asset: binding checks it against a skeleton.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/Animation/BoneReference.h:12-29 (node data serialises a
// bone's name; the index is found against the mesh in use).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Animation/AnimData/BoneMaskFilter.h:16-37 (a mask as a list
// of branches, each a bone and a depth).
// Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
// Plugins/KawaiiPhysics/Source/KawaiiPhysics/Public/KawaiiPhysicsTypes.h (FKawaiiPhysicsModifyBone)
// Source: vrm-c/vrm-specification, 94e82dd346fa6cf0337c4421728640e5252dd38e,
// specification/VRMC_springBone-1.0/README.md:63-103, 377, 450-468 (per node a parent, drag and
// stiffness; colliders in groups; nodes that carry no bone).
// Omitted: sphere, box and tapered colliders and a node's own collision
// radius (KawaiiPhysicsCollisionLimits.h; VRMC_springBone
// README.md:532-541). The game's colliders are six capsules and one floor
// plane, and its nodes are points.
// Omitted: curves over a chain's length for damping and stiffness
// (AnimNode_KawaiiPhysics.h:205-313); a chain states one damping and its
// per-length values.
//
// Core guidelines read: SL.con.3, C.183, Con.5, Enum.3, E.27. Performance
// guidelines read: CDSA.26 (nodes stored parents first), CDSA.32, CACHE.2.
namespace bw::animation {
static_assert(std::endian::native == std::endian::little);

inline constexpr std::int32_t kNoRigIndex = -1;
inline constexpr std::uint32_t kMaxRootInfluences = 3;
inline constexpr std::uint32_t kNoMask = 0xFFFFFFFFU;
inline constexpr std::uint32_t kNoGroup = 0xFFFFFFFFU;

// A u32 in the file.
enum class LayerKind : std::uint8_t {
  Base = 0,
  Additive = 1,
  Override = 2,
};

// A u32 in the file.
enum class ColliderKind : std::uint8_t {
  // A segment of half_length either side of a centre along an axis, in a
  // bone's space, with a radius.
  Capsule = 0,
  // The horizontal plane at the character's own height plus `offset`,
  // which nodes stay above.
  Floor = 1,
};

// A u32 in the file.
enum class MaskEntryKind : std::uint8_t {
  // One bone takes `value` as its weight.
  Bone = 0,
  // The bone and every bone under it: `value` is the depth D, and a bone d
  // levels under the named one takes min((d + 1) / D, 1).
  Branch = 1,
};

// A u32 in the file: where a node rests.
enum class NodePlace : std::uint8_t {
  // At root `a` of its chain: the root's frame. A node with no parent.
  Root = 0,
  // At its bone's bind place and frame.
  Bone = 1,
  // Halfway between nodes `a` and `b` of its chain, with its parent's
  // rotation.
  Mid = 2,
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
  std::uint32_t chain_count{};
  std::uint32_t node_count{};
  std::uint32_t link_count{};
  std::uint32_t collider_count{};
  std::uint32_t root_count{};
  std::uint32_t aim_count{};
  std::uint32_t aim_turn_count{};
  std::uint32_t string_bytes{};
  std::uint32_t layers_offset{};
  std::uint32_t masks_offset{};
  std::uint32_t mask_entries_offset{};
  std::uint32_t chains_offset{};
  std::uint32_t nodes_offset{};
  std::uint32_t links_offset{};
  std::uint32_t colliders_offset{};
  std::uint32_t roots_offset{};
  std::uint32_t aims_offset{};
  std::uint32_t aim_turns_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t group_count{};
  std::uint32_t groups_offset{};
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

// One chain: a set of nodes stepped together, with its gravity, its wind,
// what it follows of its roots' movement (controls.hpp) and the values its
// nodes and links take from their rest lengths when the rig is bound.
struct RigChainRecord {
  std::uint32_t first_node{};
  std::uint32_t node_count{};
  std::uint32_t first_link{};
  std::uint32_t link_count{};
  std::uint32_t first_collider{};
  std::uint32_t collider_count{};
  std::uint32_t first_root{};
  std::uint32_t root_count{};
  // The fixed interval and the most steps one evaluation takes.
  float step_seconds{};
  std::uint32_t max_steps{};
  // Acceleration, in the character's space, units per second squared.
  std::array<float, 3> gravity{};
  // The half angle every node is held within, about its rest direction.
  float cone_radians{};
  // The wind with no gust: a direction, not normalized as stored, and a
  // strength.
  std::array<float, 3> idle_wind_direction{};
  float idle_wind_strength{};
  // How much of a root's movement a node does not follow, per axis, times
  // (noise_slope * noise + noise_offset) of the step's noise
  // (controls.hpp, chain_noise).
  std::array<float, 3> world_damping{};
  float world_damping_noise_slope{};
  float world_damping_noise_offset{};
  // Every node's damping, and the three values a node or a link takes
  // from a rest length when the rig is bound (bound_rig.hpp, contract 9c).
  float damping{};
  float stiffness_per_length{};
  float wind_per_length{};
  float link_per_length{};
  // What a gust's speed, in metres a second, is multiplied by to give the
  // chain's gust strength, on the idle wind's scale (controls.hpp,
  // contract 5): each reader of the scene's wind has its own scale.
  float gust_scale{};
};
static_assert(sizeof(RigChainRecord) == 112);

struct RigNodeRecord {
  // An index within the node's chain; kNoRigIndex for none.
  std::int32_t parent{kNoRigIndex};
  std::uint32_t place{};
  // Root: the chain's root. Mid: the two nodes.
  std::uint32_t a{};
  std::uint32_t b{};
  // The bone the node gives its transform to; none when the length is 0.
  // A Bone node rests at this bone.
  RigName bone{};
  // Bit i enables collider i of the chain.
  std::uint32_t collider_mask{};
  std::uint32_t reserved{};
};
static_assert(sizeof(RigNodeRecord) == 32);

struct RigLinkRecord {
  // Indices within the chain.
  std::uint32_t first{};
  std::uint32_t second{};
};
static_assert(sizeof(RigLinkRecord) == 8);

struct RigColliderRecord {
  std::uint32_t kind{};
  // A capsule's bone; none for a floor.
  RigName bone{};
  std::array<float, 3> center{};
  std::array<float, 3> axis{};
  float half_length{};
  float radius{};
  // Floor: the height above the character's own.
  float offset{};
};
static_assert(sizeof(RigColliderRecord) == 48);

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

enum class RigAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  LayerInvalid,
  MaskInvalid,
  ChainInvalid,
  NodeParentInvalid,
  NodeRootInvalid,
  NodePlaceInvalid,
  NodeFieldInvalid,
  LinkInvalid,
  ColliderInvalid,
  AimInvalid,
  NameInvalid,
  FloatNotFinite,
  GroupInvalid,
};

struct RigAssetFailure {
  RigAssetError error{RigAssetError::None};
  // The layer, mask, chain, node, link, collider, aim or group concerned,
  // in its table, or 0.
  std::uint32_t index{};
};

class RigAssetView {
public:
  RigAssetView() = default;
  [[nodiscard]] const RigPayloadHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t layer_count() const noexcept { return header_.layer_count; }
  [[nodiscard]] std::uint32_t mask_count() const noexcept { return header_.mask_count; }
  [[nodiscard]] std::uint32_t chain_count() const noexcept { return header_.chain_count; }
  [[nodiscard]] std::uint32_t aim_count() const noexcept { return header_.aim_count; }
  [[nodiscard]] std::uint32_t group_count() const noexcept { return header_.group_count; }
  // Preconditions: the index is below the matching count of the header;
  // each indexes its whole table.
  [[nodiscard]] RigLayerRecord layer(std::uint32_t index) const noexcept;
  [[nodiscard]] RigMaskRecord mask(std::uint32_t index) const noexcept;
  [[nodiscard]] RigMaskEntryRecord mask_entry(std::uint32_t index) const noexcept;
  [[nodiscard]] RigChainRecord chain(std::uint32_t index) const noexcept;
  [[nodiscard]] RigNodeRecord node(std::uint32_t index) const noexcept;
  [[nodiscard]] RigLinkRecord link(std::uint32_t index) const noexcept;
  [[nodiscard]] RigColliderRecord collider(std::uint32_t index) const noexcept;
  [[nodiscard]] RigRootRecord root(std::uint32_t index) const noexcept;
  [[nodiscard]] RigAimRecord aim(std::uint32_t index) const noexcept;
  [[nodiscard]] RigAimTurnRecord aim_turn(std::uint32_t index) const noexcept;
  [[nodiscard]] RigGroupRecord group(std::uint32_t index) const noexcept;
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

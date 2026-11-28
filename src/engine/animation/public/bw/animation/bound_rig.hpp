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
// takes every rest place, length and per-node value from that model's own
// bind pose and control points. One rig asset therefore serves every
// model whose skeleton has the bones it names, and nothing here or in any
// consumer names a model or a bone.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BoneReference.cpp:10-37 (a bone in node data is
// a name, resolved to an index at initialisation against the mesh in use).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_AnimDynamics.cpp:450-463,
// 831-866, 1016-1019, 1041-1058, 1105-1112 (a chain's bodies and link offsets are made at
// initialisation from the mesh's bones and pose; the asset stores authored parameters).
// Omitted: re-binding when the set of required bones changes
// (AnimNode_SkeletalControlBase.cpp:36-44); a model here has one detail
// level and its bones do not change.
//
// Layout of the bound bytes, which bind_rig writes and a BoundRigView
// reads: little-endian, every record trivially copyable with no padding,
// read by copy: BoundRigHeader at 0; then, at the offsets it names, each
// a multiple of 16 from the payload start: layer records, mask weights
// (mask_count * bone_count 32-bit floats, mask-major), chain records, node
// records, link records, collider records, root records, root influence
// records, aim records, aim bone records and the string table. A group is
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
//   3. Chains: each chain's node, link, collider and root ranges lie
//      within their tables, the chains' ranges of each table are
//      consecutive in chain order and cover it; step_seconds is above 0
//      and max_steps at least 1; cone_radians is from 0 to pi
//      (ChainInvalid, index the chain).
//   4. Nodes, indexed within their chain: a node's parent is -1 or a node
//      of the chain before it, so parents precede children
//      (NodeParentInvalid); a node with no parent names a root of the
//      chain and no other node does (NodeRootInvalid); bone is -1 or
//      below bone_count, and no two nodes of the payload name one bone
//      (NodeBoneInvalid); rest_length is above 0 for a node with a
//      parent; damping and stiffness are from 0 to 1; wind_scale is at
//      least 0; collider_mask has no bit at or past the chain's collider
//      count (NodeFieldInvalid).
//   5. A link joins two different nodes of its chain; rest_length is
//      above 0 and compliance at least 0 (LinkInvalid).
//   6. Colliders: kind is an enumerator of ColliderKind; a capsule names
//      a bone below bone_count and has a radius above 0 and a half_length
//      at least 0 with a unit axis; a plane's bone is -1 (ColliderInvalid).
//   7. Roots: each has 1 to kMaxRootInfluences influences within the
//      influence table, each a bone below bone_count with a weight above
//      0 (RootInvalid).
//   8. Aims: the end bone and every listed bone are below bone_count; the
//      axis is a unit vector; the list is not empty and its shares, each
//      above 0, sum to one within 0.0001; blend_seconds and clamp_radians
//      are at least 0 (AimInvalid, index the aim). Whether the listed
//      bones are ancestors of the end bone is the player's check, which
//      has the skeleton (player.hpp).
//   Every float is finite (FloatNotFinite). Names are for callers that
//   address a layer or an aim by name; find_layer and find_aim give its
//   index.
//
// Core guidelines read: SL.con.3, C.183, Con.5, Enum.3, E.27. Performance
// guidelines read: CDSA.26 (nodes stored parents first; one forward loop
// steps a chain), CDSA.32, CACHE.2.
namespace bw::animation {
static_assert(std::endian::native == std::endian::little);

struct BoundRigHeader {
  std::uint32_t bone_count{};
  std::uint32_t layer_count{};
  std::uint32_t mask_count{};
  std::uint32_t chain_count{};
  std::uint32_t node_count{};
  std::uint32_t link_count{};
  std::uint32_t collider_count{};
  std::uint32_t root_count{};
  std::uint32_t root_influence_count{};
  std::uint32_t aim_count{};
  std::uint32_t aim_bone_count{};
  std::uint32_t string_bytes{};
  std::uint32_t layers_offset{};
  std::uint32_t masks_offset{};
  std::uint32_t chains_offset{};
  std::uint32_t nodes_offset{};
  std::uint32_t links_offset{};
  std::uint32_t colliders_offset{};
  std::uint32_t roots_offset{};
  std::uint32_t root_influences_offset{};
  std::uint32_t aims_offset{};
  std::uint32_t aim_bones_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t group_count{};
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

// One chain: a set of nodes stepped together, with its gravity, its wind
// and what it follows of its roots' movement (controls.hpp).
struct BoundChainRecord {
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
  // The rig's (rig_asset.hpp, RigChainRecord).
  float gust_scale{};
};
static_assert(sizeof(BoundChainRecord) == 96);

struct BoundNodeRecord {
  // Indices within the node's chain; kNoRigIndex for none.
  std::int32_t parent{kNoRigIndex};
  // The chain's root this node follows, for a node with no parent.
  std::int32_t root{kNoRigIndex};
  // The skeleton bone the node gives its transform to.
  std::int32_t bone{kNoRigIndex};
  // Bit i enables collider i of the chain.
  std::uint32_t collider_mask{};
  // Where the node rests from its parent, in the parent's rest frame, the
  // length of that offset, and the node's rest frame's rotation in its
  // parent's rest frame, x y z w.
  std::array<float, 3> rest_offset{};
  float rest_length{};
  std::array<float, 4> rest_rotation{0.0F, 0.0F, 0.0F, 1.0F};
  // Per step: the share of its motion the node loses, the share of its
  // distance to its rest place it closes, and what the wind is times for
  // it.
  float damping{};
  float stiffness{};
  float wind_scale{};
  std::uint32_t reserved{};
};
static_assert(sizeof(BoundNodeRecord) == 64);

struct BoundLinkRecord {
  // Indices within the chain.
  std::uint32_t first{};
  std::uint32_t second{};
  float rest_length{};
  float compliance{};
};
static_assert(sizeof(BoundLinkRecord) == 16);

struct BoundColliderRecord {
  std::uint32_t kind{};
  std::int32_t bone{kNoRigIndex};
  std::array<float, 3> center{};
  std::array<float, 3> axis{};
  float half_length{};
  float radius{};
  // Floor: the height above the character's own.
  float offset{};
  std::uint32_t reserved{};
};
static_assert(sizeof(BoundColliderRecord) == 48);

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

enum class BoundRigError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  BoneCountZero,
  LayerInvalid,
  MaskInvalid,
  ChainInvalid,
  NodeParentInvalid,
  NodeRootInvalid,
  NodeBoneInvalid,
  NodeFieldInvalid,
  LinkInvalid,
  ColliderInvalid,
  RootInvalid,
  AimInvalid,
  FloatNotFinite,
};

struct BoundRigFailure {
  BoundRigError error{BoundRigError::None};
  // The layer, mask, chain, node, link, collider, root or aim concerned,
  // in its table, or 0.
  std::uint32_t index{};
};

class BoundRigView {
public:
  BoundRigView() = default;
  [[nodiscard]] const BoundRigHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t layer_count() const noexcept { return header_.layer_count; }
  [[nodiscard]] std::uint32_t chain_count() const noexcept { return header_.chain_count; }
  [[nodiscard]] std::uint32_t aim_count() const noexcept { return header_.aim_count; }
  [[nodiscard]] std::uint32_t group_count() const noexcept { return header_.group_count; }
  // Preconditions: the index is below the matching count of the header.
  [[nodiscard]] BoundLayerRecord layer(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view layer_name(std::uint32_t index) const noexcept;
  // Weight of `bone` in mask `mask`.
  [[nodiscard]] float mask_weight(std::uint32_t mask, std::uint32_t bone) const noexcept;
  [[nodiscard]] BoundChainRecord chain(std::uint32_t index) const noexcept;
  // The next five index their whole tables.
  [[nodiscard]] BoundNodeRecord node(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundLinkRecord link(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundColliderRecord collider(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundRootRecord root(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundRootInfluenceRecord root_influence(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundAimRecord aim(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view aim_name(std::uint32_t index) const noexcept;
  [[nodiscard]] BoundAimBoneRecord aim_bone(std::uint32_t index) const noexcept;
  [[nodiscard]] std::optional<std::uint32_t> find_layer(std::string_view name) const noexcept;
  [[nodiscard]] std::optional<std::uint32_t> find_aim(std::string_view name) const noexcept;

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
//      a. every bone name of the rig (a mask entry, a node's bone, a
//         collider's bone, an aim's end bone and turned bones) resolves
//         bytewise against the skeleton's names (BoneUnknown, `name` the
//         bone's, index the record); no two nodes name one bone
//         (NodeBoneTwice); a root's control point is one the skeleton
//         holds and marks present (ControlPointInvalid, index the root);
//      b. rest places are taken in the bind pose, the skeleton's bind
//         transforms as model space: a root's frame is controls.hpp's
//         root_frame with every bone at bind; a `Bone` node's frame is
//         its bone's bind frame; a `Mid` node's place is halfway between
//         the two nodes' rest places, with its parent's rotation; `Mid`
//         references resolve in any order that needs no cycle (MidCycle);
//      c. a node's rest_offset and rest_rotation are its rest place and
//         frame in its parent's rest frame, rest_length the offset's
//         length (RestLengthZero when it is 0); a link's rest_length the
//         distance between its nodes' rest places; a node's damping is
//         its chain's; its stiffness is stiffness_per_length * step /
//         (the sum of rest lengths from its chain's root down to it); its
//         wind scale wind_per_length * its rest length; a link's
//         compliance is h * h * (2 / F - 2) for F = link_per_length *
//         step / (its rest length), the fraction one solve corrects at
//         step h between two nodes of weight 1, one value used by both of
//         the step's solves (LinkFractionInvalid when F is not above 0 or
//         is above 1);
//      d. a mask's weights are its entries applied in order, a later one
//         replacing an earlier one's bones: a `Bone` entry sets one bone;
//         a `Branch` entry of depth D sets the bone and every bone under
//         it, a bone d levels under it getting min((d + 1) / D, 1);
//      e. a root's three points and influences are the control point's,
//         as the skeleton holds them;
//      f. each layer keeps the rig's group index and the group count is
//         the rig's.
//      The result passes decode_bound_rig; bytes it would refuse fail
//      here as BoundInvalid with its failure. On a failure `out` is left
//      empty.
enum class RigBindError : std::uint8_t {
  None,
  BoneUnknown,
  NodeBoneTwice,
  ControlPointInvalid,
  MidCycle,
  RestLengthZero,
  LinkFractionInvalid,
  BoundInvalid,
};

struct RigBindFailure {
  RigBindError error{RigBindError::None};
  // The mask entry, node, collider, root, link or aim concerned, in its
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

#include "bw/animation/bound_rig.hpp"

#include "bw/animation/controls.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "payload_bytes.hpp"
#include "root_frame_math.hpp"
#include "transform_math.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/animation/bound_rig.hpp: the
// bound form's decoder and the view's reads, and bind_rig, which writes
// the bound form from a rig asset and a skeleton.
//
// Readings of the header that the checks encode:
//   The first failure in BoundRigError order is named, each check a pass
//   over its table before the next runs; FloatNotFinite, last in the
//   order, is a pass over every float of every record, so a value that is
//   not finite where a rule bounds it is named by that rule first.
//   The index is the record's position in its whole table.
//   Layers: a layer that is not Override has the mask kNoMask.
//   Chains: chain i's ranges start where chain i - 1's end, the first at
//   0, and the last ends at the table's count, for each of the four
//   tables.
//   Nodes: a node with a parent has the root kNoRigIndex; a node with no
//   parent names a root below the chain's root count that no other node of
//   the chain names.
//   A unit vector is one whose length is within 0.0001 of 1, the
//   tolerance rule 8 gives the shares.
//   Aims: an aim's name is a non-empty slice of the string table, unique
//   among the aims, as a layer's is (AimInvalid), so find_aim and aim_name
//   read only checked bytes.
//
// Readings of contract 9 that bind_rig encodes:
//   Checks run in this order, each over its whole table: names (mask
//   entries, nodes, colliders, aims' end bones and turned bones, an aim's
//   index naming both), NodeBoneTwice (the later node), the roots'
//   control points, then chain by chain the rest places (MidCycle, the
//   first unresolved node), the nodes (RestLengthZero) and the links
//   (LinkFractionInvalid); last the decode of the bytes (BoundInvalid).
//   A bone's bind frame is its rotation and position in the skeleton's
//   bind transform (Skeleton::bind); bind transforms carry no scale in the
//   content, and any scale is left out of the frame. The root frame at
//   bind is root_frame's own formula (root_frame_math.hpp) with every
//   skinning transform the identity and the character at the origin.
//   A node with no parent rests at its root's frame: offset zero, rotation
//   identity, length 0, stiffness 0 and wind scale 0; its damping is its
//   chain's, as every node's is. A Mid node is placed once its two nodes
//   and its parent are; nodes that never are form a cycle.
//   The bound tables keep the rig's order: node, link, collider and root
//   i of the rig is record i of the bound form, and each chain keeps its
//   ranges. A root's influences are written in root order. Arithmetic is
//   in single precision.
namespace bw::animation {

namespace {

using payload::aligned;
using payload::element;
using payload::read;
using payload::within;

constexpr float kUnitTolerance = 0.0001F;

struct Tables {
  std::span<const std::byte> bytes{};
  BoundRigHeader h{};

  [[nodiscard]] BoundLayerRecord layer(std::uint32_t i) const noexcept {
    return read<BoundLayerRecord>(bytes, element(h.layers_offset, i, sizeof(BoundLayerRecord)));
  }
  [[nodiscard]] float mask(std::uint32_t mask, std::uint32_t bone) const noexcept {
    return read<float>(bytes, h.masks_offset +
                                  ((std::uint64_t{mask} * h.bone_count) + bone) * sizeof(float));
  }
  [[nodiscard]] BoundChainRecord chain(std::uint32_t i) const noexcept {
    return read<BoundChainRecord>(bytes, element(h.chains_offset, i, sizeof(BoundChainRecord)));
  }
  [[nodiscard]] BoundNodeRecord node(std::uint32_t i) const noexcept {
    return read<BoundNodeRecord>(bytes, element(h.nodes_offset, i, sizeof(BoundNodeRecord)));
  }
  [[nodiscard]] BoundLinkRecord link(std::uint32_t i) const noexcept {
    return read<BoundLinkRecord>(bytes, element(h.links_offset, i, sizeof(BoundLinkRecord)));
  }
  [[nodiscard]] BoundColliderRecord collider(std::uint32_t i) const noexcept {
    return read<BoundColliderRecord>(bytes,
                                     element(h.colliders_offset, i, sizeof(BoundColliderRecord)));
  }
  [[nodiscard]] BoundRootRecord root(std::uint32_t i) const noexcept {
    return read<BoundRootRecord>(bytes, element(h.roots_offset, i, sizeof(BoundRootRecord)));
  }
  [[nodiscard]] BoundRootInfluenceRecord influence(std::uint32_t i) const noexcept {
    return read<BoundRootInfluenceRecord>(
        bytes, element(h.root_influences_offset, i, sizeof(BoundRootInfluenceRecord)));
  }
  [[nodiscard]] BoundAimRecord aim(std::uint32_t i) const noexcept {
    return read<BoundAimRecord>(bytes, element(h.aims_offset, i, sizeof(BoundAimRecord)));
  }
  [[nodiscard]] BoundAimBoneRecord aim_bone(std::uint32_t i) const noexcept {
    return read<BoundAimBoneRecord>(bytes,
                                    element(h.aim_bones_offset, i, sizeof(BoundAimBoneRecord)));
  }
  [[nodiscard]] std::string_view text(payload::Slice slice) const noexcept {
    return payload::text(bytes, h.strings_offset, slice);
  }
  [[nodiscard]] bool name_valid(payload::Slice slice) const noexcept {
    return slice.length != 0U && within(slice.offset, slice.length, h.string_bytes);
  }
};

bool unit(const std::array<float, 3>& v) noexcept {
  const float length = std::sqrt((v[0] * v[0]) + (v[1] * v[1]) + (v[2] * v[2]));
  return std::fabs(length - 1.0F) <= kUnitTolerance;
}

bool unit_range(float value) noexcept { return value >= 0.0F && value <= 1.0F; }

template <std::size_t N> bool finite(const std::array<float, N>& values) noexcept {
  for (const float v : values) {
    if (!std::isfinite(v)) {
      return false;
    }
  }
  return true;
}

BoundRigFailure check_sections(const BoundRigHeader& h, std::uint64_t size) noexcept {
  using E = BoundRigError;
  const std::array<std::pair<std::uint32_t, std::uint64_t>, 11> sections{{
      {h.layers_offset, std::uint64_t{h.layer_count} * sizeof(BoundLayerRecord)},
      {h.masks_offset, std::uint64_t{h.mask_count} * h.bone_count * sizeof(float)},
      {h.chains_offset, std::uint64_t{h.chain_count} * sizeof(BoundChainRecord)},
      {h.nodes_offset, std::uint64_t{h.node_count} * sizeof(BoundNodeRecord)},
      {h.links_offset, std::uint64_t{h.link_count} * sizeof(BoundLinkRecord)},
      {h.colliders_offset, std::uint64_t{h.collider_count} * sizeof(BoundColliderRecord)},
      {h.roots_offset, std::uint64_t{h.root_count} * sizeof(BoundRootRecord)},
      {h.root_influences_offset,
       std::uint64_t{h.root_influence_count} * sizeof(BoundRootInfluenceRecord)},
      {h.aims_offset, std::uint64_t{h.aim_count} * sizeof(BoundAimRecord)},
      {h.aim_bones_offset, std::uint64_t{h.aim_bone_count} * sizeof(BoundAimBoneRecord)},
      {h.strings_offset, h.string_bytes},
  }};
  for (const auto& section : sections) {
    if (!aligned(section.first)) {
      return {E::SectionMisaligned, 0};
    }
  }
  for (const auto& [offset, bytes] : sections) {
    if (!within(offset, bytes, size)) {
      return {E::SectionOutOfBounds, 0};
    }
  }
  if (h.bone_count == 0U) {
    return {E::BoneCountZero, 0};
  }
  return {};
}

BoundRigFailure check_layers(const Tables& t) noexcept {
  using E = BoundRigError;
  const BoundRigHeader& h = t.h;
  if (h.layer_count == 0U) {
    return {E::LayerInvalid, 0};
  }
  for (std::uint32_t l = 0; l < h.layer_count; ++l) {
    const BoundLayerRecord layer = t.layer(l);
    const bool base = layer.kind == static_cast<std::uint32_t>(LayerKind::Base);
    const bool known = layer.kind <= static_cast<std::uint32_t>(LayerKind::Override);
    const bool is_override = layer.kind == static_cast<std::uint32_t>(LayerKind::Override);
    const bool mask = is_override ? layer.mask < h.mask_count : layer.mask == kNoMask;
    const bool group =
        l == 0U ? layer.group == kNoGroup : layer.group == kNoGroup || layer.group < h.group_count;
    bool unique = t.name_valid({layer.name_offset, layer.name_length});
    for (std::uint32_t m = 0; unique && m < l; ++m) {
      const BoundLayerRecord other = t.layer(m);
      unique = t.text({other.name_offset, other.name_length}) !=
               t.text({layer.name_offset, layer.name_length});
    }
    if (!known || base != (l == 0U) || !mask || !group || !unique) {
      return {E::LayerInvalid, l};
    }
  }
  for (std::uint32_t m = 0; m < h.mask_count; ++m) {
    for (std::uint32_t b = 0; b < h.bone_count; ++b) {
      const float w = t.mask(m, b);
      if (!std::isfinite(w) || !unit_range(w)) {
        return {E::MaskInvalid, m};
      }
    }
  }
  return {};
}

BoundRigFailure check_chains(const Tables& t) noexcept {
  const BoundRigHeader& h = t.h;
  std::array<std::uint64_t, 4> next{};
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const BoundChainRecord chain = t.chain(c);
    const std::array<std::pair<std::uint32_t, std::uint32_t>, 4> ranges{
        {{chain.first_node, chain.node_count},
         {chain.first_link, chain.link_count},
         {chain.first_collider, chain.collider_count},
         {chain.first_root, chain.root_count}}};
    bool valid = std::isfinite(chain.step_seconds) && chain.step_seconds > 0.0F &&
                 chain.max_steps >= 1U && chain.cone_radians >= 0.0F &&
                 chain.cone_radians <= std::numbers::pi_v<float>;
    for (std::size_t r = 0; r < ranges.size(); ++r) {
      valid = valid && ranges[r].first == next[r];
      next[r] += ranges[r].second;
    }
    if (!valid) {
      return {BoundRigError::ChainInvalid, c};
    }
  }
  const std::array<std::uint32_t, 4> counts{h.node_count, h.link_count, h.collider_count,
                                            h.root_count};
  for (std::size_t r = 0; r < counts.size(); ++r) {
    if (next[r] != counts[r]) {
      return {BoundRigError::ChainInvalid, h.chain_count == 0U ? 0U : h.chain_count - 1U};
    }
  }
  return {};
}

// Rule 4, one pass per error; runs after rule 3, so every chain's ranges
// lie within their tables.
BoundRigFailure check_nodes(const Tables& t) noexcept {
  using E = BoundRigError;
  const BoundRigHeader& h = t.h;
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const BoundChainRecord chain = t.chain(c);
    for (std::uint32_t j = 0; j < chain.node_count; ++j) {
      const std::int32_t parent = t.node(chain.first_node + j).parent;
      if (parent != kNoRigIndex && (parent < 0 || static_cast<std::uint32_t>(parent) >= j)) {
        return {E::NodeParentInvalid, chain.first_node + j};
      }
    }
  }
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const BoundChainRecord chain = t.chain(c);
    for (std::uint32_t j = 0; j < chain.node_count; ++j) {
      const BoundNodeRecord node = t.node(chain.first_node + j);
      bool valid = false;
      if (node.parent != kNoRigIndex) {
        valid = node.root == kNoRigIndex;
      } else {
        valid = node.root >= 0 && static_cast<std::uint32_t>(node.root) < chain.root_count;
        for (std::uint32_t k = 0; valid && k < j; ++k) {
          const BoundNodeRecord other = t.node(chain.first_node + k);
          valid = other.parent != kNoRigIndex || other.root != node.root;
        }
      }
      if (!valid) {
        return {E::NodeRootInvalid, chain.first_node + j};
      }
    }
  }
  for (std::uint32_t n = 0; n < h.node_count; ++n) {
    const std::int32_t bone = t.node(n).bone;
    bool valid =
        bone == kNoRigIndex || (bone >= 0 && static_cast<std::uint32_t>(bone) < h.bone_count);
    for (std::uint32_t k = 0; valid && bone != kNoRigIndex && k < n; ++k) {
      valid = t.node(k).bone != bone;
    }
    if (!valid) {
      return {E::NodeBoneInvalid, n};
    }
  }
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const BoundChainRecord chain = t.chain(c);
    const std::uint64_t colliders = chain.collider_count >= 32U
                                        ? 0xFFFFFFFFULL
                                        : (std::uint64_t{1} << chain.collider_count) - 1U;
    for (std::uint32_t j = 0; j < chain.node_count; ++j) {
      const BoundNodeRecord node = t.node(chain.first_node + j);
      const bool length = node.parent == kNoRigIndex || node.rest_length > 0.0F;
      if (!length || !unit_range(node.damping) || !unit_range(node.stiffness) ||
          !(node.wind_scale >= 0.0F) || (node.collider_mask & ~colliders) != 0U) {
        return {E::NodeFieldInvalid, chain.first_node + j};
      }
    }
  }
  return {};
}

BoundRigFailure check_links_colliders_roots(const Tables& t) noexcept {
  using E = BoundRigError;
  const BoundRigHeader& h = t.h;
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const BoundChainRecord chain = t.chain(c);
    for (std::uint32_t k = 0; k < chain.link_count; ++k) {
      const BoundLinkRecord link = t.link(chain.first_link + k);
      if (link.first == link.second || link.first >= chain.node_count ||
          link.second >= chain.node_count || !(link.rest_length > 0.0F) ||
          !(link.compliance >= 0.0F)) {
        return {E::LinkInvalid, chain.first_link + k};
      }
    }
  }
  for (std::uint32_t k = 0; k < h.collider_count; ++k) {
    const BoundColliderRecord collider = t.collider(k);
    bool valid = false;
    if (collider.kind == static_cast<std::uint32_t>(ColliderKind::Capsule)) {
      valid = collider.bone >= 0 && static_cast<std::uint32_t>(collider.bone) < h.bone_count &&
              collider.radius > 0.0F && collider.half_length >= 0.0F && unit(collider.axis);
    } else if (collider.kind == static_cast<std::uint32_t>(ColliderKind::Floor)) {
      valid = collider.bone == kNoRigIndex;
    }
    if (!valid) {
      return {E::ColliderInvalid, k};
    }
  }
  for (std::uint32_t r = 0; r < h.root_count; ++r) {
    const BoundRootRecord root = t.root(r);
    bool valid = root.influence_count >= 1U && root.influence_count <= kMaxRootInfluences &&
                 within(root.first_influence, root.influence_count, h.root_influence_count);
    for (std::uint32_t i = 0; valid && i < root.influence_count; ++i) {
      const BoundRootInfluenceRecord influence = t.influence(root.first_influence + i);
      valid = influence.bone < h.bone_count && influence.weight > 0.0F;
    }
    if (!valid) {
      return {E::RootInvalid, r};
    }
  }
  return {};
}

BoundRigFailure check_aims(const Tables& t) noexcept {
  const BoundRigHeader& h = t.h;
  for (std::uint32_t a = 0; a < h.aim_count; ++a) {
    const BoundAimRecord aim = t.aim(a);
    bool valid = aim.end_bone < h.bone_count && unit(aim.axis) && aim.bone_count != 0U &&
                 within(aim.first_bone, aim.bone_count, h.aim_bone_count) &&
                 aim.blend_seconds >= 0.0F && aim.clamp_radians >= 0.0F &&
                 t.name_valid({aim.name_offset, aim.name_length});
    double sum = 0.0;
    for (std::uint32_t b = 0; valid && b < aim.bone_count; ++b) {
      const BoundAimBoneRecord bone = t.aim_bone(aim.first_bone + b);
      valid = bone.bone < h.bone_count && bone.share > 0.0F;
      sum += bone.share;
    }
    valid = valid && std::fabs(sum - 1.0) <= kUnitTolerance;
    for (std::uint32_t o = 0; valid && o < a; ++o) {
      const BoundAimRecord other = t.aim(o);
      valid = t.text({other.name_offset, other.name_length}) !=
              t.text({aim.name_offset, aim.name_length});
    }
    if (!valid) {
      return {BoundRigError::AimInvalid, a};
    }
  }
  return {};
}

BoundRigFailure check_finite(const Tables& t) noexcept {
  using E = BoundRigError;
  const BoundRigHeader& h = t.h;
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const BoundChainRecord r = t.chain(c);
    if (!finite(std::array{r.step_seconds, r.cone_radians, r.idle_wind_strength,
                           r.world_damping_noise_slope, r.world_damping_noise_offset,
                           r.gust_scale}) ||
        !finite(r.gravity) || !finite(r.idle_wind_direction) || !finite(r.world_damping)) {
      return {E::FloatNotFinite, c};
    }
  }
  for (std::uint32_t n = 0; n < h.node_count; ++n) {
    const BoundNodeRecord r = t.node(n);
    if (!finite(r.rest_offset) || !finite(r.rest_rotation) ||
        !finite(std::array{r.rest_length, r.damping, r.stiffness, r.wind_scale})) {
      return {E::FloatNotFinite, n};
    }
  }
  for (std::uint32_t k = 0; k < h.link_count; ++k) {
    const BoundLinkRecord r = t.link(k);
    if (!finite(std::array{r.rest_length, r.compliance})) {
      return {E::FloatNotFinite, k};
    }
  }
  for (std::uint32_t k = 0; k < h.collider_count; ++k) {
    const BoundColliderRecord r = t.collider(k);
    if (!finite(r.center) || !finite(r.axis) ||
        !finite(std::array{r.half_length, r.radius, r.offset})) {
      return {E::FloatNotFinite, k};
    }
  }
  for (std::uint32_t k = 0; k < h.root_count; ++k) {
    if (!finite(t.root(k).points)) {
      return {E::FloatNotFinite, k};
    }
  }
  for (std::uint32_t k = 0; k < h.root_influence_count; ++k) {
    if (!std::isfinite(t.influence(k).weight)) {
      return {E::FloatNotFinite, k};
    }
  }
  for (std::uint32_t k = 0; k < h.aim_count; ++k) {
    const BoundAimRecord r = t.aim(k);
    if (!finite(r.axis) || !finite(std::array{r.blend_seconds, r.clamp_radians})) {
      return {E::FloatNotFinite, k};
    }
  }
  for (std::uint32_t k = 0; k < h.aim_bone_count; ++k) {
    if (!std::isfinite(t.aim_bone(k).share)) {
      return {E::FloatNotFinite, k};
    }
  }
  return {};
}

} // namespace

BoundLayerRecord BoundRigView::layer(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.layer(index);
}
std::string_view BoundRigView::layer_name(std::uint32_t index) const noexcept {
  const Tables t{payload_, header_};
  const BoundLayerRecord record = t.layer(index);
  return t.text({record.name_offset, record.name_length});
}
float BoundRigView::mask_weight(std::uint32_t mask, std::uint32_t bone) const noexcept {
  return Tables{payload_, header_}.mask(mask, bone);
}
BoundChainRecord BoundRigView::chain(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.chain(index);
}
BoundNodeRecord BoundRigView::node(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.node(index);
}
BoundLinkRecord BoundRigView::link(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.link(index);
}
BoundColliderRecord BoundRigView::collider(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.collider(index);
}
BoundRootRecord BoundRigView::root(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.root(index);
}
BoundRootInfluenceRecord BoundRigView::root_influence(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.influence(index);
}
BoundAimRecord BoundRigView::aim(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.aim(index);
}
std::string_view BoundRigView::aim_name(std::uint32_t index) const noexcept {
  const Tables t{payload_, header_};
  const BoundAimRecord record = t.aim(index);
  return t.text({record.name_offset, record.name_length});
}
BoundAimBoneRecord BoundRigView::aim_bone(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.aim_bone(index);
}
std::optional<std::uint32_t> BoundRigView::find_layer(std::string_view name) const noexcept {
  for (std::uint32_t l = 0; l < header_.layer_count; ++l) {
    if (layer_name(l) == name) {
      return l;
    }
  }
  return std::nullopt;
}
std::optional<std::uint32_t> BoundRigView::find_aim(std::string_view name) const noexcept {
  for (std::uint32_t a = 0; a < header_.aim_count; ++a) {
    if (aim_name(a) == name) {
      return a;
    }
  }
  return std::nullopt;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Animation/AnimData/BoneMaskFilter.h:16-37
// Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
// Plugins/KawaiiPhysics/Source/KawaiiPhysics/Public/KawaiiPhysicsTypes.h (FKawaiiPhysicsModifyBone)
// Source: vrm-c/vrm-specification, 94e82dd346fa6cf0337c4421728640e5252dd38e,
// specification/VRMC_springBone-1.0/README.md:63-103, 377, 450-468
BoundRigFailure decode_bound_rig(std::span<const std::byte> bytes, BoundRigView& view) noexcept {
  using E = BoundRigError;
  if (bytes.size() < sizeof(BoundRigHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const Tables t{bytes, read<BoundRigHeader>(bytes, 0)};
  if (const BoundRigFailure f = check_sections(t.h, bytes.size()); f.error != E::None) {
    return f;
  }
  for (const auto check : {&check_layers, &check_chains, &check_nodes, &check_links_colliders_roots,
                           &check_aims, &check_finite}) {
    if (const BoundRigFailure f = check(t); f.error != E::None) {
      return f;
    }
  }
  view.payload_ = bytes;
  view.header_ = t.h;
  return {E::None, 0};
}

namespace {

using math::Quat;
using math::Vec3;

struct Frame {
  Quat rotation{math::kIdentityQuat};
  Vec3 position{};
};

std::span<const float, kTransformFloats> bind_rows(const Skeleton& skeleton,
                                                   std::uint32_t bone) noexcept {
  return std::span<const float>(skeleton.bind)
      .subspan(std::size_t{bone} * kTransformFloats)
      .first<kTransformFloats>();
}

Frame bind_frame(const Skeleton& skeleton, std::uint32_t bone) noexcept {
  const std::span<const float, kTransformFloats> rows = bind_rows(skeleton, bone);
  return {math::rotation_of(rows), Vec3{rows[3], rows[7], rows[11]}};
}

// The bound bytes under construction: sections at 16-byte boundaries,
// records copied in.
class Bytes {
public:
  template <class Record> std::uint32_t append(std::span<const Record> records) {
    static_assert(std::is_trivially_copyable_v<Record>);
    pad();
    const std::size_t offset = data_.size();
    data_.resize(offset + records.size_bytes());
    if (!records.empty()) {
      std::memcpy(data_.data() + offset, records.data(), records.size_bytes());
    }
    return static_cast<std::uint32_t>(offset);
  }
  template <class Record> void write(std::size_t offset, const Record& record) {
    std::memcpy(data_.data() + offset, &record, sizeof(Record));
  }
  void pad() {
    data_.resize((data_.size() + payload::kAlignment - 1U) / payload::kAlignment *
                 payload::kAlignment);
  }
  std::vector<std::byte> take() {
    pad();
    return std::move(data_);
  }

private:
  std::vector<std::byte> data_{};
};

struct Binder {
  const RigAssetView& rig;
  const Skeleton& skeleton;
  RigBindFailure failure{};
  std::vector<char> strings{};

  bool fail(RigBindError error, std::uint32_t index) {
    failure.error = error;
    failure.index = index;
    return false;
  }
  // The skeleton's bone of a rig name, or BoneUnknown with the name.
  bool resolve(RigName name, std::uint32_t index, std::uint32_t& out) {
    const std::string_view text = rig.text(name);
    const std::optional<std::uint32_t> found = find_bone(skeleton, text);
    if (!found) {
      failure.name = std::string(text);
      return fail(RigBindError::BoneUnknown, index);
    }
    out = *found;
    return true;
  }
  std::pair<std::uint32_t, std::uint32_t> add_string(std::string_view text) {
    const auto offset = static_cast<std::uint32_t>(strings.size());
    strings.insert(strings.end(), text.begin(), text.end());
    return {offset, static_cast<std::uint32_t>(text.size())};
  }
};

struct Resolved {
  std::vector<std::uint32_t> entry_bones{};
  // kNoRigIndex for a node or collider that names none.
  std::vector<std::int32_t> node_bones{};
  std::vector<std::int32_t> collider_bones{};
  std::vector<std::uint32_t> aim_end_bones{};
  std::vector<std::uint32_t> turn_bones{};
};

// Contract 9a: every bone name, then no bone named by two nodes, then the
// roots' control points.
bool resolve_names(Binder& b, Resolved& r) {
  const RigPayloadHeader& h = b.rig.header();
  r.entry_bones.resize(h.mask_entry_count);
  for (std::uint32_t k = 0; k < h.mask_entry_count; ++k) {
    if (!b.resolve(b.rig.mask_entry(k).bone, k, r.entry_bones[k])) {
      return false;
    }
  }
  r.node_bones.assign(h.node_count, kNoRigIndex);
  for (std::uint32_t k = 0; k < h.node_count; ++k) {
    const RigNodeRecord node = b.rig.node(k);
    std::uint32_t bone = 0;
    if (node.bone.length != 0U) {
      if (!b.resolve(node.bone, k, bone)) {
        return false;
      }
      r.node_bones[k] = static_cast<std::int32_t>(bone);
    }
  }
  r.collider_bones.assign(h.collider_count, kNoRigIndex);
  for (std::uint32_t k = 0; k < h.collider_count; ++k) {
    const RigColliderRecord collider = b.rig.collider(k);
    std::uint32_t bone = 0;
    if (collider.bone.length != 0U) {
      if (!b.resolve(collider.bone, k, bone)) {
        return false;
      }
      r.collider_bones[k] = static_cast<std::int32_t>(bone);
    }
  }
  r.aim_end_bones.resize(h.aim_count);
  r.turn_bones.resize(h.aim_turn_count);
  for (std::uint32_t a = 0; a < h.aim_count; ++a) {
    const RigAimRecord aim = b.rig.aim(a);
    if (!b.resolve(aim.end_bone, a, r.aim_end_bones[a])) {
      return false;
    }
    for (std::uint32_t t = 0; t < aim.turn_count; ++t) {
      const std::uint32_t at = aim.first_turn + t;
      if (!b.resolve(b.rig.aim_turn(at).bone, a, r.turn_bones[at])) {
        return false;
      }
    }
  }
  for (std::uint32_t k = 0; k < h.node_count; ++k) {
    for (std::uint32_t j = 0; r.node_bones[k] != kNoRigIndex && j < k; ++j) {
      if (r.node_bones[j] == r.node_bones[k]) {
        return b.fail(RigBindError::NodeBoneTwice, k);
      }
    }
  }
  for (std::uint32_t k = 0; k < h.root_count; ++k) {
    const std::uint32_t point = b.rig.root(k).control_point;
    if (point >= b.skeleton.control_points.size() || !b.skeleton.control_points[point].present) {
      return b.fail(RigBindError::ControlPointInvalid, k);
    }
  }
  return true;
}

// Contract 9d.
std::vector<float> mask_weights(const Binder& b, const Resolved& r) {
  const RigPayloadHeader& h = b.rig.header();
  const std::uint32_t bones = b.skeleton.bone_count();
  std::vector<float> weights(std::size_t{h.mask_count} * bones, 0.0F);
  for (std::uint32_t m = 0; m < h.mask_count; ++m) {
    const RigMaskRecord mask = b.rig.mask(m);
    const std::size_t row = std::size_t{m} * bones;
    for (std::uint32_t e = 0; e < mask.entry_count; ++e) {
      const RigMaskEntryRecord entry = b.rig.mask_entry(mask.first_entry + e);
      const std::uint32_t named = r.entry_bones[mask.first_entry + e];
      if (entry.kind == static_cast<std::uint32_t>(MaskEntryKind::Bone)) {
        weights[row + named] = entry.value;
        continue;
      }
      for (std::uint32_t k = 0; k < bones; ++k) {
        std::uint32_t depth = 0;
        std::int32_t at = static_cast<std::int32_t>(k);
        while (at != kNoParent && static_cast<std::uint32_t>(at) != named) {
          at = b.skeleton.parents[static_cast<std::size_t>(at)];
          ++depth;
        }
        if (at != kNoParent) {
          weights[row + k] = std::min((static_cast<float>(depth) + 1.0F) / entry.value, 1.0F);
        }
      }
    }
  }
  return weights;
}

// Contract 9b: the rest frames of a chain's nodes, model space at bind.
bool rest_frames(Binder& b, const Resolved& r, const RigChainRecord& chain,
                 std::span<const Frame> roots, std::vector<Frame>& frames) {
  const std::uint32_t count = chain.node_count;
  frames.assign(count, Frame{});
  std::vector<bool> done(count, false);
  for (std::uint32_t n = 0; n < count; ++n) {
    const RigNodeRecord node = b.rig.node(chain.first_node + n);
    if (node.place == static_cast<std::uint32_t>(NodePlace::Root)) {
      frames[n] = roots[node.a];
      done[n] = true;
    } else if (node.place == static_cast<std::uint32_t>(NodePlace::Bone)) {
      frames[n] =
          bind_frame(b.skeleton, static_cast<std::uint32_t>(r.node_bones[chain.first_node + n]));
      done[n] = true;
    }
  }
  for (bool progress = true; progress;) {
    progress = false;
    for (std::uint32_t n = 0; n < count; ++n) {
      const RigNodeRecord node = b.rig.node(chain.first_node + n);
      const auto parent = static_cast<std::size_t>(node.parent);
      if (done[n] || !done[node.a] || !done[node.b] || !done[parent]) {
        continue;
      }
      frames[n] = {frames[parent].rotation,
                   math::scale(math::add(frames[node.a].position, frames[node.b].position), 0.5F)};
      done[n] = true;
      progress = true;
    }
  }
  for (std::uint32_t n = 0; n < count; ++n) {
    if (!done[n]) {
      return b.fail(RigBindError::MidCycle, chain.first_node + n);
    }
  }
  return true;
}

struct BoundTables {
  std::vector<BoundChainRecord> chains{};
  std::vector<BoundNodeRecord> nodes{};
  std::vector<BoundLinkRecord> links{};
  std::vector<BoundColliderRecord> colliders{};
  std::vector<BoundRootRecord> roots{};
  std::vector<BoundRootInfluenceRecord> influences{};
};

// Contract 9e and the roots' frames at bind.
std::vector<Frame> bind_roots(const Binder& b, BoundTables& t) {
  const RigPayloadHeader& h = b.rig.header();
  std::vector<float> identity(std::size_t{b.skeleton.bone_count()} * kTransformFloats, 0.0F);
  for (std::size_t bone = 0; bone < b.skeleton.bone_count(); ++bone) {
    for (std::size_t k = 0; k < 3; ++k) {
      identity[(bone * kTransformFloats) + (k * 5)] = 1.0F;
    }
  }
  constexpr std::array<float, kTransformFloats> kOrigin{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  std::vector<Frame> frames;
  for (std::uint32_t k = 0; k < h.root_count; ++k) {
    const Skeleton::ControlPoint& point = b.skeleton.control_points[b.rig.root(k).control_point];
    BoundRootRecord root{};
    root.points = point.points;
    root.first_influence = static_cast<std::uint32_t>(t.influences.size());
    root.influence_count = point.influence_count;
    detail::RootCarrier carrier{};
    carrier.count = point.influence_count;
    for (std::uint32_t i = 0; i < point.influence_count; ++i) {
      t.influences.push_back({point.bones.at(i), point.weights.at(i)});
      carrier.bones.at(i) = point.bones.at(i);
      carrier.weights.at(i) = point.weights.at(i);
    }
    t.roots.push_back(root);
    const ChainFrame frame = detail::carried_frame(point.points, carrier, identity, kOrigin);
    frames.push_back({frame.rotation, frame.position});
  }
  return frames;
}

// Contract 9c for one chain.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_AnimDynamics.cpp:450-463,
// 831-866, 1016-1019, 1041-1058, 1105-1112 (bodies and link offsets made at initialisation from
// the mesh's bones and pose)
// Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
// Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/AnimNode_KawaiiPhysicsCollision.cpp:1546-1594
// (the link's compliance is the one a single distance solve of the step needs to correct the
// fraction F)
// Source: vrm-c/vrm-specification, 94e82dd346fa6cf0337c4421728640e5252dd38e,
// specification/VRMC_springBone-1.0/README.md:63-103 (a node's rest length and direction from its
// parent in the bind pose)
bool bind_chain(Binder& b, const Resolved& r, std::uint32_t c, std::span<const Frame> all_roots,
                BoundTables& t) {
  const RigChainRecord chain = b.rig.chain(c);
  BoundChainRecord record{};
  record.first_node = chain.first_node;
  record.node_count = chain.node_count;
  record.first_link = chain.first_link;
  record.link_count = chain.link_count;
  record.first_collider = chain.first_collider;
  record.collider_count = chain.collider_count;
  record.first_root = chain.first_root;
  record.root_count = chain.root_count;
  record.step_seconds = chain.step_seconds;
  record.max_steps = chain.max_steps;
  record.gravity = chain.gravity;
  record.cone_radians = chain.cone_radians;
  record.idle_wind_direction = chain.idle_wind_direction;
  record.idle_wind_strength = chain.idle_wind_strength;
  record.world_damping = chain.world_damping;
  record.world_damping_noise_slope = chain.world_damping_noise_slope;
  record.world_damping_noise_offset = chain.world_damping_noise_offset;
  record.gust_scale = chain.gust_scale;
  std::vector<Frame> frames;
  if (!rest_frames(b, r, chain, all_roots.subspan(chain.first_root, chain.root_count), frames)) {
    return false;
  }
  const float h = chain.step_seconds;
  // The sum of rest lengths from the chain's root down to each node.
  std::vector<float> reach(chain.node_count, 0.0F);
  for (std::uint32_t n = 0; n < chain.node_count; ++n) {
    const RigNodeRecord node = b.rig.node(chain.first_node + n);
    BoundNodeRecord out{};
    out.parent = node.parent;
    out.bone = r.node_bones[chain.first_node + n];
    out.collider_mask = node.collider_mask;
    out.damping = chain.damping;
    if (node.parent == kNoRigIndex) {
      out.root = static_cast<std::int32_t>(node.a);
      t.nodes.push_back(out);
      continue;
    }
    const auto p = static_cast<std::size_t>(node.parent);
    const Frame& parent = frames[p];
    const Quat to_parent = math::conjugate(parent.rotation);
    const Vec3 offset = math::rotate(to_parent, math::sub(frames[n].position, parent.position));
    const float rest_length = math::length(offset);
    if (!(rest_length > 0.0F)) {
      return b.fail(RigBindError::RestLengthZero, chain.first_node + n);
    }
    reach[n] = reach[p] + rest_length;
    out.rest_offset = offset;
    out.rest_length = rest_length;
    out.rest_rotation = math::normalize(math::multiply(to_parent, frames[n].rotation));
    out.stiffness = chain.stiffness_per_length * h / reach[n];
    out.wind_scale = chain.wind_per_length * rest_length;
    t.nodes.push_back(out);
  }
  for (std::uint32_t k = 0; k < chain.link_count; ++k) {
    const RigLinkRecord link = b.rig.link(chain.first_link + k);
    const float rest =
        math::length(math::sub(frames[link.first].position, frames[link.second].position));
    const float fraction = rest > 0.0F ? chain.link_per_length * h / rest : 0.0F;
    if (!(fraction > 0.0F) || fraction > 1.0F) {
      return b.fail(RigBindError::LinkFractionInvalid, chain.first_link + k);
    }
    t.links.push_back({link.first, link.second, rest, h * h * ((2.0F / fraction) - 2.0F)});
  }
  t.chains.push_back(record);
  return true;
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BoneReference.cpp:10-37 (a bone in node data is a
// name, resolved to an index at initialisation against the mesh in use)
// Omitted: re-binding when the set of required bones changes
// (AnimNode_SkeletalControlBase.cpp:36-44); a model here has one detail level and its bones do not
// change.
RigBindFailure bind_rig(const RigAssetView& rig, const Skeleton& skeleton, BoundRig& out) {
  out = BoundRig{};
  Binder b{rig, skeleton, {}, {}};
  Resolved r;
  if (!resolve_names(b, r)) {
    return b.failure;
  }
  const RigPayloadHeader& rh = rig.header();
  BoundTables t;
  const std::vector<Frame> roots = bind_roots(b, t);
  for (std::uint32_t c = 0; c < rh.chain_count; ++c) {
    if (!bind_chain(b, r, c, roots, t)) {
      return b.failure;
    }
  }
  for (std::uint32_t k = 0; k < rh.collider_count; ++k) {
    const RigColliderRecord collider = rig.collider(k);
    BoundColliderRecord record{};
    record.kind = collider.kind;
    record.bone = r.collider_bones[k];
    record.center = collider.center;
    record.axis = collider.axis;
    record.half_length = collider.half_length;
    record.radius = collider.radius;
    record.offset = collider.offset;
    t.colliders.push_back(record);
  }
  std::vector<BoundLayerRecord> layers;
  for (std::uint32_t l = 0; l < rh.layer_count; ++l) {
    const RigLayerRecord layer = rig.layer(l);
    const auto [offset, length] = b.add_string(rig.text(layer.name));
    // Rule 9f: the rig's group index.
    layers.push_back({offset, length, layer.kind, layer.mask, layer.group, 0U});
  }
  std::vector<BoundAimRecord> aims;
  std::vector<BoundAimBoneRecord> aim_bones;
  for (std::uint32_t a = 0; a < rh.aim_count; ++a) {
    const RigAimRecord aim = rig.aim(a);
    const auto [offset, length] = b.add_string(rig.text(aim.name));
    BoundAimRecord record{};
    record.name_offset = offset;
    record.name_length = length;
    record.end_bone = r.aim_end_bones[a];
    record.first_bone = static_cast<std::uint32_t>(aim_bones.size());
    record.bone_count = aim.turn_count;
    record.axis = aim.axis;
    record.blend_seconds = aim.blend_seconds;
    record.clamp_radians = aim.clamp_radians;
    for (std::uint32_t k = 0; k < aim.turn_count; ++k) {
      aim_bones.push_back(
          {r.turn_bones[aim.first_turn + k], rig.aim_turn(aim.first_turn + k).share});
    }
    aims.push_back(record);
  }
  const std::vector<float> masks = mask_weights(b, r);

  BoundRigHeader h{};
  h.bone_count = skeleton.bone_count();
  h.layer_count = static_cast<std::uint32_t>(layers.size());
  h.mask_count = rh.mask_count;
  h.chain_count = static_cast<std::uint32_t>(t.chains.size());
  h.node_count = static_cast<std::uint32_t>(t.nodes.size());
  h.link_count = static_cast<std::uint32_t>(t.links.size());
  h.collider_count = static_cast<std::uint32_t>(t.colliders.size());
  h.root_count = static_cast<std::uint32_t>(t.roots.size());
  h.root_influence_count = static_cast<std::uint32_t>(t.influences.size());
  h.aim_count = static_cast<std::uint32_t>(aims.size());
  h.aim_bone_count = static_cast<std::uint32_t>(aim_bones.size());
  h.string_bytes = static_cast<std::uint32_t>(b.strings.size());
  h.group_count = rh.group_count;
  Bytes bytes;
  bytes.append(std::span<const BoundRigHeader>(&h, 1));
  h.layers_offset = bytes.append(std::span<const BoundLayerRecord>(layers));
  h.masks_offset = bytes.append(std::span<const float>(masks));
  h.chains_offset = bytes.append(std::span<const BoundChainRecord>(t.chains));
  h.nodes_offset = bytes.append(std::span<const BoundNodeRecord>(t.nodes));
  h.links_offset = bytes.append(std::span<const BoundLinkRecord>(t.links));
  h.colliders_offset = bytes.append(std::span<const BoundColliderRecord>(t.colliders));
  h.roots_offset = bytes.append(std::span<const BoundRootRecord>(t.roots));
  h.root_influences_offset = bytes.append(std::span<const BoundRootInfluenceRecord>(t.influences));
  h.aims_offset = bytes.append(std::span<const BoundAimRecord>(aims));
  h.aim_bones_offset = bytes.append(std::span<const BoundAimBoneRecord>(aim_bones));
  h.strings_offset = bytes.append(std::span<const char>(b.strings));
  bytes.write(0, h);

  BoundRig bound;
  bound.bytes = bytes.take();
  const BoundRigFailure decoded = decode_bound_rig(bound.bytes, bound.view);
  if (decoded.error != BoundRigError::None) {
    RigBindFailure failure{};
    failure.error = RigBindError::BoundInvalid;
    failure.bound = decoded;
    return failure;
  }
  out = std::move(bound);
  return {};
}

} // namespace bw::animation

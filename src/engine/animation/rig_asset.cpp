#include "bw/animation/rig_asset.hpp"

#include "payload_bytes.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <string_view>
#include <utility>

// Responsibility: the out-of-line part of bw/animation/rig_asset.hpp: the
// payload decoder and the view's reads.
//
// Readings of the header that the checks encode:
//   The first failure in RigAssetError order is named, each check a pass
//   over its table before the next runs; FloatNotFinite, last in the
//   order, is a pass over every float of every record, so a value that is
//   not finite where a rule bounds it is named by that rule first.
//   The index is the record's position in its whole table.
//   Layers: a layer that is not Override has the mask kNoMask.
//   Masks and chains: range i starts where range i - 1 ends, the first at
//   0, and the last ends at the table's count.
//   Nodes: whether `place` is an enumerator is checked with the root rule
//   (NodeRootInvalid). A Mid node's `a` and `b` are checked against the
//   chain's node count and each other; one that names the node itself is
//   a cycle, which binding names (bound_rig.hpp, MidCycle).
//   Names: a name the rules require is one of length above 0 (the rule's
//   own error); every name of length above 0 lies within the string table
//   (NameInvalid), checked after the aims. Layer and aim names are read
//   for uniqueness by their own rules, which first require the slice to
//   lie within the table.
//   Groups: GroupInvalid, last in the order, is checked after every float.
//   A unit vector is one whose length is within 0.0001 of 1, the
//   tolerance rule 8 gives the shares.
namespace bw::animation {

namespace {

using payload::aligned;
using payload::element;
using payload::read;
using payload::within;

constexpr float kUnitTolerance = 0.0001F;

struct Tables {
  std::span<const std::byte> bytes{};
  RigPayloadHeader h{};

  template <class Record>
  [[nodiscard]] Record at(std::uint32_t offset, std::uint32_t i) const noexcept {
    return read<Record>(bytes, element(offset, i, sizeof(Record)));
  }
  [[nodiscard]] RigLayerRecord layer(std::uint32_t i) const noexcept {
    return at<RigLayerRecord>(h.layers_offset, i);
  }
  [[nodiscard]] RigMaskRecord mask(std::uint32_t i) const noexcept {
    return at<RigMaskRecord>(h.masks_offset, i);
  }
  [[nodiscard]] RigMaskEntryRecord entry(std::uint32_t i) const noexcept {
    return at<RigMaskEntryRecord>(h.mask_entries_offset, i);
  }
  [[nodiscard]] RigChainRecord chain(std::uint32_t i) const noexcept {
    return at<RigChainRecord>(h.chains_offset, i);
  }
  [[nodiscard]] RigNodeRecord node(std::uint32_t i) const noexcept {
    return at<RigNodeRecord>(h.nodes_offset, i);
  }
  [[nodiscard]] RigLinkRecord link(std::uint32_t i) const noexcept {
    return at<RigLinkRecord>(h.links_offset, i);
  }
  [[nodiscard]] RigColliderRecord collider(std::uint32_t i) const noexcept {
    return at<RigColliderRecord>(h.colliders_offset, i);
  }
  [[nodiscard]] RigRootRecord root(std::uint32_t i) const noexcept {
    return at<RigRootRecord>(h.roots_offset, i);
  }
  [[nodiscard]] RigAimRecord aim(std::uint32_t i) const noexcept {
    return at<RigAimRecord>(h.aims_offset, i);
  }
  [[nodiscard]] RigAimTurnRecord turn(std::uint32_t i) const noexcept {
    return at<RigAimTurnRecord>(h.aim_turns_offset, i);
  }
  [[nodiscard]] RigGroupRecord group(std::uint32_t i) const noexcept {
    return at<RigGroupRecord>(h.groups_offset, i);
  }
  [[nodiscard]] std::string_view text(RigName name) const noexcept {
    return payload::text(bytes, h.strings_offset, {name.offset, name.length});
  }
  // Within the string table; length 0 is no name and always lies within.
  [[nodiscard]] bool in_table(RigName name) const noexcept {
    return within(name.offset, name.length, h.string_bytes);
  }
  [[nodiscard]] bool named(RigName name) const noexcept {
    return name.length != 0U && in_table(name);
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

RigAssetFailure check_sections(const RigPayloadHeader& h, std::uint64_t size) noexcept {
  using E = RigAssetError;
  const std::array<std::pair<std::uint32_t, std::uint64_t>, 12> sections{{
      {h.layers_offset, std::uint64_t{h.layer_count} * sizeof(RigLayerRecord)},
      {h.masks_offset, std::uint64_t{h.mask_count} * sizeof(RigMaskRecord)},
      {h.mask_entries_offset, std::uint64_t{h.mask_entry_count} * sizeof(RigMaskEntryRecord)},
      {h.chains_offset, std::uint64_t{h.chain_count} * sizeof(RigChainRecord)},
      {h.nodes_offset, std::uint64_t{h.node_count} * sizeof(RigNodeRecord)},
      {h.links_offset, std::uint64_t{h.link_count} * sizeof(RigLinkRecord)},
      {h.colliders_offset, std::uint64_t{h.collider_count} * sizeof(RigColliderRecord)},
      {h.roots_offset, std::uint64_t{h.root_count} * sizeof(RigRootRecord)},
      {h.aims_offset, std::uint64_t{h.aim_count} * sizeof(RigAimRecord)},
      {h.aim_turns_offset, std::uint64_t{h.aim_turn_count} * sizeof(RigAimTurnRecord)},
      {h.groups_offset, std::uint64_t{h.group_count} * sizeof(RigGroupRecord)},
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
  return {};
}

RigAssetFailure check_layers(const Tables& t) noexcept {
  using E = RigAssetError;
  const RigPayloadHeader& h = t.h;
  if (h.layer_count == 0U) {
    return {E::LayerInvalid, 0};
  }
  for (std::uint32_t l = 0; l < h.layer_count; ++l) {
    const RigLayerRecord layer = t.layer(l);
    const bool base = layer.kind == static_cast<std::uint32_t>(LayerKind::Base);
    const bool known = layer.kind <= static_cast<std::uint32_t>(LayerKind::Override);
    const bool is_override = layer.kind == static_cast<std::uint32_t>(LayerKind::Override);
    const bool mask = is_override ? layer.mask < h.mask_count : layer.mask == kNoMask;
    const bool group =
        l == 0U ? layer.group == kNoGroup : layer.group == kNoGroup || layer.group < h.group_count;
    bool unique = t.named(layer.name);
    for (std::uint32_t m = 0; unique && m < l; ++m) {
      unique = t.text(t.layer(m).name) != t.text(layer.name);
    }
    if (!known || base != (l == 0U) || !mask || !group || !unique) {
      return {E::LayerInvalid, l};
    }
  }
  return {};
}

RigAssetFailure check_masks(const Tables& t) noexcept {
  const RigPayloadHeader& h = t.h;
  std::uint64_t next = 0;
  for (std::uint32_t m = 0; m < h.mask_count; ++m) {
    const RigMaskRecord mask = t.mask(m);
    bool valid = mask.first_entry == next &&
                 within(mask.first_entry, mask.entry_count, h.mask_entry_count) &&
                 (m + 1U < h.mask_count || next + mask.entry_count == h.mask_entry_count);
    next += mask.entry_count;
    for (std::uint32_t e = 0; valid && e < mask.entry_count; ++e) {
      const RigMaskEntryRecord entry = t.entry(mask.first_entry + e);
      if (entry.kind == static_cast<std::uint32_t>(MaskEntryKind::Bone)) {
        valid = unit_range(entry.value);
      } else if (entry.kind == static_cast<std::uint32_t>(MaskEntryKind::Branch)) {
        valid = entry.value > 0.0F;
      } else {
        valid = false;
      }
      valid = valid && entry.bone.length != 0U;
    }
    if (!valid) {
      return {RigAssetError::MaskInvalid, m};
    }
  }
  if (h.mask_count == 0U && h.mask_entry_count != 0U) {
    return {RigAssetError::MaskInvalid, 0};
  }
  return {};
}

RigAssetFailure check_chains(const Tables& t) noexcept {
  const RigPayloadHeader& h = t.h;
  std::array<std::uint64_t, 4> next{};
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const RigChainRecord chain = t.chain(c);
    const std::array<std::pair<std::uint32_t, std::uint32_t>, 4> ranges{
        {{chain.first_node, chain.node_count},
         {chain.first_link, chain.link_count},
         {chain.first_collider, chain.collider_count},
         {chain.first_root, chain.root_count}}};
    bool valid = std::isfinite(chain.step_seconds) && chain.step_seconds > 0.0F &&
                 chain.max_steps >= 1U && chain.cone_radians >= 0.0F &&
                 chain.cone_radians <= std::numbers::pi_v<float> && unit_range(chain.damping) &&
                 chain.stiffness_per_length >= 0.0F && chain.wind_per_length >= 0.0F &&
                 chain.link_per_length >= 0.0F && std::isfinite(chain.gust_scale) &&
                 chain.gust_scale > 0.0F;
    for (std::size_t r = 0; r < ranges.size(); ++r) {
      valid = valid && ranges[r].first == next[r];
      next[r] += ranges[r].second;
    }
    if (!valid) {
      return {RigAssetError::ChainInvalid, c};
    }
  }
  const std::array<std::uint32_t, 4> counts{h.node_count, h.link_count, h.collider_count,
                                            h.root_count};
  for (std::size_t r = 0; r < counts.size(); ++r) {
    if (next[r] != counts[r]) {
      return {RigAssetError::ChainInvalid, h.chain_count == 0U ? 0U : h.chain_count - 1U};
    }
  }
  return {};
}

// Rule 5, one pass per error; runs after rule 4, so every chain's ranges
// lie within their tables.
RigAssetFailure check_nodes(const Tables& t) noexcept {
  using E = RigAssetError;
  const RigPayloadHeader& h = t.h;
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const RigChainRecord chain = t.chain(c);
    for (std::uint32_t j = 0; j < chain.node_count; ++j) {
      const std::int32_t parent = t.node(chain.first_node + j).parent;
      if (parent != kNoRigIndex && (parent < 0 || static_cast<std::uint32_t>(parent) >= j)) {
        return {E::NodeParentInvalid, chain.first_node + j};
      }
    }
  }
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const RigChainRecord chain = t.chain(c);
    for (std::uint32_t j = 0; j < chain.node_count; ++j) {
      const RigNodeRecord node = t.node(chain.first_node + j);
      const bool at_root = node.place == static_cast<std::uint32_t>(NodePlace::Root);
      bool valid = node.place <= static_cast<std::uint32_t>(NodePlace::Mid) &&
                   at_root == (node.parent == kNoRigIndex);
      if (valid && at_root) {
        valid = node.a < chain.root_count;
        for (std::uint32_t k = 0; valid && k < j; ++k) {
          const RigNodeRecord other = t.node(chain.first_node + k);
          valid = other.place != static_cast<std::uint32_t>(NodePlace::Root) || other.a != node.a;
        }
      }
      if (!valid) {
        return {E::NodeRootInvalid, chain.first_node + j};
      }
    }
  }
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const RigChainRecord chain = t.chain(c);
    for (std::uint32_t j = 0; j < chain.node_count; ++j) {
      const RigNodeRecord node = t.node(chain.first_node + j);
      bool valid = true;
      if (node.place == static_cast<std::uint32_t>(NodePlace::Bone)) {
        valid = node.bone.length != 0U;
      } else if (node.place == static_cast<std::uint32_t>(NodePlace::Mid)) {
        valid = node.a != node.b && node.a < chain.node_count && node.b < chain.node_count;
      }
      if (!valid) {
        return {E::NodePlaceInvalid, chain.first_node + j};
      }
    }
  }
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const RigChainRecord chain = t.chain(c);
    const std::uint64_t colliders = chain.collider_count >= 32U
                                        ? 0xFFFFFFFFULL
                                        : (std::uint64_t{1} << chain.collider_count) - 1U;
    for (std::uint32_t j = 0; j < chain.node_count; ++j) {
      if ((t.node(chain.first_node + j).collider_mask & ~colliders) != 0U) {
        return {E::NodeFieldInvalid, chain.first_node + j};
      }
    }
  }
  return {};
}

RigAssetFailure check_links_colliders(const Tables& t) noexcept {
  using E = RigAssetError;
  const RigPayloadHeader& h = t.h;
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const RigChainRecord chain = t.chain(c);
    for (std::uint32_t k = 0; k < chain.link_count; ++k) {
      const RigLinkRecord link = t.link(chain.first_link + k);
      if (link.first == link.second || link.first >= chain.node_count ||
          link.second >= chain.node_count) {
        return {E::LinkInvalid, chain.first_link + k};
      }
    }
  }
  for (std::uint32_t k = 0; k < h.collider_count; ++k) {
    const RigColliderRecord collider = t.collider(k);
    bool valid = false;
    if (collider.kind == static_cast<std::uint32_t>(ColliderKind::Capsule)) {
      valid = collider.bone.length != 0U && collider.radius > 0.0F &&
              collider.half_length >= 0.0F && unit(collider.axis);
    } else if (collider.kind == static_cast<std::uint32_t>(ColliderKind::Floor)) {
      valid = collider.bone.length == 0U;
    }
    if (!valid) {
      return {E::ColliderInvalid, k};
    }
  }
  return {};
}

RigAssetFailure check_aims(const Tables& t) noexcept {
  const RigPayloadHeader& h = t.h;
  for (std::uint32_t a = 0; a < h.aim_count; ++a) {
    const RigAimRecord aim = t.aim(a);
    bool valid = aim.end_bone.length != 0U && unit(aim.axis) && aim.turn_count != 0U &&
                 within(aim.first_turn, aim.turn_count, h.aim_turn_count) &&
                 aim.blend_seconds >= 0.0F && aim.clamp_radians >= 0.0F && t.named(aim.name);
    double sum = 0.0;
    for (std::uint32_t b = 0; valid && b < aim.turn_count; ++b) {
      const RigAimTurnRecord turn = t.turn(aim.first_turn + b);
      valid = turn.bone.length != 0U && turn.share > 0.0F;
      sum += turn.share;
    }
    valid = valid && std::fabs(sum - 1.0) <= kUnitTolerance;
    for (std::uint32_t o = 0; valid && o < a; ++o) {
      valid = t.text(t.aim(o).name) != t.text(aim.name);
    }
    if (!valid) {
      return {RigAssetError::AimInvalid, a};
    }
  }
  return {};
}

// Every bone name of length above 0 lies within the string table.
RigAssetFailure check_names(const Tables& t) noexcept {
  using E = RigAssetError;
  const RigPayloadHeader& h = t.h;
  for (std::uint32_t k = 0; k < h.mask_entry_count; ++k) {
    if (!t.in_table(t.entry(k).bone)) {
      return {E::NameInvalid, k};
    }
  }
  for (std::uint32_t k = 0; k < h.node_count; ++k) {
    if (!t.in_table(t.node(k).bone)) {
      return {E::NameInvalid, k};
    }
  }
  for (std::uint32_t k = 0; k < h.collider_count; ++k) {
    if (!t.in_table(t.collider(k).bone)) {
      return {E::NameInvalid, k};
    }
  }
  for (std::uint32_t k = 0; k < h.aim_count; ++k) {
    if (!t.in_table(t.aim(k).end_bone)) {
      return {E::NameInvalid, k};
    }
  }
  for (std::uint32_t k = 0; k < h.aim_turn_count; ++k) {
    if (!t.in_table(t.turn(k).bone)) {
      return {E::NameInvalid, k};
    }
  }
  return {};
}

RigAssetFailure check_finite(const Tables& t) noexcept {
  using E = RigAssetError;
  const RigPayloadHeader& h = t.h;
  for (std::uint32_t k = 0; k < h.mask_entry_count; ++k) {
    if (!std::isfinite(t.entry(k).value)) {
      return {E::FloatNotFinite, k};
    }
  }
  for (std::uint32_t c = 0; c < h.chain_count; ++c) {
    const RigChainRecord r = t.chain(c);
    if (!finite(std::array{r.step_seconds, r.cone_radians, r.idle_wind_strength,
                           r.world_damping_noise_slope, r.world_damping_noise_offset, r.damping,
                           r.stiffness_per_length, r.wind_per_length, r.link_per_length,
                           r.gust_scale}) ||
        !finite(r.gravity) || !finite(r.idle_wind_direction) || !finite(r.world_damping)) {
      return {E::FloatNotFinite, c};
    }
  }
  for (std::uint32_t k = 0; k < h.collider_count; ++k) {
    const RigColliderRecord r = t.collider(k);
    if (!finite(r.center) || !finite(r.axis) ||
        !finite(std::array{r.half_length, r.radius, r.offset})) {
      return {E::FloatNotFinite, k};
    }
  }
  for (std::uint32_t k = 0; k < h.aim_count; ++k) {
    const RigAimRecord r = t.aim(k);
    if (!finite(r.axis) || !finite(std::array{r.blend_seconds, r.clamp_radians})) {
      return {E::FloatNotFinite, k};
    }
  }
  for (std::uint32_t k = 0; k < h.aim_turn_count; ++k) {
    if (!std::isfinite(t.turn(k).share)) {
      return {E::FloatNotFinite, k};
    }
  }
  return {};
}

// Rule 9: names non-empty slices of the string table, unique. A group with
// no layer is allowed, and a layer names one group at most by its record.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/Skeleton.cpp:1628-1659, 1661-1674
RigAssetFailure check_groups(const Tables& t) noexcept {
  for (std::uint32_t g = 0; g < t.h.group_count; ++g) {
    const RigName name = t.group(g).name;
    bool valid = t.named(name);
    for (std::uint32_t o = 0; valid && o < g; ++o) {
      valid = t.text(t.group(o).name) != t.text(name);
    }
    if (!valid) {
      return {RigAssetError::GroupInvalid, g};
    }
  }
  return {};
}

} // namespace

RigLayerRecord RigAssetView::layer(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.layer(index);
}
RigMaskRecord RigAssetView::mask(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.mask(index);
}
RigMaskEntryRecord RigAssetView::mask_entry(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.entry(index);
}
RigChainRecord RigAssetView::chain(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.chain(index);
}
RigNodeRecord RigAssetView::node(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.node(index);
}
RigLinkRecord RigAssetView::link(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.link(index);
}
RigColliderRecord RigAssetView::collider(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.collider(index);
}
RigRootRecord RigAssetView::root(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.root(index);
}
RigAimRecord RigAssetView::aim(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.aim(index);
}
RigAimTurnRecord RigAssetView::aim_turn(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.turn(index);
}
RigGroupRecord RigAssetView::group(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.group(index);
}
std::string_view RigAssetView::text(RigName name) const noexcept {
  return Tables{payload_, header_}.text(name);
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/Animation/BoneReference.h:12-29
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Animation/AnimData/BoneMaskFilter.h:16-37
// Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
// Plugins/KawaiiPhysics/Source/KawaiiPhysics/Public/KawaiiPhysicsTypes.h (FKawaiiPhysicsModifyBone)
// Source: vrm-c/vrm-specification, 94e82dd346fa6cf0337c4421728640e5252dd38e,
// specification/VRMC_springBone-1.0/README.md:63-103, 377, 450-468
RigAssetFailure decode_rig_asset(std::span<const std::byte> bytes, RigAssetView& view) noexcept {
  using E = RigAssetError;
  if (bytes.size() < sizeof(RigPayloadHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const Tables t{bytes, read<RigPayloadHeader>(bytes, 0)};
  if (const RigAssetFailure f = check_sections(t.h, bytes.size()); f.error != E::None) {
    return f;
  }
  for (const auto check :
       {&check_layers, &check_masks, &check_chains, &check_nodes, &check_links_colliders,
        &check_aims, &check_names, &check_finite, &check_groups}) {
    if (const RigAssetFailure f = check(t); f.error != E::None) {
      return f;
    }
  }
  view.payload_ = bytes;
  view.header_ = t.h;
  return {E::None, 0};
}

} // namespace bw::animation

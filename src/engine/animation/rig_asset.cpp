#include "bw/animation/rig_asset.hpp"

#include "payload_bytes.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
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
//   Masks: range i starts where range i - 1 ends, the first at 0, and the
//   last ends at the table's count.
//   Names: a name the rules require is one of length above 0 (the rule's
//   own error); every name of length above 0 lies within the string table
//   (NameInvalid), checked after the aims. Layer and aim names are read
//   for uniqueness by their own rules, which first require the slice to
//   lie within the table.
//   Groups: GroupInvalid is checked after every float, then the face slots
//   and the flags (FaceSlotInvalid, FlagsInvalid), last.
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
  [[nodiscard]] RigFaceSlotRecord face_slot(std::uint32_t i) const noexcept {
    return at<RigFaceSlotRecord>(h.face_slots_offset, i);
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
  const std::array<std::pair<std::uint32_t, std::uint64_t>, 9> sections{{
      {h.layers_offset, std::uint64_t{h.layer_count} * sizeof(RigLayerRecord)},
      {h.masks_offset, std::uint64_t{h.mask_count} * sizeof(RigMaskRecord)},
      {h.mask_entries_offset, std::uint64_t{h.mask_entry_count} * sizeof(RigMaskEntryRecord)},
      {h.roots_offset, std::uint64_t{h.root_count} * sizeof(RigRootRecord)},
      {h.aims_offset, std::uint64_t{h.aim_count} * sizeof(RigAimRecord)},
      {h.aim_turns_offset, std::uint64_t{h.aim_turn_count} * sizeof(RigAimTurnRecord)},
      {h.groups_offset, std::uint64_t{h.group_count} * sizeof(RigGroupRecord)},
      {h.face_slots_offset, std::uint64_t{h.face_slot_count} * sizeof(RigFaceSlotRecord)},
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
  if (!finite(h.pitch_limits_degrees) || !std::isfinite(h.pitch_no_clamp_degrees)) {
    return {E::FloatNotFinite, 0};
  }
  return {};
}

// Rules 7 and 8.
RigAssetFailure check_face_and_flags(const Tables& t) noexcept {
  const RigPayloadHeader& h = t.h;
  for (std::uint32_t s = 0; s < h.face_slot_count; ++s) {
    const RigFaceSlotRecord slot = t.face_slot(s);
    const bool valid =
        slot.clip.length == 0U
            ? slot.layer == kNoFaceLayer
            : t.in_table(slot.clip) && slot.layer < h.layer_count &&
                  t.layer(slot.layer).kind == static_cast<std::uint32_t>(LayerKind::Additive);
    if (!valid) {
      return {RigAssetError::FaceSlotInvalid, s};
    }
  }
  const bool limits = (h.flags & kRigHasPitchLimits) != 0U;
  if ((h.flags & ~kRigHasPitchLimits) != 0U ||
      (!limits &&
       (h.pitch_no_clamp_degrees != 0.0F || h.pitch_limits_degrees != std::array<float, 4>{}))) {
    return {RigAssetError::FlagsInvalid, 0};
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
RigFaceSlotRecord RigAssetView::face_slot(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.face_slot(index);
}
std::string_view RigAssetView::text(RigName name) const noexcept {
  return Tables{payload_, header_}.text(name);
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/Animation/BoneReference.h:12-29
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Animation/AnimData/BoneMaskFilter.h:16-37
RigAssetFailure decode_rig_asset(std::span<const std::byte> bytes, RigAssetView& view) noexcept {
  using E = RigAssetError;
  if (bytes.size() < sizeof(RigPayloadHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const Tables t{bytes, read<RigPayloadHeader>(bytes, 0)};
  if (const RigAssetFailure f = check_sections(t.h, bytes.size()); f.error != E::None) {
    return f;
  }
  for (const auto check : {&check_layers, &check_masks, &check_aims, &check_names, &check_finite,
                           &check_groups, &check_face_and_flags}) {
    if (const RigAssetFailure f = check(t); f.error != E::None) {
      return f;
    }
  }
  view.payload_ = bytes;
  view.header_ = t.h;
  return {E::None, 0};
}

} // namespace bw::animation

#include "bw/animation/bound_rig.hpp"

#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "payload_bytes.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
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
//   A unit vector is one whose length is within 0.0001 of 1, the
//   tolerance rule 4 gives the shares.
//   Aims: an aim's name is a non-empty slice of the string table, unique
//   among the aims, as a layer's is (AimInvalid), so find_aim and aim_name
//   read only checked bytes.
//
// Readings of contract 9 that bind_rig encodes:
//   Checks run in this order, each over its whole table: names (mask
//   entries, aims' end bones and turned bones, an aim's index naming
//   both), then the roots' control points; last the decode of the bytes
//   (BoundInvalid). Root i of the rig is record i of the bound form, and a
//   root's influences are written in root order.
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
  [[nodiscard]] BoundFaceSlotRecord face_slot(std::uint32_t i) const noexcept {
    return read<BoundFaceSlotRecord>(bytes,
                                     element(h.face_slots_offset, i, sizeof(BoundFaceSlotRecord)));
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
  const std::array<std::pair<std::uint32_t, std::uint64_t>, 8> sections{{
      {h.layers_offset, std::uint64_t{h.layer_count} * sizeof(BoundLayerRecord)},
      {h.masks_offset, std::uint64_t{h.mask_count} * h.bone_count * sizeof(float)},
      {h.roots_offset, std::uint64_t{h.root_count} * sizeof(BoundRootRecord)},
      {h.root_influences_offset,
       std::uint64_t{h.root_influence_count} * sizeof(BoundRootInfluenceRecord)},
      {h.aims_offset, std::uint64_t{h.aim_count} * sizeof(BoundAimRecord)},
      {h.aim_bones_offset, std::uint64_t{h.aim_bone_count} * sizeof(BoundAimBoneRecord)},
      {h.face_slots_offset, std::uint64_t{h.face_slot_count} * sizeof(BoundFaceSlotRecord)},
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

BoundRigFailure check_roots(const Tables& t) noexcept {
  using E = BoundRigError;
  const BoundRigHeader& h = t.h;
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
  if (!finite(h.pitch_limits_degrees) || !std::isfinite(h.pitch_no_clamp_degrees)) {
    return {E::FloatNotFinite, 0};
  }
  return {};
}

// Rule 5.
BoundRigFailure check_face_and_flags(const Tables& t) noexcept {
  const BoundRigHeader& h = t.h;
  for (std::uint32_t s = 0; s < h.face_slot_count; ++s) {
    const BoundFaceSlotRecord slot = t.face_slot(s);
    const bool valid =
        slot.clip_length == 0U
            ? slot.layer == kNoFaceLayer
            : within(slot.clip_offset, slot.clip_length, h.string_bytes) &&
                  slot.layer < h.layer_count &&
                  t.layer(slot.layer).kind == static_cast<std::uint32_t>(LayerKind::Additive);
    if (!valid) {
      return {BoundRigError::FaceSlotInvalid, s};
    }
  }
  const bool limits = (h.flags & kRigHasPitchLimits) != 0U;
  if ((h.flags & ~kRigHasPitchLimits) != 0U ||
      (!limits &&
       (h.pitch_no_clamp_degrees != 0.0F || h.pitch_limits_degrees != std::array<float, 4>{}))) {
    return {BoundRigError::FlagsInvalid, 0};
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
BoundFaceSlotRecord BoundRigView::face_slot(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.face_slot(index);
}
std::string_view BoundRigView::face_slot_clip(std::uint32_t index) const noexcept {
  const BoundFaceSlotRecord slot = face_slot(index);
  return payload::text(payload_, header_.strings_offset, {slot.clip_offset, slot.clip_length});
}
std::optional<PitchLimits> BoundRigView::pitch_limits() const noexcept {
  if ((header_.flags & kRigHasPitchLimits) == 0U) {
    return std::nullopt;
  }
  return PitchLimits{header_.pitch_limits_degrees, header_.pitch_no_clamp_degrees};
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
BoundRigFailure decode_bound_rig(std::span<const std::byte> bytes, BoundRigView& view) noexcept {
  using E = BoundRigError;
  if (bytes.size() < sizeof(BoundRigHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const Tables t{bytes, read<BoundRigHeader>(bytes, 0)};
  if (const BoundRigFailure f = check_sections(t.h, bytes.size()); f.error != E::None) {
    return f;
  }
  for (const auto check :
       {&check_layers, &check_roots, &check_aims, &check_finite, &check_face_and_flags}) {
    if (const BoundRigFailure f = check(t); f.error != E::None) {
      return f;
    }
  }
  view.payload_ = bytes;
  view.header_ = t.h;
  return {E::None, 0};
}

namespace {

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
  std::vector<std::uint32_t> aim_end_bones{};
  std::vector<std::uint32_t> turn_bones{};
};

// Contract 9a: every bone name, then the roots' control points.
bool resolve_names(Binder& b, Resolved& r) {
  const RigPayloadHeader& h = b.rig.header();
  r.entry_bones.resize(h.mask_entry_count);
  for (std::uint32_t k = 0; k < h.mask_entry_count; ++k) {
    if (!b.resolve(b.rig.mask_entry(k).bone, k, r.entry_bones[k])) {
      return false;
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
  for (std::uint32_t k = 0; k < h.root_count; ++k) {
    const std::uint32_t point = b.rig.root(k).control_point;
    if (point >= b.skeleton.control_points.size() || !b.skeleton.control_points[point].present) {
      return b.fail(RigBindError::ControlPointInvalid, k);
    }
  }
  return true;
}

// Contract 9b.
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

struct BoundTables {
  std::vector<BoundRootRecord> roots{};
  std::vector<BoundRootInfluenceRecord> influences{};
};

// Contract 9c.
void bind_roots(const Binder& b, BoundTables& t) {
  const RigPayloadHeader& h = b.rig.header();
  for (std::uint32_t k = 0; k < h.root_count; ++k) {
    const Skeleton::ControlPoint& point = b.skeleton.control_points[b.rig.root(k).control_point];
    BoundRootRecord root{};
    root.points = point.points;
    root.first_influence = static_cast<std::uint32_t>(t.influences.size());
    root.influence_count = point.influence_count;
    for (std::uint32_t i = 0; i < point.influence_count; ++i) {
      t.influences.push_back({point.bones.at(i), point.weights.at(i)});
    }
    t.roots.push_back(root);
  }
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
  bind_roots(b, t);
  std::vector<BoundLayerRecord> layers;
  for (std::uint32_t l = 0; l < rh.layer_count; ++l) {
    const RigLayerRecord layer = rig.layer(l);
    const auto [offset, length] = b.add_string(rig.text(layer.name));
    // Rule 9d: the rig's group index.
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
  // Rule 9e.
  std::vector<BoundFaceSlotRecord> face_slots;
  for (std::uint32_t s = 0; s < rh.face_slot_count; ++s) {
    const RigFaceSlotRecord slot = rig.face_slot(s);
    const auto [offset, length] = b.add_string(rig.text(slot.clip));
    face_slots.push_back({offset, length, slot.layer, 0U});
  }

  BoundRigHeader h{};
  h.bone_count = skeleton.bone_count();
  h.layer_count = static_cast<std::uint32_t>(layers.size());
  h.mask_count = rh.mask_count;
  h.root_count = static_cast<std::uint32_t>(t.roots.size());
  h.root_influence_count = static_cast<std::uint32_t>(t.influences.size());
  h.aim_count = static_cast<std::uint32_t>(aims.size());
  h.aim_bone_count = static_cast<std::uint32_t>(aim_bones.size());
  h.string_bytes = static_cast<std::uint32_t>(b.strings.size());
  h.group_count = rh.group_count;
  h.face_slot_count = static_cast<std::uint32_t>(face_slots.size());
  h.flags = rh.flags;
  h.pitch_no_clamp_degrees = rh.pitch_no_clamp_degrees;
  h.pitch_limits_degrees = rh.pitch_limits_degrees;
  Bytes bytes;
  bytes.append(std::span<const BoundRigHeader>(&h, 1));
  h.layers_offset = bytes.append(std::span<const BoundLayerRecord>(layers));
  h.masks_offset = bytes.append(std::span<const float>(masks));
  h.roots_offset = bytes.append(std::span<const BoundRootRecord>(t.roots));
  h.root_influences_offset = bytes.append(std::span<const BoundRootInfluenceRecord>(t.influences));
  h.aims_offset = bytes.append(std::span<const BoundAimRecord>(aims));
  h.aim_bones_offset = bytes.append(std::span<const BoundAimBoneRecord>(aim_bones));
  h.face_slots_offset = bytes.append(std::span<const BoundFaceSlotRecord>(face_slots));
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

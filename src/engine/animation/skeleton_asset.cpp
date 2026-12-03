#include "bw/animation/skeleton_asset.hpp"

#include "bw/content/asset_id.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

// Responsibility: the out-of-line part of bw/animation/skeleton_asset.hpp:
// the payload decoder and the view's record reads.
//
// Contract (the header's): the first failure in SkeletonAssetError order
// is named, each check a pass over every bone before the next check runs,
// so a payload that breaks two rules reports the one earlier in the
// enumeration. Records are copied out of the bytes; nothing is read before
// the bytes it lives in are known to be within the payload.
//
// Readings of the header that the checks encode:
//   A parent other than kNoParent that is negative is not "a value below
//   k" for any bone index, so it is ParentOrderInvalid like a parent at or
//   above the bone's own index.
//   Rule 5's determinant is of the inverse bind's three-by-three part,
//   computed in double; the rotation length is the square root of the
//   quaternion's sum of squares.
//   The record carries no stored own-index field; bone k is the record at
//   position k, so "bone k's own index equals k" holds by construction.
//   Control points: `present` is 0 or 1; an absent record's other fields
//   are not read. The rig id is valid when its slice lies within the
//   string table and its bytes pass the content module's asset id rule.
//   The names hash is FNV-1a 64 (offset basis 0xcbf29ce484222325, prime
//   0x100000001b3) over each name's bytes and then one zero byte.
namespace bw::animation {

namespace {

constexpr std::uint64_t kAlignment = 16;

template <class Record>
Record read_record(std::span<const std::byte> payload, std::uint64_t offset) noexcept {
  Record record{};
  std::memcpy(&record, payload.data() + offset, sizeof(Record));
  return record;
}

constexpr std::uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ULL;
constexpr std::uint64_t kFnvPrime = 0x100000001b3ULL;

bool finite_all(std::span<const float> values) noexcept {
  for (const float v : values) {
    if (!std::isfinite(v)) {
      return false;
    }
  }
  return true;
}

bool transforms_valid(const BoneRecord& record) noexcept {
  const BoneTransformRecord& rest = record.local_rest;
  if (!finite_all(rest.rotation) || !finite_all(rest.translation) || !finite_all(rest.scale) ||
      !finite_all(record.inverse_bind)) {
    return false;
  }
  double sum = 0.0;
  for (const float q : rest.rotation) {
    sum += static_cast<double>(q) * static_cast<double>(q);
  }
  if (std::abs(std::sqrt(sum) - 1.0) > static_cast<double>(kUnitRotationTolerance)) {
    return false;
  }
  const auto m = [&record](std::size_t row, std::size_t column) {
    return static_cast<double>(record.inverse_bind[(row * 4U) + column]);
  };
  const double determinant = (m(0, 0) * ((m(1, 1) * m(2, 2)) - (m(1, 2) * m(2, 1)))) -
                             (m(0, 1) * ((m(1, 0) * m(2, 2)) - (m(1, 2) * m(2, 0)))) +
                             (m(0, 2) * ((m(1, 0) * m(2, 1)) - (m(1, 1) * m(2, 0))));
  return std::isfinite(determinant) && determinant != 0.0;
}

std::uint64_t bone_offset(const SkeletonPayloadHeader& header, std::uint32_t index) noexcept {
  return header.bones_offset + (static_cast<std::uint64_t>(index) * sizeof(BoneRecord));
}

std::uint64_t point_offset(const SkeletonPayloadHeader& header, std::uint32_t index) noexcept {
  return header.control_points_offset +
         (static_cast<std::uint64_t>(index) * sizeof(ControlPointRecord));
}

std::uint64_t influence_offset(const SkeletonPayloadHeader& header, std::uint32_t index) noexcept {
  return header.control_point_influences_offset +
         (static_cast<std::uint64_t>(index) * sizeof(ControlPointInfluenceRecord));
}

bool within(std::uint64_t offset, std::uint64_t size, std::uint64_t limit) noexcept {
  return offset <= limit && size <= limit - offset;
}

std::string_view string_at(std::span<const std::byte> payload, const SkeletonPayloadHeader& header,
                           std::uint32_t offset, std::uint32_t length) noexcept {
  if (length == 0U) {
    return {};
  }
  const std::span<const std::byte> bytes =
      payload.subspan(static_cast<std::size_t>(header.strings_offset) + offset, length);
  // Viewing bytes as characters is the one cast the language allows for
  // this (char may alias any object).
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// Rule 6 for one present record.
bool point_valid(std::span<const std::byte> payload, const SkeletonPayloadHeader& header,
                 const ControlPointRecord& point) noexcept {
  if (point.influence_count < 1U || point.influence_count > kMaxControlPointInfluences ||
      !within(point.first_influence, point.influence_count, header.control_point_influence_count)) {
    return false;
  }
  for (const float value : point.points) {
    if (!std::isfinite(value)) {
      return false;
    }
  }
  for (std::uint32_t i = 0; i < point.influence_count; ++i) {
    const auto influence = read_record<ControlPointInfluenceRecord>(
        payload, influence_offset(header, point.first_influence + i));
    if (influence.bone >= header.bone_count || !std::isfinite(influence.weight) ||
        !(influence.weight > 0.0F)) {
      return false;
    }
  }
  return true;
}

} // namespace

BoneRecord SkeletonAssetView::bone(std::uint32_t index) const noexcept {
  return read_record<BoneRecord>(payload_, bone_offset(header_, index));
}

std::string_view SkeletonAssetView::name(std::uint32_t index) const noexcept {
  const BoneRecord record = bone(index);
  return string_at(payload_, header_, record.name_offset, record.name_length);
}

ControlPointRecord SkeletonAssetView::control_point(std::uint32_t index) const noexcept {
  return read_record<ControlPointRecord>(payload_, point_offset(header_, index));
}

ControlPointInfluenceRecord
SkeletonAssetView::control_point_influence(std::uint32_t index) const noexcept {
  return read_record<ControlPointInfluenceRecord>(payload_, influence_offset(header_, index));
}

std::string_view SkeletonAssetView::rig_id() const noexcept {
  return string_at(payload_, header_, header_.rig_id_offset, header_.rig_id_length);
}

std::string_view SkeletonAssetView::secondary_id() const noexcept {
  return string_at(payload_, header_, header_.secondary_id_offset, header_.secondary_id_length);
}

std::uint64_t bone_names_hash(const SkeletonAssetView& view) noexcept {
  std::uint64_t hash = kFnvOffsetBasis;
  const auto mix = [&hash](std::uint8_t byte) {
    hash ^= byte;
    hash *= kFnvPrime;
  };
  for (std::uint32_t b = 0; b < view.bone_count(); ++b) {
    for (const char c : view.name(b)) {
      mix(static_cast<std::uint8_t>(c));
    }
    mix(0U);
  }
  return hash;
}

SkeletonAssetFailure decode_skeleton_asset(std::span<const std::byte> payload,
                                           SkeletonAssetView& view) noexcept {
  using E = SkeletonAssetError;
  const std::uint64_t size = payload.size();
  if (size < sizeof(SkeletonPayloadHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const auto header = read_record<SkeletonPayloadHeader>(payload, 0);
  if (header.bones_offset % kAlignment != 0U || header.strings_offset % kAlignment != 0U ||
      header.control_points_offset % kAlignment != 0U ||
      header.control_point_influences_offset % kAlignment != 0U) {
    return {E::SectionMisaligned, 0};
  }
  const std::uint64_t bones_bytes =
      static_cast<std::uint64_t>(header.bone_count) * sizeof(BoneRecord);
  const std::uint64_t points_bytes =
      static_cast<std::uint64_t>(header.control_point_count) * sizeof(ControlPointRecord);
  const std::uint64_t influences_bytes =
      static_cast<std::uint64_t>(header.control_point_influence_count) *
      sizeof(ControlPointInfluenceRecord);
  if (!within(header.bones_offset, bones_bytes, size) ||
      !within(header.strings_offset, header.string_bytes, size) ||
      !within(header.control_points_offset, points_bytes, size) ||
      !within(header.control_point_influences_offset, influences_bytes, size)) {
    return {E::SectionOutOfBounds, 0};
  }
  if (header.bone_count == 0U || header.bone_count > kMaxBones) {
    return {E::BoneCountInvalid, 0};
  }
  std::uint32_t roots = 0;
  for (std::uint32_t k = 0; k < header.bone_count; ++k) {
    if (read_record<BoneRecord>(payload, bone_offset(header, k)).parent == kNoParent) {
      ++roots;
    }
  }
  if (roots != 1U) {
    return {E::RootCountInvalid, 0};
  }
  for (std::uint32_t k = 0; k < header.bone_count; ++k) {
    const std::int32_t parent = read_record<BoneRecord>(payload, bone_offset(header, k)).parent;
    if (parent != kNoParent && (parent < 0 || static_cast<std::uint32_t>(parent) >= k)) {
      return {E::ParentOrderInvalid, k};
    }
  }
  for (std::uint32_t k = 0; k < header.bone_count; ++k) {
    const auto record = read_record<BoneRecord>(payload, bone_offset(header, k));
    if (record.name_length == 0U || record.name_length > kMaxBoneNameBytes ||
        !within(record.name_offset, record.name_length, header.string_bytes)) {
      return {E::NameInvalid, k};
    }
  }
  for (std::uint32_t k = 0; k < header.bone_count; ++k) {
    if (!transforms_valid(read_record<BoneRecord>(payload, bone_offset(header, k)))) {
      return {E::TransformInvalid, k};
    }
  }
  for (std::uint32_t c = 0; c < header.control_point_count; ++c) {
    const auto point = read_record<ControlPointRecord>(payload, point_offset(header, c));
    if (point.present > 1U || (point.present == 1U && !point_valid(payload, header, point))) {
      return {E::ControlPointInvalid, c};
    }
  }
  if (header.rig_id_length != 0U &&
      (!within(header.rig_id_offset, header.rig_id_length, header.string_bytes) ||
       content::validate_asset_id(
           string_at(payload, header, header.rig_id_offset, header.rig_id_length)) !=
           content::AssetIdError::None)) {
    return {E::RigIdInvalid, 0};
  }
  if (header.secondary_id_length != 0U &&
      (!within(header.secondary_id_offset, header.secondary_id_length, header.string_bytes) ||
       content::validate_asset_id(
           string_at(payload, header, header.secondary_id_offset, header.secondary_id_length)) !=
           content::AssetIdError::None)) {
    return {E::SecondaryIdInvalid, 0};
  }
  view.payload_ = payload;
  view.header_ = header;
  return {E::None, 0};
}

} // namespace bw::animation

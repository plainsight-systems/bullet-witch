#include "bw/animation/clip_set_asset.hpp"

#include "bw/content/asset_id.hpp"
#include "payload_bytes.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// Responsibility: the out-of-line part of bw/animation/clip_set_asset.hpp:
// the payload decoder and the view's reads.
//
// Readings of the header that the checks encode:
//   The first failure in ClipSetAssetError order is named, each check a
//   pass over every sample or segment before the next runs. A coordinate
//   is within the range when minimum <= coordinate <= maximum. A segment
//   count other than sample_count - 1 is SegmentsInvalid with index 0; a
//   segment that does not join samples i and i + 1 is SegmentsInvalid for
//   that segment.
namespace bw::animation {

namespace {

using payload::aligned;
using payload::element;
using payload::read;
using payload::within;

ClipSetSampleRecord read_sample(std::span<const std::byte> bytes, const ClipSetPayloadHeader& h,
                                std::uint32_t index) noexcept {
  return read<ClipSetSampleRecord>(bytes,
                                   element(h.samples_offset, index, sizeof(ClipSetSampleRecord)));
}
ClipSetSegmentRecord read_segment(std::span<const std::byte> bytes, const ClipSetPayloadHeader& h,
                                  std::uint32_t index) noexcept {
  return read<ClipSetSegmentRecord>(
      bytes, element(h.segments_offset, index, sizeof(ClipSetSegmentRecord)));
}

} // namespace

ClipSetSampleRecord ClipSetAssetView::sample(std::uint32_t index) const noexcept {
  return read_sample(payload_, header_, index);
}
std::string_view ClipSetAssetView::clip_id(std::uint32_t sample) const noexcept {
  const ClipSetSampleRecord record = read_sample(payload_, header_, sample);
  return payload::text(payload_, header_.strings_offset,
                       {record.clip_id_offset, record.clip_id_length});
}
ClipSetSegmentRecord ClipSetAssetView::segment(std::uint32_t index) const noexcept {
  return read_segment(payload_, header_, index);
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Animation/BlendSpace.h:113-161, 163-256, 334-360
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:2794-2832
ClipSetAssetFailure decode_clip_set_asset(std::span<const std::byte> bytes,
                                          ClipSetAssetView& view) noexcept {
  using E = ClipSetAssetError;
  if (bytes.size() < sizeof(ClipSetPayloadHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const auto h = read<ClipSetPayloadHeader>(bytes, 0);
  if (!aligned(h.samples_offset) || !aligned(h.segments_offset) || !aligned(h.strings_offset)) {
    return {E::SectionMisaligned, 0};
  }
  if (!within(h.samples_offset, std::uint64_t{h.sample_count} * sizeof(ClipSetSampleRecord),
              bytes.size()) ||
      !within(h.segments_offset, std::uint64_t{h.segment_count} * sizeof(ClipSetSegmentRecord),
              bytes.size()) ||
      !within(h.strings_offset, h.string_bytes, bytes.size())) {
    return {E::SectionOutOfBounds, 0};
  }
  if (h.axis_count != 1U) {
    return {E::AxisCountUnsupported, 0};
  }
  if (!std::isfinite(h.axis.minimum) || !std::isfinite(h.axis.maximum) ||
      !(h.axis.maximum > h.axis.minimum) || h.axis.wrap > 1U) {
    return {E::AxisInvalid, 0};
  }
  if (h.axis.smoothing_time != 0.0F || h.weight_speed != 0.0F) {
    return {E::SmoothingUnsupported, 0};
  }
  if (h.sample_count == 0U) {
    return {E::NoSamples, 0};
  }
  for (std::uint32_t s = 0; s < h.sample_count; ++s) {
    const ClipSetSampleRecord sample = read_sample(bytes, h, s);
    if (sample.clip_id_length == 0U ||
        !within(sample.clip_id_offset, sample.clip_id_length, h.string_bytes) ||
        content::validate_asset_id(
            bytes.subspan(static_cast<std::size_t>(h.strings_offset) + sample.clip_id_offset,
                          sample.clip_id_length)) != content::AssetIdError::None) {
      return {E::ClipIdInvalid, s};
    }
  }
  for (std::uint32_t s = 0; s < h.sample_count; ++s) {
    const float c = read_sample(bytes, h, s).coordinate;
    if (!std::isfinite(c) || c < h.axis.minimum || c > h.axis.maximum) {
      return {E::CoordinateOutOfRange, s};
    }
  }
  for (std::uint32_t s = 1; s < h.sample_count; ++s) {
    if (read_sample(bytes, h, s).coordinate < read_sample(bytes, h, s - 1U).coordinate) {
      return {E::SampleOrderInvalid, s};
    }
  }
  if (h.segment_count != h.sample_count - 1U) {
    return {E::SegmentsInvalid, 0};
  }
  for (std::uint32_t i = 0; i < h.segment_count; ++i) {
    const ClipSetSegmentRecord segment = read_segment(bytes, h, i);
    if (segment.first != i || segment.second != i + 1U) {
      return {E::SegmentsInvalid, i};
    }
  }
  view.payload_ = bytes;
  view.header_ = h;
  return {E::None, 0};
}

} // namespace bw::animation

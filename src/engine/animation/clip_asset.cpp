#include "bw/animation/clip_asset.hpp"

#include "payload_bytes.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

// Responsibility: the out-of-line part of bw/animation/clip_asset.hpp: the
// payload decoder and the view's record and key reads.
//
// Readings of the header that the checks encode:
//   The first failure in ClipAssetError order is named, each check a pass
//   over every track, weight track or event before the next runs.
//   Sections are the five the header names; the key block is keys_bytes
//   from keys_offset. A channel's times and values must each lie wholly
//   inside the key block, at offsets that are multiples of 4 from the
//   payload start (KeysOutOfBounds).
//   For EncodingInvalid, KeysOutOfBounds and KeyTimesInvalid the index is
//   the bone track's when a bone track's channel breaks the rule, and the
//   weight track's otherwise; bone tracks are checked before weight tracks.
//   A track bone at or past bone_count, or one an earlier track names, is
//   TrackBoneInvalid for the later track. A constant's values are not read.
namespace bw::animation {

namespace {

using payload::aligned;
using payload::element;
using payload::read;
using payload::within;

ClipTrackRecord read_track(std::span<const std::byte> bytes, const ClipPayloadHeader& h,
                           std::uint32_t index) noexcept {
  return read<ClipTrackRecord>(bytes, element(h.tracks_offset, index, sizeof(ClipTrackRecord)));
}
ClipWeightTrackRecord read_weight_track(std::span<const std::byte> bytes,
                                        const ClipPayloadHeader& h, std::uint32_t index) noexcept {
  return read<ClipWeightTrackRecord>(
      bytes, element(h.weight_tracks_offset, index, sizeof(ClipWeightTrackRecord)));
}
ClipEventRecord read_event(std::span<const std::byte> bytes, const ClipPayloadHeader& h,
                           std::uint32_t index) noexcept {
  return read<ClipEventRecord>(bytes, element(h.events_offset, index, sizeof(ClipEventRecord)));
}

enum class Channel : std::uint8_t { Rotation, Vector, Weight };

bool encoding_admitted(Channel channel, std::uint32_t encoding) noexcept {
  switch (channel) {
  case Channel::Rotation:
    return encoding == static_cast<std::uint32_t>(ClipKeyEncoding::Float4) ||
           encoding == static_cast<std::uint32_t>(ClipKeyEncoding::Half4);
  case Channel::Vector:
    return encoding == static_cast<std::uint32_t>(ClipKeyEncoding::Float3);
  case Channel::Weight:
    return encoding == static_cast<std::uint32_t>(ClipKeyEncoding::Float1);
  }
  return false;
}

// Precondition: the encoding is admitted (checked by the pass before).
bool keys_inside(const ClipChannelRecord& c, const ClipPayloadHeader& h) noexcept {
  const std::uint64_t value_bytes =
      static_cast<std::uint64_t>(c.key_count) * key_bytes(static_cast<ClipKeyEncoding>(c.encoding));
  const std::uint64_t time_bytes = static_cast<std::uint64_t>(c.key_count) * sizeof(float);
  const auto inside = [&](std::uint32_t offset, std::uint64_t bytes) {
    return offset % 4U == 0U && offset >= h.keys_offset &&
           within(offset - h.keys_offset, bytes, h.keys_bytes);
  };
  return inside(c.times_offset, time_bytes) && inside(c.values_offset, value_bytes);
}

// Precondition: the times lie inside the payload (checked by the pass
// before).
bool times_valid(std::span<const std::byte> bytes, const ClipChannelRecord& c, float end) noexcept {
  float before = 0.0F;
  for (std::uint32_t k = 0; k < c.key_count; ++k) {
    const auto t = read<float>(bytes, c.times_offset + (std::uint64_t{k} * sizeof(float)));
    if (!std::isfinite(t) || (k == 0U && t < 0.0F) || (k > 0U && !(t > before)) || t > end) {
      return false;
    }
    before = t;
  }
  return true;
}

// One rule over every keyed channel: bone tracks first, then weight tracks.
template <class Check>
ClipAssetFailure check_channels(std::span<const std::byte> bytes, const ClipPayloadHeader& h,
                                ClipAssetError error, const Check& check) noexcept {
  for (std::uint32_t t = 0; t < h.track_count; ++t) {
    const ClipTrackRecord track = read_track(bytes, h, t);
    const std::array<std::pair<const ClipChannelRecord*, Channel>, 3> channels{
        {{&track.rotation, Channel::Rotation},
         {&track.translation, Channel::Vector},
         {&track.scale, Channel::Vector}}};
    for (const auto& [channel, kind] : channels) {
      if (channel->key_count != 0U && !check(*channel, kind)) {
        return {error, t};
      }
    }
  }
  for (std::uint32_t w = 0; w < h.weight_track_count; ++w) {
    const ClipWeightTrackRecord track = read_weight_track(bytes, h, w);
    if (track.channel.key_count != 0U && !check(track.channel, Channel::Weight)) {
      return {error, w};
    }
  }
  return {};
}

ClipAssetFailure check_header(const ClipPayloadHeader& h, std::uint64_t size) noexcept {
  using E = ClipAssetError;
  const std::array<std::uint32_t, 5> offsets{h.tracks_offset, h.weight_tracks_offset,
                                             h.events_offset, h.strings_offset, h.keys_offset};
  for (const std::uint32_t offset : offsets) {
    if (!aligned(offset)) {
      return {E::SectionMisaligned, 0};
    }
  }
  const std::array<std::pair<std::uint32_t, std::uint64_t>, 5> sections{{
      {h.tracks_offset, std::uint64_t{h.track_count} * sizeof(ClipTrackRecord)},
      {h.weight_tracks_offset, std::uint64_t{h.weight_track_count} * sizeof(ClipWeightTrackRecord)},
      {h.events_offset, std::uint64_t{h.event_count} * sizeof(ClipEventRecord)},
      {h.strings_offset, h.string_bytes},
      {h.keys_offset, h.keys_bytes},
  }};
  for (const auto& [offset, bytes] : sections) {
    if (!within(offset, bytes, size)) {
      return {E::SectionOutOfBounds, 0};
    }
  }
  if (!std::isfinite(h.rate) || !(h.rate > 0.0F) || !std::isfinite(h.end) || h.end < 0.0F) {
    return {E::TimingInvalid, 0};
  }
  if (h.interpolation > static_cast<std::uint32_t>(ClipInterpolation::Linear) ||
      (h.flags & ~(kClipLoops | kClipHasBlendIn | kClipHasBlendOut | kClipLoopKnown)) != 0U ||
      ((h.flags & kClipLoops) != 0U && (h.flags & kClipLoopKnown) == 0U)) {
    return {E::FieldInvalid, 0};
  }
  const auto blend_valid = [](bool present, float seconds) {
    return present ? (std::isfinite(seconds) && seconds >= 0.0F) : seconds == 0.0F;
  };
  if (!blend_valid((h.flags & kClipHasBlendIn) != 0U, h.blend_in_seconds) ||
      !blend_valid((h.flags & kClipHasBlendOut) != 0U, h.blend_out_seconds)) {
    return {E::BlendTimeInvalid, 0};
  }
  return {};
}

} // namespace

ClipTrackRecord ClipAssetView::track(std::uint32_t index) const noexcept {
  return read_track(payload_, header_, index);
}
ClipWeightTrackRecord ClipAssetView::weight_track(std::uint32_t index) const noexcept {
  return read_weight_track(payload_, header_, index);
}
std::string_view ClipAssetView::weight_track_name(std::uint32_t index) const noexcept {
  const ClipWeightTrackRecord record = weight_track(index);
  return payload::text(payload_, header_.strings_offset, {record.name_offset, record.name_length});
}
ClipEventRecord ClipAssetView::event(std::uint32_t index) const noexcept {
  return read_event(payload_, header_, index);
}
std::span<const std::byte>
ClipAssetView::key_times(const ClipChannelRecord& channel) const noexcept {
  if (channel.key_count == 0U) {
    return {};
  }
  return payload_.subspan(channel.times_offset, std::size_t{channel.key_count} * sizeof(float));
}
std::span<const std::byte>
ClipAssetView::key_values(const ClipChannelRecord& channel) const noexcept {
  if (channel.key_count == 0U) {
    return {};
  }
  return payload_.subspan(channel.values_offset,
                          std::size_t{channel.key_count} *
                              key_bytes(static_cast<ClipKeyEncoding>(channel.encoding)));
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/Animation/AnimCompressionTypes.h:832-840
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:76-79
ClipAssetFailure decode_clip_asset(std::span<const std::byte> bytes, ClipAssetView& view) noexcept {
  using E = ClipAssetError;
  if (bytes.size() < sizeof(ClipPayloadHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const auto h = read<ClipPayloadHeader>(bytes, 0);
  if (const ClipAssetFailure f = check_header(h, bytes.size()); f.error != E::None) {
    return f;
  }
  for (std::uint32_t t = 0; t < h.track_count; ++t) {
    const std::uint32_t bone = read_track(bytes, h, t).bone;
    bool repeated = false;
    for (std::uint32_t u = 0; u < t; ++u) {
      repeated = repeated || read_track(bytes, h, u).bone == bone;
    }
    if (bone >= h.bone_count || repeated) {
      return {E::TrackBoneInvalid, t};
    }
  }
  if (const ClipAssetFailure f = check_channels(bytes, h, E::EncodingInvalid,
                                                [](const ClipChannelRecord& c, Channel kind) {
                                                  return encoding_admitted(kind, c.encoding);
                                                });
      f.error != E::None) {
    return f;
  }
  if (const ClipAssetFailure f =
          check_channels(bytes, h, E::KeysOutOfBounds,
                         [&h](const ClipChannelRecord& c, Channel) { return keys_inside(c, h); });
      f.error != E::None) {
    return f;
  }
  if (const ClipAssetFailure f = check_channels(
          bytes, h, E::KeyTimesInvalid,
          [&](const ClipChannelRecord& c, Channel) { return times_valid(bytes, c, h.end); });
      f.error != E::None) {
    return f;
  }
  for (std::uint32_t w = 0; w < h.weight_track_count; ++w) {
    const ClipWeightTrackRecord track = read_weight_track(bytes, h, w);
    if (track.name_length == 0U || !within(track.name_offset, track.name_length, h.string_bytes)) {
      return {E::NameInvalid, w};
    }
  }
  for (std::uint32_t w = 0; w < h.weight_track_count; ++w) {
    const ClipWeightTrackRecord track = read_weight_track(bytes, h, w);
    const std::string_view name =
        payload::text(bytes, h.strings_offset, {track.name_offset, track.name_length});
    for (std::uint32_t u = 0; u < w; ++u) {
      const ClipWeightTrackRecord other = read_weight_track(bytes, h, u);
      if (payload::text(bytes, h.strings_offset, {other.name_offset, other.name_length}) == name) {
        return {E::NameDuplicate, w};
      }
    }
  }
  for (std::uint32_t e = 0; e < h.event_count; ++e) {
    const ClipEventRecord event = read_event(bytes, h, e);
    if (event.kind >= kClipEventKindCount || event.start < 0 || event.end < -1 ||
        event.word_count > kClipEventWords) {
      return {E::EventInvalid, e};
    }
  }
  for (std::uint32_t e = 1; e < h.event_count; ++e) {
    if (read_event(bytes, h, e).start < read_event(bytes, h, e - 1U).start) {
      return {E::EventOrderInvalid, e};
    }
  }
  view.payload_ = bytes;
  view.header_ = h;
  return {E::None, 0};
}

} // namespace bw::animation

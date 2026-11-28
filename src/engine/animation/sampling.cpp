#include "bw/animation/sampling.hpp"

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/pose.hpp"
#include "transform_math.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

// Responsibility: the out-of-line part of bw/animation/sampling.hpp.
//
// A channel's keys are found by a binary search over its times on every
// sample; nothing is cached between samples (contract 1, "no cursor
// kept"). The decoder established that a channel's times are finite and
// strictly increasing and that its keys lie inside the payload, so the
// reads here check nothing.
namespace bw::animation {
namespace {

float clamp_time(const ClipAssetView& clip, float time) noexcept {
  return std::clamp(time, 0.0F, clip.header().end);
}

float key_time(std::span<const std::byte> times, std::uint32_t k) noexcept {
  float value = 0.0F;
  std::memcpy(&value, times.data() + (std::size_t{k} * sizeof(float)), sizeof(float));
  return value;
}

// The values decoded from key k of a channel of `encoding`: one, three or
// four floats.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::array<float, 4> key_value(std::span<const std::byte> values, ClipKeyEncoding encoding,
                               std::uint32_t k) noexcept {
  std::array<float, 4> out{};
  const std::size_t offset = std::size_t{k} * key_bytes(encoding);
  switch (encoding) {
  case ClipKeyEncoding::Float1:
    std::memcpy(out.data(), values.data() + offset, sizeof(float));
    break;
  case ClipKeyEncoding::Float3:
    std::memcpy(out.data(), values.data() + offset, 3 * sizeof(float));
    break;
  case ClipKeyEncoding::Float4:
    std::memcpy(out.data(), values.data() + offset, 4 * sizeof(float));
    break;
  case ClipKeyEncoding::Half4: {
    std::array<std::uint16_t, 4> halves{};
    std::memcpy(halves.data(), values.data() + offset, sizeof(halves));
    for (std::size_t i = 0; i < 4; ++i) {
      out[i] = math::half_to_float(halves[i]);
    }
    break;
  }
  }
  return out;
}

// The bracketing keys of `time` and the fraction between them; k + 1 is k
// at and past either end.
struct Bracket {
  std::uint32_t k{};
  std::uint32_t next{};
  float s{};
};

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/AnimEncoding.h:458-505, 514-592
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
Bracket bracket(std::span<const std::byte> times, std::uint32_t count, float time,
                ClipInterpolation interpolation) noexcept {
  if (time <= key_time(times, 0)) {
    return {0, 0, 0.0F};
  }
  if (time >= key_time(times, count - 1U)) {
    return {count - 1U, count - 1U, 0.0F};
  }
  // The last key at or before `time`.
  std::uint32_t low = 0;
  std::uint32_t high = count - 1U;
  while (high - low > 1U) {
    const std::uint32_t middle = low + ((high - low) / 2U);
    if (key_time(times, middle) <= time) {
      low = middle;
    } else {
      high = middle;
    }
  }
  const float t0 = key_time(times, low);
  const float t1 = key_time(times, low + 1U);
  if (time == t0 || interpolation == ClipInterpolation::Step) {
    return {low, low, 0.0F};
  }
  return {low, low + 1U, (time - t0) / (t1 - t0)};
}

enum class ChannelKind : std::uint8_t { Rotation, Vector };

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::array<float, 4> sample_channel(const ClipAssetView& clip, const ClipChannelRecord& channel,
                                    ChannelKind kind, float time) noexcept {
  if (channel.key_count == 0U) {
    return channel.constant;
  }
  const auto encoding = static_cast<ClipKeyEncoding>(channel.encoding);
  const std::span<const std::byte> times = clip.key_times(channel);
  const std::span<const std::byte> values = clip.key_values(channel);
  const auto interpolation = static_cast<ClipInterpolation>(clip.header().interpolation);
  const Bracket b = bracket(times, channel.key_count, clamp_time(clip, time), interpolation);
  const std::array<float, 4> a = key_value(values, encoding, b.k);
  if (b.next == b.k) {
    return a;
  }
  const std::array<float, 4> c = key_value(values, encoding, b.next);
  if (kind == ChannelKind::Rotation) {
    return math::arc_blend(a, c, b.s, kArcBlendMaxCosine);
  }
  std::array<float, 4> out{};
  for (std::size_t i = 0; i < 4; ++i) {
    out[i] = a[i] + ((c[i] - a[i]) * b.s);
  }
  return out;
}

math::Vec3 first3(const std::array<float, 4>& v) noexcept { return math::Vec3{v[0], v[1], v[2]}; }

// The track of `bone`, if the clip has one.
bool find_track(const ClipAssetView& clip, std::uint32_t bone, ClipTrackRecord& out) noexcept {
  for (std::uint32_t t = 0; t < clip.track_count(); ++t) {
    const ClipTrackRecord track = clip.track(t);
    if (track.bone == bone) {
      out = track;
      return true;
    }
  }
  return false;
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
LocalTransform sample_track(const ClipAssetView& clip, const ClipTrackRecord& track,
                            float time) noexcept {
  LocalTransform out{};
  out.rotation = math::normalize(sample_channel(clip, track.rotation, ChannelKind::Rotation, time));
  out.translation = first3(sample_channel(clip, track.translation, ChannelKind::Vector, time));
  out.scale = first3(sample_channel(clip, track.scale, ChannelKind::Vector, time));
  return out;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimCurveTypes.cpp:147-150, 428-441
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
float sample_weight_track(const ClipAssetView& clip, const ClipWeightTrackRecord& track,
                          float time) noexcept {
  return sample_channel(clip, track.channel, ChannelKind::Vector, time)[0];
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void sample_clip(const ClipAssetView& clip, float time, std::span<const LocalTransform> untracked,
                 std::span<LocalTransform> out) noexcept {
  std::copy(untracked.begin(), untracked.end(), out.begin());
  for (std::uint32_t t = 0; t < clip.track_count(); ++t) {
    const ClipTrackRecord track = clip.track(t);
    out[track.bone] = sample_track(clip, track, time);
  }
}

void sample_weight_tracks(const ClipAssetView& clip, float time, std::span<float> out) noexcept {
  for (std::uint32_t w = 0; w < clip.weight_track_count(); ++w) {
    out[w] = sample_weight_track(clip, clip.weight_track(w), time);
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimSequence.cpp:1564-1651
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
LocalTransform root_motion(const ClipAssetView& clip, std::uint32_t bone, float from,
                           float to) noexcept {
  ClipTrackRecord track{};
  if (!find_track(clip, bone, track)) {
    return identity_transform();
  }
  const LocalTransform a = sample_track(clip, track, from);
  const LocalTransform b = sample_track(clip, track, to);
  const math::Quat inverse = math::conjugate(a.rotation);
  LocalTransform out = identity_transform();
  out.rotation = math::normalize(math::multiply(inverse, b.rotation));
  out.translation = math::rotate(inverse, math::Vec3{b.translation[0] - a.translation[0],
                                                     b.translation[1] - a.translation[1],
                                                     b.translation[2] - a.translation[2]});
  return out;
}

LocalTransform compose_root_motion(const LocalTransform& first,
                                   const LocalTransform& second) noexcept {
  LocalTransform out = identity_transform();
  const math::Vec3 moved = math::rotate(first.rotation, second.translation);
  out.rotation = math::normalize(math::multiply(first.rotation, second.rotation));
  out.translation = math::Vec3{first.translation[0] + moved[0], first.translation[1] + moved[1],
                               first.translation[2] + moved[2]};
  return out;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimSequenceBase.cpp:383-495
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
EventRun events_between(const ClipAssetView& clip, float from, float to,
                        bool include_from) noexcept {
  const float low = clamp_time(clip, from);
  const float high = clamp_time(clip, to);
  const std::uint32_t count = clip.event_count();
  std::uint32_t first = 0;
  while (first < count) {
    const auto start = static_cast<float>(clip.event(first).start);
    if (include_from ? start >= low : start > low) {
      break;
    }
    ++first;
  }
  std::uint32_t last = first;
  while (last < count && static_cast<float>(clip.event(last).start) <= high) {
    ++last;
  }
  return EventRun{first, last - first};
}

} // namespace bw::animation

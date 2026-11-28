#ifndef BW_ANIMATION_SAMPLING_HPP
#define BW_ANIMATION_SAMPLING_HPP

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/pose.hpp"

#include <array>
#include <cstdint>
#include <span>

// Responsibility: sampling a clip (docs/architecture/animation.md,
// invariants 5, 13, 14 and 15): a pose, the weight tracks, the root
// track's difference between two times and the events between two times,
// each a pure function of the clip and the times. No state is kept between
// samples: a caller that samples the same clip at the same time twice gets
// the same floats.
//
// Times are in the clip's frames. A time below 0 is taken as 0 and one
// above the clip's end as the end.
//
// Contract.
//   1. A channel's value at time t. A constant channel gives its constant.
//      A channel with keys gives the first key's value at or before the
//      first key's time and the last key's at or after the last key's
//      time; at a key's time, that key's value; between keys k and k + 1,
//      with s = (t - t_k) / (t_k+1 - t_k):
//        Step    the value of key k;
//        Linear  a translation, a scale or a weight: a + (b - a) * s. A
//                rotation: along the arc from a to b on the shorter side,
//                b's sign flipped when dot(a, b) is negative, by weights
//                sin((1 - s) * theta) / sin(theta) and sin(s * theta) /
//                sin(theta) with cos(theta) = |dot(a, b)|, and by the
//                weights (1 - s, s) when |dot(a, b)| is 0.99999 or more.
//      Every rotation returned is normalized. A Half4 key is four IEEE
//      half-floats.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Public/AnimEncoding.h:458-505, 514-592 (bracketing keys found
//      per sample, no cursor kept; the final key at and past the end; Step forces the parameter to
//      0).
//      Omitted: that source's rotation blend, a linear blend and a normalize
//      (AnimEncoding_VariableKeyLerp.h:188-285, Quat.h: 1365-1377). The
//      clips were authored against a blend along the arc (read
//      original-exe-key-interpolation.md, 0x406ed0), and their keys are up
//      to 247 frames apart, where the two differ.
//      Omitted: the per-call interpolation override of AnimationAsset.h:287;
//      nothing in the game samples a clip under another rule than its own.
//   2. sample_clip(clip, time, untracked, out): for each bone with a
//      track, the track's three channels at `time`; for each bone
//      without, untracked[bone]. A base or override source passes the
//      skeleton's local rest transforms; an additive source passes
//      identity transforms, so a bone its clip has no track for has no
//      delta. Preconditions: untracked and out hold the clip's
//      bone_count transforms.
//   3. sample_weight_tracks(clip, time, out) writes the value of weight
//      track i at `time` to out[i]. Precondition: out holds
//      weight_track_count floats.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimCurveTypes.cpp:147-150, 428-441
//      Omitted: the tangents of that curve type; a stored weight key is a
//      time and a value.
//   4. root_motion(clip, bone, from, to) is the transform that takes the
//      bone's track value at `from` to its value at `to`, expressed in
//      the frame of the value at `from`: rotation inverse(r_from) * r_to,
//      translation inverse(r_from) applied to (p_to - p_from), scale 1. A
//      clip with no track for the bone gives identity. Precondition: from
//      is at most to; a caller whose time wrapped calls it for each side
//      of the loop and composes the two with compose_root_motion, the
//      earlier first.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimSequence.cpp:1564-1651
//      Omitted: the root motion root-lock modes of
//      AnimCompressionTypes.h:856-900 other than the first frame; the pose's
//      root is always held at the clip's first frame (animation.md,
//      invariant 13).
//   5. events_between(clip, from, to, include_from) is the run of the
//      clip's events, which are in start order, whose start s satisfies
//      from < s <= to, or from <= s <= to when include_from is set: a
//      source's first advance includes its start time, every later one
//      does not, so an event is collected once. A caller whose time
//      wrapped asks for each side of the loop.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimSequenceBase.cpp:383-495
//      Omitted: an event's end and its per-tick update (duration notifies);
//      an event here is collected at its start and carries its end frame for
//      its consumer.
//
// Core guidelines read: I.1, Con.5 (a sample is a function of its
// arguments), F.20, R.14. Performance guidelines read: GDSA.2 (one fixed
// order of operations per sample), MEM.9.
namespace bw::animation {
// The 0.99999 of contract 1.
inline constexpr float kArcBlendMaxCosine = 0.99999F;

// Precondition of the three: the record is one of `clip`'s.
[[nodiscard]] LocalTransform sample_track(const ClipAssetView& clip, const ClipTrackRecord& track,
                                          float time) noexcept;
[[nodiscard]] float sample_weight_track(const ClipAssetView& clip,
                                        const ClipWeightTrackRecord& track, float time) noexcept;

void sample_clip(const ClipAssetView& clip, float time, std::span<const LocalTransform> untracked,
                 std::span<LocalTransform> out) noexcept;

void sample_weight_tracks(const ClipAssetView& clip, float time, std::span<float> out) noexcept;

[[nodiscard]] LocalTransform root_motion(const ClipAssetView& clip, std::uint32_t bone, float from,
                                         float to) noexcept;

// `first` then `second`, as one transform.
[[nodiscard]] LocalTransform compose_root_motion(const LocalTransform& first,
                                                 const LocalTransform& second) noexcept;

struct EventRun {
  std::uint32_t first{};
  std::uint32_t count{};
};

[[nodiscard]] EventRun events_between(const ClipAssetView& clip, float from, float to,
                                      bool include_from) noexcept;

} // namespace bw::animation

#endif

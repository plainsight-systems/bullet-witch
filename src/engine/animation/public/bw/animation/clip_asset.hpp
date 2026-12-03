#ifndef BW_ANIMATION_CLIP_ASSET_HPP
#define BW_ANIMATION_CLIP_ASSET_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the animation clip payload of a cooked asset and its
// reader (docs/architecture/content.md, "Asset kinds", Animation clip;
// docs/architecture/animation.md, invariant 4 and "Content animation
// reads"). A clip is, for one skeleton, per bone track and per channel of
// rotation, translation and scale a constant or keys; named weight tracks,
// each a constant or keys of one float; a rate, an interpolation and a key
// encoding per channel; typed timed events; whether it loops as stored;
// and a blend-in and a blend-out time where it has them. Key times and
// values are the stored ones: the writer resamples nothing.
//
// Layout, little-endian, every record trivially copyable with no padding,
// read by copy from the payload bytes: ClipPayloadHeader at 0; then, at
// the offsets it names, each a multiple of 16 from the payload start: bone
// track records, weight track records, event records, the string table
// (bytes, no terminators), and the key block. A channel's times and values
// are in the key block at offsets from the payload start that are
// multiples of 4.
//
// Contract (decode refuses a payload that breaks a rule below and names a
// broken rule; with several broken, which one is named is not promised):
//   1. The header fits; sections are 16-aligned and within the payload.
//   2. rate is finite and above 0; end is finite and at least 0
//      (TimingInvalid). interpolation is an enumerator of
//      ClipInterpolation; flags has no bit beyond the four named, and
//      kClipLoops only with kClipLoopKnown (FieldInvalid): a clip states
//      whether it loops, or that this is not known. has_loop() is
//      kClipLoopKnown; loops() is kClipLoops, meaningful only when
//      has_loop(). A blend time is finite and at least 0 when its flag
//      is set and 0 when it is clear (BlendTimeInvalid).
//   3. Bone tracks: each names a bone below bone_count, and no two name
//      one bone (TrackBoneInvalid). bone_count is at least 1 when the clip
//      has a bone track; a clip with none may state 0 and then belongs to
//      no skeleton in particular.
//   4. A channel with key_count 0 is its constant. A channel with keys
//      has an encoding its channel admits: rotation Float4 or Half4,
//      translation and scale Float3, a weight track Float1
//      (EncodingInvalid); its times, key_count 32-bit floats in frames,
//      and its values, key_count keys of key_bytes(encoding), lie within
//      the key block at 4-aligned offsets (KeysOutOfBounds); its times
//      are finite, the first at least 0, each above the one before, the
//      last at most `end` (KeyTimesInvalid). Values are not read by
//      decode. A constant rotation is x y z w; the fourth float of a
//      constant translation or scale is 0.
//   5. Weight track names are non-empty slices of the string table,
//      unique within the clip (NameInvalid, NameDuplicate).
//   6. Events: kind is an enumerator of ClipEventKind; start is at least
//      0; end is at least -1; word_count is at most kClipEventWords
//      (EventInvalid). Events are in non-decreasing start order
//      (EventOrderInvalid). end is the entry's end word as stored, or -1
//      for a table that has none; it is not compared with start: a table
//      may store 0 there on entries that start later. The words are the
//      entry's parameter words as the writer was given them, in order;
//      their meaning, and the end's, is their consumer's.
//   A view answers by copy; key_times and key_values give the bytes a
//   sampler reads (sampling.hpp).
//
// The loop flag and the blend times are data an animation controller
// reads when it makes a request; animation applies neither by itself
// (animation.md, invariants 4 and 6).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/Animation/AnimCompressionTypes.h:832-840 (a track names its
// skeleton bone).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimMontage.cpp:76-79 (blend-in and blend-out
// times held as asset defaults).
// Omitted: the per-track codec selection and bitwise key packing of
// Engine/Source/Runtime/Engine/Public/AnimEncoding_VariableKeyLerp.h:
// 188-285. A writer keeps every key it is given, so a channel is one of
// four fixed encodings, chosen by channel and not by the keys.
// Omitted: sync markers (BlendSpace.cpp:573-729); no clip of the game
// carries a marker.
//
// Core guidelines read: SL.con.3 (every offset, count and key time is
// checked before a sampler reads it), C.183 (records are copied out of
// the bytes), Con.5, ES.46, Enum.3. Performance guidelines read: CDSA.32
// (keys stay in the stored encoding the sampler reads), CACHE.2 and
// CACHE.5 (records declared with their byte layout stated and asserted).
namespace bw::animation {
static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint32_t kClipSectionAlignment = 16;
inline constexpr std::uint32_t kClipEventWords = 5;

// ClipPayloadHeader::flags.
inline constexpr std::uint32_t kClipLoops = 1U << 0U;
inline constexpr std::uint32_t kClipHasBlendIn = 1U << 1U;
inline constexpr std::uint32_t kClipHasBlendOut = 1U << 2U;
// Whether the clip loops is known: kClipLoops then says it.
inline constexpr std::uint32_t kClipLoopKnown = 1U << 3U;

// A u32 in the file. How a value between two keys is made (sampling.hpp).
// Omitted: Cubic (animation.md, invariant 4). The original makes every
// in-between value from the two keys around the time, a rotation along the
// arc and a vector linearly (research read
// original-exe-key-interpolation.md: 0x4299b0, 0x429fe0, 0x429780), so the
// converter writes Linear for every clip and nothing would sample a cubic
// one.
enum class ClipInterpolation : std::uint8_t {
  Step = 0,
  Linear = 1,
};

// A u32 in the file.
enum class ClipKeyEncoding : std::uint8_t {
  // One 32-bit float: a weight.
  Float1 = 0,
  // Three 32-bit floats: a translation or a scale.
  Float3 = 1,
  // Four 32-bit floats: a rotation x y z w.
  Float4 = 2,
  // Four IEEE half-floats: a rotation x y z w.
  Half4 = 3,
};

[[nodiscard]] constexpr std::uint32_t key_bytes(ClipKeyEncoding encoding) noexcept {
  switch (encoding) {
  case ClipKeyEncoding::Float1:
    return 4;
  case ClipKeyEncoding::Float3:
    return 12;
  case ClipKeyEncoding::Float4:
    return 16;
  case ClipKeyEncoding::Half4:
    return 8;
  }
  return 0;
}

// A u32 in the file. The per-clip event tables, by their tags.
enum class ClipEventKind : std::uint8_t {
  Se = 0,
  Vo = 1,
  Eff = 2,
  Fac = 3,
  Can = 4,
  Car = 5,
  Kak = 6,
  Vis = 7,
  Hit = 8,
};
inline constexpr std::uint32_t kClipEventKindCount = 9;

struct ClipPayloadHeader {
  std::uint32_t bone_count{};
  std::uint32_t track_count{};
  std::uint32_t weight_track_count{};
  std::uint32_t event_count{};
  // The clip's last time, in frames, and its frames per second.
  float end{};
  float rate{};
  std::uint32_t interpolation{};
  std::uint32_t flags{};
  float blend_in_seconds{};
  float blend_out_seconds{};
  std::uint32_t string_bytes{};
  std::uint32_t tracks_offset{};
  std::uint32_t weight_tracks_offset{};
  std::uint32_t events_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t keys_offset{};
  std::uint32_t keys_bytes{};
  // The low and high words of bone_names_hash of the skeleton the clip's
  // bone tracks were written against (skeleton_asset.hpp); both 0 for a
  // clip with no bone track.
  std::uint32_t skeleton_names_hash_low{};
  std::uint32_t skeleton_names_hash_high{};
  std::uint32_t reserved{};
};
static_assert(sizeof(ClipPayloadHeader) == 80);
static_assert(std::is_trivially_copyable_v<ClipPayloadHeader>);

// One channel: its constant, or key_count keys.
struct ClipChannelRecord {
  std::uint32_t key_count{};
  std::uint32_t encoding{};
  std::uint32_t times_offset{};
  std::uint32_t values_offset{};
  std::array<float, 4> constant{};
};
static_assert(sizeof(ClipChannelRecord) == 32);

struct ClipTrackRecord {
  std::uint32_t bone{};
  std::uint32_t reserved{};
  ClipChannelRecord rotation{};
  ClipChannelRecord translation{};
  ClipChannelRecord scale{};
};
static_assert(sizeof(ClipTrackRecord) == 104);
static_assert(std::is_trivially_copyable_v<ClipTrackRecord>);

struct ClipWeightTrackRecord {
  std::uint32_t name_offset{};
  std::uint32_t name_length{};
  // encoding is Float1 when the channel has keys; constant[0] otherwise.
  ClipChannelRecord channel{};
};
static_assert(sizeof(ClipWeightTrackRecord) == 40);

struct ClipEventRecord {
  std::uint32_t kind{};
  // Frames at the clip's rate; end as stored, -1 for a table with none.
  std::int32_t start{};
  std::int32_t end{-1};
  std::uint32_t word_count{};
  std::array<std::uint32_t, kClipEventWords> words{};
  std::uint32_t reserved{};
};
static_assert(sizeof(ClipEventRecord) == 40);

enum class ClipAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  TimingInvalid,
  FieldInvalid,
  BlendTimeInvalid,
  TrackBoneInvalid,
  EncodingInvalid,
  KeysOutOfBounds,
  KeyTimesInvalid,
  NameInvalid,
  NameDuplicate,
  EventInvalid,
  EventOrderInvalid,
};

struct ClipAssetFailure {
  ClipAssetError error{ClipAssetError::None};
  // The bone track, weight track or event concerned, or 0.
  std::uint32_t index{};
};

class ClipAssetView {
public:
  ClipAssetView() = default;
  [[nodiscard]] const ClipPayloadHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t track_count() const noexcept { return header_.track_count; }
  [[nodiscard]] std::uint32_t weight_track_count() const noexcept {
    return header_.weight_track_count;
  }
  [[nodiscard]] std::uint32_t event_count() const noexcept { return header_.event_count; }
  // Whether the clip states if it loops (rule 2).
  [[nodiscard]] bool has_loop() const noexcept { return (header_.flags & kClipLoopKnown) != 0U; }
  // Meaningful only when has_loop().
  [[nodiscard]] bool loops() const noexcept { return (header_.flags & kClipLoops) != 0U; }
  // The clip's length in seconds: end over rate.
  [[nodiscard]] float seconds() const noexcept { return header_.end / header_.rate; }
  // Preconditions: the index is below the matching count.
  [[nodiscard]] ClipTrackRecord track(std::uint32_t index) const noexcept;
  [[nodiscard]] ClipWeightTrackRecord weight_track(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view weight_track_name(std::uint32_t index) const noexcept;
  [[nodiscard]] ClipEventRecord event(std::uint32_t index) const noexcept;
  // A channel's key bytes: key_count 32-bit floats, and key_count keys of
  // its encoding. Empty for a constant channel.
  [[nodiscard]] std::span<const std::byte>
  key_times(const ClipChannelRecord& channel) const noexcept;
  [[nodiscard]] std::span<const std::byte>
  key_values(const ClipChannelRecord& channel) const noexcept;

private:
  friend ClipAssetFailure decode_clip_asset(std::span<const std::byte>, ClipAssetView&) noexcept;
  std::span<const std::byte> payload_{};
  ClipPayloadHeader header_{};
};

// Fills `view` and returns None, or returns a failure and leaves `view`
// unspecified. The view reads `payload`, which the caller keeps alive.
[[nodiscard]] ClipAssetFailure decode_clip_asset(std::span<const std::byte> payload,
                                                 ClipAssetView& view) noexcept;

} // namespace bw::animation

#endif

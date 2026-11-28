#ifndef BW_ANIMATION_CLIP_SET_ASSET_HPP
#define BW_ANIMATION_CLIP_SET_ASSET_HPP

#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the clip set payload of a cooked asset and its reader
// (docs/architecture/content.md, "Asset kinds", Clip set;
// docs/architecture/animation.md, "Weighted sets"): samples, each a clip
// id and a coordinate on the set's axis, the axis with its range and
// whether it wraps, and the segments between neighbouring samples that
// the converter computes from them. The lookup is weighted_set.hpp's.
//
// Layout, little-endian, read by copy: ClipSetPayloadHeader at 0; sample
// records at samples_offset; segment records at segments_offset; the
// string table at strings_offset; offsets multiples of 16 from the payload
// start.
//
// Contract (decode refuses a payload that breaks a rule below and names a
// broken rule; with several broken, which one is named is not promised):
//   1. The header fits; sections are 16-aligned and within the payload.
//   2. axis_count is 1 (AxisCountUnsupported); the axis's minimum and
//      maximum are finite with the maximum above the minimum, and wrap is
//      0 or 1 (AxisInvalid); smoothing_time and weight_speed are 0
//      (SmoothingUnsupported).
//   3. sample_count is at least 1 (NoSamples). Each sample's clip id is a
//      non-empty slice of the string table that validates as an asset id
//      (ClipIdInvalid), and its coordinate is finite and within the
//      axis's range (CoordinateOutOfRange). Samples are in non-decreasing
//      coordinate order (SampleOrderInvalid).
//   4. segment_count is sample_count - 1, and segment i joins samples i
//      and i + 1 (SegmentsInvalid). A set of one sample has none.
//   A wrapped axis has no segment across its ends: a description that
//   wants the ends joined places a sample at each end.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Animation/BlendSpace.h:113-161, 163-256, 334-360
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:2794-2832
// Omitted: the second axis, the triangles and their triangulation
// (BlendSpace.h:258-312, BlendSpace.cpp:2835-2900). The one set this slice
// cooks, the player's direction set, has one axis; a description with two
// fails by name here.
// Omitted: the input smoothing and the weight speed (BlendSpace.h:79-111,
// 784-807; BlendSpace.cpp:2154-2172, 2307-2344). The two fields are stored,
// and a set whose values are not 0 fails by name: the game switches
// direction clips with no smoothing, so nothing would run the filter.
// Omitted: a sample's rate scale (BlendSpace.h:178-179). The game holds no
// rate per direction clip; a set's samples play at the set's rate.
// Omitted: the grid lookup (BlendSpace.h:866-868), markers
// (BlendSpace.cpp:573-729), mirroring and the single-frame sample.
//
// Core guidelines read: SL.con.3, C.183, Con.5, E.27. Performance
// guidelines read: CDSA.32 (segments are computed once, by the writer).
namespace bw::animation {
static_assert(std::endian::native == std::endian::little);

struct ClipSetAxisRecord {
  float minimum{};
  float maximum{};
  std::uint32_t wrap{};
  float smoothing_time{};
};
static_assert(sizeof(ClipSetAxisRecord) == 16);

struct ClipSetPayloadHeader {
  std::uint32_t axis_count{};
  std::uint32_t sample_count{};
  std::uint32_t segment_count{};
  std::uint32_t string_bytes{};
  ClipSetAxisRecord axis{};
  float weight_speed{};
  std::uint32_t samples_offset{};
  std::uint32_t segments_offset{};
  std::uint32_t strings_offset{};
};
static_assert(sizeof(ClipSetPayloadHeader) == 48);
static_assert(std::is_trivially_copyable_v<ClipSetPayloadHeader>);

struct ClipSetSampleRecord {
  std::uint32_t clip_id_offset{};
  std::uint32_t clip_id_length{};
  float coordinate{};
  std::uint32_t reserved{};
};
static_assert(sizeof(ClipSetSampleRecord) == 16);

struct ClipSetSegmentRecord {
  std::uint32_t first{};
  std::uint32_t second{};
};
static_assert(sizeof(ClipSetSegmentRecord) == 8);

enum class ClipSetAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  AxisCountUnsupported,
  AxisInvalid,
  SmoothingUnsupported,
  NoSamples,
  ClipIdInvalid,
  CoordinateOutOfRange,
  SampleOrderInvalid,
  SegmentsInvalid,
};

struct ClipSetAssetFailure {
  ClipSetAssetError error{ClipSetAssetError::None};
  // The sample or segment concerned, or 0.
  std::uint32_t index{};
};

class ClipSetAssetView {
public:
  ClipSetAssetView() = default;
  [[nodiscard]] const ClipSetPayloadHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t sample_count() const noexcept { return header_.sample_count; }
  // Preconditions: the index is below the matching count.
  [[nodiscard]] ClipSetSampleRecord sample(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view clip_id(std::uint32_t sample) const noexcept;
  [[nodiscard]] ClipSetSegmentRecord segment(std::uint32_t index) const noexcept;

private:
  friend ClipSetAssetFailure decode_clip_set_asset(std::span<const std::byte>,
                                                   ClipSetAssetView&) noexcept;
  std::span<const std::byte> payload_{};
  ClipSetPayloadHeader header_{};
};

[[nodiscard]] ClipSetAssetFailure decode_clip_set_asset(std::span<const std::byte> payload,
                                                        ClipSetAssetView& view) noexcept;

} // namespace bw::animation

#endif

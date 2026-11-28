#ifndef BW_CONTENT_CONVERTER_CLIP_READER_HPP
#define BW_CONTENT_CONVERTER_CLIP_READER_HPP
#include "bw/content_converter/asset_data.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

// Responsibility: reading the original's three clip records into clip
// data (bw/animation/clip_asset.hpp): a motion clip (`._ba`), a shape clip
// (`._sa`) and a material clip (`._ma` with its `.cil` name list). Stored
// key times and values are kept exactly; nothing is resampled
// (docs/architecture/animation.md, invariant 4).
//
// Framing, offsets from the record's payload start, little-endian.
//   Motion clip. Magic `37 42 41 00` (compress) or `_BAB` (nocompress);
//   +0x08 f32 last time in frames; +0x0c f32 rate; +0x10 u32 loop flag;
//   +0x14 u32 bone count nb; +0x18 i32[nb] bone-to-track map (-1 none);
//   then u32[nb] per-bone flags; then u32[tracks] track offsets, the
//   track count being the map's largest entry plus one.
//   Compress track: `00 44 41 47`; +0x04 f32[3] constant scale; +0x10
//   f32[4] constant rotation x y z w; +0x20 f32[3] constant translation;
//   +0x2c, +0x30, +0x34 u32 channel descriptor offsets for scale, rotation
//   and translation, 0 for none. A descriptor is 8 u32: word 0 the value
//   format (0x46000000: 32-bit floats; anything else: IEEE half-floats),
//   word 2 key count, word 3 bytes per key, word 5 f32 end time, word 6
//   time array offset, word 7 value array offset.
//   Nocompress track: u32 1, u32 0, u32 key count, u32 0, f32 end, u32
//   time array offset, u32 value array offset; a value is 10 f32:
//   rotation x y z w, translation, scale.
//   Shape clip. `_SAB`, u32 0, f32 end, f32 rate, u32, u32 channel count
//   n, n 32-byte NUL-padded names, u32[n] track offsets (0: the channel
//   has no track); a track is 7 u32 (key count at word 2, f32 end at word
//   4, time offset at 5, value offset at 6), then f32 times and f32
//   weights.
//   Material clip. `MTAB`, u32 0, f32 end, f32 rate, u32, u32 channel
//   count n, u32[n] track offsets; a track is a 32-byte header (key count
//   at word 2, stride 8 at word 3, f32 end at word 5, time offset at 6,
//   value offset at 7), f32 times, then two f32 per key. The name list is
//   `CILB`, u32 count, then 40-byte entries of u32 id, 32-byte name, u32
//   channel index.
//
// Contract.
//   1. read_motion_clip(payload, skeleton_bone_count, out) fills a clip of
//      that skeleton: bone_count, end, rate, the loop flag as stored at
//      +0x10, Linear interpolation, and one track per mapped bone in bone
//      order. A compress track's channel is its constant when it has no
//      descriptor and otherwise the descriptor's keys with their times and
//      values as stored: a rotation as Half4, or Float4 when word 0 is
//      0x46000000; a translation or scale as Float3. A nocompress track
//      gives three keyed channels over its one time array, Float4, Float3
//      and Float3. The per-bone flags are not written into the clip: they
//      are the same in every clip of a character, and the rig description
//      holds them as a mask. Rotations and translations, constants and
//      keys, are given in the engine's space (conversion.hpp, "Space"); a
//      half-float takes its sign bit, so the encoding is kept.
//   2. read_shape_clip(payload, loops, out) fills a clip of no skeleton
//      with one weight track per channel that has a track, named by the
//      channel, keys as stored; a channel with no track is left out.
//      read_material_clip(payload, names, loops, out) fills one with two
//      weight tracks per channel, `<name>.u` from the first float of each
//      key and `<name>.v` from the second, the name the list gives the
//      channel's index. Two channels of one name whose tracks are equal
//      byte for byte are written once. `loops` is the caller's, by the
//      conversion's rule for the clip's name (conversion.hpp).
//   3. Each failure is named, with the track or channel concerned, and
//      leaves `out` unspecified (one rule each): BadMagic; Truncated (a
//      header, table, descriptor or array past the payload's end);
//      BoneCountMismatch (the clip's bone count is not the skeleton's);
//      TrackMapInvalid (a map entry at or past the track count, or two
//      bones on one track); ChannelFormatUnsupported (a scale or
//      translation channel of half-floats, or a bytes-per-key that is not
//      its format's); KeyCountInvalid (a keyed channel or track with no
//      key); NameInvalid (an empty channel name, or a name list entry
//      whose index is past the channel count); ChannelNamesDiffer (two
//      channels of one name with different tracks). Key time order and
//      the clip's timing are the encoder's to refuse (asset_data.hpp).
//
// Core guidelines read: SL.con.3, C.183, E.27 (as cpr_container.hpp).
namespace bw::content_converter {

enum class ClipReadError : std::uint8_t {
  None,
  BadMagic,
  Truncated,
  BoneCountMismatch,
  TrackMapInvalid,
  ChannelFormatUnsupported,
  KeyCountInvalid,
  NameInvalid,
  ChannelNamesDiffer,
};

struct ClipReadFailure {
  ClipReadError error{ClipReadError::None};
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == ClipReadError::None; }
};

[[nodiscard]] ClipReadFailure read_motion_clip(std::span<const std::byte> payload,
                                               std::uint32_t skeleton_bone_count,
                                               ClipAssetData& out);

[[nodiscard]] ClipReadFailure read_shape_clip(std::span<const std::byte> payload, bool loops,
                                              ClipAssetData& out);

[[nodiscard]] ClipReadFailure read_material_clip(std::span<const std::byte> payload,
                                                 std::span<const std::byte> names, bool loops,
                                                 ClipAssetData& out);

} // namespace bw::content_converter

#endif

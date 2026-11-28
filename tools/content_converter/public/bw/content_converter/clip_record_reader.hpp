#ifndef BW_CONTENT_CONVERTER_CLIP_RECORD_READER_HPP
#define BW_CONTENT_CONVERTER_CLIP_RECORD_READER_HPP
#include "bw/animation/clip_asset.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// Responsibility: reading a clip's parameter record (`<clip>.fp`, magic
// `FPA0`) into the clip's events and blend times
// (bw/animation/clip_asset.hpp, rule 6 and the two blend fields).
//
// Framing, little-endian. `FPA0`, then ten u32 table offsets at +4 to
// +0x28, 0 for an absent table; slot to table: 0 `SE_0`, 1 `VO_0`, 2
// `EFF0`, 3 `FAC0`, 4 `CAN0`, 5 `INT0`, 6 `CAR0`, 7 `KAK0`, 8 `VIS0`, 9
// `HIT0`. A table is a u32 tag (the four characters stored reversed), a
// u32 entry count, a u32 entries offset. An entry is a 32-byte NUL-padded
// name and then u32 words; entry bytes by table: SE 52, VO 52, KAK 52,
// FAC 48, VIS 40, INT 40, CAN 36.
//
// Contract.
//   1. read_clip_record(payload, out) gives one event per entry of the SE,
//      VO, FAC, CAN, KAK and VIS tables: its kind the table's, its words
//      the entry's words after the name in file order, and its start and
//      end frames the words at these entry offsets, an end of -1 where the
//      table has none:
//        SE   start +0x28      VO   start +0x28
//        FAC  start +0x24, end +0x28
//        CAN  start +0x20      VIS  start +0x20
//        KAK  start +0x2c, end +0x30
//      Events are in start order, ties in table then entry order.
//   2. INT entry 0 gives the blend times, frames at 60 a second whatever
//      the clip's rate: blend_in is the word at +0x20 over 60, present
//      whenever the table has an entry; blend_out the word at +0x24 over
//      60, present when that word is above 0.
//   3. A table of EFF, CAR or HIT is not read: its tag is listed in
//      out.unread, for the conversion's report of what it left unmapped,
//      and its entries give no event. No record of the player character
//      has one.
//   4. Failures, one rule each, `out` unspecified: BadMagic; Truncated (a
//      table or an entry past the payload's end); TagMismatch (a table
//      whose tag is not its slot's); FrameInvalid (a start or an end word
//      above the largest 32-bit signed integer), with the table's slot. An
//      end word is kept as stored, whatever its order with the start.
//
// Core guidelines read: SL.con.3, C.183, E.27.
namespace bw::content_converter {

struct ClipRecordData {
  std::vector<animation::ClipEventRecord> events{};
  std::optional<float> blend_in_seconds{};
  std::optional<float> blend_out_seconds{};
  // The tags of the tables of rule 3 the record holds, as four characters.
  std::vector<std::array<char, 4>> unread{};
};

enum class ClipRecordError : std::uint8_t {
  None,
  BadMagic,
  Truncated,
  TagMismatch,
  FrameInvalid,
};

struct ClipRecordFailure {
  ClipRecordError error{ClipRecordError::None};
  std::uint32_t slot{};
  [[nodiscard]] bool ok() const noexcept { return error == ClipRecordError::None; }
};

[[nodiscard]] ClipRecordFailure read_clip_record(std::span<const std::byte> payload,
                                                 ClipRecordData& out);

} // namespace bw::content_converter

#endif

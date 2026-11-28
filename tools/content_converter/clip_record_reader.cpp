#include "bw/content_converter/clip_record_reader.hpp"

#include "bw/animation/clip_asset.hpp"
#include "bytes.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// Responsibility: the out-of-line part of
// bw/content_converter/clip_record_reader.hpp.
//
// Readings of the header that the code encodes:
//   Table and entry offsets are from the record's start. Tables are read
//   in slot order, and a failure names the first rule broken in that
//   order; within a table its tag, then its entries' bounds, then their
//   frames. A table of rule 3 has its tag and its own three words checked
//   and its entries are not visited.
//   A start or end word is read as a u32 and refused above the largest
//   int32; the end is kept as stored. INT's two words are signed frame
//   counts; blend_in is the first over 60 whatever its sign (a negative one
//   is the clip encoder's to refuse), blend_out the second over 60 when it
//   is above 0.
//   An event's words are all the entry's words after its name: SE, VO and
//   KAK five, FAC four, VIS two, CAN one.
namespace bw::content_converter {

namespace {

constexpr std::array<char, 4> kMagic{'F', 'P', 'A', '0'};
constexpr std::size_t kSlotCount = 10;
constexpr std::size_t kHeaderBytes = 4 + (kSlotCount * 4);
constexpr std::size_t kTableBytes = 12;
constexpr std::size_t kNameBytes = 32;
constexpr float kFramesPerSecond = 60.0F;
constexpr std::int32_t kNoEnd = -1;
constexpr std::uint32_t kMaxFrame = 0x7FFFFFFFU;

enum class Use : std::uint8_t { Event, Blend, Unread };

struct Table {
  std::array<char, 4> tag;
  Use use;
  animation::ClipEventKind kind;
  std::size_t entry_bytes;
  std::size_t start;
  // 0 for a table whose events have no end.
  std::size_t end;
};

constexpr std::array<Table, kSlotCount> kTables{{
    {{'S', 'E', '_', '0'}, Use::Event, animation::ClipEventKind::Se, 52, 0x28, 0},
    {{'V', 'O', '_', '0'}, Use::Event, animation::ClipEventKind::Vo, 52, 0x28, 0},
    {{'E', 'F', 'F', '0'}, Use::Unread, animation::ClipEventKind::Eff, 0, 0, 0},
    {{'F', 'A', 'C', '0'}, Use::Event, animation::ClipEventKind::Fac, 48, 0x24, 0x28},
    {{'C', 'A', 'N', '0'}, Use::Event, animation::ClipEventKind::Can, 36, 0x20, 0},
    {{'I', 'N', 'T', '0'}, Use::Blend, animation::ClipEventKind::Se, 40, 0, 0},
    {{'C', 'A', 'R', '0'}, Use::Unread, animation::ClipEventKind::Car, 0, 0, 0},
    {{'K', 'A', 'K', '0'}, Use::Event, animation::ClipEventKind::Kak, 52, 0x2c, 0x30},
    {{'V', 'I', 'S', '0'}, Use::Event, animation::ClipEventKind::Vis, 40, 0x20, 0},
    {{'H', 'I', 'T', '0'}, Use::Unread, animation::ClipEventKind::Hit, 0, 0, 0},
}};

ClipRecordFailure fail(ClipRecordError error, std::uint32_t slot = 0) noexcept {
  return {error, slot};
}

} // namespace

ClipRecordFailure read_clip_record(std::span<const std::byte> payload, ClipRecordData& out) {
  using E = ClipRecordError;
  out = {};
  if (payload.size() < 4U || bytes::tag(payload, 0) != kMagic) {
    return fail(E::BadMagic);
  }
  if (payload.size() < kHeaderBytes) {
    return fail(E::Truncated);
  }
  for (std::uint32_t slot = 0; slot < kSlotCount; ++slot) {
    const std::uint32_t at = bytes::u32(payload, 4U + (std::size_t{slot} * 4U));
    if (at == 0U) {
      continue;
    }
    const Table& table = kTables[slot];
    if (!bytes::within(at, kTableBytes, payload.size())) {
      return fail(E::Truncated, slot);
    }
    if (bytes::reversed_tag(payload, at) != table.tag) {
      return fail(E::TagMismatch, slot);
    }
    if (table.use == Use::Unread) {
      out.unread.push_back(table.tag);
      continue;
    }
    const std::uint32_t count = bytes::u32(payload, at + 4U);
    const std::uint32_t entries = bytes::u32(payload, at + 8U);
    if (!bytes::within(entries, std::uint64_t{count} * table.entry_bytes, payload.size())) {
      return fail(E::Truncated, slot);
    }
    if (table.use == Use::Blend) {
      if (count != 0U) {
        const std::int32_t in = bytes::i32(payload, entries + 0x20U);
        const std::int32_t out_frames = bytes::i32(payload, entries + 0x24U);
        out.blend_in_seconds = static_cast<float>(in) / kFramesPerSecond;
        if (out_frames > 0) {
          out.blend_out_seconds = static_cast<float>(out_frames) / kFramesPerSecond;
        }
      }
      continue;
    }
    const std::size_t words = (table.entry_bytes - kNameBytes) / 4U;
    for (std::uint32_t e = 0; e < count; ++e) {
      const std::size_t entry = entries + (std::size_t{e} * table.entry_bytes);
      animation::ClipEventRecord event{};
      event.kind = static_cast<std::uint32_t>(table.kind);
      const std::uint32_t start = bytes::u32(payload, entry + table.start);
      const std::uint32_t end = table.end != 0U ? bytes::u32(payload, entry + table.end) : 0U;
      if (start > kMaxFrame || end > kMaxFrame) {
        return fail(E::FrameInvalid, slot);
      }
      event.start = static_cast<std::int32_t>(start);
      event.end = table.end != 0U ? static_cast<std::int32_t>(end) : kNoEnd;
      event.word_count = static_cast<std::uint32_t>(words);
      for (std::size_t w = 0; w < words; ++w) {
        event.words[w] = bytes::u32(payload, entry + kNameBytes + (w * 4U));
      }
      out.events.push_back(event);
    }
  }
  std::stable_sort(out.events.begin(), out.events.end(),
                   [](const animation::ClipEventRecord& a, const animation::ClipEventRecord& b) {
                     return a.start < b.start;
                   });
  return {};
}

} // namespace bw::content_converter

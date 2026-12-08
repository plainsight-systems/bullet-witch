#ifndef BW_ANIMATION_PAYLOAD_BYTES_HPP
#define BW_ANIMATION_PAYLOAD_BYTES_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the reads the animation module's payload decoders share
// (clip_asset.cpp, clip_set_asset.cpp, rig_asset.cpp). Private to the
// module; no public header names it. A record is copied out of the bytes,
// never read through a pointer cast, and every caller has checked that it
// lies inside the payload first.
namespace bw::animation::payload {

inline constexpr std::uint64_t kAlignment = 16;

template <class Record>
[[nodiscard]] Record read(std::span<const std::byte> payload, std::uint64_t offset) noexcept {
  static_assert(std::is_trivially_copyable_v<Record>);
  Record record{};
  std::memcpy(&record, payload.data() + offset, sizeof(Record));
  return record;
}

[[nodiscard]] inline bool within(std::uint64_t offset, std::uint64_t size,
                                 std::uint64_t limit) noexcept {
  return offset <= limit && size <= limit - offset;
}

[[nodiscard]] inline bool aligned(std::uint64_t offset) noexcept {
  return offset % kAlignment == 0U;
}

[[nodiscard]] inline std::uint64_t element(std::uint32_t base, std::uint32_t index,
                                           std::uint64_t bytes) noexcept {
  return base + (static_cast<std::uint64_t>(index) * bytes);
}

// A slice of a string table.
struct Slice {
  std::uint32_t offset{};
  std::uint32_t length{};
};

// The slice of the string table at strings_offset; precondition: it lies
// within the payload.
[[nodiscard]] inline std::string_view text(std::span<const std::byte> payload,
                                           std::uint32_t strings_offset, Slice slice) noexcept {
  if (slice.length == 0U) {
    return {};
  }
  const std::span<const std::byte> bytes =
      payload.subspan(static_cast<std::size_t>(strings_offset) + slice.offset, slice.length);
  // Viewing bytes as characters is the one cast the language allows for
  // this (char may alias any object).
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

} // namespace bw::animation::payload

#endif

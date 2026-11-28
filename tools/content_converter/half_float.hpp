#ifndef BW_CONTENT_CONVERTER_HALF_FLOAT_HPP
#define BW_CONTENT_CONVERTER_HALF_FLOAT_HPP

#include <bit>
#include <cstdint>

// Responsibility: IEEE binary16 to and from binary32 for the converter's
// mesh and clip rules. Private to the tool's library; no public header
// names it.
namespace bw::content_converter::half {

// Exact: every half is a float.
[[nodiscard]] inline float to_float(std::uint16_t h) noexcept {
  const std::uint32_t sign = (static_cast<std::uint32_t>(h) & 0x8000U) << 16U;
  const std::uint32_t exponent = (static_cast<std::uint32_t>(h) >> 10U) & 0x1FU;
  std::uint32_t mantissa = static_cast<std::uint32_t>(h) & 0x3FFU;
  if (exponent == 0U) {
    if (mantissa == 0U) {
      return std::bit_cast<float>(sign);
    }
    std::uint32_t shift = 0;
    while ((mantissa & 0x400U) == 0U) {
      mantissa <<= 1U;
      ++shift;
    }
    mantissa &= 0x3FFU;
    return std::bit_cast<float>(sign | ((113U - shift) << 23U) | (mantissa << 13U));
  }
  if (exponent == 0x1FU) {
    return std::bit_cast<float>(sign | 0x7F800000U | (mantissa << 13U));
  }
  return std::bit_cast<float>(sign | ((exponent + 112U) << 23U) | (mantissa << 13U));
}

// Round to nearest, ties to even; overflow to infinity; NaN stays NaN.
[[nodiscard]] inline std::uint16_t from_float(float value) noexcept {
  std::uint32_t f = std::bit_cast<std::uint32_t>(value);
  const std::uint32_t sign = f & 0x80000000U;
  f ^= sign;
  constexpr std::uint32_t kInfinity = 255U << 23U;
  constexpr std::uint32_t kHalfOverflow = (127U + 16U) << 23U;
  constexpr std::uint32_t kDenormMagic = ((127U - 15U) + (23U - 10U) + 1U) << 23U;
  std::uint32_t out = 0;
  if (f >= kHalfOverflow) {
    out = f > kInfinity ? 0x7E00U : 0x7C00U;
  } else if (f < (113U << 23U)) {
    // Below the smallest normal half: one float addition rounds the
    // mantissa into place, ties to even.
    const float sum = std::bit_cast<float>(f) + std::bit_cast<float>(kDenormMagic);
    out = std::bit_cast<std::uint32_t>(sum) - kDenormMagic;
  } else {
    const std::uint32_t odd = (f >> 13U) & 1U;
    f += ((15U - 127U) << 23U) + 0xFFFU;
    f += odd;
    out = f >> 13U;
  }
  return static_cast<std::uint16_t>(out | (sign >> 16U));
}

} // namespace bw::content_converter::half

#endif

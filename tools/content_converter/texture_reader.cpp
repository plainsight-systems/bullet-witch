#include "bw/content_converter/texture_reader.hpp"

#include "bw/content_converter/asset_data.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/texture_asset.hpp"

#include <bc7enc.h>
#include <lodepng.h>
#include <rgbcx.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of
// bw/content_converter/texture_reader.hpp: the PNG decode, the colour
// decode, the mip chain and the block encode.
//
// The PNG decoder is the vendored LodePNG through its C entry point, asked
// for 8-bit RGBA; it converts every other colour type, bit depth and the
// Adam7 interlace itself (a 16-bit sample keeps its high byte). It is
// compiled without its ancillary-chunk section, so gAMA, cHRM, iCCP and sRGB
// are skipped as unknown chunks and change no pixel. Its CRC and Adler-32
// checks are left at their defaults, which are on. The decoded buffer comes
// from the library's malloc and is released with free on every path. An
// RGB file with a tRNS colour key gives alpha 0 where the key matches, as
// LodePNG decodes it.
//
// The block encoders are the vendored rgbcx (BC4, BC5) and bc7enc (BC7,
// modes 1, 5, 6 and 7). Both keep tables in globals that their init
// functions write, so both inits run once, under std::call_once, before the
// first block is encoded. BC7 parameters: the library defaults, then
// linear weights (perceptual off, every channel weight 1), the mode mask
// limited to the four modes the encoder implements, 64 partitions and the
// caller's uber level (at most BC7ENC_MAX_UBER_LEVEL). Each 4x4 block is
// copied, edge-clamped, into a 4-byte-aligned local array first: rgbcx reads
// pixels through a 4-byte struct.
//
// Readings of the header that the code encodes:
//   The uber level is checked for BC7 only; BC4 and BC5 have no such knob.
//   encode_blocks requires the image invariant Rgba8Image states (width *
//   height * 4 bytes, width and height at least 1).
//   The sRGB decode uses a table built once from the transfer function
//   with a fifth root found by Newton's method in double arithmetic, using
//   only IEEE basic operations, so the table is the same bits on every
//   host whatever its maths library.
//   The library is compiled with floating-point contraction off.
namespace bw::content_converter {

namespace {

using rendering::TextureFormat;

constexpr std::uint32_t kBc7ModeMask = (1U << 1U) | (1U << 5U) | (1U << 6U) | (1U << 7U);
constexpr std::size_t kBlockPixels = 16;

// ---- sRGB tables ----------------------------------------------------------

// y^(1/5) for y in (0, 1], from above, by Newton's method; stops when an
// iteration no longer decreases the estimate.
double fifth_root(double y) noexcept {
  double r = 1.0;
  for (int i = 0; i < 200; ++i) {
    const double r2 = r * r;
    const double r4 = r2 * r2;
    const double next = ((4.0 * r) + (y / r4)) / 5.0;
    if (!(next < r)) {
      break;
    }
    r = next;
  }
  return r;
}

double srgb_to_linear(double encoded) noexcept {
  if (encoded <= 0.04045) {
    return encoded / 12.92;
  }
  const double y = (encoded + 0.055) / 1.055;
  const double root = fifth_root(y);
  // y^2.4 = y^2 * (y^(1/5))^2.
  return (y * y) * (root * root);
}

// The nearest binary16 of a finite double, ties to even, rounded once: the
// value is scaled to the half's integer significand, an exact power-of-two
// scaling, and rounded there in the default rounding mode.
std::uint16_t half_of(double value) noexcept {
  const std::uint16_t sign = std::signbit(value) ? 0x8000U : 0U;
  const double magnitude = std::fabs(value);
  if (!(magnitude < 65520.0)) {
    return static_cast<std::uint16_t>(sign | 0x7C00U);
  }
  int exponent = 0;
  static_cast<void>(std::frexp(magnitude, &exponent));
  if (magnitude == 0.0 || exponent - 1 < -14) {
    // Subnormal: units of 2^-24, 1024 rounding up to the smallest normal.
    return static_cast<std::uint16_t>(
        sign | static_cast<std::uint16_t>(std::nearbyint(std::ldexp(magnitude, 24))));
  }
  int unbiased = exponent - 1;
  auto significand =
      static_cast<std::uint32_t>(std::nearbyint(std::ldexp(magnitude, 10 - unbiased)));
  if (significand == 2048U) {
    significand = 1024U;
    ++unbiased;
  }
  if (unbiased > 15) {
    return static_cast<std::uint16_t>(sign | 0x7C00U);
  }
  return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(unbiased + 15) << 10U) |
                                    (significand - 1024U));
}

// ---- encoders -------------------------------------------------------------

void init_encoders() {
  static std::once_flag once;
  std::call_once(once, [] {
    rgbcx::init(rgbcx::bc1_approx_mode::cBC1Ideal);
    bc7enc_compress_block_init();
  });
}

bool is_bc7(TextureFormat format) noexcept {
  return format == TextureFormat::BC7Unorm || format == TextureFormat::BC7UnormSrgb;
}

} // namespace

PngError decode_png(std::span<const std::byte> png, Rgba8Image& out) {
  out = Rgba8Image{};
  unsigned char* decoded = nullptr;
  unsigned width = 0;
  unsigned height = 0;
  // Viewing bytes as unsigned char is the one cast the language allows for
  // this (unsigned char may alias any object).
  const unsigned code = lodepng_decode32(
      &decoded, &width, &height, reinterpret_cast<const unsigned char*>(png.data()), png.size());
  // The library allocates with malloc, on failure too; free(nullptr) is a
  // no-op, so the owner releases whatever came back on every path.
  const std::unique_ptr<unsigned char, decltype(&std::free)> owner(decoded, &std::free);
  if (code != 0U) {
    return PngError{code, lodepng_error_text(code)};
  }
  const std::size_t bytes = static_cast<std::size_t>(width) * height * 4U;
  out.width = width;
  out.height = height;
  out.pixels.assign(owner.get(), owner.get() + bytes);
  return PngError{};
}

WorkingImage working_image(const Rgba8Image& image, WorkingSpace space) {
  // An 8-bit code has 256 values: each decode is made once, by the same
  // function, and looked up per texel.
  static const std::array<double, 256> kDecoded = [] {
    std::array<double, 256> table{};
    for (std::size_t code = 0; code < table.size(); ++code) {
      table.at(code) = srgb_to_linear(static_cast<double>(code) / 255.0);
    }
    return table;
  }();
  WorkingImage out{image.width, image.height, std::vector<double>(image.pixels.size())};
  for (std::size_t i = 0; i < image.pixels.size(); ++i) {
    const std::uint8_t code = image.pixels[i];
    if (space == WorkingSpace::Bytes) {
      out.texels[i] = code;
    } else if (space == WorkingSpace::Srgb && i % 4U != 3U) {
      out.texels[i] = kDecoded.at(code);
    } else {
      out.texels[i] = static_cast<double>(code) / 255.0;
    }
  }
  return out;
}

std::vector<WorkingImage> working_mips(WorkingImage base) {
  std::vector<WorkingImage> chain;
  chain.push_back(std::move(base));
  while (chain.back().width > 1U || chain.back().height > 1U) {
    const WorkingImage& up = chain.back();
    WorkingImage down{std::max(1U, up.width / 2U), std::max(1U, up.height / 2U), {}};
    down.texels.resize(std::size_t{down.width} * down.height * 4U);
    const auto at = [&up](std::uint32_t x, std::uint32_t y, std::size_t c) {
      return up.texels[((std::size_t{std::min(y, up.height - 1U)} * up.width) +
                        std::min(x, up.width - 1U)) *
                           4U +
                       c];
    };
    for (std::uint32_t y = 0; y < down.height; ++y) {
      for (std::uint32_t x = 0; x < down.width; ++x) {
        for (std::size_t c = 0; c < 4U; ++c) {
          down.texels[((std::size_t{y} * down.width) + x) * 4U + c] =
              (at(2 * x, 2 * y, c) + at((2 * x) + 1, 2 * y, c) + at(2 * x, (2 * y) + 1, c) +
               at((2 * x) + 1, (2 * y) + 1, c)) *
              0.25;
        }
      }
    }
    chain.push_back(std::move(down));
  }
  return chain;
}

std::vector<std::byte> half_texels(const WorkingImage& level) {
  std::vector<std::byte> out(level.texels.size() * 2U);
  for (std::size_t i = 0; i < level.texels.size(); ++i) {
    const std::uint16_t bits = half_of(level.texels[i]);
    out[2U * i] = static_cast<std::byte>(bits & 0xFFU);
    out[(2U * i) + 1U] = static_cast<std::byte>(bits >> 8U);
  }
  return out;
}

std::vector<std::byte> byte_texels(const WorkingImage& level) {
  std::vector<std::byte> out(level.texels.size());
  for (std::size_t i = 0; i < level.texels.size(); ++i) {
    out[i] = static_cast<std::byte>(std::clamp(std::lround(level.texels[i]), 0L, 255L));
  }
  return out;
}

std::vector<Rgba8Image> generate_mips(const Rgba8Image& base) {
  std::vector<Rgba8Image> chain;
  const std::uint32_t levels = rendering::full_mip_count({base.width, base.height});
  chain.reserve(levels);
  chain.push_back(base);
  for (std::uint32_t level = 1; level < levels; ++level) {
    const Rgba8Image& src = chain.back();
    Rgba8Image dst;
    dst.width = std::max(1U, src.width >> 1U);
    dst.height = std::max(1U, src.height >> 1U);
    dst.pixels.resize(static_cast<std::size_t>(dst.width) * dst.height * 4U);
    for (std::size_t y = 0; y < dst.height; ++y) {
      const std::size_t y0 = std::min<std::size_t>(2U * y, src.height - 1U);
      const std::size_t y1 = std::min<std::size_t>((2U * y) + 1U, src.height - 1U);
      for (std::size_t x = 0; x < dst.width; ++x) {
        const std::size_t x0 = std::min<std::size_t>(2U * x, src.width - 1U);
        const std::size_t x1 = std::min<std::size_t>((2U * x) + 1U, src.width - 1U);
        const std::array<std::size_t, 4> at{
            ((y0 * src.width) + x0) * 4U, ((y0 * src.width) + x1) * 4U,
            ((y1 * src.width) + x0) * 4U, ((y1 * src.width) + x1) * 4U};
        const std::size_t out_at = ((y * dst.width) + x) * 4U;
        for (std::size_t c = 0; c < 4; ++c) {
          const std::uint32_t sum = static_cast<std::uint32_t>(src.pixels[at[0] + c]) +
                                    src.pixels[at[1] + c] + src.pixels[at[2] + c] +
                                    src.pixels[at[3] + c];
          dst.pixels[out_at + c] = static_cast<std::uint8_t>((sum + 2U) / 4U);
        }
      }
    }
    chain.push_back(std::move(dst));
  }
  return chain;
}

EncodeError encode_blocks(const Rgba8Image& mip, TextureFormat format,
                          const TexturePipelineOptions& options, std::vector<std::byte>& out) {
  out.clear();
  const bool bc7 = is_bc7(format);
  if (!bc7 && format != TextureFormat::BC5Unorm && format != TextureFormat::BC4Unorm) {
    return EncodeError::FormatNotBlockCompressed;
  }
  if (bc7 && options.bc7_uber_level > BC7ENC_MAX_UBER_LEVEL) {
    return EncodeError::UberLevelOutOfRange;
  }
  init_encoders();
  const rhi::Format rhi_format = rendering::to_rhi_format(format);
  const rhi::FormatInfo info = rhi::format_info(rhi_format);
  out.resize(static_cast<std::size_t>(rhi::slice_bytes(rhi_format, {mip.width, mip.height})));
  bc7enc_compress_block_params params{};
  bc7enc_compress_block_params_init(&params);
  bc7enc_compress_block_params_init_linear_weights(&params);
  params.m_mode_mask = kBc7ModeMask;
  params.m_max_partitions = BC7ENC_MAX_PARTITIONS;
  params.m_uber_level = options.bc7_uber_level;
  const std::size_t blocks_x = (mip.width + 3U) / 4U;
  const std::size_t blocks_y = (mip.height + 3U) / 4U;
  for (std::size_t by = 0; by < blocks_y; ++by) {
    for (std::size_t bx = 0; bx < blocks_x; ++bx) {
      alignas(4) std::array<std::uint8_t, kBlockPixels * 4U> block{};
      for (std::size_t py = 0; py < 4; ++py) {
        const std::size_t y = std::min<std::size_t>((by * 4U) + py, mip.height - 1U);
        for (std::size_t px = 0; px < 4; ++px) {
          const std::size_t x = std::min<std::size_t>((bx * 4U) + px, mip.width - 1U);
          const std::size_t from = ((y * mip.width) + x) * 4U;
          std::copy_n(mip.pixels.begin() + static_cast<std::ptrdiff_t>(from), 4,
                      block.begin() + static_cast<std::ptrdiff_t>(((py * 4U) + px) * 4U));
        }
      }
      std::byte* dst = out.data() + (((by * blocks_x) + bx) * info.block_bytes);
      if (bc7) {
        bc7enc_compress_block(dst, block.data(), &params);
      } else if (format == TextureFormat::BC5Unorm) {
        rgbcx::encode_bc5(dst, block.data(), 0, 1, 4);
      } else {
        rgbcx::encode_bc4(dst, block.data(), 4);
      }
    }
  }
  return EncodeError::None;
}

} // namespace bw::content_converter

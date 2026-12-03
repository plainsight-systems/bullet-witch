// Unit test: public contracts of bw/content_converter/texture_reader.hpp;
// each scenario names the declaration it asserts. Block encodes are checked
// against the vendored reference decoders, which the test links as a
// library.
#include "bw/content_converter/texture_reader.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/texture_asset.hpp"
#include "bw/testing/cpr_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <bc7decomp.h>
#include <rgbcx.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace cc = bw::content_converter;
namespace r = bw::rendering;
namespace fx = bw::testing::cpr;
using bw::testing::require;
using Bytes = std::vector<std::byte>;

// (texture_reader.hpp, generate_mips)
void mip_chain() {
  // Linear: p(x, y, c) = 10x + 50y + c over 5x3.
  cc::Rgba8Image base;
  base.width = 5;
  base.height = 3;
  for (std::uint32_t y = 0; y < 3; ++y) {
    for (std::uint32_t x = 0; x < 5; ++x) {
      for (std::uint32_t c = 0; c < 4; ++c) {
        base.pixels.push_back(static_cast<std::uint8_t>((10U * x) + (50U * y) + c));
      }
    }
  }
  const std::vector<cc::Rgba8Image> chain = cc::generate_mips(base);
  require(chain.size() == 3U, "the full chain down to 1x1");
  require(chain[0].pixels == base.pixels, "level 0 is the image");
  require(chain[1].width == 2U && chain[1].height == 1U && chain[2].width == 1U &&
              chain[2].height == 1U,
          "odd dimensions round down");
  // Level 1 drops the fifth column and the third row.
  require(chain[1].pixels == std::vector<std::uint8_t>{30, 31, 32, 33, 50, 51, 52, 53},
          "2x2 box over the first four columns and two rows");
  require(chain[2].pixels == std::vector<std::uint8_t>{40, 41, 42, 43}, "the 1x1 level");
}

// One channel of interleaved samples: the first sample's index and the
// distance between samples.
struct Channel {
  std::size_t first;
  std::size_t stride;
};
int max_error(std::span<const std::uint8_t> a, std::span<const std::uint8_t> b, Channel channel) {
  int worst = 0;
  for (std::size_t i = channel.first; i < a.size(); i += channel.stride) {
    worst = std::max(worst, std::abs(static_cast<int>(a[i]) - static_cast<int>(b[i])));
  }
  return worst;
}

// The header's figure for encode_blocks: a block the format can hold
// exactly comes back from the vendored decoders within 2 per 8-bit channel.
// The blocks here are such blocks: a 4x4 ramp whose colours lie on one line
// through RGBA space (16 steps of t = x + 4y), opaque or with alpha on the
// same line, for BC7; a ramp of 16 values over a range of 16 for BC4 and
// BC5; solid blocks for all three.
constexpr int kBc7Tolerance = 2;
constexpr int kBc45Tolerance = 2;

// (texture_reader.hpp, encode_blocks)
void blocks_decode_back() {
  const cc::TexturePipelineOptions options{};
  cc::Rgba8Image ramp;
  ramp.width = 4;
  ramp.height = 4;
  cc::Rgba8Image alpha_ramp = ramp;
  for (std::uint32_t t = 0; t < 16; ++t) {
    const std::array<std::uint8_t, 4> px{static_cast<std::uint8_t>(8U + (3U * t)),
                                         static_cast<std::uint8_t>(200U - (2U * t)),
                                         static_cast<std::uint8_t>(100U + t), 255};
    ramp.pixels.insert(ramp.pixels.end(), px.begin(), px.end());
    const std::array<std::uint8_t, 4> pa{
        static_cast<std::uint8_t>(100U + (4U * t)), static_cast<std::uint8_t>(200U - (4U * t)),
        static_cast<std::uint8_t>(50U + (2U * t)), static_cast<std::uint8_t>(64U + (8U * t))};
    alpha_ramp.pixels.insert(alpha_ramp.pixels.end(), pa.begin(), pa.end());
  }
  for (const r::TextureFormat format :
       {r::TextureFormat::BC7Unorm, r::TextureFormat::BC7UnormSrgb}) {
    for (const cc::Rgba8Image* source : {&ramp, &alpha_ramp}) {
      Bytes out;
      require(cc::encode_blocks(*source, format, options, out) == cc::EncodeError::None,
              "BC7 encodes");
      require(out.size() == 16U, "one 16-byte block");
      std::array<bc7decomp::color_rgba, 16> decoded{};
      require(bc7decomp::unpack_bc7(out.data(), decoded.data()), "a valid BC7 block");
      std::vector<std::uint8_t> back;
      for (const bc7decomp::color_rgba& c : decoded) {
        back.insert(back.end(), {c.r, c.g, c.b, c.a});
      }
      for (std::size_t c = 0; c < 4; ++c) {
        const int error = max_error(back, source->pixels, {c, 4});
        require(error <= kBc7Tolerance, c, "BC7 within tolerance, error " + std::to_string(error));
      }
    }
  }

  cc::Rgba8Image two;
  two.width = 4;
  two.height = 4;
  for (std::uint32_t i = 0; i < 16; ++i) {
    two.pixels.insert(two.pixels.end(), {static_cast<std::uint8_t>(100U + i),
                                         static_cast<std::uint8_t>(215U - i), 7, 9});
  }
  Bytes bc5;
  require(cc::encode_blocks(two, r::TextureFormat::BC5Unorm, options, bc5) ==
                  cc::EncodeError::None &&
              bc5.size() == 16U,
          "BC5 encodes one block");
  std::vector<std::uint8_t> back5(64, 0);
  rgbcx::unpack_bc5(bc5.data(), back5.data(), 0, 1, 4);
  require(max_error(back5, two.pixels, {0, 4}) <= kBc45Tolerance &&
              max_error(back5, two.pixels, {1, 4}) <= kBc45Tolerance,
          "BC5 keeps R and G within tolerance");
  Bytes bc4;
  require(cc::encode_blocks(two, r::TextureFormat::BC4Unorm, options, bc4) ==
                  cc::EncodeError::None &&
              bc4.size() == 8U,
          "BC4 encodes one block");
  std::vector<std::uint8_t> back4(16, 0);
  rgbcx::unpack_bc4(bc4.data(), back4.data(), 1);
  std::vector<std::uint8_t> red;
  red.reserve(16);
  for (std::size_t i = 0; i < 16; ++i) {
    red.push_back(two.pixels[4U * i]);
  }
  require(max_error(back4, red, {0, 1}) <= kBc45Tolerance, "BC4 keeps R within tolerance");

  // A 5x5 image is four blocks; the partial ones repeat the last column and
  // row, so the corner block is solid and decodes exactly.
  cc::Rgba8Image five;
  five.width = 5;
  five.height = 5;
  for (std::uint32_t y = 0; y < 5; ++y) {
    for (std::uint32_t x = 0; x < 5; ++x) {
      five.pixels.insert(five.pixels.end(), {static_cast<std::uint8_t>((40U * x) + y), 0, 0, 255});
    }
  }
  Bytes edges;
  require(cc::encode_blocks(five, r::TextureFormat::BC4Unorm, options, edges) ==
                  cc::EncodeError::None &&
              edges.size() == bw::rhi::slice_bytes(bw::rhi::Format::BC4Unorm, {5, 5}),
          "whole blocks, row-major");
  std::vector<std::uint8_t> corner(16, 0);
  rgbcx::unpack_bc4(edges.data() + std::size_t{24}, corner.data(), 1);
  require(std::ranges::all_of(corner, [](std::uint8_t v) { return v == 164U; }),
          "the corner block is pixel (4, 4) clamped to every position");
  std::vector<std::uint8_t> right(16, 0);
  rgbcx::unpack_bc4(edges.data() + 8U, right.data(), 1);
  for (std::uint32_t y = 0; y < 4; ++y) {
    for (std::uint32_t x = 0; x < 4; ++x) {
      require(std::abs(static_cast<int>(right[(4U * y) + x]) - static_cast<int>(160U + y)) <=
                  kBc45Tolerance,
              (4U * y) + x, "the right block repeats column 4 across");
    }
  }

  Bytes unused;
  require(cc::encode_blocks(ramp, r::TextureFormat::R8G8B8A8Unorm, options, unused) ==
              cc::EncodeError::FormatNotBlockCompressed,
          "an uncompressed format");
  require(cc::encode_blocks(ramp, r::TextureFormat::BC1Unorm, options, unused) ==
              cc::EncodeError::FormatNotBlockCompressed,
          "a block format the pipeline does not encode");
  cc::TexturePipelineOptions too_high{};
  too_high.bc7_uber_level = 5;
  require(cc::encode_blocks(ramp, r::TextureFormat::BC7Unorm, too_high, unused) ==
              cc::EncodeError::UberLevelOutOfRange,
          "uber level above the encoder's range");
  require(cc::encode_blocks(two, r::TextureFormat::BC5Unorm, too_high, unused) ==
              cc::EncodeError::None,
          "the uber level is a BC7 setting only");
}

// The IHDR chunk's data in fx::kPng.
constexpr std::size_t kIhdrData = 16;

// (texture_reader.hpp, decode_png: RGBA8, RGB gaining alpha 255, the CRC
// check on, PngError).
void png_decoded_and_errors() {
  const Bytes good = fx::png_bytes(fx::kPng);
  cc::Rgba8Image decoded;
  require(cc::decode_png(good, decoded).ok(), "the fixture decodes");
  require(decoded.width == 2U && decoded.height == 2U, "IHDR's size");
  require(decoded.pixels == std::vector<std::uint8_t>{255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255,
                                                      255, 10, 20, 30, 255},
          "tight 8-bit RGBA, RGB gaining alpha 255");

  Bytes bad_crc = good;
  bad_crc[kIhdrData + 3] = std::byte{3}; // width 3 under a CRC computed for 2
  const cc::PngError error = cc::decode_png(bad_crc, decoded);
  require(!error.ok() && !error.text.empty(), "a chunk whose CRC does not match is refused");
  require(error.code == 57U, "the decoder's CRC code: the CRC check is on");
}

constexpr std::array<bw::testing::Scenario<void>, 3> kScenarios{{
    {"mip_chain", mip_chain},
    {"blocks_decode_back", blocks_decode_back},
    {"png_decoded_and_errors", png_decoded_and_errors},
}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

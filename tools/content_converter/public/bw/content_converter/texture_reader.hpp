#ifndef BW_CONTENT_CONVERTER_TEXTURE_READER_HPP
#define BW_CONTENT_CONVERTER_TEXTURE_READER_HPP
#include "bw/content_converter/asset_data.hpp"
#include "bw/rendering/texture_asset.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

// Responsibility: the texture pipeline of the converter: a PNG image, the
// working-space image an imported texture is filtered in, its mip chain and
// its uncompressed texels, and the 8-bit mip chain and block encode of an
// explicitly compressed input (docs/architecture/content.md, "Asset
// kinds"). Every step is a pure
// function over vectors; the vendored decoder and encoders are reached
// only through the functions here and never from the runtime.
//
// Contract.
//   decode_png: a PNG from memory to tightly packed 8-bit RGBA, width and
//   height from IHDR; RGB gains alpha 255; a 16-bit, palette, grey or
//   interlaced file is converted the same way; gAMA, cHRM, iCCP and sRGB
//   chunks change no pixel (the decoded bytes are the stored samples);
//   CRC and Adler checks are on for the chunks the decoder reads (IHDR,
//   PLTE, tRNS, IDAT, IEND); ancillary chunks are not parsed, so a bad CRC
//   in one is passed over; any failure is a named PngError with the
//   decoder's code and text.
//   working_image(image, space): the image in double precision, four values
//   a texel. Srgb: red, green and blue x = c / 255 become x / 12.92 for
//   x <= 0.04045 and ((x + 0.055) / 1.055) ^ 2.4 otherwise, alpha c / 255;
//   Linear: every channel c / 255; Bytes: every channel c. No value is
//   quantized.
//   working_mips(base): the full chain down to 1x1, level k + 1 from level
//   k (never from a quantized level): max(1, w / 2) by max(1, h / 2), texel
//   (x, y) = (a + b + c + d) * 0.25 of the texels (2x, 2y), (2x + 1, 2y),
//   (2x, 2y + 1), (2x + 1, 2y + 1) in that order, a coordinate past the
//   last row or column clamped to it.
//   half_texels(level): each value as the nearest binary16, ties to even,
//   rounded once from the double; little-endian, eight bytes a texel.
//   byte_texels(level): each value as the nearest integer, halves away from
//   zero, held to [0, 255]; four bytes a texel.
//   generate_mips: the full chain down to 1x1 (full_mip_count), each level
//   from the previous by a 2x2 box filter over linear 8-bit channels,
//   averaged in integers, halves up; an odd dimension rounds down and the
//   last source row or column is dropped. Deterministic: the same bytes on
//   every host.
//   encode_blocks: BC7 (modes 1, 5, 6, 7; uber level from the options,
//   kBc7UberLevel by default, 64 partitions, perceptual weights off: errors
//   measured in linear RGBA), BC5 (two 8-bit channels), BC4; blocks
//   row-major over the mip, a partial edge block padded by clamping to the
//   edge; the vendored encoders' tables are built once before the first
//   block, under a lock, so a concurrent first call is safe. A block
//   decoded back by the vendored decoders is within 2 per 8-bit channel of
//   its input for a block the format can hold exactly (BC7 at
//   kBc7UberLevel measures at most 1; BC4 and BC5 at most 2).
//
// Core guidelines read: I.1 and Con.5 (every decision is a pure function
// of pixels and options), E.27 (named failures), R.1 (vectors own every
// image), CP.3 (the only shared state is the encoders' tables, written
// once). Performance guidelines read: CDSA.32 (texels transformed once
// into the format the GPU reads), GDSA.18 (block compression is the
// stored code).
namespace bw::content_converter {

inline constexpr std::uint32_t kBc7UberLevel = 2;

struct Rgba8Image {
  std::uint32_t width{};
  std::uint32_t height{};
  // width * height * 4 bytes, rows top to bottom.
  std::vector<std::uint8_t> pixels{};
};

struct PngError {
  // 0 is success; otherwise the decoder's code and its text.
  std::uint32_t code{};
  std::string_view text{};
  [[nodiscard]] bool ok() const noexcept { return code == 0U; }
};
[[nodiscard]] PngError decode_png(std::span<const std::byte> bytes, Rgba8Image& out);

enum class WorkingSpace : std::uint8_t { Srgb, Linear, Bytes };

struct WorkingImage {
  std::uint32_t width{};
  std::uint32_t height{};
  // width * height * 4 values, rows top to bottom.
  std::vector<double> texels{};
};

[[nodiscard]] WorkingImage working_image(const Rgba8Image& image, WorkingSpace space);
[[nodiscard]] std::vector<WorkingImage> working_mips(WorkingImage base);
[[nodiscard]] std::vector<std::byte> half_texels(const WorkingImage& level);
[[nodiscard]] std::vector<std::byte> byte_texels(const WorkingImage& level);

struct TexturePipelineOptions {
  std::uint32_t bc7_uber_level{kBc7UberLevel};
};

[[nodiscard]] std::vector<Rgba8Image> generate_mips(const Rgba8Image& base);

enum class EncodeError : std::uint8_t {
  None,
  FormatNotBlockCompressed,
  UberLevelOutOfRange,
};
[[nodiscard]] EncodeError encode_blocks(const Rgba8Image& mip, rendering::TextureFormat format,
                                        const TexturePipelineOptions& options,
                                        std::vector<std::byte>& out);

} // namespace bw::content_converter

#endif

#ifndef BW_CONTENT_CONVERTER_CLIP_SET_TEXT_HPP
#define BW_CONTENT_CONVERTER_CLIP_SET_TEXT_HPP
#include "bw/content_converter/asset_data.hpp"

#include <cstddef>
#include <cstdint>
#include <string_view>

// Responsibility: a clip set description, the text we write in the tree
// from the values the original holds, parsed into clip set data
// (bw/animation/clip_set_asset.hpp; docs/architecture/content.md,
// "Identity": `remaster.chara.<name>.set.<set>`). Pure.
//
// Grammar, with rig_text.hpp's lines, words, comments and numbers.
//   axis MIN MAX wrap|clamp    the set's one axis; once, first
//   sample CLIP COORDINATE     a sample: the clip's asset id and where it
//                              sits on the axis; in coordinate order
//
// Contract.
//   parse_clip_set_text(text) gives the set with its samples in file
//   order, both smoothing fields 0. The first line in error ends the
//   parse and is named with its 1-based line and offending word:
//   UnknownStatement; ArgumentCount; InvalidNumber; UnknownKeyword (not
//   wrap or clamp); OutOfPlace (a sample before the axis line, or a second
//   axis line); ClipIdInvalid (a clip word that is not an asset id). The
//   set's other rules, the coordinate order and range among them, are the
//   encoder's to refuse (asset_data.hpp, encode_clip_set_asset).
//
// Core guidelines read: I.1, Con.5, E.27, F.20.
namespace bw::content_converter {

enum class ClipSetTextError : std::uint8_t {
  None,
  UnknownStatement,
  ArgumentCount,
  InvalidNumber,
  UnknownKeyword,
  OutOfPlace,
  ClipIdInvalid,
};

struct ClipSetTextParse {
  ClipSetData set{};
  ClipSetTextError error{ClipSetTextError::None};
  std::size_t line{};
  std::string_view word{};
  [[nodiscard]] bool ok() const noexcept { return error == ClipSetTextError::None; }
};

[[nodiscard]] ClipSetTextParse parse_clip_set_text(std::string_view text);

} // namespace bw::content_converter

#endif

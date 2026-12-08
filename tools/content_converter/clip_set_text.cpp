#include "bw/content_converter/clip_set_text.hpp"

#include "bw/content/asset_id.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "description_text.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

// Responsibility: the out-of-line part of
// bw/content_converter/clip_set_text.hpp.
//
// Readings of the header that the code encodes:
//   A statement's first word is checked first (UnknownStatement), then
//   its word count (ArgumentCount), then its place (OutOfPlace), then its
//   words left to right. The offending word of ArgumentCount and
//   OutOfPlace is the statement's first.
namespace bw::content_converter {

namespace {

ClipSetTextParse failed(ClipSetTextParse parse, ClipSetTextError error, std::size_t line,
                        std::string_view word) {
  parse.error = error;
  parse.line = line;
  parse.word = word;
  return parse;
}

} // namespace

ClipSetTextParse parse_clip_set_text(std::string_view text) {
  using E = ClipSetTextError;
  ClipSetTextParse parse;
  bool axis = false;
  for (const description::Statement& s : description::statements(text)) {
    const std::string_view first = s.words[0];
    if (first == "axis") {
      if (s.words.size() != 4U) {
        return failed(std::move(parse), E::ArgumentCount, s.line, first);
      }
      if (axis) {
        return failed(std::move(parse), E::OutOfPlace, s.line, first);
      }
      const std::optional<float> minimum = description::number(s.words[1]);
      if (!minimum) {
        return failed(std::move(parse), E::InvalidNumber, s.line, s.words[1]);
      }
      const std::optional<float> maximum = description::number(s.words[2]);
      if (!maximum) {
        return failed(std::move(parse), E::InvalidNumber, s.line, s.words[2]);
      }
      if (s.words[3] != "wrap" && s.words[3] != "clamp") {
        return failed(std::move(parse), E::UnknownKeyword, s.line, s.words[3]);
      }
      parse.set.minimum = *minimum;
      parse.set.maximum = *maximum;
      parse.set.wrap = s.words[3] == "wrap";
      axis = true;
    } else if (first == "sample") {
      if (s.words.size() != 3U) {
        return failed(std::move(parse), E::ArgumentCount, s.line, first);
      }
      if (!axis) {
        return failed(std::move(parse), E::OutOfPlace, s.line, first);
      }
      if (content::validate_asset_id(s.words[1]) != content::AssetIdError::None) {
        return failed(std::move(parse), E::ClipIdInvalid, s.line, s.words[1]);
      }
      const std::optional<float> coordinate = description::number(s.words[2]);
      if (!coordinate) {
        return failed(std::move(parse), E::InvalidNumber, s.line, s.words[2]);
      }
      parse.set.samples.push_back({std::string(s.words[1]), *coordinate});
    } else {
      return failed(std::move(parse), E::UnknownStatement, s.line, first);
    }
  }
  return parse;
}

} // namespace bw::content_converter

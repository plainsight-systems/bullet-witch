#ifndef BW_CONTENT_CONVERTER_DESCRIPTION_TEXT_HPP
#define BW_CONTENT_CONVERTER_DESCRIPTION_TEXT_HPP

#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <system_error>
#include <vector>

// Responsibility: the lines, words and numbers of the descriptions we
// write in the tree (rig_text.hpp, clip_set_text.hpp). Private to the
// tool's library.
namespace bw::content_converter::description {

inline constexpr std::string_view kBlanks = " \t";

// One statement: its 1-based line and its words, viewing the text.
struct Statement {
  std::size_t line{};
  std::vector<std::string_view> words{};
};

// The statements of `text`: lines split at '\n', a '\r' before the end
// dropped, words split at spaces and tabs; a blank line, or one whose first
// word starts with '#', is skipped.
[[nodiscard]] inline std::vector<Statement> statements(std::string_view text) {
  std::vector<Statement> out;
  std::size_t number = 0;
  for (std::size_t at = 0; at < text.size();) {
    const std::size_t end = std::min(text.find('\n', at), text.size());
    std::string_view line = text.substr(at, end - at);
    at = end + 1U;
    ++number;
    if (line.ends_with('\r')) {
      line.remove_suffix(1U);
    }
    Statement statement{number, {}};
    std::size_t word = line.find_first_not_of(kBlanks);
    while (word != std::string_view::npos) {
      const std::size_t word_end = std::min(line.find_first_of(kBlanks, word), line.size());
      statement.words.push_back(line.substr(word, word_end - word));
      word = line.find_first_not_of(kBlanks, word_end);
    }
    if (!statement.words.empty() && !statement.words[0].starts_with('#')) {
      out.push_back(std::move(statement));
    }
  }
  return out;
}

// A finite decimal float spelled by the whole word, with no exponent.
[[nodiscard]] inline std::optional<float> number(std::string_view word) {
  float value = 0.0F;
  const auto parsed =
      std::from_chars(word.data(), word.data() + word.size(), value, std::chars_format::fixed);
  if (parsed.ec != std::errc{} || parsed.ptr != word.data() + word.size() ||
      !std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

// A decimal u32 spelled by the whole word.
[[nodiscard]] inline std::optional<std::uint32_t> integer(std::string_view word) {
  std::uint32_t value = 0;
  const auto parsed = std::from_chars(word.data(), word.data() + word.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != word.data() + word.size()) {
    return std::nullopt;
  }
  return value;
}

// A u32 of hexadecimal digits spelled by the whole word.
[[nodiscard]] inline std::optional<std::uint32_t> hexadecimal(std::string_view word) {
  std::uint32_t value = 0;
  const auto parsed = std::from_chars(word.data(), word.data() + word.size(), value, 16);
  if (word.empty() || parsed.ec != std::errc{} || parsed.ptr != word.data() + word.size()) {
    return std::nullopt;
  }
  return value;
}

} // namespace bw::content_converter::description

#endif

// character_viewer's input script (bw/character_viewer/script.hpp): the
// grammar's parse, a pure function of the text. A SOURCE is checked by the
// content module's asset id rule, a constexpr header function. Each line is split into
// words that view the text, so an error's word is a view of the caller's
// text; each command is built with window.hpp's input constructors.
#include "bw/character_viewer/script.hpp"

#include "bw/content/asset_id.hpp"
#include "bw/platform/window/window.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace bw::character_viewer {
namespace {

using platform::Key;
using platform::MouseButton;
using platform::PixelPoint;

constexpr std::string_view kBlanks = " \t";

// The most words a command takes: a play with every option, `play LAYER
// SOURCE loop blend S linear rate R at S out S hold`, is 14.
constexpr std::size_t kMaxWords = 14;

// The words of one line, at most kMaxWords kept; `count` is every word on
// the line, so a line with more is still seen as too long.
struct Words {
  std::array<std::string_view, kMaxWords> word{};
  std::size_t count{};
};

Words split_words(std::string_view line) {
  Words words;
  std::size_t at = line.find_first_not_of(kBlanks);
  while (at != std::string_view::npos) {
    const std::size_t end = std::min(line.find_first_of(kBlanks, at), line.size());
    if (words.count < kMaxWords) {
      words.word.at(words.count) = line.substr(at, end - at);
    }
    ++words.count;
    at = line.find_first_not_of(kBlanks, end);
  }
  return words;
}

// A decimal int32 spelled by the whole word.
std::optional<std::int32_t> integer_of(std::string_view word) {
  std::int32_t value = 0;
  const auto parsed = std::from_chars(word.data(), word.data() + word.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != word.data() + word.size()) {
    return std::nullopt;
  }
  return value;
}

// A finite decimal float spelled by the whole word, with no exponent.
std::optional<float> lines_of(std::string_view word) {
  float value = 0.0F;
  const auto parsed =
      std::from_chars(word.data(), word.data() + word.size(), value, std::chars_format::fixed);
  if (parsed.ec != std::errc{} || parsed.ptr != word.data() + word.size() ||
      !std::isfinite(value)) {
    return std::nullopt;
  }
  return value;
}

std::optional<MouseButton> button_of(std::string_view word) {
  if (word == "left") {
    return MouseButton::Left;
  }
  if (word == "right") {
    return MouseButton::Right;
  }
  if (word == "middle") {
    return MouseButton::Middle;
  }
  return std::nullopt;
}

std::optional<Key> key_of(std::string_view word) {
  constexpr std::array<std::pair<std::string_view, Key>, 16> kKeys{{
      {"Escape", Key::Escape},
      {"R", Key::R},
      {"P", Key::P},
      {"W", Key::W},
      {"A", Key::A},
      {"S", Key::S},
      {"D", Key::D},
      {"Left", Key::Left},
      {"Right", Key::Right},
      {"Up", Key::Up},
      {"Down", Key::Down},
      {"Equal", Key::Equal},
      {"Minus", Key::Minus},
      {"LeftBracket", Key::LeftBracket},
      {"RightBracket", Key::RightBracket},
      {"Other", Key::Other},
  }};
  for (const auto& [name, key] : kKeys) {
    if (word == name) {
      return key;
    }
  }
  return std::nullopt;
}

// down is pressed, up released; nullopt for any other word.
std::optional<bool> pressed_of(std::string_view word) {
  if (word == "down") {
    return true;
  }
  if (word == "up") {
    return false;
  }
  return std::nullopt;
}

// One line's command, or its error and the offending word.
struct LineResult {
  ScriptCommand command{};
  ScriptError error{ScriptError::None};
  std::string_view word{};
};

LineResult failed(ScriptError error, std::string_view word) {
  LineResult result;
  result.error = error;
  result.word = word;
  return result;
}

LineResult event_command(platform::WindowEvent event) {
  LineResult result;
  result.command.kind = ScriptCommandKind::Event;
  result.command.event = event;
  return result;
}

// X and Y at words[first] and words[first + 1].
std::optional<PixelPoint> point_of(const Words& words, std::size_t first, LineResult& error) {
  const std::optional<std::int32_t> x = integer_of(words.word.at(first));
  if (!x.has_value()) {
    error = failed(ScriptError::InvalidNumber, words.word.at(first));
    return std::nullopt;
  }
  const std::optional<std::int32_t> y = integer_of(words.word.at(first + 1U));
  if (!y.has_value()) {
    error = failed(ScriptError::InvalidNumber, words.word.at(first + 1U));
    return std::nullopt;
  }
  return PixelPoint{*x, *y};
}

// move X Y [left] [right] [middle]
LineResult parse_move(const Words& words) {
  if (words.count < 3U || words.count > 6U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  LineResult error;
  const std::optional<PixelPoint> point = point_of(words, 1U, error);
  if (!point.has_value()) {
    return error;
  }
  std::uint8_t buttons = 0;
  for (std::size_t i = 3; i < words.count; ++i) {
    const std::optional<MouseButton> button = button_of(words.word.at(i));
    if (!button.has_value()) {
      return failed(ScriptError::UnknownButton, words.word.at(i));
    }
    buttons = static_cast<std::uint8_t>(buttons | platform::mouse_button_bit(*button));
  }
  return event_command(platform::mouse_moved_event(*point, buttons));
}

// button left|right|middle down|up X Y
LineResult parse_button(const Words& words) {
  if (words.count != 5U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  const std::optional<MouseButton> button = button_of(words.word[1]);
  if (!button.has_value()) {
    return failed(ScriptError::UnknownButton, words.word[1]);
  }
  const std::optional<bool> pressed = pressed_of(words.word[2]);
  if (!pressed.has_value()) {
    return failed(ScriptError::UnknownButton, words.word[2]);
  }
  LineResult error;
  const std::optional<PixelPoint> point = point_of(words, 3U, error);
  if (!point.has_value()) {
    return error;
  }
  return event_command(platform::mouse_button_event(*button, *pressed, *point));
}

// scroll LINES
LineResult parse_scroll(const Words& words) {
  if (words.count != 2U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  const std::optional<float> lines = lines_of(words.word[1]);
  if (!lines.has_value()) {
    return failed(ScriptError::InvalidNumber, words.word[1]);
  }
  return event_command(platform::scrolled_event(*lines));
}

// key NAME [down|up]
LineResult parse_key(const Words& words) {
  if (words.count != 2U && words.count != 3U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  const std::optional<Key> key = key_of(words.word[1]);
  if (!key.has_value()) {
    return failed(ScriptError::UnknownKey, words.word[1]);
  }
  bool pressed = true;
  if (words.count == 3U) {
    const std::optional<bool> word = pressed_of(words.word[2]);
    if (!word.has_value()) {
      return failed(ScriptError::UnknownKey, words.word[2]);
    }
    pressed = *word;
  }
  return event_command(platform::key_event(*key, pressed));
}

// dump FILE and export DIR: the line after the command word, trimmed of
// blanks, or `empty` when nothing is left. `command` views `line`.
LineResult parse_rest(std::string_view line, std::string_view command, ScriptCommandKind kind,
                      ScriptError empty) {
  const std::size_t after = static_cast<std::size_t>(command.data() - line.data()) + command.size();
  std::string_view rest = line.substr(after);
  const std::size_t first = rest.find_first_not_of(kBlanks);
  if (first == std::string_view::npos) {
    return failed(empty, command);
  }
  rest = rest.substr(first, rest.find_last_not_of(kBlanks) - first + 1U);
  LineResult result;
  result.command.kind = kind;
  result.command.file = std::string(rest);
  return result;
}

// tick N
LineResult parse_tick(const Words& words) {
  if (words.count != 2U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  const std::optional<std::int32_t> count = integer_of(words.word[1]);
  if (!count.has_value()) {
    return failed(ScriptError::InvalidNumber, words.word[1]);
  }
  if (*count <= 0) {
    return failed(ScriptError::InvalidCount, words.word[1]);
  }
  LineResult result;
  result.command.kind = ScriptCommandKind::Tick;
  result.command.count = static_cast<std::uint32_t>(*count);
  return result;
}

// A float word at words[at], into `out`.
bool float_at(const Words& words, std::size_t at, float& out, LineResult& error) {
  const std::optional<float> value = lines_of(words.word.at(at));
  if (!value.has_value()) {
    error = failed(ScriptError::InvalidNumber, words.word.at(at));
    return false;
  }
  out = *value;
  return true;
}

// play LAYER SOURCE [OPTION]...
LineResult parse_play(const Words& words) {
  if (words.count < 3U || words.count > kMaxWords) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  LineResult result;
  ScriptCommand& command = result.command;
  command.kind = ScriptCommandKind::Play;
  command.name = std::string(words.word[1]);
  if (content::validate_asset_id(words.word[2]) != content::AssetIdError::None) {
    return failed(ScriptError::InvalidSource, words.word[2]);
  }
  command.source = std::string(words.word[2]);
  // Options seen, each at most once; the three starts count as one.
  bool loop = false;
  bool blend = false;
  bool linear = false;
  bool rate = false;
  bool start = false;
  bool out = false;
  bool hold = false;
  const auto once = [](bool& seen) {
    const bool first = !seen;
    seen = true;
    return first;
  };
  for (std::size_t at = 3; at < words.count; ++at) {
    const std::string_view word = words.word.at(at);
    const bool takes_value =
        word == "blend" || word == "rate" || word == "at" || word == "phase" || word == "out";
    if (takes_value && at + 1U >= words.count) {
      return failed(ScriptError::ArgumentCount, word);
    }
    bool fresh = false;
    if (word == "loop") {
      fresh = once(loop);
      command.loop = true;
    } else if (word == "linear") {
      fresh = once(linear);
      command.linear = true;
    } else if (word == "hold") {
      fresh = once(hold);
      command.hold = true;
    } else if (word == "layer_phase") {
      fresh = once(start);
      command.start = ScriptStart::LayerPhase;
    } else if (takes_value) {
      float value = 0.0F;
      if (!float_at(words, at + 1U, value, result)) {
        return result;
      }
      ++at;
      if (word == "blend") {
        fresh = once(blend);
        command.blend_seconds = value;
      } else if (word == "rate") {
        fresh = once(rate);
        command.value = value;
      } else if (word == "out") {
        fresh = once(out);
        command.blend_out_seconds = value;
      } else {
        fresh = once(start);
        command.start = word == "at" ? ScriptStart::Time : ScriptStart::Phase;
        command.start_value = value;
      }
    } else {
      return failed(ScriptError::InvalidOption, word);
    }
    if (!fresh) {
      return failed(ScriptError::InvalidOption, word);
    }
  }
  return result;
}

// stop LAYER [blend SECONDS] [linear]
LineResult parse_stop(const Words& words) {
  if (words.count < 2U || words.count > 5U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  LineResult result;
  result.command.kind = ScriptCommandKind::Stop;
  result.command.name = std::string(words.word[1]);
  bool blend = false;
  bool linear = false;
  for (std::size_t at = 2; at < words.count; ++at) {
    const std::string_view word = words.word.at(at);
    if (word == "blend") {
      if (at + 1U >= words.count) {
        return failed(ScriptError::ArgumentCount, word);
      }
      if (blend) {
        return failed(ScriptError::InvalidOption, word);
      }
      blend = true;
      if (!float_at(words, at + 1U, result.command.blend_seconds, result)) {
        return result;
      }
      ++at;
    } else if (word == "linear") {
      if (linear) {
        return failed(ScriptError::InvalidOption, word);
      }
      linear = true;
      result.command.linear = true;
    } else {
      return failed(ScriptError::InvalidOption, word);
    }
  }
  return result;
}

// rate LAYER R, coordinate LAYER VALUE
LineResult parse_layer_value(const Words& words, ScriptCommandKind kind) {
  if (words.count != 3U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  LineResult result;
  result.command.kind = kind;
  result.command.name = std::string(words.word[1]);
  if (!float_at(words, 2U, result.command.value, result)) {
    return result;
  }
  return result;
}

// aim AIM X Y Z, aim AIM off
LineResult parse_aim(const Words& words) {
  LineResult result;
  result.command.kind = ScriptCommandKind::Aim;
  if (words.count == 3U && words.word[2] == "off") {
    result.command.name = std::string(words.word[1]);
    return result;
  }
  if (words.count != 5U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  result.command.name = std::string(words.word[1]);
  result.command.has_point = true;
  for (std::size_t k = 0; k < 3; ++k) {
    if (!float_at(words, 2U + k, result.command.vector.at(k), result)) {
      return result;
    }
  }
  return result;
}

// gust X Y Z SPEED SECONDS
LineResult parse_gust(const Words& words) {
  if (words.count != 6U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  LineResult result;
  result.command.kind = ScriptCommandKind::Gust;
  for (std::size_t k = 0; k < 3; ++k) {
    if (!float_at(words, 1U + k, result.command.vector.at(k), result)) {
      return result;
    }
  }
  if (!float_at(words, 4U, result.command.strength, result) ||
      !float_at(words, 5U, result.command.seconds, result)) {
    return result;
  }
  return result;
}

// show NUMBER, hide NUMBER: a decimal integer from 0; the scene refuses a
// number past its range when the command is applied.
LineResult parse_visibility(const Words& words, ScriptCommandKind kind) {
  if (words.count != 2U) {
    return failed(ScriptError::ArgumentCount, words.word[0]);
  }
  const std::optional<std::int32_t> number = integer_of(words.word[1]);
  if (!number.has_value() || *number < 0) {
    return failed(ScriptError::InvalidNumber, words.word[1]);
  }
  LineResult result;
  result.command.kind = kind;
  result.command.count = static_cast<std::uint32_t>(*number);
  return result;
}

LineResult parse_line(std::string_view line, const Words& words) {
  const std::string_view command = words.word[0];
  if (command == "move") {
    return parse_move(words);
  }
  if (command == "button") {
    return parse_button(words);
  }
  if (command == "scroll") {
    return parse_scroll(words);
  }
  if (command == "key") {
    return parse_key(words);
  }
  if (command == "dump") {
    return parse_rest(line, command, ScriptCommandKind::Dump, ScriptError::EmptyDumpFile);
  }
  if (command == "export") {
    return parse_rest(line, command, ScriptCommandKind::Export, ScriptError::EmptyExportDirectory);
  }
  if (command == "tick") {
    return parse_tick(words);
  }
  if (command == "play") {
    return parse_play(words);
  }
  if (command == "stop") {
    return parse_stop(words);
  }
  if (command == "rate") {
    return parse_layer_value(words, ScriptCommandKind::Rate);
  }
  if (command == "coordinate") {
    return parse_layer_value(words, ScriptCommandKind::Coordinate);
  }
  if (command == "aim") {
    return parse_aim(words);
  }
  if (command == "gust") {
    return parse_gust(words);
  }
  if (command == "show") {
    return parse_visibility(words, ScriptCommandKind::Show);
  }
  if (command == "hide") {
    return parse_visibility(words, ScriptCommandKind::Hide);
  }
  if (command == "teleport") {
    if (words.count != 1U) {
      return failed(ScriptError::ArgumentCount, command);
    }
    LineResult result;
    result.command.kind = ScriptCommandKind::Teleport;
    return result;
  }
  return failed(ScriptError::UnknownCommand, command);
}

} // namespace

ScriptParse parse_script(std::string_view text) {
  ScriptParse parse;
  std::size_t number = 0;
  for (std::size_t at = 0; at < text.size();) {
    const std::size_t end = std::min(text.find('\n', at), text.size());
    std::string_view line = text.substr(at, end - at);
    at = end + 1U;
    ++number;
    if (line.ends_with('\r')) {
      line.remove_suffix(1U);
    }
    const Words words = split_words(line);
    if (words.count == 0U || words.word[0].starts_with('#')) {
      continue;
    }
    LineResult result = parse_line(line, words);
    if (result.error != ScriptError::None) {
      parse.error = result.error;
      parse.line = number;
      parse.word = result.word;
      return parse;
    }
    result.command.line = number;
    parse.commands.push_back(std::move(result.command));
  }
  return parse;
}

} // namespace bw::character_viewer

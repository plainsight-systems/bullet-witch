// game_host's command line (bw/hosts/game_host_options.hpp): the thirteen rows
// and the functions that take their values, with no environment, file system
// or global read.
#include "bw/hosts/game_host_options.hpp"

#include "bw/content/asset_id.hpp"
#include "bw/hosts/option_table.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <system_error>

namespace bw::hosts {
namespace {

using Row = OptionRow<GameHostOptions>;

std::string_view take_seconds(GameHostOptions& options, std::string_view text) {
  double value = 0.0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    return "is not a number";
  }
  if (!std::isfinite(value) || value < 0.0) {
    return "is not finite and non-negative";
  }
  options.seconds = value;
  return {};
}

std::string_view take_fullscreen(GameHostOptions& options, std::string_view /*value*/) {
  options.fullscreen = true;
  return {};
}

template <std::filesystem::path GameHostOptions::* Member>
std::string_view take_directory(GameHostOptions& options, std::string_view value) {
  if (value.empty()) {
    return "is an empty directory";
  }
  options.*Member = std::filesystem::path(value);
  return {};
}

// The empty value is an id that does not validate (asset_id.hpp, Empty).
std::string_view take_asset(GameHostOptions& options, std::string_view value) {
  if (bw::content::validate_asset_id(value) != bw::content::AssetIdError::None) {
    return "is not an asset id";
  }
  options.asset = std::string(value);
  return {};
}

std::string_view take_fixed_step(GameHostOptions& options, std::string_view text) {
  double value = 0.0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    return "is not a number";
  }
  if (!std::isfinite(value) || value <= 0.0) {
    return "is not finite and above 0";
  }
  options.fixed_step = value;
  return {};
}

template <std::filesystem::path GameHostOptions::* Member>
std::string_view take_file(GameHostOptions& options, std::string_view value) {
  if (value.empty()) {
    return "is an empty path";
  }
  options.*Member = std::filesystem::path(value);
  return {};
}

std::string_view take_action_log(GameHostOptions& options, std::string_view /*value*/) {
  options.action_log = true;
  return {};
}

template <std::string GameHostOptions::* Member>
std::string_view take_id(GameHostOptions& options, std::string_view value) {
  if (bw::content::validate_asset_id(value) != bw::content::AssetIdError::None) {
    return "is not an asset id";
  }
  options.*Member = std::string(value);
  return {};
}

// --place X,Y,Z,D: four finite decimals in fixed notation, the last above 0.
std::string_view take_place(GameHostOptions& options, std::string_view text) {
  std::array<float, 4> values{};
  std::string_view rest = text;
  for (std::size_t index = 0; index < values.size(); ++index) {
    const std::size_t comma = rest.find(',');
    const bool last = index + 1U == values.size();
    if (last != (comma == std::string_view::npos)) {
      return "is not four numbers separated by commas";
    }
    const std::string_view number = last ? rest : rest.substr(0, comma);
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(), values[index],
                                        std::chars_format::fixed);
    if (number.empty() || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() ||
        !std::isfinite(values[index])) {
      return "is not four finite decimal numbers";
    }
    rest = last ? std::string_view{} : rest.substr(comma + 1U);
  }
  if (values[3] <= 0.0F) {
    return "has a length down that is not above 0";
  }
  options.placed = true;
  options.place_x = values[0];
  options.place_y = values[1];
  options.place_z = values[2];
  options.place_drop = values[3];
  return {};
}

// --script needs --fixed-step, which needs --asset, so a script has both.
constexpr std::array kRows{
    Row{"--seconds", "N", &take_seconds, {}},
    Row{"--fullscreen", {}, &take_fullscreen, {}},
    Row{"--shaders", "DIR", &take_directory<&GameHostOptions::shaders>, {}},
    Row{"--cache", "DIR", &take_directory<&GameHostOptions::cache>, {}},
    Row{"--overrides", "DIR", &take_directory<&GameHostOptions::overrides>, {}},
    Row{"--asset", "ID", &take_asset, "--cache"},
    Row{"--fixed-step", "S", &take_fixed_step, "--asset"},
    Row{"--script", "FILE", &take_file<&GameHostOptions::script>, "--fixed-step"},
    Row{"--dump", "DIR", &take_directory<&GameHostOptions::dump>, "--script"},
    Row{"--action-log", {}, &take_action_log, "--asset"},
    Row{"--stage", "ID", &take_id<&GameHostOptions::stage>, "--asset"},
    Row{"--collision", "ID", &take_id<&GameHostOptions::collision>, "--stage"},
    Row{"--place", "X,Y,Z,D", &take_place, "--collision"},
};

} // namespace

std::span<const OptionRow<GameHostOptions>> game_host_option_rows() noexcept { return kRows; }

GameHostParse parse_game_host_options(std::span<const std::string_view> arguments) {
  return parse_options(game_host_option_rows(), arguments);
}

std::string game_host_usage() { return usage_line("game_host", game_host_option_rows()); }

} // namespace bw::hosts

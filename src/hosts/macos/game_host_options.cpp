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

// --spawn: her place from the package's spawn rule; not with --place.
std::string_view take_spawn(GameHostOptions& options, std::string_view /*value*/) {
  if (options.placed) {
    return "--spawn and --place both place her";
  }
  options.spawn = true;
  return {};
}

#if BW_CAPTURE_TRACE
// N finite decimals in fixed notation separated by commas, spelled by the
// whole of `text`; false otherwise.
template <std::size_t N> bool take_decimals(std::string_view text, std::array<float, N>& values) {
  std::string_view rest = text;
  for (std::size_t index = 0; index < N; ++index) {
    const std::size_t comma = rest.find(',');
    const bool last = index + 1U == N;
    if (last != (comma == std::string_view::npos)) {
      return false;
    }
    const std::string_view number = last ? rest : rest.substr(0, comma);
    const auto parsed = std::from_chars(number.data(), number.data() + number.size(),
                                        values.at(index), std::chars_format::fixed);
    if (number.empty() || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size() ||
        !std::isfinite(values.at(index))) {
      return false;
    }
    rest = last ? std::string_view{} : rest.substr(comma + 1U);
  }
  return true;
}

std::string_view take_trace_fixture(GameHostOptions& options, std::string_view /*value*/) {
  options.trace_fixture = true;
  return {};
}

// --trace-view X,Y,Z,YAW,PITCH: five finite decimals in fixed notation.
std::string_view take_trace_view(GameHostOptions& options, std::string_view text) {
  if (options.inspect) {
    return "--inspect and --trace-view both set the view";
  }
  std::array<float, 5> values{};
  if (!take_decimals(text, values)) {
    return "is not five finite decimal numbers separated by commas";
  }
  options.trace_view = values;
  return {};
}

// --inspect: the stage's inspection view; not with --trace-view.
std::string_view take_inspect(GameHostOptions& options, std::string_view /*value*/) {
  if (options.trace_view) {
    return "--inspect and --trace-view both set the view";
  }
  options.inspect = true;
  return {};
}

// --start-gimmick TICK,SLOT: two whole numbers.
std::string_view take_start_gimmick(GameHostOptions& options, std::string_view text) {
  const std::size_t comma = text.find(',');
  std::array<std::uint32_t, 2> values{};
  for (std::size_t index = 0; index < 2U; ++index) {
    const std::string_view number =
        comma == std::string_view::npos
            ? std::string_view{}
            : (index == 0U ? text.substr(0, comma) : text.substr(comma + 1U));
    const auto parsed =
        std::from_chars(number.data(), number.data() + number.size(), values.at(index));
    if (number.empty() || parsed.ec != std::errc{} || parsed.ptr != number.data() + number.size()) {
      return "is not two whole numbers separated by a comma";
    }
  }
  options.start_gimmick = values;
  return {};
}

// --secondary on|off|nowind.
std::string_view take_secondary(GameHostOptions& options, std::string_view text) {
  if (text != "on" && text != "off" && text != "nowind") {
    return "is not on, off or nowind";
  }
  options.secondary_mode = std::string(text);
  return {};
}

// --gust TICK,X,Y,Z,STRENGTH: five finite decimals, the tick whole and not
// negative, the strength above 0.
std::string_view take_gust(GameHostOptions& options, std::string_view text) {
  std::array<float, 5> values{};
  if (!take_decimals(text, values) || values[0] < 0.0F || values[0] != std::floor(values[0]) ||
      values[4] <= 0.0F) {
    return "is not a whole tick, a direction and a strength above 0";
  }
  options.gust = values;
  return {};
}

// --secondary-reset TICK: a whole number.
std::string_view take_secondary_reset(GameHostOptions& options, std::string_view text) {
  std::uint64_t tick{};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), tick);
  if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) {
    return "is not a whole number";
  }
  options.secondary_reset = tick;
  return {};
}

// --fixed-exposure E: a finite number above 0, in any float notation.
std::string_view take_fixed_exposure(GameHostOptions& options, std::string_view text) {
  float value = 0.0F;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
      !std::isfinite(value) || value <= 0.0F) {
    return "is not a finite number above 0";
  }
  options.fixed_exposure = value;
  return {};
}

// A component list: all, none, or names of kLightComponentNames separated
// by commas, each at most once; the bit mask.
std::optional<std::uint32_t> component_mask(std::string_view text) {
  if (text == "all") {
    return kAllLightComponents;
  }
  if (text == "none") {
    return 0U;
  }
  std::uint32_t mask = 0;
  std::string_view rest = text;
  while (true) {
    const std::size_t comma = rest.find(',');
    const std::string_view name = rest.substr(0, comma);
    std::uint32_t bit = 0;
    while (bit < kLightComponentNames.size() && kLightComponentNames.at(bit) != name) {
      ++bit;
    }
    if (bit == kLightComponentNames.size() || (mask & (1U << bit)) != 0U) {
      return std::nullopt;
    }
    mask |= 1U << bit;
    if (comma == std::string_view::npos) {
      return mask;
    }
    rest = rest.substr(comma + 1U);
  }
}

template <std::optional<std::uint32_t> GameHostOptions::* Member>
std::string_view take_components(GameHostOptions& options, std::string_view text) {
  const std::optional<std::uint32_t> mask = component_mask(text);
  if (!mask) {
    return "is not all, none or distinct component names separated by commas";
  }
  options.*Member = mask;
  return {};
}
#endif // BW_CAPTURE_TRACE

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
  if (options.spawn) {
    return "--spawn and --place both place her";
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
    Row{"--place", "X,Y,Z,D", &take_place, "--stage"},
    Row{"--spawn", {}, &take_spawn, "--stage"},
    Row{"--clip", "ID", &take_id<&GameHostOptions::clip>, "--asset"},
#if BW_CAPTURE_TRACE
    Row{"--trace", "FILE", &take_file<&GameHostOptions::trace>, "--dump"},
    Row{"--trace-fixture", {}, &take_trace_fixture, "--trace"},
    Row{"--trace-view", "X,Y,Z,YAW,PITCH", &take_trace_view, "--trace"},
    Row{"--inspect", {}, &take_inspect, "--trace"},
    Row{"--start-gimmick", "TICK,SLOT", &take_start_gimmick, "--trace"},
    Row{"--secondary", "MODE", &take_secondary, "--trace"},
    Row{"--gust", "TICK,X,Y,Z,STRENGTH", &take_gust, "--trace"},
    Row{"--secondary-reset", "TICK", &take_secondary_reset, "--trace"},
    Row{"--surface", "DIR", &take_directory<&GameHostOptions::surface>, "--trace"},
    Row{"--surface-baseline", "DIR", &take_directory<&GameHostOptions::surface_baseline>,
        "--trace"},
    Row{"--replay", "FILE", &take_file<&GameHostOptions::replay>, "--trace"},
    Row{"--light-trace", "DIR", &take_directory<&GameHostOptions::light_trace>, "--dump"},
    Row{"--fixed-exposure", "E", &take_fixed_exposure, "--stage"},
    Row{"--light-components", "LIST", &take_components<&GameHostOptions::light_components>,
        "--stage"},
    Row{"--character-components", "LIST", &take_components<&GameHostOptions::character_components>,
        "--stage"},
#endif // BW_CAPTURE_TRACE
};

} // namespace

std::span<const OptionRow<GameHostOptions>> game_host_option_rows() noexcept { return kRows; }

GameHostParse parse_game_host_options(std::span<const std::string_view> arguments) {
  return parse_options(game_host_option_rows(), arguments);
}

std::string game_host_usage() { return usage_line("game_host", game_host_option_rows()); }

} // namespace bw::hosts

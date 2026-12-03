#ifndef BW_DEV_VIEWER_VIEWER_OPTIONS_HPP
#define BW_DEV_VIEWER_VIEWER_OPTIONS_HPP

#include "bw/hosts/option_table.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: dev_viewer's command line: its options and the
// table that parses them (bw/hosts/option_table.hpp, whose grammar, errors
// and usage line apply as stated there), in the form of
// bw/hosts/game_host_options.hpp. A new option is a member of ViewerOptions
// and a row of the table.
//
// The rows, in table order:
//   --seconds N       as game_host's: a finite, non-negative decimal; 0,
//                     the default, runs until Q, the window's close or the
//                     OS's quit (Escape releases the mouse and never ends
//                     the run; script.hpp, contract 5).
//   --fullscreen      a flag: the window starts in borderless fullscreen.
//   --shaders DIR     the Metal shader artifact directory; refused when
//                     empty; absent, resolved from the executable's
//                     location as game_host does.
//   --cache DIR       the converted-originals cache; refused when empty.
//   --overrides DIR   the local overrides directory; refused when empty.
//   --size WxH        the window's content area in points: two decimal
//                     integers joined by one 'x', both positive and at most
//                     kMaxWindowPoints; refused otherwise. Default 1280x720.
//   --asset ID        a mesh id to draw (content/asset_id.hpp); refused
//                     when it does not validate. Repeatable: each
//                     occurrence appends to `assets` in argument order.
//                     Needs --cache.
//   --dump FILE       the PNG the first frame and each press of P are
//                     written to; refused when empty. Needs --asset.
//   --script FILE     the input script (bw/dev_viewer/script.hpp)
//                     applied one command per frame; refused when empty.
//                     Needs --asset.
//                     Locomotion at the start (script.hpp, contract 9): a
//                     run with --script starts with locomotion off, the
//                     base layer the manual animation commands' alone, so
//                     a script of play, turn and advance runs as it did,
//                     until its `locomotion on`. A run without --script
//                     starts with locomotion on when the game's locomotion
//                     accepts the first asset (its setup check passes) and
//                     off otherwise; the window's title says which, and why
//                     when off.
//   --grid N          a decimal integer from 1 to kMaxViewerGrid;
//                     refused otherwise. Default 1. Needs --asset. The
//                     preview draws its one character once: a value above
//                     1 passes this parse and is then refused when the
//                     viewer composes the scene, with a line naming it.
//   --fixed-step S    as game_host's: S a finite decimal number above 0,
//                     spelled by the whole argument; every frame's real
//                     delta, which the preview's world takes under its
//                     playback controls (bw/world/world.hpp, contract 9),
//                     the held keys' time and the chain's time step, is S
//                     seconds, scripted or not, in place of the script's
//                     kScriptFrameSeconds or the clock, and the step a
//                     `command preview.step` admits. Refused otherwise.
//                     Needs --asset.
//   --trace FILE      BW_CAPTURE_TRACE only (bw/hosts/game_host_options.hpp
//                     states the macro): the development trace of the
//                     script's trace commands (script.hpp, contract 7) is
//                     written to FILE when the run ends; refused when
//                     empty. Needs --script. Without the macro the row,
//                     its member and the trace do not exist.
//   --secondary MODE  BW_CAPTURE_TRACE only: the secondary rigs simulated
//                     (on, the default) or not (off, the no-simulation
//                     baseline): off sets the simulation switch
//                     (p.RigidBodyNode.EnableSimulation) false before the
//                     first frame, so the rig is made and kept, sized as it
//                     is, but neither driven nor stepped, and the drawn pose
//                     is the animation alone until the switch is turned on
//                     (bw/world/secondary_rig.hpp, contract 6c). The
//                     character still moves, turns and teleports as the
//                     script says. Refused for another word. Needs --trace.
//   --replay FILE     BW_CAPTURE_TRACE only: the first scene's secondary
//                     rig's dense replay trace (bw_surface_probe,
//                     replay_trace.hpp) is written to FILE: a line at its
//                     attach, one a consumed step, one a reset; with
//                     --secondary off a clean line a tick. Needs --trace.
//   --surface DIR     BW_CAPTURE_TRACE only: each script dump frame's final
//                     vertices (bw_surface_probe, surface_probe.hpp) are
//                     written to DIR/<dump file's stem>.surface.bin. Needs
//                     --trace.
//   --surface-baseline DIR
//                     BW_CAPTURE_TRACE only: each script dump frame's final-surface
//                     probes against DIR/<dump file's stem>.surface.bin,
//                     the baseline a --surface run of the same assets and
//                     script wrote, go into the trace as `surfaces`, one
//                     {"screenshot", "asset", "surface"} per dump frame; a
//                     missing file or one of another size ends the run with
//                     exit 1 and a line naming it. Needs --trace.
// The executable requires at least one --asset; that is its check, after
// the parse, with the usage line and exit 2 like a table error, since a
// table row cannot state "at least once".
//
// Core guidelines read: I.1, Con.5 (a parse is a pure function of rows and
// arguments), E.27, F.20, ES.3 (the rows share game_host's loop).
namespace bw::dev_viewer {

inline constexpr std::uint32_t kMaxWindowPoints = 16384;
// rendering::kMaxModelGrid.
inline constexpr std::uint32_t kMaxViewerGrid = 64;

struct ViewerOptions {
  double seconds{};
  bool fullscreen{};
  std::filesystem::path shaders{};
  std::filesystem::path cache{};
  std::filesystem::path overrides{};
  std::uint32_t width{1280};
  std::uint32_t height{720};
  // In argument order; empty when --asset is absent.
  std::vector<std::string> assets{};
  // Empty when --dump is absent.
  std::filesystem::path dump{};
  // Empty when --script is absent.
  std::filesystem::path script{};
  std::uint32_t grid{1};
  // 0 when --fixed-step is absent.
  double fixed_step{};
#if BW_CAPTURE_TRACE
  // Empty when --trace is absent.
  std::filesystem::path trace{};
  // --secondary: false for off.
  bool secondary{true};
  // Empty when absent.
  std::filesystem::path surface{};
  std::filesystem::path surface_baseline{};
  std::filesystem::path replay{};
#endif // BW_CAPTURE_TRACE
};

using ViewerParse = hosts::OptionParse<ViewerOptions>;

// The rows above: fifteen with BW_CAPTURE_TRACE, else eleven. The span views
// static storage.
[[nodiscard]] std::span<const hosts::OptionRow<ViewerOptions>> viewer_option_rows() noexcept;

// parse_options over viewer_option_rows(): the arguments after the program
// name.
[[nodiscard]] ViewerParse parse_viewer_options(std::span<const std::string_view> arguments);

// usage_line("dev_viewer", viewer_option_rows()).
[[nodiscard]] std::string viewer_usage();

} // namespace bw::dev_viewer

#endif

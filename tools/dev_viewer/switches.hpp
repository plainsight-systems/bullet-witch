#ifndef BW_TOOLS_DEV_VIEWER_SWITCHES_HPP
#define BW_TOOLS_DEV_VIEWER_SWITCHES_HPP

#include "bw/development/console.hpp"
#include "bw/development/preview/scene.hpp"

#include <string>
#include <string_view>

// The preview's switches (bw/dev_viewer/script.hpp, contract 9) as console
// variables and commands in the viewer's registry
// (bw/development/console.hpp), private to the executable. The keys, a
// script's `set` and `command` lines and the reset all reach this one
// registry; the composition commits it once a preview frame, before that
// frame's controls are made, and hands the preview ordinary typed options
// and playback controls: no runtime owner reads a variable's name.
namespace bw::dev_viewer {

inline constexpr std::string_view kSwitchWind = "preview.wind";
inline constexpr std::string_view kSwitchGust = "preview.gust";
inline constexpr std::string_view kSwitchCarryPush = "p.RigidBodyNode.EnableComponentAcceleration";
inline constexpr std::string_view kSwitchSimulation = "p.RigidBodyNode.EnableSimulation";
inline constexpr std::string_view kSwitchGravityScale = "p.RigidBodyNode.GravityScale";
inline constexpr std::string_view kSwitchPause = "preview.pause";
inline constexpr std::string_view kSwitchTimeDilation = "preview.timeDilation";
inline constexpr std::string_view kCommandStep = "preview.step";
inline constexpr std::string_view kCommandReset = "preview.reset";
inline constexpr std::string_view kCommandGustRestart = "preview.gust.restart";

// What one commit asks of the composition, each at most once.
struct SwitchEffects {
  // The wind, carry push, simulation or gravity changed: the preview's
  // options are to be set again.
  bool options_changed{};
  // A gust is to start along the idle direction at strength 1, or the one
  // that lasts to be cancelled.
  bool gust_start{};
  bool gust_cancel{};
  // preview.step: admitted (paused), refused (running: StepRequiresPause)
  // or given twice (StepConflict).
  bool step{};
  bool step_refused{};
  bool step_conflict{};
  bool reset{};
};

class PreviewSwitches {
public:
  // Registers every variable and command of contract 9 at its default.
  explicit PreviewSwitches(development::ConsoleRegistry& registry);
  PreviewSwitches(const PreviewSwitches&) = delete;
  PreviewSwitches& operator=(const PreviewSwitches&) = delete;
  PreviewSwitches(PreviewSwitches&&) = delete;
  PreviewSwitches& operator=(PreviewSwitches&&) = delete;
  ~PreviewSwitches() = default;

  // The first registration that failed; ok when all registered.
  [[nodiscard]] development::ConsoleFailure failure() const;
  // The frame's command boundary: the registry committed, and what it asked.
  [[nodiscard]] SwitchEffects commit();

  [[nodiscard]] development::preview::PreviewOptions options() const;
  [[nodiscard]] bool paused() const noexcept { return pause_.value(); }
  [[nodiscard]] float dilation() const noexcept { return dilation_.value(); }
  [[nodiscard]] bool gust() const noexcept { return gust_.value(); }

  // The keys (script.hpp, contract 5): a toggle of a bool variable, and
  // the cycles of F5 (1, 0, 0.25, 0.5) and F8 (1, 0.25, 0.1), each queued
  // for the next commit.
  [[nodiscard]] development::ConsoleFailure toggle(std::string_view name);
  [[nodiscard]] development::ConsoleFailure cycle_gravity();
  [[nodiscard]] development::ConsoleFailure cycle_dilation();
  // The gust ended by itself: preview.gust is set back to false.
  void gust_ended();

  // The title's switch slot: `wind:on gust:off carryPush:on sim:on
  // gravity:1`.
  [[nodiscard]] std::string title_slot() const;
  // Every variable by name, as the members of one JSON object.
  [[nodiscard]] std::string json_members() const;

private:
  development::ConsoleRegistry* registry_;
  SwitchEffects effects_{};
  // A restart's own assignment of preview.gust to true starts nothing more.
  bool restarting_{};
  development::AutoConsoleVariable<bool> wind_;
  development::AutoConsoleVariable<bool> gust_;
  development::AutoConsoleVariable<bool> carry_push_;
  development::AutoConsoleVariable<bool> simulation_;
  development::AutoConsoleVariable<float> gravity_;
  development::AutoConsoleVariable<bool> pause_;
  development::AutoConsoleVariable<float> dilation_;
  development::AutoConsoleCommand step_;
  development::AutoConsoleCommand reset_;
  development::AutoConsoleCommand restart_;
};

// The registry's error by name, for a failure line.
[[nodiscard]] const char* console_error_name(development::ConsoleError error) noexcept;

// The shortest decimal of up to nine significant digits that rounds to
// the float, `0` for a zero; none when it does not fit.
[[nodiscard]] std::string shortest_float(float value);

} // namespace bw::dev_viewer

#endif

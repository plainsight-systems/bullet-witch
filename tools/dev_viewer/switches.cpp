// The preview's switches in the viewer's registry (switches.hpp).
#include "switches.hpp"

#include "bw/development/console.hpp"
#include "bw/development/preview/scene.hpp"

#include <array>
#include <charconv>
#include <cstddef>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace bw::dev_viewer {
namespace {

using development::ConsoleError;
using development::ConsoleFailure;
using development::ConsoleRange;
using development::ConsoleValue;

// The F5 and F8 cycles (script.hpp, contract 9): the entry after the
// current value, the first when the value is none of them.
template <std::size_t N> float next_in(const std::array<float, N>& cycle, float value) {
  for (std::size_t i = 0; i < N; ++i) {
    if (cycle[i] == value) {
      return cycle[(i + 1U) % N];
    }
  }
  return cycle[0];
}

const char* on_off(bool on) { return on ? "on" : "off"; }

} // namespace

// The registrations: name, default, help and range, as the source's
// scoped console variables declare them; the variables' names are the
// source's own where it has the switch.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:63-105
// (p.RigidBodyNode.EnableSimulation, EnableComponentAcceleration and GravityScale, default 1).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Private/AnimationEditorPreviewScene.cpp:1121-1129,1166-1197,
// 1213-1222 (the preview's wind source and its enable, and its gravity scale).
// The names preview.wind and preview.gust are this viewer's: the rigid body node has no wind
// switch. Departure: the source's preview gravity scale is multiplied by 4 into the world's
// gravity; here the node's multiplier of each body's authored gravity, default 1, is taken.
PreviewSwitches::PreviewSwitches(development::ConsoleRegistry& registry)
    : registry_(&registry),
      wind_(registry, kSwitchWind, true, "The game's wind reaches the secondary rig.", {},
            [this](bool) { effects_.options_changed = true; }),
      gust_(registry, kSwitchGust, false,
            "One gust of the game's wind along its idle direction at strength 1; false when it "
            "ends.",
            {},
            [this](bool on) {
              if (on && restarting_) {
                restarting_ = false;
                return;
              }
              (on ? effects_.gust_start : effects_.gust_cancel) = true;
            }),
      carry_push_(registry, kSwitchCarryPush, true,
                  "The secondary rig's space velocity and acceleration push.", {},
                  [this](bool) { effects_.options_changed = true; }),
      simulation_(registry, kSwitchSimulation, true, "The secondary rig simulated.", {},
                  [this](bool) { effects_.options_changed = true; }),
      gravity_(registry, kSwitchGravityScale, 1.0F,
               "Multiplies each secondary body's authored gravity.", ConsoleRange<float>{0.0F, {}},
               [this](float) { effects_.options_changed = true; }),
      pause_(registry, kSwitchPause, false, "Pauses the preview's simulation."),
      dilation_(registry, kSwitchTimeDilation, 1.0F,
                "Multiplies the running preview's real time step; above 0, at most 1.",
                ConsoleRange<float>{std::numeric_limits<float>::denorm_min(), 1.0F}),
      step_(registry, kCommandStep, "While paused, the next frame admits one simulation step.",
            [this] {
              if (!pause_.value()) {
                effects_.step_refused = true;
              } else if (effects_.step) {
                effects_.step_conflict = true;
              } else {
                effects_.step = true;
              }
            }),
      reset_(registry, kCommandReset,
             "The preview's reset: the character at its spawn, the camera reset and framed.",
             [this] {
               effects_.reset = true;
               // The reset cancels the gust (scene.hpp, contract 8: the wind
               // starts again).
               if (gust_.value()) {
                 static_cast<void>(registry_->set(kSwitchGust, ConsoleValue{false}));
               }
             }),
      restart_(registry, kCommandGustRestart, "Starts preview.gust's gust again.", [this] {
        effects_.gust_start = true;
        if (!gust_.value()) {
          restarting_ = true;
          static_cast<void>(registry_->set(kSwitchGust, ConsoleValue{true}));
        }
      }) {}

ConsoleFailure PreviewSwitches::failure() const {
  for (const ConsoleFailure* failed :
       {&wind_.failure(), &gust_.failure(), &carry_push_.failure(), &simulation_.failure(),
        &gravity_.failure(), &pause_.failure(), &dilation_.failure(), &step_.failure(),
        &reset_.failure(), &restart_.failure()}) {
    if (!failed->ok()) {
      return *failed;
    }
  }
  return {};
}

SwitchEffects PreviewSwitches::commit() {
  effects_ = SwitchEffects{};
  registry_->commit();
  return effects_;
}

development::preview::PreviewOptions PreviewSwitches::options() const {
  development::preview::PreviewOptions options{};
  options.wind = wind_.value();
  options.rig.simulation_enabled = simulation_.value();
  options.rig.gravity_scale = gravity_.value();
  options.rig.component_acceleration_enabled = carry_push_.value();
  return options;
}

ConsoleFailure PreviewSwitches::toggle(std::string_view name) {
  const std::optional<ConsoleValue> value = registry_->value(name);
  const bool* on = value.has_value() ? std::get_if<bool>(&*value) : nullptr;
  if (on == nullptr) {
    return ConsoleFailure{ConsoleError::WrongType, std::string(name)};
  }
  return registry_->set(name, ConsoleValue{!*on});
}

ConsoleFailure PreviewSwitches::cycle_gravity() {
  constexpr std::array<float, 4> kCycle{1.0F, 0.0F, 0.25F, 0.5F};
  return registry_->set(kSwitchGravityScale, ConsoleValue{next_in(kCycle, gravity_.value())});
}

ConsoleFailure PreviewSwitches::cycle_dilation() {
  constexpr std::array<float, 3> kCycle{1.0F, 0.25F, 0.1F};
  return registry_->set(kSwitchTimeDilation, ConsoleValue{next_in(kCycle, dilation_.value())});
}

void PreviewSwitches::gust_ended() {
  if (gust_.value()) {
    static_cast<void>(registry_->set(kSwitchGust, ConsoleValue{false}));
  }
}

std::string PreviewSwitches::title_slot() const {
  return std::string("wind:") + on_off(wind_.value()) + " gust:" + on_off(gust_.value()) +
         " carryPush:" + on_off(carry_push_.value()) + " sim:" + on_off(simulation_.value()) +
         " gravity:" + shortest_float(gravity_.value());
}

std::string PreviewSwitches::json_members() const {
  const auto flag = [](bool on) { return std::string(on ? "true" : "false"); };
  const auto member = [](std::string_view name, const std::string& value) {
    return "\"" + std::string(name) + "\": " + value;
  };
  return member(kSwitchWind, flag(wind_.value())) + ", " +
         member(kSwitchGust, flag(gust_.value())) + ", " +
         member(kSwitchCarryPush, flag(carry_push_.value())) + ", " +
         member(kSwitchSimulation, flag(simulation_.value())) + ", " +
         member(kSwitchGravityScale, shortest_float(gravity_.value())) + ", " +
         member(kSwitchPause, flag(pause_.value())) + ", " +
         member(kSwitchTimeDilation, shortest_float(dilation_.value()));
}

const char* console_error_name(ConsoleError error) noexcept {
  switch (error) {
  case ConsoleError::None:
    return "None";
  case ConsoleError::InvalidName:
    return "InvalidName";
  case ConsoleError::DuplicateName:
    return "DuplicateName";
  case ConsoleError::UnknownName:
    return "UnknownName";
  case ConsoleError::WrongKind:
    return "WrongKind";
  case ConsoleError::WrongType:
    return "WrongType";
  case ConsoleError::OutOfRange:
    return "OutOfRange";
  case ConsoleError::NotFinite:
    return "NotFinite";
  case ConsoleError::InvalidValue:
    return "InvalidValue";
  }
  return "unknown";
}

// Any float fits the buffer in the shortest form; to_chars is
// locale-independent.
std::string shortest_float(float value) {
  std::array<char, 64> buffer{};
  const float written = value == 0.0F ? 0.0F : value;
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), written);
  return error == std::errc{} ? std::string(buffer.data(), end) : std::string("?");
}

} // namespace bw::dev_viewer

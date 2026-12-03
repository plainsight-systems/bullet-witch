// Unit test: the console variable registry (bw/development/console.hpp).
#include "bw/development/console.hpp"

#include "bw/testing/harness.hpp"

#include <array>
#include <cstddef>
#include <limits>
#include <string>

namespace {

using bw::development::ConsoleError;
using bw::development::ConsoleFailure;
using bw::development::ConsoleValue;
using bw::testing::require;

// (console.hpp, contracts 4 and 5): an edit is checked when made and a
// refused one queues nothing; accepted edits are visible only at commit,
// the later over the earlier with one notification; a command runs once.
void registry_admission() {
  const auto registry = bw::development::ConsoleRegistry::create();
  int changes = 0;
  int runs = 0;
  const bw::development::AutoConsoleVariable<float> scale{
      *registry, "a.scale", 1.0F, "", {0.0F, 1.0F}, [&changes](float) { ++changes; }};
  const bw::development::AutoConsoleVariable<bool> flag{*registry, "a.flag", true, ""};
  const bw::development::AutoConsoleCommand step{*registry, "a.step", "", [&runs] { ++runs; }};
  struct Row {
    ConsoleFailure got;
    ConsoleError error{};
  };
  const std::array rows{
      Row{registry->set_text("a.scale", "0.25"), ConsoleError::None},
      Row{registry->set_text("a.scale", "5e-1"), ConsoleError::None},
      Row{registry->set_text("a.flag", "0"), ConsoleError::None},
      Row{registry->command("a.step"), ConsoleError::None},
      Row{registry->set_text("a.none", "1"), ConsoleError::UnknownName},
      Row{registry->set("a.step", ConsoleValue{true}), ConsoleError::WrongKind},
      Row{registry->set("a.scale", ConsoleValue{true}), ConsoleError::WrongType},
      Row{registry->set("a.scale", ConsoleValue{2.0F}), ConsoleError::OutOfRange},
      Row{registry->set("a.scale", ConsoleValue{std::numeric_limits<float>::quiet_NaN()}),
          ConsoleError::NotFinite},
      Row{registry->set_text("a.scale", "0.75x"), ConsoleError::InvalidValue},
  };
  for (std::size_t i = 0; i < rows.size(); ++i) {
    require(rows[i].got.error == rows[i].error, i,
            "error " + std::to_string(static_cast<unsigned>(rows[i].got.error)));
  }
  require(scale.value() == 1.0F && flag.value() && runs == 0, "nothing is visible before commit");
  registry->commit();
  require(scale.value() == 0.5F && !flag.value() && changes == 1 && runs == 1,
          "the later assignment, one notification, one run; no refused edit");
  registry->commit();
  require(changes == 1 && runs == 1, "a command never runs at a later commit");
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{Scenario{"registry_admission", &registry_admission}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

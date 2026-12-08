// Unit test: the world's tick, errors, clocks and publication
// (bw/world/world.hpp, bw/world/clocks.hpp), one table-driven scenario per
// invariant.
#include "bw/world/world.hpp"

#include "bw/camera/evaluator.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/testing/harness.hpp"
#include "bw/world/clocks.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using bw::testing::require;
using bw::world::Stage;
using bw::world::WorldError;

struct Call {
  std::string_view name;
  Stage stage;
  [[nodiscard]] friend bool operator==(const Call&, const Call&) = default;
};

// A tick function that writes its name and stage to a shared log.
class Recorder final : public bw::world::TickFunction {
public:
  Recorder(std::string_view name, std::vector<Call>& log) : name_(name), log_(&log) {}
  void tick(const bw::world::TickContext& context) override {
    log_->push_back(Call{name_, context.stage});
  }

private:
  std::string_view name_;
  std::vector<Call>* log_;
};

// (world.hpp, contracts 3 and 4): stages in order; one stage in
// registration order; a prerequisite in a later stage demotes its
// dependent there, after it; a disabled prerequisite is ignored and a
// disabled function not called; a cycle runs both once and reports one
// entry naming both.
void tick_order() {
  struct Row {
    std::string_view name;
    Stage stage;
    // Index of the prerequisite row, or -1.
    int prerequisite;
    bool enabled;
  };
  constexpr std::array rows{
      Row{"late", Stage::Late, -1, true},
      Row{"first", Stage::BeforeSimulation, -1, true},
      Row{"second", Stage::BeforeSimulation, -1, true},
      Row{"during", Stage::DuringSimulation, -1, true},
      Row{"demoted", Stage::BeforeSimulation, 3, true},
      Row{"disabled", Stage::BeforeSimulation, -1, false},
      Row{"after_disabled", Stage::BeforeSimulation, 5, true},
      Row{"cycle_a", Stage::SimulationEnd, 8, true},
      Row{"cycle_b", Stage::SimulationEnd, 7, true},
  };
  std::vector<Call> log;
  std::vector<std::unique_ptr<Recorder>> recorders;
  std::vector<bw::world::TickFunctionId> ids;
  const std::unique_ptr<bw::world::World> world = bw::world::World::create({});
  for (const Row& row : rows) {
    recorders.push_back(std::make_unique<Recorder>(row.name, log));
    const bw::world::TickFunctionResult registered =
        world->register_tick_function(row.name, row.stage, *recorders.back());
    require(registered.ok(), "registers " + std::string(row.name));
    ids.push_back(registered.id);
  }
  for (std::size_t index = 0; index < rows.size(); ++index) {
    if (rows[index].prerequisite >= 0) {
      require(world->add_prerequisite(ids[index],
                                      ids[static_cast<std::size_t>(rows[index].prerequisite)]) ==
                  WorldError::None,
              index, "the prerequisite is added");
    }
    if (!rows[index].enabled) {
      require(world->set_enabled(ids[index], false) == WorldError::None, index, "disabled");
    }
  }
  const bw::world::TickReport report = world->tick(0.0);
  // The two functions of the cycle run once each in SimulationEnd; which
  // runs first is not promised.
  const Call cycle_a{"cycle_a", Stage::SimulationEnd};
  const Call cycle_b{"cycle_b", Stage::SimulationEnd};
  const bool cycle_once = log.size() == 8U && ((log[5] == cycle_a && log[6] == cycle_b) ||
                                               (log[5] == cycle_b && log[6] == cycle_a));
  if (cycle_once) {
    log.erase(log.begin() + 5, log.begin() + 7);
  }
  const std::vector<Call> expected{
      {"first", Stage::BeforeSimulation},          {"second", Stage::BeforeSimulation},
      {"after_disabled", Stage::BeforeSimulation}, {"during", Stage::DuringSimulation},
      {"demoted", Stage::DuringSimulation},        {"late", Stage::Late},
  };
  require(cycle_once && log == expected,
          "the calls are in stage order, then by prerequisite and registration");
  require(report.cycles.size() == 1U, "one cycle is reported");
  const bw::world::PrerequisiteCycle& cycle = report.cycles[0];
  require((cycle.function == "cycle_a" && cycle.prerequisite == "cycle_b") ||
              (cycle.function == "cycle_b" && cycle.prerequisite == "cycle_a"),
          "the report names both functions of the cycle");
}

// A tick function that tries to register another from inside the tick.
class Registrar final : public bw::world::TickFunction {
public:
  explicit Registrar(bw::world::World& world) : world_(&world) {}
  void tick(const bw::world::TickContext& /*context*/) override {
    error = world_->register_tick_function("inner", Stage::Late, *this).error;
  }
  WorldError error{WorldError::None};

private:
  bw::world::World* world_;
};

// (world.hpp, WorldError): one row per name, each breaking one rule.
void errors() {
  std::vector<Call> log;
  Recorder recorder("recorder", log);
  std::array<WorldError, 6> got{};
  {
    bw::world::WorldDescription description{};
    description.max_objects = 1;
    const auto world = bw::world::World::create(description);
    static_cast<void>(world->create_object({}));
    got[0] = world->create_object({}).error;
  }
  {
    bw::world::WorldDescription description{};
    description.max_tick_functions = 1;
    const auto world = bw::world::World::create(description);
    static_cast<void>(world->register_tick_function("one", Stage::Late, recorder));
    got[1] = world->register_tick_function("two", Stage::Late, recorder).error;
  }
  {
    bw::world::WorldDescription description{};
    description.max_prerequisites = 0;
    const auto world = bw::world::World::create(description);
    const auto one = world->register_tick_function("one", Stage::Late, recorder).id;
    const auto two = world->register_tick_function("two", Stage::Late, recorder).id;
    got[2] = world->add_prerequisite(one, two);
  }
  {
    const auto world = bw::world::World::create({});
    const auto one = world->register_tick_function("one", Stage::Late, recorder).id;
    got[3] = world->add_prerequisite(one, bw::world::TickFunctionId{7});
  }
  {
    const auto world = bw::world::World::create({});
    const auto evaluator = bw::camera::Evaluator::create({});
    got[4] = world->set_camera(*evaluator, bw::world::ObjectId{3});
  }
  {
    const auto world = bw::world::World::create({});
    Registrar registrar(*world);
    static_cast<void>(world->register_tick_function("registrar", Stage::Late, registrar));
    static_cast<void>(world->tick(0.0));
    got[5] = registrar.error;
  }
  constexpr std::array expected{WorldError::ObjectsFull,       WorldError::FunctionsFull,
                                WorldError::PrerequisitesFull, WorldError::UnknownFunction,
                                WorldError::UnknownObject,     WorldError::TickInProgress};
  for (std::size_t row = 0; row < expected.size(); ++row) {
    require(got[row] == expected[row], row, "the error named");
  }
}

// (clocks.hpp, contract 1; world.hpp, contract 6): each clock advances by
// the step and holds the last step; the publication holds the objects in
// creation order, as created before the first tick; with no camera set the
// published camera is not valid.
void clocks_and_publication() {
  const auto world = bw::world::World::create({});
  bw::world::Transform moved{};
  moved.location = bw::math::Vector3f{1.0F, 2.0F, 3.0F};
  const auto first = world->create_object({}).id;
  const auto second = world->create_object(moved).id;
  for (const bool ticked : {false, true}) {
    const bw::world::Publication published = world->publication();
    require(published.objects.size() == 2U && published.objects[0].id == first &&
                published.objects[1].id == second &&
                published.objects[1].transform.location == moved.location,
            ticked ? "published after a tick" : "published before the first tick");
    require(!published.camera_valid, "no camera is valid with none set");
    static_cast<void>(world->tick(0.25));
  }
  static_cast<void>(world->tick(0.5));
  const bw::world::Clocks& clocks = world->clocks();
  require(clocks.world == 1.0 && clocks.unpaused == 1.0 && clocks.real == 1.0 &&
              clocks.audio == 1.0 && clocks.step == 0.5,
          "every clock advanced by each step and the step is the last");
}

// A movement part that moves its object one metre along +x a tick.
class Mover final : public bw::world::MovementFunction {
public:
  bw::world::Transform move(const bw::world::TickContext& /*context*/,
                            const bw::world::Transform& current) override {
    bw::world::Transform next = current;
    next.location = current.location + bw::math::Vector3f{1.0F, 0.0F, 0.0F};
    return next;
  }
};

// (world.hpp, contract 8): the transform a movement part returns is the
// object's, read and published, and another object is untouched; a
// movement for an object the world did not make is UnknownObject.
void movement() {
  const auto world = bw::world::World::create({});
  const auto moved = world->create_object({}).id;
  const auto still = world->create_object({}).id;
  Mover mover;
  require(world->register_movement("mover", Stage::BeforeSimulation, moved, mover).ok(),
          "the movement is registered");
  require(world->register_movement("mover", Stage::BeforeSimulation, bw::world::ObjectId{9}, mover)
                  .error == WorldError::UnknownObject,
          "an unknown object is named");
  static_cast<void>(world->tick(0.1));
  static_cast<void>(world->tick(0.1));
  const bw::world::Publication published = world->publication();
  require(world->transform(moved).location == bw::math::Vector3f{2.0F, 0.0F, 0.0F} &&
              published.objects[0].transform.location == bw::math::Vector3f{2.0F, 0.0F, 0.0F} &&
              world->transform(still).location == bw::math::Vector3f{0.0F, 0.0F, 0.0F},
          "the world writes what the movement returns");
}

// A participant and a camera director keeping the steps they are called with.
struct Viewer final : bw::world::TickFunction, bw::camera::Director {
  void tick(const bw::world::TickContext& c) override { ticks.push_back(c.clocks.step); }
  std::size_t run(double step, std::span<bw::camera::RigRequest> /*out*/) override {
    last = step;
    return 0;
  }
  double last{};
  std::vector<double> ticks;
};

// (world.hpp, contract 9; clocks.hpp, contract 3), r = 0.5: per row, the admitted and camera
// steps, the world, unpaused, audio and real clocks, the participant's last step and its calls.
void controlled_frames() {
  using Row = std::pair<bw::world::PlaybackControls, std::array<double, 8>>;
  const std::array rows{
      Row{{false, 1.0, 0.0}, {0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 0.5, 1.0}},
      Row{{false, 0.25, 0.0}, {0.125, 0.125, 0.625, 0.625, 1.0, 1.0, 0.125, 1.0}},
      Row{{true, 0.25, 0.0}, {0.0, 0.5, 0.625, 0.75, 1.0, 1.5, 0.125, 0.0}},
      Row{{true, 0.25, 0.25}, {0.25, 0.25, 0.875, 0.875, 1.0, 2.0, 0.25, 1.0}},
      Row{{true, 0.25, 0.0}, {0.0, 0.5, 0.875, 1.0, 1.0, 2.5, 0.25, 0.0}},
  };
  Viewer viewer;
  const auto world = bw::world::World::create({});
  const auto evaluator = bw::camera::Evaluator::create({});
  evaluator->set_director(&viewer);
  static_cast<void>(world->set_camera(*evaluator, world->create_object({}).id));
  static_cast<void>(world->register_tick_function("participant", Stage::Late, viewer));
  for (std::size_t r = 0; r < rows.size(); ++r) {
    const std::size_t calls = viewer.ticks.size();
    const bw::world::FrameReport report = world->frame(0.5, rows[r].first);
    const bw::world::Clocks& c = world->clocks();
    const auto called = static_cast<double>(viewer.ticks.size() - calls);
    const std::array got{report.simulation_step, viewer.last, c.world, c.unpaused, c.audio, c.real,
                         viewer.ticks.back(),    called};
    require(report.ok() && report.simulated == (got[0] > 0.0) && got == rows[r].second, r,
            "the frame ran, viewed and advanced as its controls say");
  }
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"tick_order", &tick_order},
    Scenario{"errors", &errors},
    Scenario{"clocks_and_publication", &clocks_and_publication},
    Scenario{"movement", &movement},
    Scenario{"controlled_frames", &controlled_frames},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

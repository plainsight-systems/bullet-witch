// What exists at one moment and the order of one tick (bw/world/world.hpp).
#include "bw/world/world.hpp"

#include "bw/camera/evaluator.hpp"
#include "bw/world/clocks.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bw::world {

struct World::State {
  struct Function {
    std::string name{};
    Stage stage{Stage::BeforeSimulation};
    TickFunction* function{};
    bool enabled{true};
    // Contract 8: a movement part and its object, in place of `function`.
    MovementFunction* movement{};
    ObjectId object{};
  };
  struct Prerequisite {
    std::uint32_t later{};
    std::uint32_t earlier{};
  };
  // Where a function is in this tick's queueing walk.
  enum class Mark : std::uint8_t { Unvisited, Visiting, Queued };

  WorldDescription description{};
  Clocks clocks{};
  std::vector<PublishedObject> objects{};
  std::vector<Function> functions{};
  std::vector<Prerequisite> prerequisites{};
  camera::Evaluator* camera{};
  ObjectId camera_owner{};
  bool ticking{};
  // Whether a tick has ended: before it the publication follows
  // create_object.
  bool ticked{};
  // This tick's camera evaluation, published after the Late stage.
  camera::Pose evaluated_camera{};
  bool evaluated_valid{};
  bool evaluated_cut{};
  // This tick's queue, in the order the walk queued them, each function's
  // stage after its prerequisites, and the walk's marks.
  std::vector<std::uint32_t> queue{};
  std::vector<Stage> run_stage{};
  std::vector<Mark> marks{};
  std::vector<PrerequisiteCycle> cycles{};
  // The publication's storage.
  std::vector<PublishedObject> published{};
  camera::Pose published_camera{};
  bool camera_valid{};
  bool camera_cut{};

  // Unvisited prerequisites are queued first, recursively; one still on the walk would close a
  // cycle and is not used, with a report; a disabled one is ignored. The function runs in the
  // latest of its own stage and its prerequisites' stages.
  void queue_function(std::uint32_t index) {
    marks[index] = Mark::Visiting;
    Stage stage = functions[index].stage;
    for (const Prerequisite& prerequisite : prerequisites) {
      if (prerequisite.later != index || !functions[prerequisite.earlier].enabled) {
        continue;
      }
      const std::uint32_t earlier = prerequisite.earlier;
      if (marks[earlier] == Mark::Visiting) {
        cycles.push_back(PrerequisiteCycle{functions[index].name, functions[earlier].name});
        continue;
      }
      if (marks[earlier] == Mark::Unvisited) {
        queue_function(earlier);
      }
      stage = std::max(stage, run_stage[earlier]);
    }
    run_stage[index] = stage;
    marks[index] = Mark::Queued;
    queue.push_back(index);
  }

  void run_stage_functions(Stage stage) {
    TickContext context{};
    context.clocks = clocks;
    context.stage = stage;
    for (const std::uint32_t index : queue) {
      if (run_stage[index] != stage) {
        continue;
      }
      Function& function = functions[index];
      if (function.movement != nullptr) {
        Transform& transform = objects[function.object.value].transform;
        transform = function.movement->move(context, transform);
      } else {
        function.function->tick(context);
      }
    }
  }

  // Contract 6: the objects, then the camera this tick evaluated; the cut
  // flag stays set until cleared.
  void publish() {
    published.assign(objects.begin(), objects.end());
    published_camera = evaluated_camera;
    camera_valid = evaluated_valid;
    camera_cut = camera_cut || evaluated_cut;
  }

  // Contract 5: the owner's transform into the evaluator's context, then
  // one evaluation of `step`; no camera set evaluates nothing.
  camera::CameraError evaluate_camera(double step) {
    if (camera == nullptr) {
      return camera::CameraError::None;
    }
    camera::Context& context = camera->context();
    const Transform& owner = objects[camera_owner.value].transform;
    context.owner_location = owner.location;
    context.owner_rotation = owner.rotation;
    const camera::Evaluation& evaluation = camera->evaluate(step);
    evaluated_camera = evaluation.pose;
    evaluated_valid = evaluation.valid;
    evaluated_cut = evaluation.cut;
    return evaluation.error;
  }

  // Contract 3 after the clocks advanced: queue, the stages with the camera
  // before Late, the publication.
  TickReport run_tick(double step) {
    queue.clear();
    cycles.clear();
    camera::CameraError camera_error = camera::CameraError::None;
    std::fill(marks.begin(), marks.end(), Mark::Unvisited);
    for (std::uint32_t index = 0; index < functions.size(); ++index) {
      if (functions[index].enabled && marks[index] == Mark::Unvisited) {
        queue_function(index);
      }
    }
    for (std::uint32_t stage = 0; stage < kStageCount; ++stage) {
      const auto current = static_cast<Stage>(stage);
      if (current == Stage::Late) {
        camera_error = evaluate_camera(step);
      }
      run_stage_functions(current);
    }
    publish();
    ticked = true;
    return TickReport{std::span<const PrerequisiteCycle>(cycles), camera_error};
  }
};

World::World() : state_(std::make_unique<State>()) {}
World::~World() = default;

std::unique_ptr<World> World::create(const WorldDescription& description) {
  std::unique_ptr<World> world(new World());
  State& state = *world->state_;
  state.description = description;
  state.objects.reserve(description.max_objects);
  state.published.reserve(description.max_objects);
  state.functions.reserve(description.max_tick_functions);
  state.queue.reserve(description.max_tick_functions);
  state.run_stage.reserve(description.max_tick_functions);
  state.marks.reserve(description.max_tick_functions);
  state.prerequisites.reserve(description.max_prerequisites);
  // At most one report per prerequisite.
  state.cycles.reserve(description.max_prerequisites);
  return world;
}

std::string_view world_error_name(WorldError error) noexcept {
  switch (error) {
  case WorldError::None:
    return "None";
  case WorldError::ObjectsFull:
    return "ObjectsFull";
  case WorldError::FunctionsFull:
    return "FunctionsFull";
  case WorldError::PrerequisitesFull:
    return "PrerequisitesFull";
  case WorldError::UnknownFunction:
    return "UnknownFunction";
  case WorldError::UnknownObject:
    return "UnknownObject";
  case WorldError::TickInProgress:
    return "TickInProgress";
  case WorldError::ControlsInvalid:
    return "ControlsInvalid";
  case WorldError::StepRequiresPause:
    return "StepRequiresPause";
  }
  return "unnamed";
}

ObjectResult World::create_object(const Transform& transform) {
  State& state = *state_;
  if (state.ticking) {
    return ObjectResult{ObjectId{}, WorldError::TickInProgress};
  }
  if (state.objects.size() >= state.description.max_objects) {
    return ObjectResult{ObjectId{}, WorldError::ObjectsFull};
  }
  const ObjectId id{static_cast<std::uint32_t>(state.objects.size())};
  state.objects.push_back(PublishedObject{id, transform});
  // Before the first tick the publication holds the objects as created;
  // after it, an object appears at the end of the next tick (contract 6).
  if (!state.ticked) {
    state.published.push_back(PublishedObject{id, transform});
  }
  return ObjectResult{id, WorldError::None};
}

const Transform& World::transform(ObjectId id) const noexcept {
  return state_->objects[id.value].transform;
}

// Contract 1: the object is put at the place at once, with nothing swept;
// the publication takes it with the next one, as it takes a movement's.
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/Actor.cpp:5057
// Omitted: the source's teleport search for a free spot (Actor.cpp:763-800); no caller asks
// the world to find one.
WorldError World::teleport(ObjectId id, const Transform& transform) {
  State& state = *state_;
  if (state.ticking) {
    return WorldError::TickInProgress;
  }
  if (id.value >= state.objects.size()) {
    return WorldError::UnknownObject;
  }
  state.objects[id.value].transform = transform;
  return WorldError::None;
}

TickFunctionResult World::register_tick_function(std::string_view name, Stage stage,
                                                 TickFunction& function) {
  State& state = *state_;
  if (state.ticking) {
    return TickFunctionResult{TickFunctionId{}, WorldError::TickInProgress};
  }
  if (state.functions.size() >= state.description.max_tick_functions) {
    return TickFunctionResult{TickFunctionId{}, WorldError::FunctionsFull};
  }
  const TickFunctionId id{static_cast<std::uint32_t>(state.functions.size())};
  state.functions.push_back(State::Function{std::string(name), stage, &function, true});
  state.run_stage.push_back(stage);
  state.marks.push_back(State::Mark::Unvisited);
  return TickFunctionResult{id, WorldError::None};
}

TickFunctionResult World::register_movement(std::string_view name, Stage stage, ObjectId object,
                                            MovementFunction& movement) {
  State& state = *state_;
  if (state.ticking) {
    return TickFunctionResult{TickFunctionId{}, WorldError::TickInProgress};
  }
  if (object.value >= state.objects.size()) {
    return TickFunctionResult{TickFunctionId{}, WorldError::UnknownObject};
  }
  if (state.functions.size() >= state.description.max_tick_functions) {
    return TickFunctionResult{TickFunctionId{}, WorldError::FunctionsFull};
  }
  const TickFunctionId id{static_cast<std::uint32_t>(state.functions.size())};
  State::Function function{std::string(name), stage, nullptr, true};
  function.movement = &movement;
  function.object = object;
  state.functions.push_back(std::move(function));
  state.run_stage.push_back(stage);
  state.marks.push_back(State::Mark::Unvisited);
  return TickFunctionResult{id, WorldError::None};
}

WorldError World::add_prerequisite(TickFunctionId later_function, TickFunctionId earlier_function) {
  State& state = *state_;
  if (state.ticking) {
    return WorldError::TickInProgress;
  }
  if (later_function.value >= state.functions.size() ||
      earlier_function.value >= state.functions.size()) {
    return WorldError::UnknownFunction;
  }
  if (state.prerequisites.size() >= state.description.max_prerequisites) {
    return WorldError::PrerequisitesFull;
  }
  state.prerequisites.push_back(State::Prerequisite{later_function.value, earlier_function.value});
  return WorldError::None;
}

WorldError World::set_enabled(TickFunctionId function, bool enabled) {
  State& state = *state_;
  if (state.ticking) {
    return WorldError::TickInProgress;
  }
  if (function.value >= state.functions.size()) {
    return WorldError::UnknownFunction;
  }
  state.functions[function.value].enabled = enabled;
  return WorldError::None;
}

WorldError World::set_camera(camera::Evaluator& evaluator, ObjectId owner) {
  State& state = *state_;
  if (owner.value >= state.objects.size()) {
    return WorldError::UnknownObject;
  }
  state.camera = &evaluator;
  state.camera_owner = owner;
  return WorldError::None;
}

TickReport World::tick(double step) { return frame(step, PlaybackControls{}).tick; }

FrameReport World::frame(double real_delta, const PlaybackControls& controls) {
  // Contract 9.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Private/LevelTick.cpp:1583-1611, 1650-1656, 1782-1785, 1843-1847
  State& state = *state_;
  FrameReport report{};
  if (state.ticking) {
    report.error = WorldError::TickInProgress;
    return report;
  }
  const double dilation = controls.dilation;
  const bool valid = std::isfinite(real_delta) && real_delta >= 0.0 && std::isfinite(dilation) &&
                     dilation > 0.0 && dilation <= 1.0 && std::isfinite(controls.step) &&
                     controls.step >= 0.0;
  if (!valid) {
    report.error = WorldError::ControlsInvalid;
    return report;
  }
  if (controls.step > 0.0 && !controls.paused) {
    report.error = WorldError::StepRequiresPause;
    return report;
  }
  state.ticking = true;
  // clocks.hpp, contract 3.
  const double dilated = real_delta * dilation;
  Clocks& clocks = state.clocks;
  clocks.real += real_delta;
  clocks.unpaused += dilated;
  if (!controls.paused) {
    clocks.audio += real_delta;
    clocks.world += dilated;
    clocks.step = dilated;
  } else {
    clocks.world += controls.step;
    clocks.step = controls.step;
  }
  if (!controls.paused || controls.step > 0.0) {
    report.tick = state.run_tick(clocks.step);
    report.simulated = true;
    report.simulation_step = clocks.step;
  } else {
    // A paused frame: no tick function, the camera live on the real delta,
    // the publication made again.
    // Differs: the source's paused camera update (LevelTick.cpp:1843-1847) passes the dilated
    // delta; contract 9 gives the camera the real delta so inspection does not slow with the
    // dilation.
    state.cycles.clear();
    report.tick =
        TickReport{std::span<const PrerequisiteCycle>(), state.evaluate_camera(real_delta)};
    state.publish();
    state.ticked = true;
  }
  state.ticking = false;
  return report;
}

const Clocks& World::clocks() const noexcept { return state_->clocks; }

Publication World::publication() const noexcept {
  const State& state = *state_;
  return Publication{std::span<const PublishedObject>(state.published), state.published_camera,
                     state.camera_valid, state.camera_cut};
}

void World::clear_camera_cut() noexcept { state_->camera_cut = false; }

} // namespace bw::world

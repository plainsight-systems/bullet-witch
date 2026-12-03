#ifndef BW_WORLD_WORLD_HPP
#define BW_WORLD_WORLD_HPP

#include "bw/camera/evaluator.hpp"
#include "bw/camera/pose.hpp"
#include "bw/world/clocks.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>

// Responsibility: what exists at one moment and the order in which one
// tick changes it (docs/architecture/world.md). The world owns every
// object's transform and lifetime, advances its clocks by the step it is
// handed, runs the registered tick functions in stages, updates the camera
// after them, and publishes what the renderer reads. It holds no game
// rule and no renderer: a run with nothing drawing runs the same tick
// (invariant 16).
//
// Contract.
//   1. Objects. create_object(transform) makes an object with that
//      transform; ObjectsFull when the description's capacity is used;
//      TickInProgress, and nothing made, when called from inside tick().
//      transform(id) reads it. A movement part moves its object through
//      contract 8; teleport(id, transform), between frames, puts the object
//      at `transform` at once, with nothing swept, and the next publication
//      (6), a paused frame's included, holds it; UnknownObject for an
//      object the world did not make, TickInProgress, and nothing moved,
//      from inside tick(). Precondition: the rotation is a unit quaternion
//      and the location finite. Nothing else outside the world writes a
//      transform.
//   2. Tick functions. register_tick_function(name, stage, function)
//      registers `function` (observed, tick_function.hpp contract 3) to
//      run in `stage`, enabled; FunctionsFull at capacity. The name is
//      copied and is what a cycle report says.
//      add_prerequisite(function, prerequisite) makes `prerequisite`
//      finish before `function` starts; UnknownFunction for an id the
//      world did not give, PrerequisitesFull at capacity.
//      set_enabled(function, enabled) takes it out of or back into the
//      next tick's queue. register_tick_function, add_prerequisite,
//      set_enabled and create_object return TickInProgress, and change
//      nothing, when called from inside tick().
//   3. tick(step), in this order: the clocks advance by `step`
//      (clocks.hpp); every enabled tick function is queued, before any
//      stage runs; the stages run in order, each to its end before the
//      next starts; the camera is updated (contract 5); the Late stage
//      runs; the publication is made (contract 6). Precondition: step is
//      finite and not negative, and tick is not called from inside tick.
//   4. Order. A function runs in the later of its own stage and the
//      stages its enabled prerequisites run in, never an earlier one, and
//      only after every enabled prerequisite has run. A disabled
//      prerequisite is ignored. Functions of one stage that no
//      prerequisite orders run in registration order. A prerequisite that
//      would close a cycle is not used: the function runs as if it did
//      not name it, and the tick's report holds one entry naming both
//      functions. So the same steps, registrations and inputs in the same
//      order give the same calls in the same order (invariant 2).
//   5. The camera. set_camera(evaluator, owner) names the camera the
//      world updates and the object it is evaluated for; the evaluator is
//      observed. Each tick, after the AfterSimulation stage and before the
//      Late stage, the world writes the owner's location and rotation
//      into the evaluator's context and calls evaluator.evaluate(step)
//      (bw/camera/evaluator.hpp). UnknownObject for an owner the world
//      did not make. With no camera set the published camera is not
//      valid.
//   6. Publication. publication() is what the consumers read, as of the
//      end of the last tick: every object's id and transform, in creation
//      order; the camera's pose and whether it is valid; and the camera
//      cut flag. The cut flag is set when a tick's evaluation reports a
//      cut and stays set until clear_camera_cut(), which the host calls
//      after the frame that used it is drawn, or after reading it when
//      nothing draws. Before the first tick the publication holds the
//      objects as created and no valid camera.
//   7. Failures are WorldError by name; no call falls back. A world is
//      created into a unique_ptr and is neither copied nor moved.
//   8. Movement. register_movement(name, stage, object, movement)
//      registers `movement` (observed, tick_function.hpp's
//      MovementFunction) for `object` as a tick function of `stage`: when
//      it runs, in its place in the order of contract 4, the world calls
//      movement.move(context, the object's transform) and makes the
//      returned transform the object's. Its id is a TickFunctionId, for
//      add_prerequisite and set_enabled. UnknownObject for an object the
//      world did not make; FunctionsFull at capacity; TickInProgress, and
//      nothing registered, from inside tick(). Precondition: the returned
//      rotation is a unit quaternion and the location finite.
//   9. Playback. frame(real_delta, controls) is one presented frame under
//      the world's pause, time dilation and one-step controls; tick(step)
//      is frame(step, {}) with every control at its default (running,
//      dilation 1, no step), so a caller of tick sees no change. With r
//      the real delta and d the dilation, in each case the clocks advance
//      (clocks.hpp, contract 3) and then:
//        Running (not paused, no step): one tick of r * d as contract 3,
//          every enabled tick function called with clocks.step r * d; its
//          clock advance is the one above, not made twice.
//        Paused, no step: no tick function runs and nothing is queued;
//          the camera is updated as contract 5 states but evaluated with
//          r (camera and inspection stay live while the simulation
//          stands); the publication is made again (contract 6) with the
//          objects' transforms unchanged. clocks.step is 0. No tick
//          function is called with a step of 0.
//        Paused with a step of quantum q: one tick of q as contract 3
//          (the clock advance again the one above), the world stays paused
//          afterwards. The quantum is the step's
//          own, independent of d.
//      The report says whether a simulation tick ran and the step it ran
//      with (`simulation_step`, 0 when none ran), and carries that tick's
//      TickReport (empty cycles and the camera's error when none ran).
//      Failures, each changing nothing: ControlsInvalid when real_delta is
//      not finite or is negative, d is not finite or not in (0, 1], or the
//      step is not finite or is negative; StepRequiresPause for a step
//      above 0 while not paused (a step never pauses the world nor runs a
//      second tick); TickInProgress from inside tick() or frame(). The
//      controls are the caller's each frame: the world keeps no pause or
//      dilation state of its own between frames.
//
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/LevelTick.cpp:1583-1611
// (UWorld::Tick: real and audio seconds take the undilated delta, audio not while paused;
// the delta is multiplied by the time dilation; unpaused seconds take the dilated delta;
// time seconds only while not paused), 1650-1656 (the actor tick groups skipped while paused),
// 1782-1785 (a paused frame runs the pause frame instead), 1843-1847 (the camera managers
// updated during a paused frame when the world ticks fully while paused).
// Omitted: FixupDeltaSeconds's clamp of the delta (1599; the host's step is already the
// frame's, and a script's is fixed), the per-level and network pause sources, and the
// photography-only paused camera update (1849-1851): the preview's camera is always live
// while paused, as a world that performs a full tick while paused has it. The one-step
// control is ours: the world takes it as a tick of its own quantum, and audio does not
// advance (clocks.hpp, contract 3).
//
// Core guidelines read: I.11 and R.1 (created into a unique_ptr), R.3 and
// F.7 (tick functions and the evaluator are observed), E.27 (named
// errors), I.1 (the step is an argument; no clock is read). Performance
// guidelines read: MEM.9 (every table is sized at creation; a tick
// allocates nothing), EMB.2 (fixed capacities from the description).
namespace bw::world {

struct WorldDescription {
  std::uint32_t max_objects{16};
  std::uint32_t max_tick_functions{16};
  std::uint32_t max_prerequisites{32};
};

enum class WorldError : std::uint8_t {
  None,
  ObjectsFull,
  FunctionsFull,
  PrerequisitesFull,
  UnknownFunction,
  UnknownObject,
  TickInProgress,
  // Contract 9.
  ControlsInvalid,
  StepRequiresPause,
};

// The error's name, as its enumerator is spelled.
[[nodiscard]] std::string_view world_error_name(WorldError error) noexcept;

struct ObjectResult {
  ObjectId id{};
  WorldError error{WorldError::None};
  [[nodiscard]] bool ok() const noexcept { return error == WorldError::None; }
};

struct TickFunctionResult {
  TickFunctionId id{};
  WorldError error{WorldError::None};
  [[nodiscard]] bool ok() const noexcept { return error == WorldError::None; }
};

// A prerequisite that was not used because it would close a cycle; the
// names view the world's copies.
struct PrerequisiteCycle {
  std::string_view function{};
  std::string_view prerequisite{};
};

struct TickReport {
  std::span<const PrerequisiteCycle> cycles{};
  // The camera evaluation's error this tick (evaluator.hpp,
  // Evaluation::error).
  camera::CameraError camera_error{camera::CameraError::None};
};

// Contract 9: one frame's playback controls, the caller's each frame.
struct PlaybackControls {
  bool paused{};
  // Multiplies the real delta while running; finite, above 0, at most 1.
  double dilation{1.0};
  // Seconds of the one simulation tick a paused frame runs; 0 for none.
  double step{};
};

// Contract 9.
struct FrameReport {
  TickReport tick{};
  // Whether a simulation tick ran, and its step (0 when none ran).
  bool simulated{};
  double simulation_step{};
  WorldError error{WorldError::None};
  [[nodiscard]] bool ok() const noexcept { return error == WorldError::None; }
};

struct PublishedObject {
  ObjectId id{};
  Transform transform{};
};

struct Publication {
  std::span<const PublishedObject> objects{};
  camera::Pose camera{};
  bool camera_valid{};
  bool camera_cut{};
};

class World {
public:
  [[nodiscard]] static std::unique_ptr<World> create(const WorldDescription& description);
  World(const World&) = delete;
  World& operator=(const World&) = delete;
  ~World();

  [[nodiscard]] ObjectResult create_object(const Transform& transform);
  // Precondition: `id` is an object of this world.
  [[nodiscard]] const Transform& transform(ObjectId id) const noexcept;
  // Contract 1.
  [[nodiscard]] WorldError teleport(ObjectId id, const Transform& transform);

  [[nodiscard]] TickFunctionResult register_tick_function(std::string_view name, Stage stage,
                                                          TickFunction& function);
  // Contract 8.
  [[nodiscard]] TickFunctionResult register_movement(std::string_view name, Stage stage,
                                                     ObjectId object, MovementFunction& movement);
  // `earlier_function` is the prerequisite of `later_function`.
  [[nodiscard]] WorldError add_prerequisite(TickFunctionId later_function,
                                            TickFunctionId earlier_function);
  [[nodiscard]] WorldError set_enabled(TickFunctionId function, bool enabled);

  [[nodiscard]] WorldError set_camera(camera::Evaluator& evaluator, ObjectId owner);

  // Contract 3. The report views storage the next tick reuses.
  TickReport tick(double step);
  // Contract 9. The report views storage the next frame or tick reuses.
  FrameReport frame(double real_delta, const PlaybackControls& controls);

  [[nodiscard]] const Clocks& clocks() const noexcept;
  [[nodiscard]] Publication publication() const noexcept;
  void clear_camera_cut() noexcept;

private:
  World();
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace bw::world
#endif

// game_host: the first stage of the game executable. It composes: the
// window (bw/platform/os/macos/window.hpp), the Metal device and the
// viewport on the window's surface (bw/rendering/rhi/device.hpp,
// viewport.hpp), and a frame loop on the main thread that runs until the
// window is asked to close or the seconds limit passes. What it draws is
// chosen by its options: without --asset the cube scene (cube_scene.hpp);
// with --cache and --asset the engine's model scene through its adapter
// (model_scene.hpp, bw/rendering/model_scene.hpp), whose light the post
// chain takes to the back buffer, seen through the player's camera of the
// world's tick (below). The viewport's format follows: the cube
// draws linear colour into B8G8R8A8UnormSrgb, which the surface encodes;
// the asset's chain writes values its table has already encoded into
// B8G8R8A8Unorm (bw/rendering/rhi/viewport.hpp, invariant 7). The shell
// holds the one scene through host_scene.hpp and one frame graph
// (bw/rendering/graph/builder.hpp) with the schedule policy of the device's
// backend; each frame it imports the back buffer in the state the viewport
// hands it in, marks it presented, lets the scene declare its passes, then
// compiles the graph and records it into the frame's command list, and asks
// the scene whether every pass recorded what it declared before the device
// executes the list (host_scene.hpp, frame_recorded). The
// scene is given the frame's elapsed seconds, the seconds since the last
// frame drawn, whether no frame has been drawn yet, the count of frames
// drawn and the viewport's display report (host_scene.hpp, HostFrame); the
// clock is read where it was before, once before each frame, and nothing
// else reads it. A backend without a schedule policy in this build is a
// named failure at startup.
//
// The world's tick, with --asset (bw/hosts/game_host_options.hpp): the
// world (bw/world/world.hpp) holds one object, her place,
// alicia::kBodyBelowPlace above the origin with the identity rotation; the player's input
// (bw/input/player_input.hpp) holds the game's tables (bw/game/input/actions.hpp); the player's
// controller (bw/characters/player_controller.hpp) is registered in the before-simulation stage and
// possesses the object; the evaluator (bw/camera/evaluator.hpp) is the world's camera for that
// object, with Alicia's view (bw/game/characters/alicia/view.hpp) as its director. Each loop: the
// window is pumped; without --script the window's device samples are handed to key state and the
// cursor is captured permanently, a game's form (bw/platform/window/cursor_capture.hpp, contract
// 8): at the window's first focus and at a press in the key window, held with no button held,
// released on Escape, focus loss or close, focus returning capturing nothing until a press; the
// press that takes the capture is not handed to key state (a refused capture prints
// `capture refused` once, and `capture held` when a later one succeeds),
// with --script the script's samples of the tick are
// handed over and no device is read. Without --script the host creates the pad
// (bw/platform/os/macos/pad.hpp) with the world and, before each tick,
// polls it once and hands its samples to key state; when it connects or
// disconnects one stdout line `pad connected=<0|1>` is printed, so a pad
// present at startup prints `pad connected=1` at the first tick. With
// --script no pad is created. Key state then begins its frame; the step is made
// (bw/runtime/step.hpp) from the fixed step and kLongestStep with the
// clock's two readings; the world ticks; a camera error the tick reports
// ends the run as a named failure; a prerequisite cycle the tick
// reports is one stdout line `prerequisite_cycle function=<name>
// prerequisite=<name>`; the frame is drawn from the publication, the view
// at the pose's location looking along its forward with +z up, its vertical
// field of view and its clip planes, the model drawn kBodyBelowPlace below
// the object's transform, so her feet are on the origin, the model scene's cut flag the
// publication's and its clock the world's; after the frame is drawn the marks of a script are
// printed and dumped and the cut flag is cleared. A frame that is not drawn (the size mismatch
// below) is drawn again from the same tick, which is not run again.
//
// Command line: bw/hosts/game_host_options.hpp states the rows and parses
// them. Without --shaders the directory is
// <executable directory>/shaders/metal, the executable's path read from the
// OS, not from argv[0], and resolved through symbolic links
// (bw/platform/process/executable_directory.hpp).
//
// Exit codes: 0 when the window asked to close, the seconds limit passed or
// a script's last tick was drawn,
// with one line on stdout, `frames=N elapsed=S waited=W`: the frames drawn,
// the elapsed seconds and how many end_frame calls blocked on the oldest
// frame in flight; 1 on a named failure, one line on stderr
// naming what failed and, for an error code, the enumerator's number and
// the detail; 2 on a usage error, with a line naming the error and the
// argument, then the usage line, on stderr. Named failures include an
// executable path the OS cannot give or resolve when --shaders is absent,
// the OS refusing the borderless fullscreen --fullscreen asked for, a frame
// graph that does not compile or whose execute fails, and for
// --asset: a post chain pass that recorded less than it declared (the
// chain's failure line, the frame neither executed nor presented), layers that do not open (with a
// second line naming the content_converter command for every failure of the converted layer), a
// model that does not load (the id concerned and the failing layer's own
// error), a resource the RHI refuses, a script that cannot be read or does
// not parse (its line, error number and word), the world's composition
// refused (the call and its error), a tick whose camera evaluation reports
// an error, a tick that publishes no valid camera, a scripted run that the
// window's close request or --seconds ends before the script's last tick,
// and a dump that cannot be read back, encoded or written. No failure falls
// back: every failure ends the run.
//
// Window events: Resized resizes the viewport to the event's pixel size;
// CloseRequested ends the run; ModeChanged, FocusChanged and, without
// --fullscreen, ModeRefused print one stdout line each; FocusChanged, the
// mouse buttons, Escape and CloseRequested reach the capture policy, and
// the input events are otherwise ignored, since the game reads the device
// samples. A frame whose back
// buffer's size does not match the viewport's (BackBufferSizeMismatch) is
// not drawn: the viewport is resized to the window's pixel size and the
// next frame is drawn (viewport.hpp, invariant 4); a second mismatch before
// any frame is drawn means the resize did not take, and is a named failure.
//
// The host owns its loop; the headless engine loop stays engine_host's. One
// thread, the process main thread, owns the window, the viewport and the
// submission (window.hpp, Threads; device.hpp, Viewports).
#include "cube_scene.hpp"
#if BW_CAPTURE_TRACE
#include "frame_trace.hpp"
#include "light_trace.hpp"
#include "replay_trace.hpp"
#include "surface_probe.hpp"
#endif // BW_CAPTURE_TRACE
#include "host_failure.hpp"
#include "host_scene.hpp"
#include "model_scene.hpp"
#include "stage_scene.hpp"

#include "bw/camera/evaluator.hpp"
#include "bw/camera/pose.hpp"
#include "bw/camera/scene_sweep.hpp"
#include "bw/capture/png.hpp"
#include "bw/characters/character_movement.hpp"
#include "bw/characters/player_controller.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/layers.hpp"
#include "bw/content/loader.hpp"
#include "bw/game/characters/alicia/aim.hpp"
#include "bw/game/characters/alicia/movement.hpp"
#include "bw/game/characters/alicia/view.hpp"
#include "bw/game/input/actions.hpp"
#include "bw/game/physics/stage_collision.hpp"
#include "bw/game/stage/gimmicks.hpp"
#include "bw/game/stage/stage_package.hpp"
#include "bw/game/wind/wind_driver.hpp"
#include "bw/hosts/game_host_options.hpp"
#include "bw/hosts/option_table.hpp"
#include "bw/input/key_state.hpp"
#include "bw/input/modifiers.hpp"
#include "bw/input/player_input.hpp"
#include "bw/math/frame/basis.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/hit.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/wind.hpp"
#include "bw/platform/input/device_input.hpp"
#include "bw/platform/input/pad.hpp"
#include "bw/platform/input/scripted_device.hpp"
#include "bw/platform/os/macos/pad.hpp"
#include "bw/platform/os/macos/platform_time.hpp"
#include "bw/platform/os/macos/window.hpp"
#include "bw/platform/process/executable_directory.hpp"
#include "bw/platform/window/cursor_capture.hpp"
#include "bw/platform/window/window.hpp"
#include "bw/world/secondary_rig.hpp"
#if BW_CAPTURE_TRACE
#include "bw/rendering/geometry/skinned_instances.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#endif // BW_CAPTURE_TRACE
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/compiled_frame.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/graph/executor.hpp"
#include "bw/rendering/graph/schedule_policy.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/rhi/access.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/rhi/synchronization.hpp"
#include "bw/rendering/rhi/viewport.hpp"
#include "bw/rendering/scene/instance.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/rendering/stage_scene.hpp"
#include "bw/runtime/step.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"
#include "bw/world/world.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <new>
#include <numbers>
#include <optional>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace graph = bw::graph;
namespace platform = bw::platform;
namespace rhi = bw::rhi;

using bw::hosts::fail;

// ---- The host ------------------------------------------------------------------------

// A transform as three rows of four (bw/animation/pose.hpp): row r is
// column r of the row-vector matrix.
std::array<float, bw::animation::kTransformFloats> rows_of(const bw::math::Matrix4f& m) {
  std::array<float, bw::animation::kTransformFloats> rows{};
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < 4; ++c) {
      rows[(r * 4) + c] = m.m[c][r];
    }
  }
  return rows;
}

// The solver bodies the world's secondary rigs may take together: one
// character's bodies, colliders and floor several times over.
constexpr std::uint32_t kSecondaryBodies = 512;

#if BW_CAPTURE_TRACE
// ---- The development trace (--trace) ---------------------------------------------------

namespace trace = bw::hosts::trace;

// The root probe's ticks: frames 0 to 59 of the clip at 60 a second, inside
// one cycle of every looping clip the captures play.
constexpr std::uint32_t kTraceRootTicks = 59;

// A skeleton transform, three rows of four of a column-vector matrix, as the
// engine's row-vector 4x4.
bw::math::Matrix4f row_matrix(std::span<const float> rows) {
  bw::math::Matrix4f m{bw::math::Matrix4f::translation(bw::math::Vector3f{0.0F, 0.0F, 0.0F})};
  for (std::size_t r = 0; r < 3U; ++r) {
    for (std::size_t c = 0; c < 4U; ++c) {
      m.m.at(c).at(r) = rows[(r * 4U) + c];
    }
  }
  return m;
}

// The inverse of a row-vector affine transform, its 3x3 inverted by
// cofactors in double.
bw::math::Matrix4f affine_inverse(const bw::math::Matrix4f& m) {
  const auto a = [&m](std::size_t r, std::size_t c) {
    return static_cast<double>(m.m.at(r).at(c));
  };
  std::array<std::array<double, 3>, 3> inv{};
  for (std::size_t r = 0; r < 3U; ++r) {
    for (std::size_t c = 0; c < 3U; ++c) {
      const std::size_t r1 = (c + 1U) % 3U;
      const std::size_t r2 = (c + 2U) % 3U;
      const std::size_t c1 = (r + 1U) % 3U;
      const std::size_t c2 = (r + 2U) % 3U;
      inv.at(r).at(c) = (a(r1, c1) * a(r2, c2)) - (a(r1, c2) * a(r2, c1));
    }
  }
  const double det = (a(0, 0) * inv[0][0]) + (a(0, 1) * inv[1][0]) + (a(0, 2) * inv[2][0]);
  bw::math::Matrix4f out{bw::math::Matrix4f::translation(bw::math::Vector3f{0.0F, 0.0F, 0.0F})};
  for (std::size_t c = 0; c < 3U; ++c) {
    double t = 0.0;
    for (std::size_t r = 0; r < 3U; ++r) {
      out.m.at(r).at(c) = static_cast<float>(inv.at(r).at(c) / det);
      t -= a(3, r) * inv.at(r).at(c) / det;
    }
    out.m.at(3).at(c) = static_cast<float>(t);
  }
  return out;
}

// A local transform's rotation (x y z w), translation and per-axis scale
// from its row-vector matrix (rows the images of the axes, no shear).
std::string local_text(const bw::math::Matrix4f& m) {
  std::array<double, 3> scale{};
  std::array<std::array<double, 3>, 3> r{};
  for (std::size_t i = 0; i < 3U; ++i) {
    for (std::size_t j = 0; j < 3U; ++j) {
      scale.at(i) += static_cast<double>(m.m.at(i).at(j)) * m.m.at(i).at(j);
    }
    scale.at(i) = std::sqrt(scale.at(i));
    for (std::size_t j = 0; j < 3U; ++j) {
      // Column-vector form: r[j][i] is row i's component j.
      r.at(j).at(i) = m.m.at(i).at(j) / scale.at(i);
    }
  }
  std::array<double, 4> q{};
  const double trace_sum = r[0][0] + r[1][1] + r[2][2];
  if (trace_sum > 0.0) {
    const double s = std::sqrt(trace_sum + 1.0) * 2.0;
    q = {(r[2][1] - r[1][2]) / s, (r[0][2] - r[2][0]) / s, (r[1][0] - r[0][1]) / s, 0.25 * s};
  } else if (r[0][0] > r[1][1] && r[0][0] > r[2][2]) {
    const double s = std::sqrt(1.0 + r[0][0] - r[1][1] - r[2][2]) * 2.0;
    q = {0.25 * s, (r[0][1] + r[1][0]) / s, (r[0][2] + r[2][0]) / s, (r[2][1] - r[1][2]) / s};
  } else if (r[1][1] > r[2][2]) {
    const double s = std::sqrt(1.0 + r[1][1] - r[0][0] - r[2][2]) * 2.0;
    q = {(r[0][1] + r[1][0]) / s, 0.25 * s, (r[1][2] + r[2][1]) / s, (r[0][2] - r[2][0]) / s};
  } else {
    const double s = std::sqrt(1.0 + r[2][2] - r[0][0] - r[1][1]) * 2.0;
    q = {(r[0][2] + r[2][0]) / s, (r[1][2] + r[2][1]) / s, 0.25 * s, (r[1][0] - r[0][1]) / s};
  }
  const std::array<float, 4> rotation{static_cast<float>(q[0]), static_cast<float>(q[1]),
                                      static_cast<float>(q[2]), static_cast<float>(q[3])};
  const std::array<float, 3> translation{m.m[3][0], m.m[3][1], m.m[3][2]};
  const std::array<float, 3> scales{static_cast<float>(scale[0]), static_cast<float>(scale[1]),
                                    static_cast<float>(scale[2])};
  return "{\"rotation\":" + trace::numbers(rotation) +
         ",\"translation\":" + trace::numbers(translation) +
         ",\"scale\":" + trace::numbers(scales) + "}";
}
#endif // BW_CAPTURE_TRACE

const char* mode_name(platform::WindowMode mode) {
  return mode == platform::WindowMode::BorderlessFullscreen ? "borderless_fullscreen" : "windowed";
}

// The shortest decimal that reads back as the float, in fixed notation (up
// to nine significant digits for a float), a zero of either sign as `0`.
// The longest such text of a float is 48 characters (a sign and the
// smallest subnormal's 47), so the buffer always holds it.
std::string shortest_decimal(float value) {
  std::array<char, 64> buffer{};
  const float written = value == 0.0F ? 0.0F : value;
  const std::to_chars_result result = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                                                    written, std::chars_format::fixed);
  return std::string(buffer.data(), result.ptr);
}

// The drawn view of a published pose: from its location along its
// forward, +z up, its vertical field and clip planes.
bw::scene::PerspectiveView view_of(const bw::camera::Pose& pose) {
  bw::scene::PerspectiveView view{};
  view.eye = pose.location;
  view.target = pose.location + bw::camera::forward(pose.yaw_degrees, pose.pitch_degrees);
  view.up = bw::math::up_axis<float>();
  view.vertical_fov = bw::camera::vertical_fov_degrees(pose) * std::numbers::pi_v<float> / 180.0F;
  view.near_plane = pose.near_plane;
  view.far_plane = pose.far_plane;
  return view;
}

// The enumerator's name of a camera error (bw/camera/evaluator.hpp).
std::string_view camera_error_name(bw::camera::CameraError error) {
  switch (error) {
  case bw::camera::CameraError::None:
    return "None";
  case bw::camera::CameraError::UnknownRig:
    return "UnknownRig";
  case bw::camera::CameraError::UnknownAction:
    return "UnknownAction";
  case bw::camera::CameraError::SecondBoom:
    return "SecondBoom";
  case bw::camera::CameraError::DuplicateRig:
    return "DuplicateRig";
  case bw::camera::CameraError::RigsFull:
    return "RigsFull";
  case bw::camera::CameraError::NodesFull:
    return "NodesFull";
  case bw::camera::CameraError::TransitionsFull:
    return "TransitionsFull";
  case bw::camera::CameraError::StackFull:
    return "StackFull";
  case bw::camera::CameraError::CollisionNodesFull:
    return "CollisionNodesFull";
  case bw::camera::CameraError::NoSweepQuery:
    return "NoSweepQuery";
  }
  return "an unnamed camera error";
}

// The events of an action state joined by '+', in the header's order.
std::string events_text(const bw::input::ActionState& state) {
  std::string text;
  const auto add = [&](bw::input::ActionEvent event, std::string_view name) {
    if (state.has(event)) {
      text += text.empty() ? "" : "+";
      text += name;
    }
  };
  add(bw::input::ActionEvent::Started, "Started");
  add(bw::input::ActionEvent::Fired, "Fired");
  add(bw::input::ActionEvent::Completed, "Completed");
  return text;
}

// The enumerator's name of a physics failure (bw/physics/scene.hpp).
std::string_view physics_error_name(bw::physics::PhysicsError error) {
  switch (error) {
  case bw::physics::PhysicsError::None:
    return "None";
  case bw::physics::PhysicsError::BackendAlreadyStarted:
    return "BackendAlreadyStarted";
  case bw::physics::PhysicsError::ProfilesFull:
    return "ProfilesFull";
  case bw::physics::PhysicsError::DuplicateProfile:
    return "DuplicateProfile";
  case bw::physics::PhysicsError::UnknownProfile:
    return "UnknownProfile";
  case bw::physics::PhysicsError::DescriptionsFull:
    return "DescriptionsFull";
  case bw::physics::PhysicsError::DescriptionInvalid:
    return "DescriptionInvalid";
  case bw::physics::PhysicsError::MeshBuildFailed:
    return "MeshBuildFailed";
  case bw::physics::PhysicsError::UnknownDescription:
    return "UnknownDescription";
  case bw::physics::PhysicsError::BodiesFull:
    return "BodiesFull";
  case bw::physics::PhysicsError::SecondaryRigInvalid:
    return "SecondaryRigInvalid";
  case bw::physics::PhysicsError::SecondaryRigsFull:
    return "SecondaryRigsFull";
  case bw::physics::PhysicsError::UnknownSecondaryRig:
    return "UnknownSecondaryRig";
  case bw::physics::PhysicsError::SecondaryProjectionFailed:
    return "SecondaryProjectionFailed";
  }
  return "an unnamed physics error";
}

// A physics failure for a failure line: its name, the description check's
// error, mesh and index, and the solver's text when it has one.
std::string physics_failure_text(const bw::physics::PhysicsFailure& failure) {
  std::ostringstream text;
  text << "error " << static_cast<unsigned>(failure.error) << " "
       << physics_error_name(failure.error);
  if (failure.error == bw::physics::PhysicsError::DescriptionInvalid) {
    text << " (check error " << static_cast<unsigned>(failure.description.error) << " mesh "
         << failure.description.mesh << " index " << failure.description.index << ")";
  }
  if (failure.error == bw::physics::PhysicsError::MeshBuildFailed) {
    text << " (mesh " << failure.description.mesh << ")";
  }
  if (!failure.detail.empty()) {
    text << ": " << failure.detail;
  }
  return text.str();
}

// A hit of the placing trace for the state line (game_host_options.hpp):
// <distance>,<nx>,<ny>,<nz>,<face>,<surface>.
std::string hit_text(const bw::physics::Hit& hit) {
  return shortest_decimal(hit.distance) + ',' + shortest_decimal(hit.surface_normal.x) + ',' +
         shortest_decimal(hit.surface_normal.y) + ',' + shortest_decimal(hit.surface_normal.z) +
         ',' + std::to_string(hit.face) + ',' + std::to_string(hit.surface.value);
}

// The step of the unscripted preview policy that refused a candidate
// (stage_package.hpp, contract 6b), for the failure line.
std::string_view preview_refusal_name(bw::game::StagePreviewRefusal refusal) {
  switch (refusal) {
  case bw::game::StagePreviewRefusal::Falls:
    return "falls";
  case bw::game::StagePreviewRefusal::Blocked:
    return "blocked";
  case bw::game::StagePreviewRefusal::OtherSupport:
    return "other_support";
  }
  return "unknown";
}

class Host {
public:
  explicit Host(bw::hosts::GameHostOptions options) : options_(std::move(options)) {}

  // Creates everything and runs the frame loop; the exit code.
  int run();

  // Waits for the GPU, then destroys in order: command list, the frame
  // graph's frame, resources, the dump's staging buffer and fence,
  // viewport, device, window.
  void shut_down();

private:
  // What one frame did. Resized: the back buffer's size did not match, the
  // frame was not drawn and the viewport now has the window's pixel size.
  // Failed: the failure line is printed and the run ends with exit 1.
  enum class FrameOutcome : std::uint8_t { Drawn, Resized, Failed };

  int run_frames();
  // One frame: the graph declared, compiled and executed into the list, the
  // list executed, end_frame.
  FrameOutcome draw_frame(double elapsed);
  // The frame graph of one frame into the list; false after a failure line.
  bool record_frame(rhi::Texture& back_buffer, rhi::Extent2 size, double elapsed);
  // The answer to BackBufferSizeMismatch (viewport.hpp, invariant 4).
  FrameOutcome resize_after_mismatch();

  // --script: the file read and parsed, `scripted_device script=` printed;
  // false after a failure line.
  bool load_script();
  // --asset: the physics scene, with --stage the stage's collision pieces'
  // bodies in it; false after a failure line.
  bool set_up_physics();
  // --collision: the collision asset loaded and decoded and its parts added
  // to the scene; false after a failure line.
  bool load_stage_collision();
  // --spawn (and --inspect): the stage's start (stage_package.hpp, contract
  // 6 or 6b), its spawn line and its inspection view (6a), over the built
  // stage scene's draws; false after a failure line.
  bool choose_start();
  // --place or --spawn: the placing trace and its complex twin
  // (game_host_options.hpp, her place); false after a failure line.
  bool place_her();
  // --asset: the world, the player's input, controller, camera and view;
  // false after a failure line.
  bool set_up_world();
  // Without --script: the window's samples to key state, and the capture
  // policy's request made of the window.
  void read_devices();
  // Without --script, once before each tick: the pad's samples to key
  // state, and its connection line when connected() changed.
  void read_pad();
  // One tick of the world and the scene's inputs from its publication;
  // false after a failure line.
  bool tick_world();
  // --action-log: one line per action with an event this tick.
  void log_actions();
  // After the tick's frame is drawn: its marks' lines and dumps, then the
  // cut flag cleared; false after a failure line.
  bool finish_tick();
  // The staging buffer for the back buffer's layout and the fence reset;
  // false after a failure line.
  bool prepare_dump(const rhi::TextureDescription& back_buffer);
  // The drawn frame's readback encoded as PNG into png_; false after a
  // failure line.
  bool read_dump();
  // png_ written to `path`; false after a failure line.
  bool write_dump_file(const std::filesystem::path& path);
#if BW_CAPTURE_TRACE
  // --trace (game_host_options.hpp): a mark's line and the run's last line;
  // false after a failure line.
  bool write_trace_capture(std::string_view name, const bw::world::Publication& published);
  [[nodiscard]] std::string aim_trace(const bw::rendering::ModelScene& scene,
                                      std::span<const float> bones,
                                      const bw::math::Matrix4f& object) const;
  [[nodiscard]] static std::string secondary_trace(const bw::world::SecondaryRig& rig);
  // --surface and --surface-baseline (surface_probe.hpp): the mark's final
  // vertices written, and their probes against the baseline's as the
  // trace's "surface" member (`text`, empty without the baseline); false
  // after a failure line.
  bool surface_capture(std::string_view name, std::span<const std::byte> copy,
                       std::span<const float> skinning, const bw::math::Matrix4f& to_world,
                       std::string& text);
  bool write_trace_probes();
#endif // BW_CAPTURE_TRACE
  // Her secondary rig's tick; false after a failure line.
  bool step_secondary(float step);
  // --stage: the gimmicks' update and their parts drawn where it puts them;
  // with --start-gimmick, the start at its tick.
  bool step_gimmicks(double step);

  bw::hosts::GameHostOptions options_;
  bw::platform::macos::PlatformTime time_{};
  std::unique_ptr<platform::Window> window_{};
  std::unique_ptr<rhi::Device> device_{};
  rhi::Ref<rhi::Viewport> viewport_{};
  // The dump's fence (made at startup with --dump) and staging buffer (made
  // at the first dump), and the layout the staging buffer was made for.
  rhi::Ref<rhi::GpuFence> fence_{};
  rhi::Ref<rhi::StagingBuffer> staging_{};
  rhi::StagingLayout staging_layout_{};
  std::vector<std::byte> rgba_{};
  std::vector<std::byte> png_{};
#if BW_CAPTURE_TRACE
  // --trace: the open file, the readback of a dump frame's deformation
  // copy, and the base layer's root motion of ticks 1 to 59 summed in double.
  std::ofstream trace_{};
  rhi::Ref<rhi::GpuFence> trace_fence_{};
  rhi::Ref<rhi::StagingBuffer> trace_staging_{};
  std::array<double, 3> trace_root_{};
  std::uint32_t trace_root_ticks_{};
  bool trace_copy_in_frame_{};
  // --replay: the rig's dense trace, and her object's transform of the
  // tick (the drawn mesh's is the model offset times it).
  bw::hosts::ReplayTrace replay_{};
  bw::math::Matrix4f her_object_{
      bw::math::Matrix4f::translation(bw::math::Vector3f{0.0F, 0.0F, 0.0F})};
  // --light-trace (light_trace.hpp); empty without it.
  std::unique_ptr<bw::hosts::LightTrace> light_trace_{};
#endif // BW_CAPTURE_TRACE
  // The one scene: the asset's with --asset, else the cube's; the asset's
  // also as itself, for the inputs the world gives it each frame.
  std::unique_ptr<bw::hosts::HostScene> scene_{};
  bw::hosts::AssetScene* asset_scene_{};
  // --stage: the stage scene, for the mark line's stage field.
  bw::hosts::StageScene* stage_scene_{};
  std::unique_ptr<rhi::CommandList> list_{};
  // The schedule policy of the device's backend (process lifetime), and the
  // graph declared again each frame with its compiled form; both keep their
  // storage across frames.
  const graph::SchedulePolicy* policy_{};
  graph::FrameGraph graph_{};
  graph::CompiledFrame compiled_{};
  std::uint64_t frames_{};
  std::uint64_t waited_frames_{};
  // The elapsed seconds of the last frame drawn; the next frame's time step
  // is measured from it.
  double drawn_elapsed_{};
  // A mismatch resized the viewport and no frame has been drawn since. Only
  // a drawn frame clears it: a resize from a Resized event in between is
  // another explicit resize, and a mismatch after it still means the
  // resize did not take.
  bool resized_after_mismatch_{};

  // The physics scene (--asset), its backend declared first so the scene
  // goes before it; with --place the placing trace's hits and her
  // object's location.
  std::unique_ptr<bw::physics::Backend> physics_backend_{};
  std::unique_ptr<bw::physics::Scene> physics_scene_{};
  // --stage: the package, its collision pieces as loaded (their bytes held
  // for the preview policy), the lowest z of their vertices, its start and
  // what stands on it (stage_package.hpp, contracts 6 to 6b) and its
  // gimmicks (bw/game/stage/gimmicks.hpp).
  struct StageRun {
    bw::game::StagePackage package{};
    std::vector<bw::content::AssetHandle> held{};
    std::vector<bw::content::CollisionPayloadView> views{};
    float lowest_z{};
    std::optional<bw::game::StageStart> start{};
    // --inspect: the view of the start (stage_package.hpp, contract 6a).
    bw::game::StageInspectionView inspection{};
    // --spawn: the start's spawn line (stage_package.hpp, contract 6).
    bw::game::StageSpawnTrace spawn_trace{};
    bw::game::StageGimmicks gimmicks{};
  };
  std::unique_ptr<StageRun> stage_run_{std::make_unique<StageRun>()};
  bw::math::Vector3f place_{0.0F, 0.0F, bw::game::alicia::kBodyBelowPlace};
  bw::physics::Hit floor_{};
  std::optional<bw::physics::Hit> floor_complex_{};
  // The placing trace's start.
  bw::math::Vector3f place_from_{bw::math::zero_init};
  // The camera's sweeps over the physics scene, handed to the evaluator
  // before her rigs load; declared after the scene so it goes first, and
  // before the evaluator, which observes it, so it goes after it.
  std::unique_ptr<bw::camera::SceneSweep> sweep_{};

  // The world's tick (--asset). Members go in the reverse of this order,
  // which is the order the contracts ask on every path, so shut_down
  // resets none of them: the view before the input, the controller and the
  // evaluator it was set up with (alicia/view.hpp, contract 3); the world
  // before the controller it observes as a tick function
  // (world/tick_function.hpp, contract 3) and the evaluator it observes as
  // its camera; the controller before the input and key state it reads;
  // the evaluator before the sweep query it observes (camera/evaluator.hpp,
  // contract 8); the sweep before the physics scene and the scene before
  // its backend, declared above (camera/scene_sweep.hpp, contract 2).
  platform::InputScript script_{};
  bw::input::KeyState keys_{};
  std::unique_ptr<bw::input::PlayerInput> input_{};
  std::unique_ptr<bw::camera::Evaluator> evaluator_{};
  std::unique_ptr<bw::characters::PlayerController> controller_{};
  // With --place or --spawn: her movement over the stage's collision
  // (bw/characters/character_movement.hpp), a movement part of the world
  // registered after the controller; its intent is her animation's advance
  // half and the move action read against the control rotation.
  struct HerIntent final : bw::characters::MovementIntentSource {
    Host* host{};
    bw::characters::MovementIntent intent(const bw::world::TickContext& context,
                                          const bw::world::Transform& current) override;
  };
  HerIntent intent_{};
  std::unique_ptr<bw::characters::CharacterMovement> movement_{};
  std::unique_ptr<bw::world::World> world_{};
  bw::game::alicia::PlayerView view_{};
  // Her raised weapon, bound to the model's rig when it has the aim.
  bw::game::alicia::PlayerAim aim_{};
  // The pad (without --script), and whether it was connected at the last
  // poll, for the connection line.
  std::unique_ptr<platform::Pad> pad_{};
  bool pad_connected_{};
  // Whether the shoot action gave her raised weapon an accepted input this
  // tick.
  bool aim_accepted_{};
  bw::world::ObjectId object_{};
  // The tick to run next, whether it is still to run (its frame not yet
  // drawn), and whether its frame is read back.
  std::uint32_t tick_{};
  bool tick_due_{true};
  bool dump_due_{};
  bool dump_in_frame_{};
  // The clock's reading at the last tick, the step is measured from it.
  double previous_seconds_{};
  // The capture policy the window's events feed, permanent capture
  // (cursor_capture.hpp, contract 8); whether the last capture asked for
  // was refused; whether a script's last tick was drawn.
  platform::CursorCapturePolicy capture_{platform::CaptureMode::Permanently};
  bool capture_refused_{};
  bool script_finished_{};
  // Each action's value as of the tick before, for the action log.
  std::vector<bw::input::ActionValue> logged_values_{};
  // The scene's wind sources and the game's wind driving one of them, made
  // with her rig (none with the trace's --secondary nowind).
  bw::physics::WindSources wind_sources_{1U};
  std::optional<bw::game::wind::WindDriver> wind_{};
};

int Host::run() {
  if (!options_.script.empty() && !load_script()) {
    return 1;
  }
  platform::WindowDescription window_description{};
  window_description.title = "Bullet Witch";
  window_description.width = 1280;
  window_description.height = 720;
  window_description.mode = options_.fullscreen ? platform::WindowMode::BorderlessFullscreen
                                                : platform::WindowMode::Windowed;
  platform::WindowError window_error = platform::WindowError::None;
  window_ = bw::platform::macos::create_window(window_description, window_error);
  if (window_ == nullptr) {
    return fail("window creation", window_error, "");
  }

  // The defaults: the Metal backend, and in debug builds the validation layer
  // with the default reporter, which aborts on a failure.
  rhi::DeviceResult device = rhi::Device::create(rhi::DeviceDescription{});
  if (!device.ok()) {
    return fail("device creation", device.error(), device.detail());
  }
  device_ = std::move(device.value());
  policy_ = graph::schedule_policy_for(device_->capabilities().backend);
  if (policy_ == nullptr) {
    std::cerr << "game_host: the render graph has no schedule policy for the device's backend "
              << static_cast<unsigned>(device_->capabilities().backend) << '\n';
    return 1;
  }

  const platform::PixelSize pixels = window_->pixel_size();
  rhi::ViewportDescription viewport_description{};
  viewport_description.window = window_->native_handle();
  viewport_description.pixel_size = rhi::Extent2{pixels.width, pixels.height};
  viewport_description.format =
      options_.asset.empty() ? rhi::Format::B8G8R8A8UnormSrgb : rhi::Format::B8G8R8A8Unorm;
  viewport_description.vsync = true;
  viewport_description.debug_name = "game_host viewport";
  rhi::ViewportResult viewport = device_->create_viewport(viewport_description);
  if (!viewport.ok()) {
    return fail("viewport creation", viewport.error(), viewport.detail());
  }
  viewport_ = std::move(viewport.value());

  // The scene is held before it is built, so a scene whose build failed is
  // destroyed by shut_down in the same place as a built one.
  if (options_.asset.empty()) {
    auto cube = std::make_unique<bw::hosts::Scene>();
    bw::hosts::Scene& scene = *cube;
    scene_ = std::move(cube);
    if (!bw::hosts::build_scene(*device_, options_.shaders, viewport_->format(), scene)) {
      return 1;
    }
  } else {
    if (!set_up_physics()) {
      return 1;
    }
    if (options_.stage.empty()) {
      auto asset = std::make_unique<bw::hosts::AssetScene>();
      bw::hosts::AssetScene& scene = *asset;
      asset_scene_ = asset.get();
      scene_ = std::move(asset);
      if (!bw::hosts::build_asset_scene(*device_, options_, viewport_->format(), scene)) {
        return 1;
      }
      if (scene.animating) {
        static_cast<void>(aim_.bind(scene.scene->bound_rig.view, scene.posture));
      }
    } else {
      auto stage = std::make_unique<bw::hosts::StageScene>();
      bw::hosts::StageScene& scene = *stage;
      asset_scene_ = stage.get();
      stage_scene_ = stage.get();
      scene_ = std::move(stage);
      if (!bw::hosts::build_stage_scene(*device_, options_, viewport_->format(), scene)) {
        return 1;
      }
      if (scene.animating) {
        static_cast<void>(aim_.bind(scene.scene->bound_rig.view, scene.posture));
      }
      if (!choose_start()) {
        return 1;
      }
      if ((options_.placed || options_.spawn) && !place_her()) {
        return 1;
      }
    }
    if (!set_up_world()) {
      return 1;
    }
    if (!options_.dump.empty()) {
      rhi::GpuFenceResult fence = device_->create_fence("game_host dump fence");
      if (!fence.ok()) {
        return fail("dump fence creation", fence.error(), fence.detail());
      }
      fence_ = std::move(fence.value());
    }
#if BW_CAPTURE_TRACE
    if (!options_.trace.empty()) {
      trace_.open(options_.trace, std::ios::binary | std::ios::trunc);
      rhi::GpuFenceResult fence = device_->create_fence("game_host trace fence");
      if (!trace_ || !fence.ok()) {
        std::cerr << "game_host: the trace " << options_.trace.string() << " cannot be opened\n";
        return 1;
      }
      trace_fence_ = std::move(fence.value());
    }
    if (!options_.replay.empty()) {
      if (const std::string opened = replay_.open(options_.replay, options_.asset);
          !opened.empty()) {
        std::cerr << "game_host: the replay trace: " << opened << '\n';
        return 1;
      }
    }
    if (!options_.light_trace.empty()) {
      if (stage_scene_ == nullptr) {
        std::cerr << "game_host: --light-trace traces a stage's light and needs --stage\n";
        return 1;
      }
      light_trace_ = std::make_unique<bw::hosts::LightTrace>();
      if (!light_trace_->open(*device_, options_.light_trace)) {
        return 1;
      }
    }
#endif // BW_CAPTURE_TRACE
  }
  list_ = std::make_unique<rhi::CommandList>();
  return run_frames();
}

int Host::run_frames() {
  const double start = time_.seconds();
  previous_seconds_ = start;
  double elapsed = 0.0;
  for (;;) {
    window_->pump();
    bool close = false;
    platform::WindowEvent event{};
    while (window_->poll_event(event)) {
      switch (event.kind) {
      case platform::WindowEventKind::Resized: {
        const rhi::Status<rhi::ViewportError> resized =
            device_->resize_viewport(*viewport_, rhi::Extent2{event.size.width, event.size.height});
        if (!resized.ok()) {
          return fail("viewport resize", resized.error(), resized.detail());
        }
        break;
      }
      case platform::WindowEventKind::CloseRequested:
        capture_.closing();
        close = true;
        break;
      case platform::WindowEventKind::ModeChanged:
        std::cout << "mode_changed mode=" << mode_name(event.mode) << '\n';
        break;
      case platform::WindowEventKind::ModeRefused:
        // The one mode request this host makes is --fullscreen's, at window
        // creation; its refusal ends the run rather than running windowed.
        if (options_.fullscreen) {
          std::cerr << "game_host: borderless fullscreen failed: the OS refused the transition and "
                       "the window stays "
                    << mode_name(event.mode) << '\n';
          return 1;
        }
        std::cout << "mode_refused mode=" << mode_name(event.mode) << '\n';
        break;
      case platform::WindowEventKind::FocusChanged:
        std::cout << "focus_changed focused=" << (event.focused ? 1 : 0) << '\n';
        capture_.focus(event.focused);
        break;
      case platform::WindowEventKind::MouseButton:
        if (event.pressed) {
          const platform::PixelSize size = window_->pixel_size();
          capture_.press(event.button, event.position.x >= 0 && event.position.y >= 0 &&
                                           std::cmp_less(event.position.x, size.width) &&
                                           std::cmp_less(event.position.y, size.height));
        } else {
          capture_.release(event.button);
        }
        break;
      case platform::WindowEventKind::Key:
        if (event.pressed && event.key == platform::Key::Escape) {
          capture_.escape();
        }
        break;
      // The game reads the device samples, not these.
      case platform::WindowEventKind::MouseMoved:
      case platform::WindowEventKind::Scrolled:
        break;
      }
    }
    if (close) {
      break;
    }
    if (world_ != nullptr) {
      if (options_.script.empty()) {
        read_devices();
      }
      if (tick_due_) {
        if (!tick_world()) {
          return 1;
        }
        tick_due_ = false;
      }
    }
    elapsed = time_.seconds() - start;
    const FrameOutcome frame = draw_frame(elapsed);
    if (frame == FrameOutcome::Failed) {
      return 1;
    }
    if (frame == FrameOutcome::Drawn && world_ != nullptr) {
      if (!finish_tick()) {
        return 1;
      }
      tick_due_ = true;
      // A scripted run ends after its last tick is drawn.
      if (!options_.script.empty() && tick_ == platform::last_tick(script_)) {
        script_finished_ = true;
        elapsed = time_.seconds() - start;
        break;
      }
      ++tick_;
    }
    elapsed = time_.seconds() - start;
    if (bw::hosts::seconds_limit_reached(options_.seconds, elapsed)) {
      break;
    }
  }
  if (!options_.script.empty() && !script_finished_) {
    std::cerr << "game_host: the scripted run ended at tick " << tick_
              << " before the script's last tick " << platform::last_tick(script_)
              << " (the window asked to close or --seconds passed)\n";
    return 1;
  }
  std::cout << "frames=" << frames_ << " elapsed=" << elapsed << " waited=" << waited_frames_
            << '\n';
  return 0;
}

Host::FrameOutcome Host::draw_frame(double elapsed) {
  rhi::Texture& back_buffer = viewport_->back_buffer();
  const rhi::Extent2 size = viewport_->size();

  rhi::CommandList& list = *list_;
  list.reset();
  if (!record_frame(back_buffer, size, elapsed)) {
    return FrameOutcome::Failed;
  }

  const rhi::Status<rhi::ExecuteError> executed = device_->execute(list);
  if (!executed.ok()) {
    if (executed.error() == rhi::ExecuteError::BackBufferSizeMismatch) {
      // The frame's graph did not run to its end; every other failure ends
      // the run. The replay stopped before the readback, so the dump stays
      // due for the frame drawn again.
      dump_in_frame_ = false;
#if BW_CAPTURE_TRACE
      if (light_trace_ != nullptr) {
        light_trace_->dropped();
      }
#endif // BW_CAPTURE_TRACE
      scene_->frame_dropped();
      return resize_after_mismatch();
    }
    fail("frame execute", executed.error(), executed.detail());
    return FrameOutcome::Failed;
  }
  const rhi::EndFrameResult ended = device_->end_frame();
  ++frames_;
  drawn_elapsed_ = elapsed;
  resized_after_mismatch_ = false;
  if (ended.waited) {
    ++waited_frames_;
  }
  // The frame's results are undefined after a GPU fault (device.hpp,
  // EndFrameResult::gpu_fault); the host does not draw on past one.
  if (ended.gpu_fault) {
    std::cerr << "game_host: the GPU reported a fault in work completed by frame "
              << ended.completed << '\n';
    return FrameOutcome::Failed;
  }
  if (dump_in_frame_) {
    dump_in_frame_ = false;
    if (!read_dump()) {
      return FrameOutcome::Failed;
    }
  }
#if BW_CAPTURE_TRACE
  if (light_trace_ != nullptr && !light_trace_->read(*device_)) {
    return FrameOutcome::Failed;
  }
#endif // BW_CAPTURE_TRACE
  return FrameOutcome::Drawn;
}

// The back buffer enters the frame in Present, the state the viewport hands
// it in and the state every frame leaves it in, and leaves in Present through
// the mark (graph/declaration.hpp, contract 7). The graph is reset first, so
// the previous frame's handles and imported pointers are gone.
bool Host::record_frame(rhi::Texture& back_buffer, rhi::Extent2 size, double elapsed) {
  graph_.reset();
  const graph::TextureHandle target = graph_.import_texture(
      graph::ImportedTexture{&back_buffer, rhi::Access::Present, rhi::Access::Present});
  graph_.mark_presented(target);
  if (dump_due_) {
    if (!prepare_dump(back_buffer.description())) {
      return false;
    }
    graph_.mark_readback(target, graph::ReadBack{staging_.get(), fence_.get(), 0});
    dump_in_frame_ = true;
  }
  bw::hosts::HostFrame frame{};
  frame.elapsed = elapsed;
  frame.first = frames_ == 0U;
  frame.delta_seconds = frame.first ? 0.0F : static_cast<float>(elapsed - drawn_elapsed_);
  // The chain reads the index modulo 8 (tone_mapping.hpp, contract 4), which
  // the narrowing keeps.
  frame.frame_index = static_cast<std::uint32_t>(frames_);
  frame.display = viewport_->display_report();
  if (!scene_->declare(*device_, graph_, target, size, frame)) {
    return false;
  }
#if BW_CAPTURE_TRACE
  // --light-trace: the dump frame's light read back beside the dump.
  if (light_trace_ != nullptr && dump_due_ &&
      !light_trace_->mark(*device_, graph_, *stage_scene_)) {
    return false;
  }
  // --trace: the dump frame's deformation copy read back beside the dump.
  trace_copy_in_frame_ = false;
  if (trace_.is_open() && dump_due_ && asset_scene_ != nullptr && asset_scene_->scene->has_feed &&
      asset_scene_->scene->feed_frame.copies.valid()) {
    const graph::ImportedBuffer* copies =
        graph_.imported_buffer(asset_scene_->scene->feed_frame.copies);
    if (copies == nullptr || copies->buffer == nullptr) {
      std::cerr << "game_host: the trace finds no deformation copy in the frame\n";
      return false;
    }
    const std::uint64_t bytes = copies->buffer->description().size;
    if (trace_staging_.get() == nullptr || trace_staging_->size() != bytes) {
      trace_staging_.reset();
      rhi::StagingBufferResult staging =
          device_->create_staging_buffer(bytes, "game_host trace staging");
      if (!staging.ok()) {
        fail("trace staging buffer creation", staging.error(), staging.detail());
        return false;
      }
      trace_staging_ = std::move(staging.value());
    }
    trace_fence_->reset();
    graph_.mark_readback(asset_scene_->scene->feed_frame.copies,
                         graph::ReadBack{trace_staging_.get(), trace_fence_.get(), 0});
    trace_copy_in_frame_ = true;
  }
#endif // BW_CAPTURE_TRACE
  const graph::CompileResult compiled =
      graph_.compile(*policy_, device_->capabilities(), compiled_);
  if (!compiled.ok()) {
    std::cerr << "game_host: the frame graph did not compile: "
              << graph::graph_error_name(compiled.error) << " at pass '" << compiled.pass
              << "' resource '" << compiled.resource << "'\n";
    return false;
  }
  const graph::ExecuteFailure executed = graph::execute(compiled_, graph_, *device_, *list_);
  if (!executed.ok()) {
    std::cerr << "game_host: the frame graph's execute failed: error "
              << static_cast<unsigned>(executed.error) << " resource error "
              << static_cast<unsigned>(executed.resource_error) << ": " << executed.detail << '\n';
    return false;
  }
  // A pass that recorded less than it declared ends the run here: the list
  // is never executed, so the frame is neither presented, counted nor
  // dumped.
  if (!scene_->frame_recorded()) {
    dump_in_frame_ = false;
    return false;
  }
  return true;
}

// The path is opened and read to its end: a path that does not open, or a
// read that fails (a directory, an I/O error), is the named read failure
// with the path, never a parse of cut text.
bool Host::load_script() {
  const auto read_failure = [this](std::string_view why) {
    std::cerr << "game_host: reading the script " << options_.script.string() << " failed: " << why
              << '\n';
    return false;
  };
  // The file is closed on every path, a thrown one included.
  struct Close {
    void operator()(std::FILE* file) const noexcept { static_cast<void>(std::fclose(file)); }
  };
  errno = 0;
  const std::unique_ptr<std::FILE, Close> file(std::fopen(options_.script.c_str(), "rb"));
  if (file == nullptr) {
    return read_failure(errno != 0 ? std::strerror(errno) : "it does not open");
  }
  std::string text;
  std::array<char, 4096> chunk{};
  // A short read is the end of the file or an error, told apart below. A
  // file that does not fit in memory is the read failure, not an
  // exception out of the host.
  try {
    for (;;) {
      const std::size_t got = std::fread(chunk.data(), 1, chunk.size(), file.get());
      text.append(chunk.data(), got);
      if (got < chunk.size() || std::feof(file.get()) != 0 || std::ferror(file.get()) != 0) {
        break;
      }
    }
  } catch (const std::bad_alloc&) {
    return read_failure("the file does not fit in memory");
  } catch (const std::length_error&) {
    return read_failure("the file does not fit in memory");
  }
  if (std::ferror(file.get()) != 0) {
    const int read_error = errno;
    return read_failure(read_error != 0 ? std::strerror(read_error) : "the read failed");
  }
  // The script's words view `text`, which the parse's error line reads
  // before `text` goes; the commands own their names.
  platform::InputScript parsed = platform::parse_script(text);
  if (!parsed.ok()) {
    std::cerr << "game_host: script " << options_.script.string() << " line " << parsed.line
              << ": error " << static_cast<unsigned>(parsed.error) << " at '" << parsed.word
              << "'\n";
    return false;
  }
  parsed.word = {};
  script_ = std::move(parsed);
  std::cout << "scripted_device script=" << options_.script.string() << '\n';
  return true;
}

bool Host::set_up_physics() {
  bw::physics::BackendResult backend = bw::physics::Backend::start(bw::memory::general_allocator());
  if (!backend.ok()) {
    std::cerr << "game_host: starting the physics backend failed: "
              << physics_failure_text(backend.failure) << '\n';
    return false;
  }
  physics_backend_ = std::move(backend.backend);
  bw::physics::SceneDescription limits{};
  limits.max_secondary_bodies = kSecondaryBodies;
  physics_scene_ = bw::physics::Scene::create(*physics_backend_, limits);
  return options_.stage.empty() || load_stage_collision();
}

// The pieces are read through the same layers as the models; the scene
// copies what it keeps, so each asset's bytes go after its parts are added.
// --collision names the one piece; without it, every collision piece the
// stage package names (bw/game/stage/stage_package.hpp, contract 2).
bool Host::load_stage_collision() {
  const std::optional<bw::content::LayerDirectories> layers =
      bw::hosts::open_asset_layers(options_);
  if (!layers.has_value()) {
    return false;
  }
  const bw::content::Loader loader(*layers);
  const bw::game::StagePackageFailure loaded =
      bw::game::load_stage_package(loader, options_.stage, stage_run_->package);
  if (!loaded.ok()) {
    std::cerr << "game_host: the stage package " << options_.stage << " did not load: error "
              << static_cast<unsigned>(loaded.error) << " " << loaded.detail << '\n';
    return false;
  }
  const bw::game::GimmickFailure gimmicks =
      bw::game::StageGimmicks::create(loader, stage_run_->package, stage_run_->gimmicks);
  if (!gimmicks.ok()) {
    std::cerr << "game_host: the stage's gimmicks did not load: error "
              << static_cast<unsigned>(gimmicks.error) << " " << gimmicks.detail << '\n';
    return false;
  }
  std::vector<std::string> pieces;
  if (!options_.collision.empty()) {
    pieces.push_back(options_.collision);
  } else {
    pieces = bw::game::stage_collisions(stage_run_->package);
  }
  if (pieces.empty()) {
    return true;
  }
  const bw::physics::PhysicsFailure profiles = bw::game::add_stage_profiles(*physics_scene_);
  if (!profiles.ok()) {
    std::cerr << "game_host: adding the stage profiles failed: " << physics_failure_text(profiles)
              << '\n';
    return false;
  }
  std::vector<bw::content::AssetHandle>& held = stage_run_->held;
  std::vector<bw::content::CollisionPayloadView>& views = stage_run_->views;
  held.reserve(pieces.size());
  views.reserve(pieces.size());
  for (const std::string& piece_id : pieces) {
    const bw::content::AssetIdResult id = bw::content::make_asset_id(piece_id);
    if (!id.ok()) {
      std::cerr << "game_host: the collision id " << piece_id << " does not validate: error "
                << static_cast<unsigned>(id.error) << '\n';
      return false;
    }
    bw::content::LoadResult loaded_piece = loader.load(id.id, bw::content::AssetKind::Collision);
    if (!loaded_piece.ok()) {
      std::cerr << "game_host: loading the collision asset failed: "
                << bw::content::load_failure_text(loaded_piece.failure) << '\n';
      return false;
    }
    bw::content::CollisionPayloadView view;
    const bw::content::CollisionPayloadFailure decoded =
        bw::content::decode_collision_payload(loaded_piece.handle.payload(), view);
    if (!decoded.ok()) {
      std::cerr << "game_host: the collision asset " << piece_id << " does not decode: error "
                << static_cast<unsigned>(decoded.error) << " part " << decoded.part << '\n';
      return false;
    }
    const bw::game::StagePieceFailure piece = bw::game::add_stage_piece(*physics_scene_, view);
    if (!piece.ok()) {
      std::cerr << "game_host: adding part " << piece.part << " of the collision asset " << piece_id
                << " failed: " << physics_failure_text(piece.physics) << '\n';
      return false;
    }
    views.push_back(view);
    held.push_back(std::move(loaded_piece.handle));
  }
  // The spawn line drops to the pieces' lowest vertex (stage_package.hpp,
  // contract 6).
  const std::optional<float> lowest = bw::game::stage_collision_lowest_z(views);
  if (!lowest.has_value()) {
    std::cerr << "game_host: the stage's collision pieces hold no vertex\n";
    return false;
  }
  stage_run_->lowest_z = *lowest;
  return true;
}

// The start is the package's script start, or for a package no script
// places the player, the unscripted preview policy's placement over the
// pieces and the stage scene's draws; the spawn line and the inspection
// view both stand on its point.
bool Host::choose_start() {
  bool wanted = options_.spawn;
#if BW_CAPTURE_TRACE
  wanted = wanted || options_.inspect;
#endif // BW_CAPTURE_TRACE
  if (!wanted) {
    return true;
  }
  if (stage_run_->views.empty()) {
    std::cerr << "game_host: the stage has no collision piece to start on\n";
    return false;
  }
  std::vector<bw::game::StageDrawBox> draws;
  for (const bw::scene::Box& box : bw::rendering::stage_draw_boxes(*stage_scene_->stage)) {
    draws.push_back({{box.min.x, box.min.y, box.min.z}, {box.max.x, box.max.y, box.max.z}});
  }
  const bw::content::StagePayloadHeader& header = stage_run_->package.view.header();
  stage_run_->start = bw::game::stage_scripted_start(header);
  if (stage_run_->start.has_value()) {
    std::cout << "stage_start source=script point=" << shortest_decimal(stage_run_->start->point[0])
              << ',' << shortest_decimal(stage_run_->start->point[1]) << ','
              << shortest_decimal(stage_run_->start->point[2])
              << " facing=" << shortest_decimal(stage_run_->start->facing_degrees) << '\n';
  } else {
    const bw::game::StagePreviewResult preview = bw::game::stage_preview_start(
        *physics_scene_, stage_run_->views, draws, bw::game::alicia::kMovement,
        bw::physics::by_channel(bw::physics::kChannelCharacter));
    if (!preview.start.has_value()) {
      std::cerr << "game_host: the unscripted preview policy found no supported placement: ranked "
                << preview.ranked << " tried " << preview.tried;
      for (const bw::game::StagePreviewTried& tried : preview.refused) {
        std::cerr << "; " << tried.triangle.piece << ',' << tried.triangle.part << ','
                  << tried.triangle.face << " at " << shortest_decimal(tried.centroid[0]) << ','
                  << shortest_decimal(tried.centroid[1]) << ','
                  << shortest_decimal(tried.centroid[2]) << ' '
                  << preview_refusal_name(tried.refusal);
      }
      std::cerr << '\n';
      return false;
    }
    stage_run_->start = preview.start;
    const bw::game::StageTriangle& support = preview.start->support;
    std::cout << "stage_start source=unscripted_preview_policy point="
              << shortest_decimal(preview.start->point[0]) << ','
              << shortest_decimal(preview.start->point[1]) << ','
              << shortest_decimal(preview.start->point[2]) << " facing=0 support=" << support.piece
              << ',' << support.part << ',' << support.face << " ranked=" << preview.ranked
              << " tried=" << preview.tried << '\n';
  }
  stage_run_->spawn_trace = bw::game::stage_spawn_trace(*stage_run_->start, stage_run_->lowest_z);
#if BW_CAPTURE_TRACE
  if (options_.inspect) {
    // The stage's own far distance (its default capture's environment
    // set, the lens's far when it has none) and class cutoffs bound the
    // view.
    const std::optional<bw::content::StageEnvironmentRecord> environment =
        bw::game::stage_environment(stage_run_->package, 0);
    const float far = environment.has_value() ? environment->camera_far : bw::game::alicia::kFar;
    const std::optional<bw::game::StageInspectionView> view = bw::game::stage_inspection_view(
        header, stage_run_->start->point, draws,
        bw::game::StageLens{bw::game::alicia::kStandardFov, bw::game::alicia::kViewAspect,
                            bw::game::alicia::kPitchLimit, far,
                            bw::game::stage_class_cutoffs(stage_run_->package, far)});
    if (!view.has_value()) {
      std::cerr << "game_host: no draw of the stage is near its start\n";
      return false;
    }
    stage_run_->inspection = *view;
    std::cout << "stage_inspection eye=" << shortest_decimal(view->eye[0]) << ','
              << shortest_decimal(view->eye[1]) << ',' << shortest_decimal(view->eye[2])
              << " target=" << shortest_decimal(view->target[0]) << ','
              << shortest_decimal(view->target[1]) << ',' << shortest_decimal(view->target[2])
              << " near=" << view->near << '\n';
  }
#endif // BW_CAPTURE_TRACE
  return true;
}

// One line trace straight down by the character channel, every response
// Block, simple collision, with the face and the surface, for the first
// blocking hit; then the same reading complex collision, for the line only.
bool Host::place_her() {
  bw::math::Vector3f from{options_.place_x, options_.place_y, options_.place_z};
  bw::math::Vector3f to{options_.place_x, options_.place_y, options_.place_z - options_.place_drop};
  if (options_.spawn) {
    from = bw::math::Vector3f{stage_run_->spawn_trace.from[0], stage_run_->spawn_trace.from[1],
                              stage_run_->spawn_trace.from[2]};
    to = bw::math::Vector3f{stage_run_->spawn_trace.to[0], stage_run_->spawn_trace.to[1],
                            stage_run_->spawn_trace.to[2]};
  }
  place_from_ = from;
  bw::physics::QueryOptions query{};
  query.complexity = bw::physics::Complexity::Simple;
  query.return_face = true;
  query.return_surface = true;
  const bw::physics::Ask ask = bw::physics::by_channel(bw::physics::kChannelCharacter);
  std::array<bw::physics::Hit, 1> out{};
  const bw::physics::QueryResult simple =
      physics_scene_->trace(from, to, ask, query, bw::physics::QueryMode::Single, out);
  if (simple.count == 0U) {
    std::cerr << "game_host: the placing trace from " << shortest_decimal(from.x) << ','
              << shortest_decimal(from.y) << ',' << shortest_decimal(from.z) << " down "
              << shortest_decimal(from.z - to.z) << " m met no simple collision\n";
    return false;
  }
  floor_ = out[0];
  place_ = floor_.location + bw::math::Vector3f{0.0F, 0.0F, bw::game::alicia::kBodyBelowPlace};
  if (options_.spawn) {
    std::cout << "stage_floor body=" << floor_.body.value << " face=" << floor_.face
              << " point=" << shortest_decimal(floor_.location.x) << ','
              << shortest_decimal(floor_.location.y) << ',' << shortest_decimal(floor_.location.z)
              << '\n';
  }
  query.complexity = bw::physics::Complexity::Complex;
  const bw::physics::QueryResult complex =
      physics_scene_->trace(from, to, ask, query, bw::physics::QueryMode::Single, out);
  if (complex.count == 1U) {
    floor_complex_ = out[0];
  }
  return true;
}

bool Host::set_up_world() {
  world_ = bw::world::World::create(bw::world::WorldDescription{});
  // Her object stands her place's height above the ground, so her feet
  // are on it (alicia/view.hpp, contract 1): the origin, or the placing
  // trace's hit.
  bw::world::Transform place{};
  place.location = place_;
  // --spawn: she stands at the spawn's facing (stage_package.hpp, 6).
  if (options_.spawn) {
    constexpr float kRadians = 3.14159265358979F / 180.0F;
    place.rotation = bw::math::Quaternion4f::from_axis_angle(
        bw::math::Vector3f{0.0F, 0.0F, 1.0F}, stage_run_->spawn_trace.facing_degrees * kRadians);
  }
  const bw::world::ObjectResult object = world_->create_object(place);
  if (!object.ok()) {
    return fail("the world's object creation", object.error, "");
  }
  object_ = object.id;
  input_ = bw::input::PlayerInput::create(bw::input::PlayerInputDescription{});
  const bw::game::GameInput loaded = bw::game::load_game_input(*input_);
  if (!loaded.ok()) {
    return fail("loading the game's input", loaded.failure.error, loaded.failure.name);
  }
  evaluator_ = bw::camera::Evaluator::create(bw::camera::EvaluatorDescription{});
  // Her rigs' CollisionPush nodes ask the host's scene, empty without
  // --collision (bw/camera/evaluator.hpp, contract 1).
  sweep_ = std::make_unique<bw::camera::SceneSweep>(*physics_scene_);
  evaluator_->set_sweep_query(sweep_.get());
  controller_ = std::make_unique<bw::characters::PlayerController>(*world_, *input_, keys_);
  const bw::world::TickFunctionResult registered = world_->register_tick_function(
      "player controller", bw::world::Stage::BeforeSimulation, *controller_);
  if (!registered.ok()) {
    return fail("registering the player's controller", registered.error, "");
  }
  controller_->possess(object_);
  if (options_.placed || options_.spawn) {
    intent_.host = this;
    movement_ = std::make_unique<bw::characters::CharacterMovement>(
        *physics_scene_, bw::game::alicia::kMovement, intent_,
        bw::physics::by_channel(bw::physics::kChannelCharacter));
    const bw::world::TickFunctionResult moving = world_->register_movement(
        "her movement", bw::world::Stage::BeforeSimulation, object_, *movement_);
    if (!moving.ok()) {
      return fail("registering her movement", moving.error, "");
    }
    if (const bw::world::WorldError ordered = world_->add_prerequisite(moving.id, registered.id);
        ordered != bw::world::WorldError::None) {
      return fail("ordering her movement after the controller", ordered, "");
    }
  }
  const bw::game::alicia::ViewSetupFailure view = view_.setup(*input_, *controller_, *evaluator_);
  if (view.error == bw::game::alicia::ViewSetupError::RigsFailed) {
    return fail("loading Alicia's rigs", view.camera.error, view.camera.name);
  }
  if (view.error == bw::game::alicia::ViewSetupError::BindFailed) {
    return fail("binding Alicia's view action", view.input, "");
  }
  const bw::world::WorldError camera = world_->set_camera(*evaluator_, object_);
  if (camera != bw::world::WorldError::None) {
    return fail("setting the world's camera", camera, "");
  }
  logged_values_.assign(input_->action_count(), bw::input::ActionValue{});
  if (options_.script.empty()) {
    pad_ = bw::platform::macos::create_pad();
  }
  return true;
}

// The window's samples to key state, but the press that took the capture
// (cursor_capture.hpp, contract 8). Then the window is asked what the
// capture policy requests, from its actual state: a capture from the first
// focus or a press in the key window until Escape, focus loss or close; a
// refusal is asked again on the next loop only while still wanted
// (contract 7). The window releases by itself when it stops being key.
void Host::read_devices() {
  platform::InputSample sample{};
  while (window_->poll_input(sample)) {
    const std::optional<platform::MouseButton> button =
        sample.element == platform::InputElement::MouseLeft    ? platform::MouseButton::Left
        : sample.element == platform::InputElement::MouseRight ? platform::MouseButton::Right
        : sample.element == platform::InputElement::MouseMiddle
            ? platform::MouseButton::Middle
            : std::optional<platform::MouseButton>{};
    if (button.has_value() && sample.value > 0.0F && capture_.consume_press(*button)) {
      continue;
    }
    keys_.accumulate(sample);
  }
  capture_.actual(window_->cursor_captured());
  switch (capture_.request()) {
  case platform::CaptureRequest::Capture: {
    const bool held = window_->set_cursor_captured(true);
    if (!held && !capture_refused_) {
      std::cout << "capture refused\n";
    } else if (held && capture_refused_) {
      std::cout << "capture held\n";
    }
    capture_refused_ = !held;
    capture_.actual(window_->cursor_captured());
    break;
  }
  case platform::CaptureRequest::Release:
    static_cast<void>(window_->set_cursor_captured(false));
    capture_.actual(window_->cursor_captured());
    break;
  case platform::CaptureRequest::None:
    break;
  }
}

// Polled here, once per tick, and not with the window's samples on every
// loop: key state sums an axis's samples, and a loop that draws a frame
// again without a tick would hand the stick's position twice.
void Host::read_pad() {
  std::array<platform::InputSample, platform::kPadElementCount> samples{};
  const std::size_t count = pad_->poll(samples);
  for (std::size_t index = 0; index < count; ++index) {
    keys_.accumulate(samples[index]);
  }
  const bool connected = pad_->connected();
  if (connected != pad_connected_) {
    pad_connected_ = connected;
    std::cout << "pad connected=" << (connected ? 1 : 0) << '\n';
  }
}

bool Host::tick_world() {
  if (!options_.script.empty()) {
    for (const platform::ScriptCommand& command : platform::commands_at(script_, tick_)) {
      if (command.kind == platform::ScriptCommandKind::Set) {
        keys_.accumulate(command.sample);
      }
    }
  } else {
    read_pad();
  }
  keys_.begin_frame();
  const double now = time_.seconds();
  const double step =
      bw::engine::make_step(bw::engine::StepSettings{options_.fixed_step, bw::hosts::kLongestStep},
                            previous_seconds_, now);
  previous_seconds_ = now;
  const bw::world::TickReport report = world_->tick(step);
  if (report.camera_error != bw::camera::CameraError::None) {
    std::cerr << "game_host: the camera's evaluation failed at tick " << tick_ << ": "
              << camera_error_name(report.camera_error) << '\n';
    return false;
  }
  for (const bw::world::PrerequisiteCycle& cycle : report.cycles) {
    std::cout << "prerequisite_cycle function=" << cycle.function
              << " prerequisite=" << cycle.prerequisite << '\n';
  }
  if (options_.action_log) {
    log_actions();
  }
  const bw::world::Publication published = world_->publication();
  if (!published.camera_valid) {
    std::cerr << "game_host: the world published no valid camera at tick " << tick_ << '\n';
    return false;
  }
  asset_scene_->view = view_of(published.camera);
#if BW_CAPTURE_TRACE
  // --trace-view: the frame is drawn from the fixed inspection view; the
  // world's camera still drives her aim below.
  if (options_.trace_view) {
    const std::array<float, 5>& fixed = *options_.trace_view;
    bw::camera::Pose inspection = published.camera;
    inspection.location = bw::math::Vector3f{fixed[0], fixed[1], fixed[2]};
    inspection.yaw_degrees = fixed[3];
    inspection.pitch_degrees = fixed[4];
    asset_scene_->view = view_of(inspection);
  }
  // --inspect: the stage's inspection view (stage_package.hpp, 6a).
  if (options_.inspect) {
    constexpr float kDegrees = 180.0F / 3.14159265358979F;
    const float dx = stage_run_->inspection.target[0] - stage_run_->inspection.eye[0];
    const float dy = stage_run_->inspection.target[1] - stage_run_->inspection.eye[1];
    const float dz = stage_run_->inspection.target[2] - stage_run_->inspection.eye[2];
    bw::camera::Pose inspection = published.camera;
    inspection.location =
        bw::math::Vector3f{stage_run_->inspection.eye[0], stage_run_->inspection.eye[1],
                           stage_run_->inspection.eye[2]};
    inspection.yaw_degrees = std::atan2(dy, dx) * kDegrees;
    inspection.pitch_degrees = std::atan2(dz, std::sqrt((dx * dx) + (dy * dy))) * kDegrees;
    asset_scene_->view = view_of(inspection);
  }
#endif // BW_CAPTURE_TRACE
  for (const bw::world::PublishedObject& object : published.objects) {
    if (object.id == object_) {
      // The mesh is drawn her place's height below her object.
      asset_scene_->object_to_world =
          bw::math::Matrix4f::translation(
              bw::math::Vector3f{0.0F, 0.0F, -bw::game::alicia::kBodyBelowPlace}) *
          bw::math::Matrix4f::rotation_translation(object.transform.rotation,
                                                   object.transform.location);
#if BW_CAPTURE_TRACE
      her_object_ = bw::math::Matrix4f::rotation_translation(object.transform.rotation,
                                                             object.transform.location);
#endif // BW_CAPTURE_TRACE
    }
  }
  asset_scene_->camera_cut = published.camera_cut;
  asset_scene_->world_seconds = world_->clocks().world;
  asset_scene_->step_seconds = static_cast<float>(step);
  // --clip: her raised aim from the view (alicia/aim.hpp), then the model
  // scene's tick, at the model's place, before the frame.
  if (asset_scene_->animating && aim_.aim()) {
    aim_accepted_ = input_->state(input_->find_action(bw::game::kActionShoot))
                        .has(bw::input::ActionEvent::Fired);
    const bw::camera::Pose& pose = published.camera;
    const bw::animation::RequestError aimed =
        aim_.tick(asset_scene_->scene->player, static_cast<float>(step), aim_accepted_,
                  pose.location, bw::camera::forward(pose.yaw_degrees, pose.pitch_degrees), false);
    if (aimed != bw::animation::RequestError::None) {
      std::cerr << "game_host: the aim is refused at tick " << tick_ << ": error "
                << static_cast<unsigned>(aimed) << '\n';
      return false;
    }
  }
  if (asset_scene_->animating) {
    // With her movement the advance half ran inside the tick (HerIntent);
    // the pose is evaluated where movement left her.
    if (movement_ != nullptr) {
      bw::rendering::evaluate_model_scene(*asset_scene_->scene, asset_scene_->object_to_world);
    } else {
      bw::rendering::tick_model_scene(*asset_scene_->scene, static_cast<float>(step),
                                      asset_scene_->object_to_world);
    }
    if (!step_secondary(static_cast<float>(step))) {
      return false;
    }
  }
  if (stage_scene_ != nullptr && !step_gimmicks(step)) {
    return false;
  }
  if (asset_scene_->animating) {
#if BW_CAPTURE_TRACE
    if (trace_.is_open() && trace_root_ticks_ < kTraceRootTicks) {
      const bw::animation::LocalTransform moved = asset_scene_->scene->player.root_motion();
      for (std::size_t axis = 0; axis < 3U; ++axis) {
        trace_root_.at(axis) += moved.translation.at(axis);
      }
      ++trace_root_ticks_;
    }
#endif // BW_CAPTURE_TRACE
  }
  dump_due_ = false;
  if (!options_.script.empty() && !options_.dump.empty()) {
    for (const platform::ScriptCommand& command : platform::commands_at(script_, tick_)) {
      dump_due_ = dump_due_ || command.kind == platform::ScriptCommandKind::Mark;
    }
  }
  return true;
}

// Her movement's intent: the animation's advance half by the tick's step
// (model_scene.hpp, contract 1c), its root motion the move; with the move
// action off zero, the yaw of the stick's direction turned by the control
// rotation's yaw (x to the right, y forward), the way she is asked to face.
bw::characters::MovementIntent Host::HerIntent::intent(const bw::world::TickContext& context,
                                                       const bw::world::Transform& /*current*/) {
  bw::characters::MovementIntent intent{};
  if (host->asset_scene_->animating) {
    bw::rendering::advance_model_scene(*host->asset_scene_->scene,
                                       static_cast<float>(context.clocks.step));
    const bw::animation::LocalTransform moved = host->asset_scene_->scene->player.root_motion();
    intent.root_translation =
        bw::math::Vector3f{moved.translation[0], moved.translation[1], moved.translation[2]};
  }
  const bw::input::ActionValue stick =
      host->input_->state(host->input_->find_action(bw::game::kActionMove)).value;
  if (stick.x != 0.0F || stick.y != 0.0F) {
    constexpr float kDegrees = 180.0F / 3.14159265358979F;
    intent.yaw_degrees = host->controller_->control_rotation().yaw_degrees +
                         (std::atan2(stick.x, stick.y) * kDegrees);
  }
  return intent;
}

bool Host::step_gimmicks(double step) {
#if BW_CAPTURE_TRACE
  const bool starting = options_.start_gimmick && (*options_.start_gimmick)[0] == tick_;
  if (starting) {
    const auto slot = static_cast<std::uint32_t>((*options_.start_gimmick)[1]);
    const bw::game::GimmickError started = stage_run_->gimmicks.start(slot);
    if (started != bw::game::GimmickError::None) {
      std::cerr << "game_host: the start of gimmick slot " << slot << " is refused: error "
                << static_cast<unsigned>(started) << '\n';
      return false;
    }
  }
#endif // BW_CAPTURE_TRACE
  const bw::game::GimmickFailure updated = stage_run_->gimmicks.update(*physics_scene_, step);
  if (!updated.ok()) {
    std::cerr << "game_host: the gimmicks' update failed: error "
              << static_cast<unsigned>(updated.error) << " " << updated.detail << '\n';
    return false;
  }
  for (const bw::game::GimmickPart& part : stage_run_->gimmicks.parts()) {
    const bw::rendering::StageSceneFailure placed =
        bw::rendering::place_stage_preload(*stage_scene_->stage, part.preload, part.transform);
    if (!placed.ok()) {
      std::cerr << "game_host: "
                << bw::rendering::stage_scene_failure_text(placed, stage_scene_->stage_asset)
                << '\n';
      return false;
    }
  }
#if BW_CAPTURE_TRACE
  if (starting) {
    std::cout << "gimmick_start slot=" << (*options_.start_gimmick)[1] << " tick=" << tick_
              << " parts=" << stage_run_->gimmicks.parts().size() << " collisions="
              << stage_run_->gimmicks.collision_count(
                     static_cast<std::uint32_t>((*options_.start_gimmick)[1]))
              << '\n';
  }
#endif // BW_CAPTURE_TRACE
  return true;
}

// Her secondary rig (bw/rendering/model_scene.hpp, contract 1h): made at
// rest at the first evaluated pose, with the game's wind; then each tick
// the wind driven, the rig driven, stepped once with the world's step and
// written into her palette. With the trace, --secondary off makes no rig,
// nowind makes no wind, and --gust (a gust of the game's wind) and
// --secondary-reset act at their ticks.
bool Host::step_secondary(float step) {
  bw::rendering::ModelScene& scene = *asset_scene_->scene;
  bw::world::SecondaryRig& rig = asset_scene_->secondary;
  const std::array<float, bw::animation::kTransformFloats> world =
      rows_of(asset_scene_->object_to_world);
#if BW_CAPTURE_TRACE
  const bw::math::Matrix4f model = bw::math::Matrix4f::translation(
      bw::math::Vector3f{0.0F, 0.0F, -bw::game::alicia::kBodyBelowPlace});
  if (options_.secondary_mode == "off") {
    replay_.clean(tick_, scene.player.publication().model, her_object_, model);
    return true;
  }
  const bool windy = options_.secondary_mode != "nowind";
#else
  const bool windy = true;
#endif // BW_CAPTURE_TRACE
  const auto failed = [this](const bw::world::SecondaryRigFailure& failure) {
    std::cerr << "game_host: her secondary motion failed at tick " << tick_ << ": " << failure.text
              << '\n';
    return false;
  };
  if (!rig.attached()) {
#if BW_CAPTURE_TRACE
    // The pose it is attached at, before its own bones are written.
    const std::vector<float> attached_at(scene.player.publication().model.begin(),
                                         scene.player.publication().model.end());
#endif // BW_CAPTURE_TRACE
    const bw::world::SecondaryRigFailure attached =
        rig.attach(*physics_scene_, scene.player, world);
    if (attached.ok() && rig.attached() && windy && !wind_) {
      wind_ = bw::game::wind::WindDriver::create(rig.asset().header().wind, wind_sources_);
      if (!wind_) {
        std::cerr << "game_host: the game's wind found no room for its source\n";
        return false;
      }
    }
#if BW_CAPTURE_TRACE
    if (attached.ok() && rig.attached()) {
      replay_.begin(tick_, rig, scene.skeleton, attached_at, her_object_, model);
    }
#endif // BW_CAPTURE_TRACE
    return attached.ok() || failed(attached);
  }
#if BW_CAPTURE_TRACE
  if (options_.gust && static_cast<std::uint64_t>((*options_.gust)[0]) == tick_) {
    const std::array<float, 5>& gust = *options_.gust;
    if (wind_) {
      wind_->start_gust(bw::math::Vector3f{gust[1], gust[2], gust[3]}, gust[4]);
    }
  }
  // The reset's tick is not stepped (bw/world/secondary_rig.hpp, contract 2).
  if (options_.secondary_reset && *options_.secondary_reset == tick_) {
    const bw::world::SecondaryRigFailure reset = rig.reset(*physics_scene_, scene.player, world);
    replay_.reset(tick_);
    return reset.ok() || failed(reset);
  }
#endif // BW_CAPTURE_TRACE
  if (!(step > 0.0F)) {
    return true;
  }
  bw::game::wind::WindDriverStep blown{};
  if (wind_) {
    blown = wind_->drive(wind_sources_, step);
    if (!blown.ok) {
      std::cerr << "game_host: the game's wind lost its source at tick " << tick_ << '\n';
      return false;
    }
  }
#if BW_CAPTURE_TRACE
  replay_.before(scene.player.publication().model, step, her_object_, model, world[11],
                 bw::hosts::ReplayWind{blown.ok, rig.motion().time(), blown.gust_left,
                                       blown.gust_duration, blown.gust_strength,
                                       blown.gust_direction, blown.source.speed,
                                       blown.source.direction});
#endif // BW_CAPTURE_TRACE
  if (const bw::world::SecondaryRigFailure driven =
          rig.drive(*physics_scene_, scene.player, step, world, wind_sources_);
      !driven.ok()) {
    return failed(driven);
  }
  if (const bw::physics::PhysicsError stepped = physics_scene_->step(step);
      stepped != bw::physics::PhysicsError::None) {
    std::cerr << "game_host: the physics step failed at tick " << tick_ << ": "
              << physics_error_name(stepped) << '\n';
    return false;
  }
  const bw::world::SecondaryRigFailure finished = rig.finish(*physics_scene_, scene.player, world);
#if BW_CAPTURE_TRACE
  if (finished.ok()) {
    replay_.after(rig, scene.player.publication());
  }
#endif // BW_CAPTURE_TRACE
  return finished.ok() || failed(finished);
}

void Host::log_actions() {
  for (std::size_t index = 0; index < input_->action_count(); ++index) {
    const bw::input::ActionState& state = input_->state(input_->action_at(index));
    const bw::input::ActionValue before = logged_values_[index];
    logged_values_[index] = state.value;
    if (state.events == 0U) {
      continue;
    }
    const bool fired_alone =
        state.events == static_cast<std::uint8_t>(bw::input::ActionEvent::Fired);
    if (fired_alone && state.value == before) {
      continue;
    }
    std::cout << "action tick=" << tick_ << " name=" << input_->action_name(state.action)
              << " events=" << events_text(state) << " value=" << shortest_decimal(state.value.x)
              << ',' << shortest_decimal(state.value.y) << ',' << shortest_decimal(state.value.z)
              << '\n';
  }
}

bool Host::finish_tick() {
  if (!options_.script.empty()) {
    const bw::world::Publication published = world_->publication();
    const bw::camera::Pose& pose = published.camera;
    for (const platform::ScriptCommand& command : platform::commands_at(script_, tick_)) {
      if (command.kind != platform::ScriptCommandKind::Mark) {
        continue;
      }
      std::filesystem::path dump;
      if (!options_.dump.empty()) {
        dump = options_.dump / (command.name + ".png");
        if (!write_dump_file(dump)) {
          return false;
        }
      }
#if BW_CAPTURE_TRACE
      if (trace_.is_open() && !write_trace_capture(command.name, published)) {
        return false;
      }
      if (light_trace_ != nullptr && !light_trace_->write(command.name, *stage_scene_)) {
        return false;
      }
#endif // BW_CAPTURE_TRACE
      const std::array numbers{static_cast<float>(world_->clocks().world),
                               pose.location.x,
                               pose.location.y,
                               pose.location.z,
                               pose.yaw_degrees,
                               pose.pitch_degrees,
                               bw::camera::vertical_fov_degrees(pose)};
      std::array<std::string, numbers.size()> text{};
      for (std::size_t index = 0; index < numbers.size(); ++index) {
        text[index] = shortest_decimal(numbers[index]);
      }
      std::ostringstream line;
      line << "mark=" << command.name << " tick=" << tick_ << " time=" << text[0]
           << " pose=" << text[1] << ',' << text[2] << ',' << text[3] << " yaw=" << text[4]
           << " pitch=" << text[5] << " fov=" << text[6]
           << " cut=" << (published.camera_cut ? 1 : 0) << " rigs=";
      bool first = true;
      for (const bw::camera::StackEntry& entry : evaluator_->stack()) {
        line << (first ? "" : ",") << evaluator_->rig_name(entry.rig) << ':'
             << shortest_decimal(entry.weight);
        first = false;
      }
      line << " actions=";
      first = true;
      for (std::size_t index = 0; index < input_->action_count(); ++index) {
        const bw::input::ActionState& state = input_->state(input_->action_at(index));
        if (state.has(bw::input::ActionEvent::Fired)) {
          line << (first ? "" : ",") << input_->action_name(state.action);
          first = false;
        }
      }
      if (options_.placed || options_.spawn) {
        // Her object as the world published it (bw/world/world.hpp,
        // contract 6: every object is published).
        const bw::world::PublishedObject* her = nullptr;
        for (const bw::world::PublishedObject& published_object : published.objects) {
          if (published_object.id == object_) {
            her = &published_object;
          }
        }
        if (her == nullptr) {
          std::cerr << "game_host: the world's publication of tick " << tick_
                    << " holds no transform of her object\n";
          return false;
        }
        const bw::math::Vector3f& object = her->transform.location;
        line << " place=" << shortest_decimal(object.x) << ',' << shortest_decimal(object.y) << ','
             << shortest_decimal(object.z) << " floor=" << hit_text(floor_) << " floor_complex="
             << (floor_complex_.has_value() ? hit_text(*floor_complex_) : "none") << " push=";
        const bw::camera::Evaluation& evaluation = evaluator_->evaluation();
        for (std::uint32_t index = 0; index < evaluation.push_factor_count; ++index) {
          line << (index == 0U ? "" : ",") << shortest_decimal(evaluation.push_factors[index]);
        }
        const bw::math::Vector3f pivot =
            object + bw::math::Vector3f{0.0F, 0.0F, bw::game::alicia::kPivotHeight};
        line << " arm=" << shortest_decimal((pose.location - pivot).length());
      }
      if (stage_scene_ != nullptr) {
        line << " stage=" << stage_scene_->package.view.header().instance_count << ','
             << stage_scene_->stage->instances.extent() << ','
             << std::count_if(
                    stage_scene_->stage->entries.begin(), stage_scene_->stage->entries.end(),
                    [](const bw::rendering::StagePackageScene::Entry& entry) { return entry.sky; });
        // The draws the visibility volumes test, and those shown this frame.
        std::size_t tested = 0;
        std::size_t shown = 0;
        for (const bw::rendering::StagePackageScene::Entry& entry : stage_scene_->stage->entries) {
          if (entry.volume != bw::rendering::kNoStageVolume) {
            ++tested;
            shown += entry.shown ? 1U : 0U;
          }
        }
        line << " volumes=" << shown << ',' << tested;
      }
      if (!dump.empty()) {
        line << " dump=" << dump.string();
      }
      // Flushed so the line survives a process ended by a signal.
      std::cout << line.str() << '\n' << std::flush;
    }
  }
  world_->clear_camera_cut();
#if BW_CAPTURE_TRACE
  if (trace_.is_open() && tick_ == platform::last_tick(script_)) {
    return write_trace_probes();
  }
#endif // BW_CAPTURE_TRACE
  return true;
}

// The fence has no write pending here: it is new, or the previous dump's
// write was waited on by the lock, or the frame that recorded it was not
// drawn and its replay stopped before the write.
bool Host::prepare_dump(const rhi::TextureDescription& back_buffer) {
  const rhi::StagingLayout layout = rhi::staging_layout(back_buffer, 0);
  if (staging_.get() == nullptr || layout.width != staging_layout_.width ||
      layout.height != staging_layout_.height || layout.row_pitch != staging_layout_.row_pitch ||
      layout.total_bytes != staging_layout_.total_bytes) {
    staging_.reset();
    rhi::StagingBufferResult staging =
        device_->create_staging_buffer(layout.total_bytes, "game_host dump staging");
    if (!staging.ok()) {
      fail("dump staging buffer creation", staging.error(), staging.detail());
      return false;
    }
    staging_ = std::move(staging.value());
    staging_layout_ = layout;
  }
  fence_->reset();
  return true;
}

bool Host::read_dump() {
  const rhi::StagingLockResult locked =
      device_->lock_staging(*staging_, *fence_, rhi::WaitPolicy::Block);
  if (!locked.ok()) {
    fail("locking the dump's staging buffer", locked.error(), locked.detail());
    return false;
  }
  const bw::capture::PngError packed =
      bw::capture::pack_bgra8_rows(locked.value().bytes, staging_layout_.row_pitch,
                                   staging_layout_.width, staging_layout_.height, rgba_);
  const rhi::StagingError unlocked = device_->unlock_staging(*staging_);
  if (packed != bw::capture::PngError::None) {
    fail("packing the dump's rows", packed, "");
    return false;
  }
  if (unlocked != rhi::StagingError::None) {
    fail("unlocking the dump's staging buffer", unlocked, "");
    return false;
  }
  const bw::capture::PngError encoded =
      bw::capture::encode_png_rgba8(staging_layout_.width, staging_layout_.height, rgba_, png_);
  if (encoded != bw::capture::PngError::None) {
    fail("encoding the dump as PNG", encoded, "");
    return false;
  }
  return true;
}

bool Host::write_dump_file(const std::filesystem::path& path) {
  errno = 0;
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (file) {
    file.write(reinterpret_cast<const char*>(png_.data()),
               static_cast<std::streamsize>(png_.size()));
    file.close();
  }
  if (!file) {
    const int error = errno;
    std::cerr << "game_host: writing the dump " << path.string()
              << " failed: " << (error != 0 ? std::strerror(error) : "the stream reported an error")
              << '\n';
    return false;
  }
  return true;
}

#if BW_CAPTURE_TRACE
// The mark's frame as it was drawn: its tick (the steps taken, 1 for the
// first tick's frame), the camera, her object and the model under it, every
// bone, and three vertices of copy 0 in the world, read back from the
// frame's deformation copy, or from the cooked stream for a model the feed
// did not deform.
// The mark's aim state: whether her weapon is raised, whether the shoot
// action gave an accepted input this tick, the raised state's seconds left,
// its blend, the target direction and the end bone's aimed axis in the
// world, the pitch limit's index and the limit applied, and the clip each
// layer's newest source plays (the posture, alicia/aim.hpp, contract 3);
// null without an aim.
// The mark's secondary rig: each body's world place and velocities after
// the last step and the place the last drive gave it (its kinematic target
// or animated rest frame), in the asset's order; [] without a rig.
std::string Host::secondary_trace(const bw::world::SecondaryRig& rig) {
  std::ostringstream text;
  text << '[';
  if (rig.attached()) {
    const std::span<const bw::physics::SecondaryPlace> targets = rig.motion().places();
    const std::span<const bw::physics::SecondaryBodyState> states = rig.states();
    const auto vec = [&text](const bw::math::Vector3f& v) {
      text << '[' << trace::number(v.x) << ',' << trace::number(v.y) << ',' << trace::number(v.z)
           << ']';
    };
    const auto quat = [&text](const bw::math::Quaternion4f& q) {
      text << '[' << trace::number(q.x) << ',' << trace::number(q.y) << ',' << trace::number(q.z)
           << ',' << trace::number(q.w) << ']';
    };
    for (std::size_t k = 0; k < states.size(); ++k) {
      const bw::physics::SecondaryBodyState& state = states[k];
      text << (k == 0U ? "" : ",") << "{\"index\":" << k << ",\"position\":";
      vec(state.place.position);
      text << ",\"rotation\":";
      quat(state.place.rotation);
      text << ",\"linear\":";
      vec(state.linear);
      text << ",\"angular\":";
      vec(state.angular);
      text << ",\"target_position\":";
      vec(targets[k].position);
      text << ",\"target_rotation\":";
      quat(targets[k].rotation);
      text << '}';
    }
  }
  text << ']';
  return text.str();
}

std::string Host::aim_trace(const bw::rendering::ModelScene& scene, std::span<const float> bones,
                            const bw::math::Matrix4f& object) const {
  if (!aim_.aim()) {
    return "null";
  }
  const bw::animation::BoundAimRecord record = scene.bound_rig.view.aim(*aim_.aim());
  const std::span<const float> end = bones.subspan(std::size_t{record.end_bone} * 12U, 12U);
  std::array<float, 3> model{};
  for (std::size_t r = 0; r < 3U; ++r) {
    model.at(r) = (end[(r * 4U)] * record.axis[0]) + (end[(r * 4U) + 1U] * record.axis[1]) +
                  (end[(r * 4U) + 2U] * record.axis[2]);
  }
  // Row vectors: a direction d in the model goes to d * M in the world.
  std::array<float, 3> world{};
  for (std::size_t c = 0; c < 3U; ++c) {
    world.at(c) = (model[0] * object.m.at(0).at(c)) + (model[1] * object.m.at(1).at(c)) +
                  (model[2] * object.m.at(2).at(c));
  }
  const bw::game::alicia::AimTarget& target = aim_.last();
  std::ostringstream text;
  text << "{\"raised\":" << (aim_.lifetime().active() ? "true" : "false")
       << ",\"accepted\":" << (aim_accepted_ ? "true" : "false")
       << ",\"seconds_left\":" << trace::number(aim_.lifetime().seconds_left())
       << ",\"blend\":" << trace::number(scene.player.aim_weight(*aim_.aim())) << ",\"target\":"
       << trace::numbers(std::array{target.direction.x, target.direction.y, target.direction.z})
       << ",\"end_axis\":" << trace::numbers(world) << ",\"limit_index\":" << target.limit_index
       << ",\"limit_degrees\":"
       << (target.limit_degrees ? trace::number(*target.limit_degrees) : std::string("null"))
       << ",\"clamped\":" << (target.clamped ? "true" : "false") << ",\"layers\":{";
  const char* separator = "";
  for (std::uint32_t layer = 0; layer < scene.bound_rig.view.layer_count(); ++layer) {
    const std::uint32_t count = scene.player.live_source_count(layer);
    if (count == 0U) {
      continue;
    }
    const bw::animation::LiveSource live = scene.player.live_source(layer, count - 1U);
    const auto held = std::find_if(scene.sources.begin(), scene.sources.end(),
                                   [&live](const auto& s) { return s->source == live.source; });
    text << separator << '"' << scene.bound_rig.view.layer_name(layer) << "\":{\"clip\":\""
         << (held == scene.sources.end() ? std::string("unknown") : std::string((*held)->id.view()))
         << "\",\"seconds\":" << trace::number(live.seconds)
         << ",\"weight\":" << trace::number(live.weight) << '}';
    separator = ",";
  }
  text << "}}";
  return text.str();
}

bool Host::write_trace_capture(std::string_view name, const bw::world::Publication& published) {
  const bw::camera::Pose& pose = published.camera;
  bw::math::Matrix4f object{bw::math::Matrix4f::translation(bw::math::Vector3f{0.0F, 0.0F, 0.0F})};
  for (const bw::world::PublishedObject& o : published.objects) {
    if (o.id == object_) {
      object = bw::math::Matrix4f::rotation_translation(o.transform.rotation, o.transform.location);
    }
  }
  const bw::math::Matrix4f model = bw::math::Matrix4f::translation(
      bw::math::Vector3f{0.0F, 0.0F, -bw::game::alicia::kBodyBelowPlace});
  const bw::math::Vector3f forward = bw::camera::forward(pose.yaw_degrees, pose.pitch_degrees);
  const bw::math::Vector3f right = bw::camera::right(pose.yaw_degrees);
  const bw::math::Vector3f up = bw::camera::up(pose.yaw_degrees, pose.pitch_degrees);
  const auto vec = [](const bw::math::Vector3f& v) {
    return trace::numbers(std::array{v.x, v.y, v.z});
  };
  const std::uint32_t evaluated = tick_ + 1U;
  bw::rendering::ModelScene& scene = *asset_scene_->scene;
  std::ostringstream line;
  line << "{\"file\":\"" << name << ".png\",\"tick\":" << evaluated
       << ",\"time_seconds\":" << trace::number(static_cast<float>(evaluated * options_.fixed_step))
       << ",\"asset_ids\":[\"" << options_.asset << "\"" << (options_.clip.empty() ? "" : ",\"")
       << options_.clip << (options_.clip.empty() ? "" : "\"")
       << "],\"clip_id\":" << (options_.clip.empty() ? "null" : "\"" + options_.clip + "\"")
       << ",\"clip_frame\":";
  float clip_frame = 0.0F;
  if (!options_.clip.empty() && !scene.sources.empty()) {
    clip_frame = scene.player.layer_report(0).phase * scene.sources.front()->clip.header().end;
  }
  line << trace::number(clip_frame) << ",\"object_matrix\":" << trace::matrix(object)
       << ",\"model_matrix\":" << trace::matrix(model)
       << ",\"camera\":{\"position\":" << vec(pose.location)
       << ",\"yaw_degrees\":" << trace::number(pose.yaw_degrees)
       << ",\"pitch_degrees\":" << trace::number(pose.pitch_degrees)
       << ",\"forward\":" << vec(forward) << ",\"right\":" << vec(right) << ",\"up\":" << vec(up)
       << ",\"world_to_view\":"
       << trace::matrix(bw::math::Matrix4f::look_at(pose.location, pose.location + forward,
                                                    bw::math::up_axis<float>()))
       << "},\"bones\":[";
  // The published model-space pose with a clip; without one the player
  // evaluates nothing and the model is drawn at its bind pose.
  const bw::animation::Publication publication = scene.player.publication();
  const std::span<const float> bones = options_.clip.empty() || publication.model.empty()
                                           ? std::span<const float>(scene.skeleton.bind)
                                           : publication.model;
  const std::uint32_t count = scene.skeleton.bone_count();
  for (std::uint32_t b = 0; b < count; ++b) {
    const bw::math::Matrix4f bone = row_matrix(bones.subspan(std::size_t{b} * 12U, 12U));
    const std::int32_t parent = scene.skeleton.parents[b];
    const bw::math::Matrix4f local =
        parent < 0 ? bone
                   : bone * affine_inverse(row_matrix(
                                bones.subspan(static_cast<std::size_t>(parent) * 12U, 12U)));
    line << (b == 0U ? "" : ",") << "{\"name\":\"" << scene.skeleton.names[b]
         << "\",\"local\":" << local_text(local) << ",\"model_matrix\":" << trace::matrix(bone)
         << "}";
  }
  line << "],\"morph_weights\":[";
  for (std::size_t t = 0; t < publication.track_names.size(); ++t) {
    line << (t == 0U ? "" : ",") << "{\"id\":\"" << publication.track_names[t]
         << "\",\"weight\":" << trace::number(publication.track_values[t]) << "}";
  }
  line << "],\"aim\":" << aim_trace(scene, bones, object) << ",\"material_weights\":[],"
       << "\"bodies\":" << secondary_trace(asset_scene_->secondary) << ",\"vertex_probes\":[";
  std::vector<std::byte> copy;
  if (trace_copy_in_frame_) {
    const rhi::StagingLockResult locked =
        device_->lock_staging(*trace_staging_, *trace_fence_, rhi::WaitPolicy::Block);
    if (!locked.ok()) {
      fail("locking the trace's staging buffer", locked.error(), locked.detail());
      return false;
    }
    copy.assign(locked.value().bytes.begin(), locked.value().bytes.end());
    if (device_->unlock_staging(*trace_staging_) != rhi::StagingError::None) {
      std::cerr << "game_host: unlocking the trace's staging buffer failed\n";
      return false;
    }
  }
  const bw::geometry::MeshAssetView& mesh = scene.model.mesh_view;
  // Which draws are bound whole to one bone (skinned_instances.hpp,
  // contract 5), and to which: every cluster of such a draw names it.
  std::vector<std::uint32_t> rigid(mesh.draw_count(), bw::geometry::kNoClusterBone);
  for (std::uint32_t c = 0; c < mesh.cluster_count(); ++c) {
    const bw::geometry::MeshClusterRecord cluster = mesh.cluster(c);
    if (cluster.bone == bw::geometry::kNoClusterBone) {
      continue;
    }
    if (rigid.at(cluster.draw) != bw::geometry::kNoClusterBone &&
        rigid.at(cluster.draw) != cluster.bone) {
      std::cerr << "game_host: the trace finds draw " << cluster.draw << " bound to two bones\n";
      return false;
    }
    rigid.at(cluster.draw) = cluster.bone;
  }
  const auto has_tangent = [&mesh](std::uint32_t g) {
    const bw::geometry::VertexStreamLayout layout = mesh.layout(mesh.group(g));
    for (std::uint32_t a = 0; a < layout.attribute_count; ++a) {
      if (layout.attributes.at(a).attribute == bw::geometry::VertexAttribute::Tangent) {
        return true;
      }
    }
    return false;
  };
  // The probes, one draw per group: the first and the last weighted
  // tangent-bearing draws, and the first tangent-bearing draw bound whole
  // to one bone when the mesh has one; vertex 0 of each.
  std::vector<std::uint32_t> probes;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    if (has_tangent(g) && rigid.at(g) == bw::geometry::kNoClusterBone) {
      probes.push_back(g);
      break;
    }
  }
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    if (has_tangent(g) && rigid.at(g) != bw::geometry::kNoClusterBone) {
      probes.push_back(g);
      break;
    }
  }
  for (std::uint32_t g = mesh.group_count(); g-- > 0;) {
    if (has_tangent(g) && rigid.at(g) == bw::geometry::kNoClusterBone) {
      probes.push_back(g);
      break;
    }
  }
  // Without the feed the model is drawn from the cooked streams with no
  // bone (a stage scene's frames). With it, a bone holds the identity until
  // a pose is published (bone_buffer.hpp, contract 1), which only a played
  // clip's ticks do.
  const bool fed = asset_scene_->declares_feed && scene.has_feed;
  const std::span<const float> skinning =
      fed && !options_.clip.empty() ? publication.skinning : std::span<const float>{};
  const bw::math::Matrix4f to_world = model * object;
  for (std::size_t p = 0; p < probes.size(); ++p) {
    const std::uint32_t g = probes.at(p);
    const bw::geometry::MeshGroupRecord group = mesh.group(g);
    const bw::geometry::VertexStreamLayout layout = mesh.layout(group);
    // A group has a copy when it is shaped or holds a weighted draw.
    bool expect_copy = group.morph_set != bw::geometry::kNoMorphSet;
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      expect_copy = expect_copy || rigid.at(d) == bw::geometry::kNoClusterBone;
    }
    expect_copy = expect_copy && fed;
    std::span<const std::byte> stream = mesh.stream_bytes(group, 0);
    if (expect_copy) {
      const bw::geometry::CopyRange range =
          copy.empty() ? bw::geometry::CopyRange{}
                       : bw::geometry::copy_range(scene.feed, scene.feed_ids[0], g);
      if (range.buffer == nullptr || range.offset + range.size > copy.size() ||
          range.size < layout.streams.at(0).stride) {
        std::cerr << "game_host: the trace finds no readable deformation copy of group " << g
                  << (copy.empty() ? " (no copy read back in this frame)"
                                   : " (outside the readback)")
                  << "\n";
        return false;
      }
      stream = std::span<const std::byte>(copy).subspan(range.offset, range.size);
    }
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<float, 4> tangent{};
    for (std::uint32_t a = 0; a < layout.attribute_count; ++a) {
      const bw::geometry::VertexAttributeDescription& d = layout.attributes.at(a);
      if (d.stream != 0U) {
        continue;
      }
      const std::byte* at = stream.data() + d.offset;
      if (d.attribute == bw::geometry::VertexAttribute::Position) {
        std::memcpy(position.data(), at, sizeof(position));
      } else if (d.attribute == bw::geometry::VertexAttribute::Normal ||
                 d.attribute == bw::geometry::VertexAttribute::Tangent) {
        std::array<std::int16_t, 4> packed{};
        std::memcpy(packed.data(), at, sizeof(packed));
        for (std::size_t c = 0; c < 4U; ++c) {
          const float value = std::max(-1.0F, static_cast<float>(packed.at(c)) / 32767.0F);
          if (d.attribute == bw::geometry::VertexAttribute::Tangent) {
            tangent.at(c) = value;
          } else if (c < 3U) {
            normal.at(c) = value;
          }
        }
      }
    }
    // The draw's bone, as the vertex shader applies it (record_draw.hlsli,
    // bw_record_position and bw_record_bone_direction): three rows of four
    // of the published skinning transform, the identity before one.
    const std::uint32_t bone = rigid.at(g);
    const bool boned = bone != bw::geometry::kNoClusterBone && !skinning.empty();
    const auto bone_apply = [&](const std::array<float, 3>& v, float w) {
      if (!boned) {
        return v;
      }
      const std::span<const float> r =
          skinning.subspan(std::size_t{bone} * bw::geometry::kBoneTransformFloats, 12U);
      std::array<float, 3> out{};
      for (std::size_t row = 0; row < 3U; ++row) {
        out.at(row) = (r[(row * 4U) + 0U] * v[0]) + (r[(row * 4U) + 1U] * v[1]) +
                      (r[(row * 4U) + 2U] * v[2]) + (r[(row * 4U) + 3U] * w);
      }
      return out;
    };
    const auto place = [&to_world](const std::array<float, 3>& v, float w) {
      std::array<float, 3> out{};
      for (std::size_t c = 0; c < 3U; ++c) {
        out.at(c) = (v[0] * to_world.m[0][c]) + (v[1] * to_world.m[1][c]) +
                    (v[2] * to_world.m[2][c]) + (w * to_world.m[3][c]);
      }
      return out;
    };
    // Directions normalized after the instance transform, as the vertex
    // shader does.
    const auto unit = [](std::array<float, 3> v) {
      const float length = std::sqrt((v[0] * v[0]) + (v[1] * v[1]) + (v[2] * v[2]));
      for (float& c : v) {
        c /= length;
      }
      return v;
    };
    const std::array<float, 3> n = unit(place(bone_apply(normal, 0.0F), 0.0F));
    const std::array<float, 3> t =
        unit(place(bone_apply({tangent[0], tangent[1], tangent[2]}, 0.0F), 0.0F));
    line << (p == 0U ? "" : ",") << "{\"mesh_id\":\"" << options_.asset << "\",\"draw\":" << g
         << ",\"vertex\":0,\"path\":\""
         << (expect_copy ? "copy"
                         : (fed && bone != bw::geometry::kNoClusterBone ? "bone" : "cooked"))
         << "\"";
    if (bone != bw::geometry::kNoClusterBone) {
      line << ",\"bone\":" << bone;
    }
    line << ",\"position\":" << trace::numbers(place(bone_apply(position, 1.0F), 1.0F))
         << ",\"normal\":" << trace::numbers(n)
         << ",\"tangent\":" << trace::numbers(std::array{t[0], t[1], t[2], tangent[3]}) << "}";
  }
  line << ']';
  if (!options_.surface.empty() || !options_.surface_baseline.empty()) {
    std::string surface;
    if (!surface_capture(name, copy, skinning, to_world, surface)) {
      return false;
    }
    if (!surface.empty()) {
      line << ",\"surface\":" << surface;
    }
  }
  line << '}';
  trace_ << line.str() << '\n' << std::flush;
  return static_cast<bool>(trace_);
}

// The mark's final surface (surface_probe.hpp): written with --surface,
// and probed against the baseline's with --surface-baseline, the regions
// her rig's output bones.
bool Host::surface_capture(std::string_view name, std::span<const std::byte> copy,
                           std::span<const float> skinning, const bw::math::Matrix4f& to_world,
                           std::string& text) {
  const auto failed = [](std::string_view detail) {
    std::cerr << "game_host: the surface probe " << detail << '\n';
    return false;
  };
  const bw::rendering::ModelScene& scene = *asset_scene_->scene;
  bw::hosts::SurfaceLayout layout;
  std::vector<bw::hosts::SurfaceVertex> vertices;
  if (const std::string captured =
          bw::hosts::capture_surface(scene, asset_scene_->declares_feed && scene.has_feed, copy,
                                     skinning, to_world, layout, vertices);
      !captured.empty()) {
    return failed(captured);
  }
  const std::string file = std::string(name) + ".surface.bin";
  if (!options_.surface.empty()) {
    if (const std::string written = bw::hosts::write_surface(options_.surface / file, vertices);
        !written.empty()) {
      return failed(written);
    }
  }
  if (options_.surface_baseline.empty()) {
    return true;
  }
  std::vector<bw::hosts::SurfaceVertex> baseline;
  if (const std::string read =
          bw::hosts::read_surface(options_.surface_baseline / file, vertices.size(), baseline);
      !read.empty()) {
    return failed(read);
  }
  text = bw::hosts::surface_probe_text(
      layout, scene.skeleton, asset_scene_->secondary.motion().output_bones(), baseline, vertices);
  return true;
}

// The run's probes, evaluated by the engine's own functions: the frame's
// axes, a +90 degree yaw and a positive pitch, the root motion summed over
// the clip's frames 0 to 59, the placing traces and the control fixture.
bool Host::write_trace_probes() {
  const auto vec = [](const bw::math::Vector3f& v) {
    return trace::numbers(std::array{v.x, v.y, v.z});
  };
  std::ostringstream line;
  line << "{\"probes\":true,\"fixed_step_seconds\":"
       << trace::number(static_cast<float>(options_.fixed_step)) << ",\"basis\":["
       << vec(bw::math::forward_axis<float>()) << "," << vec(bw::math::right_axis<float>()) << ","
       << vec(bw::math::up_axis<float>())
       << "],\"yaw90_forward\":" << vec(bw::camera::forward(90.0F, 0.0F))
       << ",\"positive_pitch_forward\":" << vec(bw::camera::forward(0.0F, 30.0F));
  if (!options_.clip.empty() && !asset_scene_->scene->sources.empty()) {
    line << ",\"root_probe\":{\"clip_id\":\"" << options_.clip << "\",\"bone\":\""
         << asset_scene_->scene->skeleton.names[0] << "\",\"start_frame\":0,\"end_frame\":"
         << trace::number(
                static_cast<float>(trace_root_ticks_ * options_.fixed_step *
                                   asset_scene_->scene->sources.front()->clip.header().rate))
         << ",\"ticks\":" << trace_root_ticks_ << "},\"root_engine\":[";
    for (std::size_t axis = 0; axis < 3U; ++axis) {
      // The shortest decimal that reads back as the summed double.
      std::array<char, 32> text{};
      const std::to_chars_result written =
          std::to_chars(text.data(), text.data() + text.size(), trace_root_.at(axis));
      line << (axis == 0U ? "" : ",") << std::string_view(text.data(), written.ptr);
    }
    line << "]";
  }
  if (options_.placed || options_.spawn) {
    const auto ray = [&](const bw::physics::Hit& hit) {
      return "{\"origin\":" +
             trace::numbers(std::array{place_from_.x, place_from_.y, place_from_.z}) +
             ",\"direction\":[0,0,-1],\"distance\":" + trace::number(hit.distance) +
             ",\"face\":" + std::to_string(hit.face) +
             ",\"surface\":" + std::to_string(hit.surface.value) + "}";
    };
    line << ",\"floor\":{\"simple\":" << ray(floor_)
         << ",\"complex\":" << (floor_complex_.has_value() ? ray(*floor_complex_) : "null") << "}";
  }
  std::string failure;
  const std::optional<trace::ControlFixture> fixture = trace::control_fixture(failure);
  if (!fixture.has_value()) {
    std::cerr << "game_host: the trace's control fixture failed: " << failure << '\n';
    return false;
  }
  const auto frame = [](const std::array<float, 9>& f) {
    return "[" + trace::numbers(std::span(f).first(3)) + "," +
           trace::numbers(std::span(f).subspan(3, 3)) + "," + trace::numbers(std::span(f).last(3)) +
           "]";
  };
  line << ",\"control_fixture\":{\"id\":\"synthetic.two_bone_one_root\",\"source_points\":"
       << trace::numbers(fixture->points) << ",\"expected_bind_frames\":["
       << frame(fixture->expected_bind_frame) << "]},\"control_frames\":["
       << frame(fixture->bind_frame) << "," << frame(fixture->turned_frame) << "]}";
  trace_ << line.str() << '\n' << std::flush;
  return static_cast<bool>(trace_);
}
#endif // BW_CAPTURE_TRACE

// The replay stopped at the pass that would have acquired the back buffer,
// and a mismatch holds nothing (viewport.hpp, after_acquire), so the resize
// is accepted in the frame being recorded (validate_resize). The frame is
// not drawn: it gets no end_frame and is not counted, and the next loop
// iteration records it again under the same frame number; what the replay
// ran before the failed pass (any transition of the replaced back buffer)
// is submitted with that frame, and the replaced back buffer stays alive in
// the delete queue until the frame completes. The size is the window's
// current pixel size, not a size from an earlier event.
Host::FrameOutcome Host::resize_after_mismatch() {
  if (resized_after_mismatch_) {
    std::cerr << "game_host: frame execute failed: the back buffer's size still differs from the "
                 "viewport's after the viewport was resized to the window's pixel size\n";
    return FrameOutcome::Failed;
  }
  const platform::PixelSize pixels = window_->pixel_size();
  const rhi::Status<rhi::ViewportError> resized =
      device_->resize_viewport(*viewport_, rhi::Extent2{pixels.width, pixels.height});
  if (!resized.ok()) {
    fail("viewport resize after a back buffer size mismatch", resized.error(), resized.detail());
    return FrameOutcome::Failed;
  }
  resized_after_mismatch_ = true;
  return FrameOutcome::Resized;
}

void Host::shut_down() {
  if (device_ != nullptr) {
    device_->wait_idle();
  }
  list_.reset();
  graph_.reset();
  asset_scene_ = nullptr;
  scene_.reset();
  // The world's tick and the physics scene go with the host, in the order
  // of their declarations.
  staging_.reset();
  fence_.reset();
#if BW_CAPTURE_TRACE
  trace_staging_.reset();
  trace_fence_.reset();
  light_trace_.reset();
#endif // BW_CAPTURE_TRACE
  viewport_.reset();
  device_.reset();
  window_.reset();
}

} // namespace

// An exception (allocation, path handling) is a failure like any other: one
// line on stderr and exit 1. The host's members are declared in teardown
// order, so leaving by an exception destroys the frame graph, the command
// list, the resources, the viewport, the device (which waits for the GPU)
// and the window in that order.
int main(int argc, char** argv) {
  try {
    const std::span<char*> raw(argv, static_cast<std::size_t>(argc));
    std::vector<std::string_view> arguments;
    arguments.reserve(raw.size());
    for (std::size_t i = 1; i < raw.size(); ++i) {
      arguments.emplace_back(raw[i]);
    }
    bw::hosts::GameHostParse parse = bw::hosts::parse_game_host_options(arguments);
    if (parse.error != bw::hosts::OptionError::None) {
      std::cerr << "game_host: usage error " << static_cast<unsigned>(parse.error) << ": "
                << parse.argument;
      if (!parse.reason.empty()) {
        std::cerr << " " << parse.reason;
      }
      std::cerr << '\n' << bw::hosts::game_host_usage() << '\n';
      return 2;
    }
    bw::hosts::GameHostOptions options = std::move(parse.options);
    if (options.shaders.empty()) {
      std::filesystem::path directory;
      std::string detail;
      if (!bw::platform::executable_directory(directory, detail)) {
        std::cerr << "game_host: resolving the executable's directory for the default --shaders "
                     "failed: "
                  << detail << '\n';
        return 1;
      }
      options.shaders = directory / "shaders" / "metal";
    }
    Host host(std::move(options));
    const int code = host.run();
    host.shut_down();
    return code;
  } catch (const std::exception& error) {
    std::cerr << "game_host: unexpected exception: " << error.what() << '\n';
    return 1;
  } catch (...) {
    std::cerr << "game_host: unexpected exception of unknown type\n";
    return 1;
  }
}

// dev_viewer: a windowed composition of the runtime that draws a
// converted model through the engine's model scene
// (bw/rendering/model_scene.hpp), the draw game_host makes with --asset,
// under the game's camera or an orbit the user moves
// (bw/development/preview/camera.hpp), and
// writes the frame to a PNG file on request (bw/capture/png.hpp). The model
// scene writes light into scene colour and the post chain
// (bw/rendering/postprocess/post_chain.hpp) takes it to the back buffer,
// B8G8R8A8Unorm, which receives values the chain has already encoded
// (bw/rendering/rhi/viewport.hpp, invariant 7). It composes the window
// (bw/platform/os/macos/window.hpp), the Metal device and the viewport on
// the window's surface (bw/rendering/rhi/device.hpp,
// viewport.hpp), one frame graph (bw/rendering/graph/builder.hpp) with the
// schedule policy of the device's backend, and a frame loop on the main
// thread, as game_host does.
//
// Command line: bw/dev_viewer/viewer_options.hpp states the rows and
// parses them; at least one --asset is required. Without --shaders the
// directory is <executable directory>/shaders/metal, the executable's path
// read from the OS (bw/platform/process/executable_directory.hpp).
//
// Startup: the window at --size points, titled "Dev Viewer"; the device,
// the schedule policy and the viewport; the layers over --cache and
// --overrides opened once with one loader (the overrides carry the
// preview's floor and the game's locomotion set, content_converter
// --dev-viewer-assets); then a physics backend and the preview scene
// (bw/development/preview/scene.hpp) with the first --asset as its one
// character, the game's parts attached to it (preview_adapters.hpp), and
// one post chain for the viewport's format. LeftBracket and RightBracket
// replace the character with the previous or next --asset
// (replace_character, at the next frame boundary). The camera is the
// preview camera (bw/development/preview/camera.hpp): it starts in the
// game's camera and Semicolon switches it to the orbit and back; F frames
// the orbit. After each reset it is reset and frames the orbit; after a
// replacement it is reset to the game's camera, and frames the orbit again
// when the orbit was showing.
//
// Switches (script.hpp, contract 9): console variables and commands in the
// viewer's own registry (switches.hpp, bw/development/console.hpp), which
// the keys, a script's set and command lines and the reset reach alike. The
// registry is committed once a preview frame, before that frame's controls:
// the variables become the preview's options (set when they change) and its
// pause, dilation and one step, so no runtime owner reads a name.
//
// Input (bw/platform/window/window.hpp, Input): the mapping of events and
// held keys to the camera and the character is script.hpp's contract 5.
// The drag's pixels are the pointer's travel since the press or the last
// move for a script's moves and a free cursor, and the window's relative
// samples while the cursor is captured. The cursor is captured, without
// --script, while a button pressed in the viewport is held
// (bw/platform/window/cursor_capture.hpp); Escape releases it and Q ends
// the run. Without --script the window's W, A, S, D and E samples and the
// pad's left stick (polled once per preview frame) reach the game's
// actions through the key state; with --script the script's W, A, S, D and
// E events do, and no device is read. The title names the costume, the
// camera's mode, her speed, the locomotion, the switches, the run state and
// the mouse (update_title). Each dump has its state sidecar beside it
// (state_sidecar.hpp; script.hpp, contract 4b). A key is held from its
// pressed event to its released event (a release with no press changes
// nothing), and the window losing focus releases them all, since a key let
// go while the window is not key never reports its release. Each frame,
// after its window and script events are handled and before the scene is
// declared, the held keys act for dt, the seconds since the previous
// frame's same point (0 on the first frame; --fixed-step's S every frame
// when given, else kScriptFrameSeconds every frame with --script, so a
// scripted run is a pure function of its script and its step): in the
// orbit an arrow turns as a drag in its direction, = moves in and - moves
// out. Each
// frame runs one preview frame, then declares the floor and the character
// under the camera's view into scene colour (PreviewScene::declare), then
// the chain from scene colour into the back buffer (post_chain.hpp,
// contract 2) under preview_grade() (its exposure pinned) and the viewport's
// display report, with the frame's dt summed since the last frame drawn as
// its time step (the fixed step for every drawn frame under --script or
// --fixed-step,
// however many frames the surface dropped before it), a reset on the
// first frame drawn and after every preview reset or replacement (whose
// camera reset also raises the camera cut) until a frame is drawn with it, and the count of frames
// drawn as its frame index; so under --script the chain's inputs, like the
// camera's, are a pure function of the script. After the frame's graph is
// recorded the chain is asked whether a pass recorded less than it declared
// (end_post_frame); such a frame is one failure line and exit 1, and is
// neither executed, presented, counted nor dumped.
//
// Dump: with --dump FILE, the first drawn frame and the frame after each P
// are written to FILE; without it, P prints one stdout line saying no file
// was given. The dump frame marks the imported back buffer for readback
// into a staging buffer with a fence, beside the presented mark, so the
// graph records the copy and the fence write after the pass and the exit
// transition to Present after the copy (graph/declaration.hpp, contract 7;
// executor.hpp, contract 1); frames not dumped carry no mark. After that
// frame's end_frame the staging buffer is locked on the fence, its rows (at
// the pitch staging_layout gives, B, G, R, A as the swapchain holds them,
// the chain's encoded display values) are packed to R, G, B, 255 and
// encoded as PNG, and the file is written; one stdout line
// `dump=<file> size=<w>x<h> yaw=<y> pitch=<p> distance=<d> offset=<x>,<y>,<z>`
// gives the pixel size and the camera the frame was drawn from (after its
// commands and held keys): its angles, its distance and the pan's offset
// from the sphere's centre, each number the shortest decimal of up to nine
// significant digits that rounds to the float (a zero is `0`), the offset's
// three components joined by commas. One line is printed per
// file when --dump and a script's dump fall on the same frame. A frame that
// is not drawn (the size mismatch path below) keeps the request for the next
// frame drawn. The staging buffer is made at the first dump and made again
// when the back buffer's staging layout changes; the fence is made at
// startup and reset before each dump frame.
//
// Script (bw/dev_viewer/script.hpp): with --script FILE the file is
// read and parsed before the window is made; a file that cannot be opened
// or read, or a directory, is a named failure, and a parse error is one stderr line
// "dev_viewer: script FILE line N: <error name> at '<word>'" and exit
// 2, with no usage line. Then each frame, after the window's events are
// handled, the next command is applied once: an Event command goes through
// the same handler as the window's events (a Q ends the run as a window Q
// does); a Dump command asks for that frame to be dumped to
// its file, beside and independent of --dump's request. A command is
// consumed when its frame is drawn; a frame that is not drawn keeps it,
// already applied, for the next frame drawn. An Export command (script.hpp,
// contract 6) asks for that frame's geometry: when the character has a
// geometry feed, its copy buffer, which the declaration imported, is marked
// for readback into a staging buffer of its size with a fence of its own,
// beside and independent of the dump's; after that frame's end_frame the
// staging buffer is locked on the fence and export.cpp writes the files
// from the bytes and the scene. After the last command's frame is drawn
// (and its dump and export written) the run ends as a close does. A script
// with no commands ends the run after the first frame drawn.
//
// Exit codes, failure lines and window events as game_host's: 0 when the
// window asked to close, Q was pressed, the script ended or the
// seconds limit passed,
// with one line on stdout, `frames=N elapsed=S waited=W`; 1 on a named
// failure, one line on stderr; 2 on a usage error, with a line naming the
// error and the argument, then the usage line, on stderr. Every failure line
// starts "dev_viewer: ". Named failures include, beyond game_host's,
// a post chain pass that recorded less than it declared, a dump whose
// staging lock fails, whose rows or PNG cannot be made, or
// whose file cannot be opened or written (with the OS's error text), and
// an export whose readback, directory or file fails (contract 6's line). No
// failure falls back: every failure ends the run.
//
// One thread, the process main thread, owns the window, the viewport and
// the submission (window.hpp, Threads; device.hpp, Viewports).
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/capture/png.hpp"
#include "export.hpp"
#include "preview_adapters.hpp"
#include "state_sidecar.hpp"
#include "switches.hpp"
#if BW_CAPTURE_TRACE
#include "replay_trace.hpp"
#include "surface_probe.hpp"
#include "trace.hpp"
#endif // BW_CAPTURE_TRACE

#include "bw/characters/character_movement.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/layers.hpp"
#include "bw/content/loader.hpp"
#include "bw/dev_viewer/script.hpp"
#include "bw/dev_viewer/viewer_options.hpp"
#include "bw/development/console.hpp"
#include "bw/development/preview/camera.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/development/preview/scene.hpp"
#include "bw/game/characters/alicia/locomotion.hpp"
#include "bw/game/characters/alicia/movement.hpp"
#include "bw/game/characters/alicia/view.hpp"
#include "bw/hosts/game_host_options.hpp"
#include "bw/hosts/option_table.hpp"
#include "bw/input/key_state.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/scene.hpp"
#include "bw/platform/input/device_input.hpp"
#include "bw/platform/input/pad.hpp"
#include "bw/platform/os/macos/pad.hpp"
#include "bw/platform/os/macos/platform_time.hpp"
#include "bw/platform/os/macos/window.hpp"
#include "bw/platform/process/executable_directory.hpp"
#include "bw/platform/window/cursor_capture.hpp"
#include "bw/platform/window/window.hpp"
#include "bw/rendering/geometry/mesh_resources.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/compiled_frame.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/graph/executor.hpp"
#include "bw/rendering/graph/schedule_policy.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/grade.hpp"
#include "bw/rendering/postprocess/post_chain.hpp"
#include "bw/rendering/rhi/access.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/rhi/synchronization.hpp"
#include "bw/rendering/rhi/viewport.hpp"
#include "bw/rendering/scene/orbit.hpp"
#include "bw/rendering/scene/view.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace graph = bw::graph;
namespace platform = bw::platform;
namespace rhi = bw::rhi;
namespace postprocess = bw::postprocess;
namespace rendering = bw::rendering;
namespace scene = bw::scene;
namespace preview = bw::development::preview;

using bw::dev_viewer::ScriptCommand;
using bw::dev_viewer::ScriptCommandKind;
using bw::dev_viewer::ViewerOptions;

// One line on stderr: what failed, the enumerator's number, the detail.
template <class Code> int fail(std::string_view what, Code code, std::string_view detail) {
  std::cerr << "dev_viewer: " << what << " failed: error " << static_cast<unsigned>(code);
  if (!detail.empty()) {
    std::cerr << ": " << detail;
  }
  std::cerr << '\n';
  return 1;
}

// The shortest fixed-notation decimal that reads back as `value` (at most
// nine significant digits for a float), with a negative zero written `0`;
// to_chars is locale-independent. Any float fits the buffer in fixed form
// (39 integer digits at the largest, 45 decimal places at the smallest), so
// the empty result is a failure the caller names, not a path the run takes.
std::optional<std::string> shortest_decimal(float value) {
  std::array<char, 64> buffer{};
  const float written = value == 0.0F ? 0.0F : value;
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), written,
                                          std::chars_format::fixed);
  if (error != std::errc{}) {
    return std::nullopt;
  }
  return std::string(buffer.data(), end);
}

const char* mode_name(platform::WindowMode mode) {
  return mode == platform::WindowMode::BorderlessFullscreen ? "borderless_fullscreen" : "windowed";
}

float aspect_of(rhi::Extent2 size) {
  return static_cast<float>(size.width) / static_cast<float>(size.height);
}

// The preview's floor, made by content_converter --dev-viewer-assets into
// the overrides layer.
constexpr std::string_view kFloorMesh = "development.preview.floor.mesh";
// One character's bodies, colliders and floor several times over, as
// game_host's scene takes.
constexpr std::uint32_t kSecondaryBodies = 512;
// The character's place above its feet: the capsule's lower hemisphere's
// centre at its radius plus the middle of the movement's floor band
// (character_movement.hpp, contract 3), the mesh drawn kBodyBelowPlace
// below it (bw/game/characters/alicia/view.hpp, contract 1).
constexpr float kPlaceAboveFeet =
    bw::game::alicia::kMovement.radius +
    ((bw::characters::kMinFloorDistance + bw::characters::kMaxFloorDistance) / 2.0F);

#if BW_CAPTURE_TRACE
// The mesh's world transform: the object's with the mesh offset in its
// axes, as the preview draws it.
bw::math::Matrix4f mesh_to_world(const bw::world::Transform& object,
                                 const bw::math::Vector3f& offset) {
  return bw::math::Matrix4f::rotation_translation(object.rotation,
                                                  object.location + object.rotation.rotate(offset));
}
#endif // BW_CAPTURE_TRACE

// The layers over --cache and --overrides, with no published cache; prints
// the failure and, for every failure of the converted layer, the converter
// command that makes one, as game_host does.
std::optional<bw::content::LayerDirectories> open_layers(const ViewerOptions& options) {
  std::optional<std::filesystem::path> overrides;
  if (!options.overrides.empty()) {
    overrides = options.overrides;
  }
  const bw::content::OpenLayersResult opened =
      bw::content::open_layers(overrides, std::nullopt, options.cache);
  if (opened.ok()) {
    return opened.layers;
  }
  std::cerr << "dev_viewer: opening the content layers failed: error "
            << static_cast<unsigned>(opened.error) << " "
            << bw::content::layer_error_name(opened.error) << ": " << opened.detail << '\n';
  if (opened.error == bw::content::LayerError::ConvertedNotADirectory ||
      opened.error == bw::content::LayerError::ConvertedRecordMissing ||
      opened.error == bw::content::LayerError::ConvertedRecordUnreadable ||
      opened.error == bw::content::LayerError::ConvertedRecordInvalid ||
      opened.error == bw::content::LayerError::ConvertedRecordVersionMismatch ||
      opened.error == bw::content::LayerError::ConvertedRecordUntransacted ||
      opened.error == bw::content::LayerError::ConvertedRecordNotAdmitted) {
    std::cerr << "dev_viewer: " << options.cache.string()
              << " is not a converted-originals cache this dev_viewer can read; make it "
                 "with: content_converter import-characters --exports <export root> --install "
                 "<install directory> --out "
              << options.cache.string() << '\n';
  }
  return std::nullopt;
}

// The drawn game view as an orbit about the envelope's centre: the orbit's
// angles look along the view (its eye lies at distance * (-cos p cos y,
// cos p sin y, sin p) from its target, orbit.hpp, contract 6), its distance
// is the eye's from the centre, and its offset puts its eye on the view's;
// none when the view has no direction.
std::optional<scene::OrbitCamera> game_as_orbit(const scene::PerspectiveView& view,
                                                const preview::PreviewEnvelope& bounds) {
  const bw::math::Vector3f look = view.target - view.eye;
  const float length = look.length();
  if (!(length > 0.0F)) {
    return std::nullopt;
  }
  const bw::math::Vector3f away = look * (-1.0F / length);
  scene::OrbitCamera orbit{};
  orbit.centre = (bounds.min + bounds.max) * 0.5F;
  orbit.radius = ((bounds.max - bounds.min) * 0.5F).length();
  orbit.pitch = std::asin(std::clamp(away.z, -1.0F, 1.0F));
  orbit.yaw = std::atan2(away.y, -away.x);
  orbit.distance = (view.eye - orbit.centre).length();
  orbit.offset = view.eye - orbit.centre - (away * orbit.distance);
  return orbit;
}

#if BW_CAPTURE_TRACE
// The replay's begin at a rebuild of the preview (a reset): the preview
// attaches each participant after the rebuilt character's rig is attached
// at rest at its spawn pose (scene.hpp, contracts 3 and 8), before that
// frame's tick drives it, so the pose read here is the attach's.
class ReplayAttach final : public preview::PreviewParticipant {
public:
  explicit ReplayAttach(std::function<void()> attached) : attached_(std::move(attached)) {}
  [[nodiscard]] preview::PreviewPolicyFailure
  attach(const preview::PreviewAttachment& /*attachment*/) override {
    attached_();
    return {};
  }
  [[nodiscard]] preview::PreviewPolicyFailure
  before_secondary(const bw::world::TickContext& /*context*/,
                   bw::physics::WindSources& /*sources*/) override {
    return {};
  }
  [[nodiscard]] preview::PreviewPolicyFailure
  reset(bw::physics::WindSources& /*sources*/) override {
    return {};
  }

private:
  std::function<void()> attached_;
};
#endif // BW_CAPTURE_TRACE

class Host {
public:
  // `script` is --script's commands in file order, empty without it.
  Host(ViewerOptions options, std::vector<ScriptCommand> script)
      : options_(std::move(options)), script_(std::move(script)) {}

  // Creates everything and runs the frame loop; the exit code.
  int run();

  // Waits for the GPU, then destroys in order: command list, the frame
  // graph's frame, the preview scene, the post chain, the staging buffer
  // and fence, viewport, device, window.
  void shut_down();

private:
  // What one frame did; as game_host's.
  enum class FrameOutcome : std::uint8_t { Drawn, Resized, Failed };
  // What one event asks of the loop.
  enum class EventOutcome : std::uint8_t { Continue, Close, Failed };

  // The layers, the loader, the physics backend, the preview scene with
  // the first --asset and the game's parts, then the post chain; false
  // after a failure line.
  bool build_scenes();
  // The preview character of --asset `index` (scene.hpp, contract 7).
  [[nodiscard]] preview::PreviewCharacterDescription character_of(std::size_t index);
  // The frame's preview frame of `step` seconds and what follows it (the
  // trace's clock, the replay); false after a failure line.
  bool frame_preview(double step);
#if BW_CAPTURE_TRACE
  // The replay's begin for a rig attached by a rebuild inside this frame.
  void replay_rebuilt();
#endif
  // The frame's camera from the last preview frame's facts; false after a
  // failure line.
  bool update_camera();
  EventOutcome handle(const platform::WindowEvent& event);
  EventOutcome handle_key(platform::Key key);
  // A drag of dx, dy pixels by the held chord (script.hpp, contract 5).
  void drag(float dx, float dy);
  // Under --script, a key event's device sample for the game's actions.
  void script_key_sample(platform::Key key, bool pressed);
  // Without --script: the capture policy's request made of the window.
  void apply_capture();
  // The title of contract 6 of the plan, set when it changes.
  void update_title();
  // The held keys' turn, pan and dolly for the time since the previous call.
  void apply_held_keys();
  [[nodiscard]] bool held(platform::Key key) const;
  // The step of a frame whose time is fixed: --fixed-step's, or the
  // script's kScriptFrameSeconds (viewer_options.hpp, --fixed-step).
  [[nodiscard]] double fixed_step() const noexcept {
    return options_.fixed_step > 0.0 ? options_.fixed_step : bw::dev_viewer::kScriptFrameSeconds;
  }
  int run_frames();
  // The next script command, applied once (script.hpp, contract 3).
  EventOutcome apply_script_command();
  // The animation commands from the next one on, each applied in order
  // with no frame (script.hpp, contract 3); Failed after the failure line
  // of contract 3a.
  EventOutcome apply_animation_commands();
  EventOutcome apply_animation_command(const ScriptCommand& command);
  // Contract 8: a gust, teleport, reset, turn or advance on the character.
  EventOutcome apply_character_command(const ScriptCommand& command);
  // Contract 9: locomotion, drive, steering_yaw, camera, frame, set and
  // command.
  EventOutcome apply_preview_command(const ScriptCommand& command);
  // A switch key's edit (contract 5): a refusal is a stderr line and the
  // title's error, and ends nothing.
  void switch_key(const bw::development::ConsoleFailure& edit);
  // Contract 9 at the frame boundary: the registry committed and its
  // effects handed to the preview, the wind and the camera; false after a
  // failure line.
  bool commit_switches(bw::dev_viewer::SwitchEffects& effects);
  // Contract 4b: the dump's sidecar beside `dump`; false after a failure
  // line.
  bool write_sidecar(const std::filesystem::path& dump);
  // The failure line of an animation command the model cannot take.
  EventOutcome animation_failed(const ScriptCommand& command, std::string_view error);
  FrameOutcome draw_frame();
  bool record_frame(rhi::Texture& back_buffer, rhi::Extent2 size);
  // The staging buffer for the back buffer's layout, made when absent or of
  // another layout, and the fence reset; false after a failure line.
  bool prepare_dump(const rhi::TextureDescription& back_buffer);
  // The dump frame's bytes to each requested file; false after a failure
  // line.
  bool write_dump();
  // The PNG to `file` and its stdout line; false after a failure line.
  bool write_dump_file(const std::filesystem::path& file);
  // Contract 6: the copy buffer's readback marked on the frame being
  // recorded, its staging buffer made when absent or of another size and
  // its fence made when absent and reset; false after a failure line.
  bool prepare_export();
  // The frame's readback locked and the export's files written, with its
  // stdout line; false after a failure line.
  bool write_export();
  // The failure line of an export step.
  bool export_failed(std::string_view step, std::string_view detail);
  FrameOutcome resize_after_mismatch();
#if BW_CAPTURE_TRACE
  // Contract 7: whether the frame being recorded is a sample's, which reads
  // the copy back; the marks of the frame drawn taken by the writer; the
  // file written at the run's end. Each false after a failure line.
  [[nodiscard]] bool trace_reads_back() const;
  bool record_trace();
  // --surface and --surface-baseline: whether the frame being recorded is a
  // dump frame they read back; its surface written and probed after it is
  // drawn. False after a failure line.
  [[nodiscard]] bool surface_reads_back() const;
  bool record_surface();
  bool write_trace();
  bool trace_failed(const ScriptCommand& mark, std::string_view detail);
#endif // BW_CAPTURE_TRACE

  ViewerOptions options_;
  // --script's commands, the next one's index, and whether it has been
  // applied to a frame not yet drawn.
  std::vector<ScriptCommand> script_{};
  std::size_t next_command_{};
  bool command_applied_{};
  // The frames the applied Tick command has still to draw.
  std::uint32_t tick_left_{};
  // The pointer's last position while a button is held: a script's
  // absolute moves become the drag's pixels from it (script.hpp, contract
  // 5).
  std::optional<platform::PixelPoint> drag_last_{};
  // The preview frame run for the frame being made and not yet drawn: a
  // frame that is not drawn is not run again (script.hpp, contract 3a).
  bool ticked_{};
  // The loader the preview was built from, which its sources load through
  // (model_scene.hpp, contract 1b), and the --asset ids, validated.
  std::optional<bw::content::Loader> loader_{};
  std::vector<bw::content::AssetId> asset_ids_{};
  // The tool's key state, which the game's controller evaluates; the
  // game's parts the preview composes (preview_adapters.hpp). Each
  // outlives the preview scene, which observes them.
  bw::input::KeyState keys_{};
  // The viewer's console registry and its switches (switches.hpp), the
  // registry outliving them.
  std::unique_ptr<bw::development::ConsoleRegistry> registry_{
      bw::development::ConsoleRegistry::create()};
  std::unique_ptr<bw::dev_viewer::PreviewSwitches> switches_{};
  // A script's `command preview.step` applied and not yet committed, for
  // its failure line; the last switch refused from a key, for the title.
  std::optional<ScriptCommand> pending_step_{};
  std::string switch_error_{};
  bw::dev_viewer::GameViewParticipant game_view_{keys_};
  bw::dev_viewer::SteeredIntent intent_{game_view_};
  bw::dev_viewer::WindParticipant wind_{};
  std::unique_ptr<bw::dev_viewer::LocomotionPolicy> locomotion_{};
  std::unique_ptr<bw::physics::Backend> backend_{};
  bw::platform::macos::PlatformTime time_{};
  std::unique_ptr<platform::Window> window_{};
  std::unique_ptr<rhi::Device> device_{};
  rhi::Ref<rhi::Viewport> viewport_{};
  // The dump's fence (made at startup) and staging buffer (made at the
  // first dump), and the layout the staging buffer was made for.
  rhi::Ref<rhi::GpuFence> fence_{};
  rhi::Ref<rhi::StagingBuffer> staging_{};
  rhi::StagingLayout staging_layout_{};
  // The preview scene and the chain its frame goes through.
  std::unique_ptr<preview::PreviewScene> preview_{};
  std::unique_ptr<postprocess::PostChain> chain_{};
  std::unique_ptr<rhi::CommandList> list_{};
  const graph::SchedulePolicy* policy_{};
  graph::FrameGraph graph_{};
  graph::CompiledFrame compiled_{};
  // The --asset the character is, the camera, the orbit input gathered
  // since the last camera update, and the view it last gave (the orbit
  // as it stands, for the dump line).
  std::size_t current_{};
  preview::PreviewCamera camera_{};
  preview::PreviewCameraInput camera_input_{};
  preview::PreviewCameraView view_{};
  // The orbit the last update showed, for the dump line.
  scene::OrbitCamera orbit_{};
  // A camera cut, and an exposure reset (post_chain.hpp, PostFrameInputs),
  // not yet carried by a drawn frame.
  bool camera_cut_{};
  bool exposure_reset_{};
  // A preview reset (R, reset) asked for and not yet applied; the camera
  // to be reset and framed at its next update (a fresh preview frame:
  // scene.hpp, contract 5).
  bool reset_due_{};
  bool replaced_due_{};
  bool camera_reset_due_{};
  // The held keys' dt summed since the last frame drawn: the chain's time
  // step without --script.
  double post_seconds_{};
  // The state sidecar's record of the last frame that simulated: its tick
  // count since the reset and its step (whether it reset the rig is below).
  std::uint64_t last_simulation_tick_{};
  double last_simulation_delta_{};
  // The pad (without --script), polled once per preview frame.
  std::unique_ptr<platform::Pad> pad_{};
  // The title last set, so it is set only when it changes.
  std::string title_{};
  // The keys pressed and not yet released, by Key's value, and the clock at
  // the previous frame's held-key step (none before the first; not read
  // with --script).
  std::bitset<platform::kKeyCount> held_{};
  std::optional<double> held_time_{};
  // A dump to --dump's file, and one to a script's file (empty when none),
  // asked for and not yet written; the frame being drawn carries the
  // readback mark.
  std::filesystem::path script_dump_{};
  bool dump_requested_{};
  bool dump_in_frame_{};
  // The frame being drawn is an export's, and it carries the copy buffer's
  // readback (contract 6).
  bool export_in_frame_{};
  bool export_reads_back_{};
  // A script's export asked for and not yet written (empty when none) and
  // its script line; the export's fence and staging buffer, made at the
  // first export of a model with a feed; the bytes read back.
  std::filesystem::path export_dir_{};
  std::size_t export_line_{};
  rhi::Ref<rhi::GpuFence> export_fence_{};
  rhi::Ref<rhi::StagingBuffer> export_staging_{};
  std::vector<std::byte> export_copy_{};
  // The packed rows and the file, kept across dumps.
  std::vector<std::byte> rgba_{};
  std::vector<std::byte> png_{};
  std::uint64_t frames_{};
  std::uint64_t waited_frames_{};
  bool resized_after_mismatch_{};
  // The capture policy the events feed (cursor_capture.hpp), applied to the
  // window only without --script; whether the last capture asked for was
  // refused; the buttons held, as mouse_button_bit bits, from the button
  // events; whether the pad was connected at the last poll.
  platform::CursorCapturePolicy capture_{};
  bool capture_refused_{};
  std::uint8_t buttons_{};
  bool pad_connected_{};
  // A reset asked through the registry, which frames the camera after it;
  // a gust seen lasting since it was started; whether a script's drive
  // gives the move; a script's fixed steering yaw, degrees.
  bool reset_frames_camera_{};
  bool gust_live_{};
  bool drive_set_{};
  // Whether the last frame that simulated reset the rig; the game camera's
  // evaluation error at the last frame.
  bool last_rig_reset_{};
  bw::camera::CameraError camera_error_{bw::camera::CameraError::None};
  std::optional<float> steering_yaw_{};
#if BW_CAPTURE_TRACE
  // A dump frame read back for --surface or --surface-baseline.
  bool surface_in_frame_{};
#endif // BW_CAPTURE_TRACE
#if BW_CAPTURE_TRACE
  // Contract 7, for the character since its last build: the ticks it has
  // taken; per layer of its rig the id last played there and the ticks
  // when it was; per aim the point the script last gave it.
  struct TraceClock {
    std::uint64_t ticks{};
    std::vector<std::string> sources{};
    std::vector<std::uint64_t> played{};
    std::vector<std::pair<std::string, std::array<float, 3>>> aims{};
  };
  TraceClock clock_{};
  // The trace commands applied since the last frame-taking command, the
  // marks of the frame being drawn, and that frame's dump.
  std::vector<ScriptCommand> pending_marks_{};
  std::vector<ScriptCommand> frame_marks_{};
  std::filesystem::path frame_dump_{};
  bw::dev_viewer::TraceWriter trace_{};
  // --replay: the first --asset's rig's dense trace (replay_trace.hpp),
  // written while that character is the one drawn; the admitted ticks of
  // the run, and the rig's clock after the last frame (the next step's
  // clock before it).
  bw::hosts::ReplayTrace replay_{};
  std::uint64_t replay_ticks_{};
  double rig_time_{};
  ReplayAttach replay_attach_{[this] { replay_rebuilt(); }};
  bool replay_live_{};
  // Set while a frame that rebuilds the preview runs.
  bool rebuilding_{};
#endif // BW_CAPTURE_TRACE
};

int Host::run() {
  platform::WindowDescription window_description{};
  window_description.title = "Dev Viewer";
  window_description.width = options_.width;
  window_description.height = options_.height;
  window_description.mode = options_.fullscreen ? platform::WindowMode::BorderlessFullscreen
                                                : platform::WindowMode::Windowed;
  platform::WindowError window_error = platform::WindowError::None;
  window_ = bw::platform::macos::create_window(window_description, window_error);
  if (window_ == nullptr) {
    return fail("window creation", window_error, "");
  }

  rhi::DeviceResult device = rhi::Device::create(rhi::DeviceDescription{});
  if (!device.ok()) {
    return fail("device creation", device.error(), device.detail());
  }
  device_ = std::move(device.value());
  policy_ = graph::schedule_policy_for(device_->capabilities().backend);
  if (policy_ == nullptr) {
    std::cerr << "dev_viewer: the render graph has no schedule policy for the device's "
                 "backend "
              << static_cast<unsigned>(device_->capabilities().backend) << '\n';
    return 1;
  }

  const platform::PixelSize pixels = window_->pixel_size();
  rhi::ViewportDescription viewport_description{};
  viewport_description.window = window_->native_handle();
  viewport_description.pixel_size = rhi::Extent2{pixels.width, pixels.height};
  viewport_description.format = rhi::Format::B8G8R8A8Unorm;
  viewport_description.vsync = true;
  viewport_description.debug_name = "dev_viewer viewport";
  rhi::ViewportResult viewport = device_->create_viewport(viewport_description);
  if (!viewport.ok()) {
    return fail("viewport creation", viewport.error(), viewport.detail());
  }
  viewport_ = std::move(viewport.value());

  rhi::GpuFenceResult fence = device_->create_fence("dev_viewer dump fence");
  if (!fence.ok()) {
    return fail("dump fence creation", fence.error(), fence.detail());
  }
  fence_ = std::move(fence.value());

  if (!build_scenes()) {
    return 1;
  }
  dump_requested_ = !options_.dump.empty();
  list_ = std::make_unique<rhi::CommandList>();
  return run_frames();
}

preview::PreviewCharacterDescription Host::character_of(std::size_t index) {
  preview::PreviewCharacterDescription character{};
  character.mesh = asset_ids_[index];
  character.spawn.location = bw::math::Vector3f{0.0F, 0.0F, kPlaceAboveFeet};
  character.mesh_offset = bw::math::Vector3f{0.0F, 0.0F, -bw::game::alicia::kBodyBelowPlace};
  character.movement = bw::game::alicia::kMovement;
  character.intent = &intent_;
  character.animation = &*locomotion_;
  // The model's face slots take their clips from its shape clips,
  // `model.<model>.shape.nocompress.<clip>` (content.md, "Identity"); the
  // policy gives them at each attach.
  constexpr std::string_view kMeshSuffix = ".mesh";
  const std::string& asset = options_.assets[index];
  locomotion_->set_face_prefix(asset.ends_with(kMeshSuffix)
                                   ? asset.substr(0, asset.size() - kMeshSuffix.size()) +
                                         ".shape.nocompress"
                                   : std::string{});
  return character;
}

bool Host::build_scenes() {
  const std::optional<bw::content::LayerDirectories> layers = open_layers(options_);
  if (!layers.has_value()) {
    return false;
  }
  const bw::content::Loader& loader = loader_.emplace(*layers);
  for (const std::string& asset : options_.assets) {
    const bw::content::AssetIdResult id = bw::content::make_asset_id(asset);
    if (!id.ok()) {
      std::cerr << "dev_viewer: the asset id " << asset << " does not validate: error "
                << static_cast<unsigned>(id.error) << '\n';
      return false;
    }
    asset_ids_.push_back(id.id);
  }
  // The preview has one character, drawn once: --grid's copies are not
  // drawn by it, so a grid above 1 is refused rather than drawn as 1.
  static_assert(bw::dev_viewer::kMaxViewerGrid == rendering::kMaxModelGrid);
  if (options_.grid != 1U) {
    std::cerr << "dev_viewer: --grid " << options_.grid
              << " is not drawn: the preview scene draws one character\n";
    return false;
  }
  bw::physics::BackendResult backend = bw::physics::Backend::start(bw::memory::general_allocator());
  if (!backend.ok()) {
    return fail("starting the physics backend", backend.failure.error, "");
  }
  backend_ = std::move(backend.backend);
  // A scripted run starts with locomotion off (viewer_options.hpp,
  // --script); otherwise it is on when the game's locomotion accepts the
  // asset.
  locomotion_ = std::make_unique<bw::dev_viewer::LocomotionPolicy>(loader, options_.script.empty());
  const bw::content::AssetIdResult floor = bw::content::make_asset_id(kFloorMesh);
  if (!floor.ok()) {
    std::cerr << "dev_viewer: the floor's id " << kFloorMesh << " does not validate\n";
    return false;
  }
  preview::PreviewSceneDescription description{};
  description.floor_mesh = floor.id;
  description.shader_directory = options_.shaders;
  description.character = character_of(0);
  description.max_secondary_bodies = kSecondaryBodies;
  preview::PreviewSceneResult built =
      preview::PreviewScene::build(*backend_, *device_, loader, description);
  if (!built.ok()) {
    std::cerr << "dev_viewer: the preview scene's build failed: "
              << preview::preview_error_name(built.failure.error) << " " << built.failure.owner
              << ": " << built.failure.detail << '\n';
    return false;
  }
  preview_ = std::move(built.scene);
  switches_ = std::make_unique<bw::dev_viewer::PreviewSwitches>(*registry_);
  if (const bw::development::ConsoleFailure registered = switches_->failure(); !registered.ok()) {
    std::cerr << "dev_viewer: registering the switch " << registered.name
              << " failed: " << bw::dev_viewer::console_error_name(registered.error) << '\n';
    return false;
  }
  for (preview::PreviewParticipant* participant :
       std::initializer_list<preview::PreviewParticipant*>{&game_view_, &wind_}) {
    if (const preview::PreviewFailure added = preview_->add_participant(*participant);
        !added.ok()) {
      std::cerr << "dev_viewer: " << added.owner << ": " << added.detail << '\n';
      return false;
    }
  }
#if BW_CAPTURE_TRACE
  if (const preview::PreviewFailure added = preview_->add_participant(replay_attach_);
      !added.ok()) {
    std::cerr << "dev_viewer: " << added.owner << ": " << added.detail << '\n';
    return false;
  }
#endif
  // Locomotion off (a scripted run, or an asset it refuses): the manual
  // motion and the manual requests (character.hpp, contract 2).
  if (!locomotion_->on()) {
    if (options_.script.empty()) {
      std::cout << "locomotion off: "
                << (locomotion_->refused().empty() ? "not asked" : locomotion_->refused()) << '\n';
    }
    if (const preview::PreviewCharacterFailure manual =
            preview_->character().set_mode(preview::PreviewMotionMode::Manual);
        !manual.ok()) {
      std::cerr << "dev_viewer: the manual motion: " << manual.detail << '\n';
      return false;
    }
  }
  if (preview_->character().rig().present()) {
    wind_.give_values(preview_->character().rig().asset().header().wind);
  }
#if BW_CAPTURE_TRACE
  {
    const rendering::ModelScene& model = preview_->character().model();
    const std::uint32_t layers = model.has_player ? model.bound_rig.view.layer_count() : 0U;
    clock_.sources.resize(layers);
    clock_.played.resize(layers);
  }
  // --secondary off: the rig is kept out of the simulation, the animation
  // alone drawn (secondary_rig.hpp, contract 6), through the switch the
  // first commit takes.
  if (!options_.secondary) {
    static_cast<void>(
        registry_->set(bw::dev_viewer::kSwitchSimulation, bw::development::ConsoleValue{false}));
  }
  if (!options_.replay.empty()) {
    if (const std::string opened = replay_.open(options_.replay, options_.assets.front());
        !opened.empty()) {
      std::cerr << "dev_viewer: the replay trace: " << opened << '\n';
      return false;
    }
    replay_live_ = true;
    // The rig was attached at rest at the build's pose, outside any tick.
    const preview::PreviewCharacter& character = preview_->character();
    if (options_.secondary && character.rig().attached()) {
      const bw::world::Transform& object = character.state().transform;
      replay_.begin(0, character.rig(), character.model().skeleton,
                    character.model().player.publication().model,
                    bw::math::Matrix4f::rotation_translation(object.rotation, object.location),
                    bw::math::Matrix4f::translation(description.character.mesh_offset));
    }
  }
#endif // BW_CAPTURE_TRACE
  // Without --script the pad steers her too (macos/pad.hpp); a scripted
  // run reads no device (script.hpp, contract 4).
  if (options_.script.empty()) {
    pad_ = bw::platform::macos::create_pad();
  }
  chain_ = std::make_unique<postprocess::PostChain>();
  const postprocess::PostChainFailure chain =
      postprocess::build_post_chain(*device_, options_.shaders, viewport_->format(), *chain_);
  if (!chain.ok()) {
    std::cerr << "dev_viewer: " << postprocess::post_chain_failure_text(chain) << '\n';
    return false;
  }
  return true;
}

Host::EventOutcome Host::handle(const platform::WindowEvent& event) {
  switch (event.kind) {
  // A resize keeps the distance the user chose; R refits it to the new
  // aspect.
  case platform::WindowEventKind::Resized: {
    const rhi::Status<rhi::ViewportError> resized =
        device_->resize_viewport(*viewport_, rhi::Extent2{event.size.width, event.size.height});
    if (!resized.ok()) {
      fail("viewport resize", resized.error(), resized.detail());
      return EventOutcome::Failed;
    }
    return EventOutcome::Continue;
  }
  case platform::WindowEventKind::CloseRequested:
    capture_.closing();
    return EventOutcome::Close;
  case platform::WindowEventKind::ModeChanged:
    std::cout << "mode_changed mode=" << mode_name(event.mode) << '\n';
    return EventOutcome::Continue;
  case platform::WindowEventKind::ModeRefused:
    // The one mode request this viewer makes is --fullscreen's, at window
    // creation; its refusal ends the run rather than running windowed.
    if (options_.fullscreen) {
      std::cerr << "dev_viewer: borderless fullscreen failed: the OS refused the "
                   "transition and the window stays "
                << mode_name(event.mode) << '\n';
      return EventOutcome::Failed;
    }
    std::cout << "mode_refused mode=" << mode_name(event.mode) << '\n';
    return EventOutcome::Continue;
  case platform::WindowEventKind::FocusChanged:
    std::cout << "focus_changed focused=" << (event.focused ? 1 : 0) << '\n';
    // Focus loss forgets the held keys and buttons and the drag's anchor;
    // focus returning captures nothing (cursor_capture.hpp, contract 5).
    capture_.focus(event.focused);
    if (!event.focused) {
      held_.reset();
      buttons_ = 0U;
      drag_last_.reset();
    }
    return EventOutcome::Continue;
  case platform::WindowEventKind::MouseButton: {
    const std::uint8_t bit = platform::mouse_button_bit(event.button);
    if (event.pressed) {
      buttons_ = static_cast<std::uint8_t>(buttons_ | bit);
      const platform::PixelSize size = window_->pixel_size();
      capture_.press(event.button, event.position.x >= 0 && event.position.y >= 0 &&
                                       std::cmp_less(event.position.x, size.width) &&
                                       std::cmp_less(event.position.y, size.height));
      drag_last_ = event.position;
    } else {
      buttons_ = static_cast<std::uint8_t>(buttons_ & static_cast<std::uint8_t>(~bit));
      capture_.release(event.button);
      drag_last_ = buttons_ != 0U ? std::optional{event.position} : std::nullopt;
    }
    return EventOutcome::Continue;
  }
  case platform::WindowEventKind::MouseMoved:
    // A script's absolute moves, and the window's while the cursor is free,
    // are the drag's pixels; a captured cursor's drag is the relative
    // samples instead (run_frames), so one OS motion reaches one path.
    if (buttons_ != 0U && drag_last_.has_value()) {
      if (!options_.script.empty() || !window_->cursor_captured()) {
        drag(static_cast<float>(event.position.x - drag_last_->x),
             static_cast<float>(event.position.y - drag_last_->y));
      }
      drag_last_ = event.position;
    }
    return EventOutcome::Continue;
  case platform::WindowEventKind::Scrolled:
    if (camera_.mode() == preview::PreviewCameraMode::Orbit) {
      camera_input_.dolly_lines += event.lines;
    }
    return EventOutcome::Continue;
  case platform::WindowEventKind::Key:
    held_.set(static_cast<std::size_t>(event.key), event.pressed);
    if (!options_.script.empty()) {
      script_key_sample(event.key, event.pressed);
    }
    return event.pressed ? handle_key(event.key) : EventOutcome::Continue;
  }
  return EventOutcome::Continue;
}

// Script.hpp, contract 5: the chord resolved before a single button. In
// the orbit Right, or Left and Middle together, dolly, a drag down moving
// out, at the lines a held = gives for the pixels a held arrow turns in the
// same time; otherwise Middle pans; otherwise Left turns. In the game
// camera a Right drag is the game's Look action and the others do nothing.
// No motion is taken while the capture's release latch holds.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/UnrealEd/Private/EditorViewportClient.cpp:2981-3006 (the chords), 3146-3170
// (a dolly drag moves along the view by the drag's vertical travel).
// Departure: the source moves by world units at the camera speed; here the drag is lines of the
// orbit's dolly, which moves by a factor per line within its range of radii.
void Host::drag(float dx, float dy) {
  if (capture_.latched()) {
    return;
  }
  const auto held_button = [this](platform::MouseButton button) {
    return (buttons_ & platform::mouse_button_bit(button)) != 0U;
  };
  const bool left = held_button(platform::MouseButton::Left);
  const bool middle = held_button(platform::MouseButton::Middle);
  const bool right = held_button(platform::MouseButton::Right);
  if (camera_.mode() == preview::PreviewCameraMode::Game) {
    if (right) {
      keys_.accumulate(platform::InputSample{platform::InputElement::MouseMotionX, dx});
      keys_.accumulate(platform::InputSample{platform::InputElement::MouseMotionY, dy});
    }
    return;
  }
  if (right || (left && middle)) {
    constexpr float kDragLinesPerPixel =
        scene::kOrbitKeyLinesPerSecond / scene::kOrbitKeyPixelsPerSecond;
    camera_input_.dolly_lines += dy * kDragLinesPerPixel;
  } else if (middle) {
    camera_input_.pan_x += dx;
    camera_input_.pan_y += dy;
  } else if (left) {
    camera_input_.rotate_x += dx;
    camera_input_.rotate_y += dy;
  }
}

// A scripted key's device sample, for the keys the game's actions read
// here: W, A, S and D (Move) and E (View). Without --script the window's
// own samples carry them (run_frames).
void Host::script_key_sample(platform::Key key, bool pressed) {
  std::optional<platform::InputElement> element;
  switch (key) {
  case platform::Key::W:
    element = platform::InputElement::KeyW;
    break;
  case platform::Key::A:
    element = platform::InputElement::KeyA;
    break;
  case platform::Key::S:
    element = platform::InputElement::KeyS;
    break;
  case platform::Key::D:
    element = platform::InputElement::KeyD;
    break;
  case platform::Key::E:
    element = platform::InputElement::KeyE;
    break;
  default:
    break;
  }
  if (element.has_value()) {
    keys_.accumulate(platform::InputSample{*element, pressed ? 1.0F : 0.0F});
  }
}

Host::EventOutcome Host::handle_key(platform::Key key) {
  switch (key) {
  // Escape releases the mouse and cancels a drag in progress, latching
  // until every button is up (cursor_capture.hpp, contract 4); Q ends the
  // run.
  case platform::Key::Escape:
    capture_.escape();
    return EventOutcome::Continue;
  case platform::Key::Q:
    return EventOutcome::Close;
  case platform::Key::F:
    camera_input_.frame = true;
    return EventOutcome::Continue;
  case platform::Key::Semicolon:
    camera_input_.toggle_mode = true;
    return EventOutcome::Continue;
  // The preview reset (scene.hpp, contract 8) through the registry, at the
  // next frame boundary; the camera is reset and framed after it.
  case platform::Key::R:
    switch_key(registry_->command(bw::dev_viewer::kCommandReset));
    return EventOutcome::Continue;
  // The switches of contract 9, each queued for the next frame boundary.
  case platform::Key::F1:
    switch_key(switches_->toggle(bw::dev_viewer::kSwitchWind));
    return EventOutcome::Continue;
  case platform::Key::F2:
    switch_key(switches_->toggle(bw::dev_viewer::kSwitchGust));
    return EventOutcome::Continue;
  case platform::Key::F3:
    switch_key(switches_->toggle(bw::dev_viewer::kSwitchCarryPush));
    return EventOutcome::Continue;
  case platform::Key::F4:
    switch_key(switches_->toggle(bw::dev_viewer::kSwitchSimulation));
    return EventOutcome::Continue;
  case platform::Key::F5:
    switch_key(switches_->cycle_gravity());
    return EventOutcome::Continue;
  case platform::Key::Space:
    switch_key(switches_->toggle(bw::dev_viewer::kSwitchPause));
    return EventOutcome::Continue;
  case platform::Key::F7:
    switch_key(registry_->command(bw::dev_viewer::kCommandStep));
    return EventOutcome::Continue;
  case platform::Key::F8:
    switch_key(switches_->cycle_dilation());
    return EventOutcome::Continue;
  // Script.hpp, contract 8: the costume replacement, the old rig removed
  // first, at the next frame boundary; the camera is reset and framed
  // after it.
  case platform::Key::LeftBracket:
  case platform::Key::RightBracket: {
    const std::size_t count = asset_ids_.size();
    current_ = key == platform::Key::RightBracket ? (current_ + 1U == count ? 0U : current_ + 1U)
                                                  : (current_ == 0U ? count - 1U : current_ - 1U);
    preview_->replace_character(character_of(current_));
    replaced_due_ = true;
#if BW_CAPTURE_TRACE
    // The replay is the first --asset's rig alone.
    replay_live_ = false;
#endif // BW_CAPTURE_TRACE
    return EventOutcome::Continue;
  }
  case platform::Key::P:
    if (options_.dump.empty()) {
      // Flushed so the line survives a process ended by a signal.
      std::cout << "dump skipped: no --dump file given\n" << std::flush;
    } else {
      dump_requested_ = true;
    }
    return EventOutcome::Continue;
  // The held keys act each frame (apply_held_keys), not on the press; W,
  // A, S, D and E reach the game's actions as device samples.
  case platform::Key::Left:
  case platform::Key::Right:
  case platform::Key::Up:
  case platform::Key::Down:
  case platform::Key::W:
  case platform::Key::A:
  case platform::Key::S:
  case platform::Key::D:
  case platform::Key::E:
  case platform::Key::LeftShift:
  case platform::Key::Equal:
  case platform::Key::Minus:
  case platform::Key::Other:
    return EventOutcome::Continue;
  }
  return EventOutcome::Continue;
}

bool Host::held(platform::Key key) const { return held_.test(static_cast<std::size_t>(key)); }

// A held key's rate times the frame's seconds: the arrows turn, = and -
// dolly. The rates, the key layout and the signs are explained beside
// kOrbitKeyPixelsPerSecond in orbit.hpp.
void Host::apply_held_keys() {
  double dt = fixed_step();
  if (options_.script.empty() && options_.fixed_step <= 0.0) {
    const double now = time_.seconds();
    dt = held_time_.has_value() ? now - *held_time_ : 0.0;
    held_time_ = now;
  }
  post_seconds_ += dt;
  const auto axis = [this](platform::Key positive, platform::Key negative) {
    return static_cast<double>(static_cast<int>(held(positive)) - static_cast<int>(held(negative)));
  };
  // The orbit's keys only; the game camera takes none (script.hpp,
  // contract 5).
  if (camera_.mode() != preview::PreviewCameraMode::Orbit) {
    return;
  }
  camera_input_.rotate_x += static_cast<float>(axis(platform::Key::Right, platform::Key::Left) *
                                               scene::kOrbitKeyPixelsPerSecond * dt);
  camera_input_.rotate_y += static_cast<float>(axis(platform::Key::Down, platform::Key::Up) *
                                               scene::kOrbitKeyPixelsPerSecond * dt);
  camera_input_.dolly_lines += static_cast<float>(axis(platform::Key::Minus, platform::Key::Equal) *
                                                  scene::kOrbitKeyLinesPerSecond * dt);
}

int Host::run_frames() {
  const double start = time_.seconds();
  double elapsed = 0.0;
  for (;;) {
    window_->pump();
    bool close = false;
    platform::WindowEvent event{};
    while (window_->poll_event(event)) {
      const EventOutcome outcome = handle(event);
      if (outcome == EventOutcome::Failed) {
        return 1;
      }
      close = close || outcome == EventOutcome::Close;
    }
    if (close) {
      break;
    }
    // The hand's input samples: W, A, S, D and E reach the game's
    // controller through the key state; a captured cursor's relative motion
    // is the drag (script.hpp, contract 5). A scripted run takes none
    // (script.hpp, contract 4); its keys and moves arrive as events.
    platform::InputSample sample{};
    float motion_x = 0.0F;
    float motion_y = 0.0F;
    while (window_->poll_input(sample)) {
      if (!options_.script.empty()) {
        continue;
      }
      switch (sample.element) {
      case platform::InputElement::KeyW:
      case platform::InputElement::KeyA:
      case platform::InputElement::KeyS:
      case platform::InputElement::KeyD:
      case platform::InputElement::KeyE:
        keys_.accumulate(sample);
        break;
      case platform::InputElement::MouseMotionX:
        motion_x += sample.value;
        break;
      case platform::InputElement::MouseMotionY:
        motion_y += sample.value;
        break;
      default:
        break;
      }
    }
    if ((motion_x != 0.0F || motion_y != 0.0F) && buttons_ != 0U) {
      drag(motion_x, motion_y);
    }
    if (options_.script.empty()) {
      apply_capture();
    }
    if (apply_animation_commands() == EventOutcome::Failed) {
      return 1;
    }
    const EventOutcome command = apply_script_command();
    if (command == EventOutcome::Failed) {
      return 1;
    }
    if (command == EventOutcome::Close) {
      break;
    }
    apply_held_keys();
    const FrameOutcome frame = draw_frame();
    if (frame == FrameOutcome::Failed) {
      return 1;
    }
    if (frame == FrameOutcome::Drawn && !options_.script.empty()) {
      // A Tick command is consumed when its last frame is drawn.
      if (command_applied_ && tick_left_ > 0U) {
        --tick_left_;
      }
      if (command_applied_ && tick_left_ == 0U) {
        command_applied_ = false;
        ++next_command_;
      }
      // Animation commands after the last frame-taking one take no frame:
      // they are applied, and the run ends.
      if (!command_applied_ && apply_animation_commands() == EventOutcome::Failed) {
        return 1;
      }
      if (next_command_ == script_.size()) {
        break;
      }
    }
    if (frame == FrameOutcome::Drawn) {
      update_title();
    }
    elapsed = time_.seconds() - start;
    if (bw::hosts::seconds_limit_reached(options_.seconds, elapsed)) {
      break;
    }
  }
  // Teardown releases the capture (cursor_capture.hpp, contract 6).
  capture_.closing();
  if (options_.script.empty()) {
    apply_capture();
  }
#if BW_CAPTURE_TRACE
  if (!write_trace()) {
    return 1;
  }
#endif // BW_CAPTURE_TRACE
  elapsed = time_.seconds() - start;
  std::cout << "frames=" << frames_ << " elapsed=" << elapsed << " waited=" << waited_frames_
            << '\n';
  return 0;
}

Host::EventOutcome Host::apply_script_command() {
  if (command_applied_ || next_command_ == script_.size()) {
    return EventOutcome::Continue;
  }
  command_applied_ = true;
  const ScriptCommand& command = script_[next_command_];
#if BW_CAPTURE_TRACE
  frame_marks_.insert(frame_marks_.end(), pending_marks_.begin(), pending_marks_.end());
  pending_marks_.clear();
#endif // BW_CAPTURE_TRACE
  if (command.kind == ScriptCommandKind::Dump) {
    script_dump_ = command.file;
    return EventOutcome::Continue;
  }
  if (command.kind == ScriptCommandKind::Tick) {
    tick_left_ = command.count;
    return EventOutcome::Continue;
  }
  if (command.kind == ScriptCommandKind::Export) {
    export_dir_ = command.file;
    export_line_ = command.line;
    return EventOutcome::Continue;
  }
  return handle(command.event);
}

namespace {

bool takes_frame(ScriptCommandKind kind) {
  return kind == ScriptCommandKind::Event || kind == ScriptCommandKind::Dump ||
         kind == ScriptCommandKind::Tick || kind == ScriptCommandKind::Export;
}

const char* request_error_name(bw::animation::RequestError error) {
  using bw::animation::RequestError;
  switch (error) {
  case RequestError::None:
    return "None";
  case RequestError::LayerUnknown:
    return "LayerUnknown";
  case RequestError::SourceUnknown:
    return "SourceUnknown";
  case RequestError::NoBoneTrack:
    return "NoBoneTrack";
  case RequestError::StartPastEnd:
    return "StartPastEnd";
  case RequestError::StartNeedsSource:
    return "StartNeedsSource";
  case RequestError::StopOfBase:
    return "StopOfBase";
  case RequestError::RateNeedsSource:
    return "RateNeedsSource";
  case RequestError::CoordinateNeedsSet:
    return "CoordinateNeedsSet";
  case RequestError::ControlUnknown:
    return "ControlUnknown";
  case RequestError::ValueInvalid:
    return "ValueInvalid";
  }
  return "unknown";
}

// The scene's error by name, for a refused show or hide.
const char* scene_error_name(rendering::ModelSceneError error) {
  switch (error) {
  case rendering::ModelSceneError::NumberInvalid:
    return "NumberInvalid";
  case rendering::ModelSceneError::NoPlayer:
    return "NoPlayer";
  default:
    return "SceneFailed";
  }
}

const char* command_name(ScriptCommandKind kind) {
  switch (kind) {
  case ScriptCommandKind::Play:
    return "play";
  case ScriptCommandKind::Stop:
    return "stop";
  case ScriptCommandKind::Rate:
    return "rate";
  case ScriptCommandKind::Coordinate:
    return "coordinate";
  case ScriptCommandKind::Aim:
    return "aim";
  case ScriptCommandKind::Show:
    return "show";
  case ScriptCommandKind::Hide:
    return "hide";
  case ScriptCommandKind::Export:
    return "export";
  case ScriptCommandKind::Gust:
    return "gust";
  case ScriptCommandKind::Teleport:
    return "teleport";
  case ScriptCommandKind::Reset:
    return "reset";
  case ScriptCommandKind::Turn:
    return "turn";
  case ScriptCommandKind::Advance:
    return "advance";
  case ScriptCommandKind::Locomotion:
    return "locomotion";
  case ScriptCommandKind::Drive:
    return "drive";
  case ScriptCommandKind::SteeringYaw:
    return "steering_yaw";
  case ScriptCommandKind::Camera:
    return "camera";
  case ScriptCommandKind::Frame:
    return "frame";
  case ScriptCommandKind::Set:
    return "set";
  case ScriptCommandKind::Command:
    return "command";
#if BW_CAPTURE_TRACE
  case ScriptCommandKind::Trace:
    return "trace";
#endif // BW_CAPTURE_TRACE
  case ScriptCommandKind::Event:
  case ScriptCommandKind::Dump:
  case ScriptCommandKind::Tick:
    break;
  }
  return "command";
}

} // namespace

Host::EventOutcome Host::apply_animation_commands() {
  while (!command_applied_ && next_command_ < script_.size() &&
         !takes_frame(script_[next_command_].kind)) {
    if (apply_animation_command(script_[next_command_]) == EventOutcome::Failed) {
      return EventOutcome::Failed;
    }
    ++next_command_;
  }
  return EventOutcome::Continue;
}

Host::EventOutcome Host::animation_failed(const ScriptCommand& command, std::string_view error) {
  std::cerr << "dev_viewer: script " << options_.script.string() << " line " << command.line << ": "
            << command_name(command.kind) << ": " << error << '\n';
  return EventOutcome::Failed;
}

// Contract 3a: a request on the character's player, or a show or hide on
// its scene, which needs no player; contract 8: the character's commands.
Host::EventOutcome Host::apply_animation_command(const ScriptCommand& command) {
  preview::PreviewCharacter& character = preview_->character();
#if BW_CAPTURE_TRACE
  if (command.kind == ScriptCommandKind::Trace) {
    if (options_.trace.empty()) {
      return animation_failed(command, "TraceOff: a trace command needs --trace");
    }
    pending_marks_.push_back(command);
    return EventOutcome::Continue;
  }
#endif // BW_CAPTURE_TRACE
  if (command.kind == ScriptCommandKind::Gust || command.kind == ScriptCommandKind::Teleport ||
      command.kind == ScriptCommandKind::Reset || command.kind == ScriptCommandKind::Turn ||
      command.kind == ScriptCommandKind::Advance) {
    return apply_character_command(command);
  }
  if (command.kind == ScriptCommandKind::Locomotion || command.kind == ScriptCommandKind::Drive ||
      command.kind == ScriptCommandKind::SteeringYaw || command.kind == ScriptCommandKind::Camera ||
      command.kind == ScriptCommandKind::Frame || command.kind == ScriptCommandKind::Set ||
      command.kind == ScriptCommandKind::Command) {
    return apply_preview_command(command);
  }
  // The layer is the manual requests' only while locomotion is off
  // (character.hpp, contract 2).
  rendering::ModelScene* const manual = character.manual_model();
  if (manual == nullptr) {
    return animation_failed(command,
                            "LocomotionOwnsLayer: the game's locomotion owns the base layer");
  }
  rendering::ModelScene& model = *manual;
  if (command.kind == ScriptCommandKind::Show || command.kind == ScriptCommandKind::Hide) {
    const rendering::ModelSceneFailure shown =
        rendering::show_model_draws(model, command.count, command.kind == ScriptCommandKind::Show);
    if (!shown.ok()) {
      return animation_failed(
          command, std::string(scene_error_name(shown.error)) + ": " +
                       rendering::model_scene_failure_text(shown, options_.assets[current_]));
    }
    return EventOutcome::Continue;
  }
  if (!model.has_player) {
    return animation_failed(command,
                            "NoPlayer: the asset " + options_.assets[current_] + " has no player");
  }
  const auto layer_of = [&model](const std::string& name) {
    return model.bound_rig.view.find_layer(name);
  };
  const auto curve_of = [](bool linear) {
    return linear ? bw::animation::FadeCurve::Linear : bw::animation::FadeCurve::Smoothstep;
  };
  bw::animation::RequestError error = bw::animation::RequestError::None;
  switch (command.kind) {
  case ScriptCommandKind::Play: {
    const std::optional<std::uint32_t> layer = layer_of(command.name);
    if (!layer.has_value()) {
      return animation_failed(command, "LayerUnknown: the rig names no layer " + command.name);
    }
    const bw::content::AssetIdResult id = bw::content::make_asset_id(command.source);
    if (!id.ok()) {
      return animation_failed(command, "InvalidSource: " + command.source);
    }
    // The loader is made with the preview, before any command runs.
    if (!loader_.has_value()) {
      return animation_failed(command, "SourceFailed: no content loader");
    }
    bw::animation::SourceId source{};
    const rendering::ModelSceneFailure given =
        rendering::model_scene_source(model, *loader_, id.id, source);
    if (!given.ok()) {
      return animation_failed(command, "SourceFailed: " + rendering::model_scene_failure_text(
                                                              given, options_.assets[current_]));
    }
    bw::animation::PlayRequest play{};
    play.layer = *layer;
    play.source = source;
    play.start.kind = command.start == bw::dev_viewer::ScriptStart::Time
                          ? bw::animation::StartKind::Time
                      : command.start == bw::dev_viewer::ScriptStart::Phase
                          ? bw::animation::StartKind::Phase
                          : bw::animation::StartKind::LayerPhase;
    play.start.value = command.start_value;
    play.looping = command.loop;
    play.blend_seconds = command.blend_seconds;
    play.curve = curve_of(command.linear);
    play.rate = command.value;
    play.blend_out_seconds = command.blend_out_seconds;
    play.hold = command.hold;
    error = model.player.request(play).error;
#if BW_CAPTURE_TRACE
    if (error == bw::animation::RequestError::None) {
      clock_.sources.at(*layer) = command.source;
      clock_.played.at(*layer) = clock_.ticks;
    }
#endif // BW_CAPTURE_TRACE
    break;
  }
  case ScriptCommandKind::Stop: {
    const std::optional<std::uint32_t> layer = layer_of(command.name);
    if (!layer.has_value()) {
      return animation_failed(command, "LayerUnknown: the rig names no layer " + command.name);
    }
    error = model.player.request(
        bw::animation::StopRequest{*layer, command.blend_seconds, curve_of(command.linear)});
    break;
  }
  case ScriptCommandKind::Rate:
  case ScriptCommandKind::Coordinate: {
    const std::optional<std::uint32_t> layer = layer_of(command.name);
    if (!layer.has_value()) {
      return animation_failed(command, "LayerUnknown: the rig names no layer " + command.name);
    }
    error = command.kind == ScriptCommandKind::Rate
                ? model.player.request(bw::animation::RateRequest{*layer, command.value})
                : model.player.request(bw::animation::CoordinateRequest{*layer, command.value});
    break;
  }
  case ScriptCommandKind::Aim: {
    const std::optional<std::uint32_t> aim = model.bound_rig.view.find_aim(command.name);
    if (!aim.has_value()) {
      return animation_failed(command, "ControlUnknown: the rig names no aim " + command.name);
    }
    std::optional<bw::animation::AimPoint> point;
    if (command.has_point) {
      point = bw::animation::AimPoint{command.vector, bw::animation::AimSpace::World};
    }
    error = model.player.set_aim(*aim, point);
#if BW_CAPTURE_TRACE
    std::erase_if(clock_.aims,
                  [&command](const auto& entry) { return entry.first == command.name; });
    if (error == bw::animation::RequestError::None && command.has_point) {
      clock_.aims.emplace_back(command.name, command.vector);
    }
#endif // BW_CAPTURE_TRACE
    break;
  }
  case ScriptCommandKind::Show:
  case ScriptCommandKind::Hide:
  case ScriptCommandKind::Event:
  case ScriptCommandKind::Dump:
  case ScriptCommandKind::Tick:
  case ScriptCommandKind::Export:
  case ScriptCommandKind::Gust:
  case ScriptCommandKind::Teleport:
  case ScriptCommandKind::Reset:
  case ScriptCommandKind::Turn:
  case ScriptCommandKind::Advance:
  // The preview's commands: apply_preview_command's.
  case ScriptCommandKind::Locomotion:
  case ScriptCommandKind::Drive:
  case ScriptCommandKind::SteeringYaw:
  case ScriptCommandKind::Camera:
  case ScriptCommandKind::Frame:
  case ScriptCommandKind::Set:
  case ScriptCommandKind::Command:
#if BW_CAPTURE_TRACE
  case ScriptCommandKind::Trace:
#endif // BW_CAPTURE_TRACE
    break;
  }
  if (error != bw::animation::RequestError::None) {
    return animation_failed(command, std::string(request_error_name(error)) +
                                         ": the player refused the request");
  }
  return EventOutcome::Continue;
}

// Contract 8 on the preview's character. A teleport's Z is the feet's
// height, as the model's origin was before the preview: the character's
// place is put kPlaceAboveFeet above it, as at its spawn.
Host::EventOutcome Host::apply_character_command(const ScriptCommand& command) {
  preview::PreviewCharacter& character = preview_->character();
  const bw::math::Vector3f vector{command.vector[0], command.vector[1], command.vector[2]};
  switch (command.kind) {
  case ScriptCommandKind::Reset: {
    // `reset` is `command preview.reset` (contract 9).
    const bw::development::ConsoleFailure queued =
        registry_->command(bw::dev_viewer::kCommandReset);
    if (!queued.ok()) {
      return animation_failed(command,
                              std::string(bw::dev_viewer::console_error_name(queued.error)) + ": " +
                                  queued.name);
    }
    return EventOutcome::Continue;
  }
  case ScriptCommandKind::Turn:
  case ScriptCommandKind::Advance: {
    const preview::PreviewCharacterFailure moved =
        command.kind == ScriptCommandKind::Turn
            ? character.turn(command.value, command.blend_seconds)
            : character.advance(command.value);
    if (moved.error == preview::PreviewCharacterError::TurnTimeInvalid) {
      return animation_failed(command, "TurnTimeInvalid: the turn's time is not above 0");
    }
    if (!moved.ok()) {
      return animation_failed(command, "LocomotionOwnsLayer: the game's locomotion steers the "
                                       "character");
    }
    return EventOutcome::Continue;
  }
  case ScriptCommandKind::Gust:
  case ScriptCommandKind::Teleport:
    if (!character.rig().present()) {
      return animation_failed(command, "NoSecondaryRig: the asset has no secondary rig");
    }
    if (command.kind == ScriptCommandKind::Teleport) {
      character.teleport(vector + bw::math::Vector3f{0.0F, 0.0F, kPlaceAboveFeet}, command.value);
      return EventOutcome::Continue;
    }
#if BW_CAPTURE_TRACE
    // --secondary off: the rig is not simulated, and a gust does nothing.
    if (!options_.secondary) {
      return EventOutcome::Continue;
    }
#endif // BW_CAPTURE_TRACE
    wind_.gust(vector, command.value);
    return EventOutcome::Continue;
  default:
    return EventOutcome::Continue;
  }
}

// Contract 9 on the preview: each applied at the next frame boundary, in
// file order, through the same registry and controls as the keys.
Host::EventOutcome Host::apply_preview_command(const ScriptCommand& command) {
  preview::PreviewCharacter& character = preview_->character();
  const auto refused = [this, &command](const bw::development::ConsoleFailure& failure) {
    return animation_failed(command,
                            std::string(bw::dev_viewer::console_error_name(failure.error)) + ": " +
                                failure.name);
  };
  switch (command.kind) {
  case ScriptCommandKind::Locomotion: {
    if (command.on) {
      if (const std::string why = locomotion_->turn_on(); !why.empty()) {
        return animation_failed(command, "LocomotionRefused: " + why);
      }
    } else {
      locomotion_->turn_off();
    }
    if (const preview::PreviewCharacterFailure set = character.set_mode(
            command.on ? preview::PreviewMotionMode::Steered : preview::PreviewMotionMode::Manual);
        !set.ok()) {
      return animation_failed(command, "PolicyFailed: " + set.detail);
    }
    return EventOutcome::Continue;
  }
  case ScriptCommandKind::Drive:
    intent_.set_drive(std::array<float, 2>{command.vector[0], command.vector[1]});
    drive_set_ = true;
    return EventOutcome::Continue;
  case ScriptCommandKind::SteeringYaw:
    steering_yaw_ = command.on ? std::optional<float>{command.value} : std::nullopt;
    return EventOutcome::Continue;
  case ScriptCommandKind::Camera:
    switch (command.camera) {
    case bw::dev_viewer::ScriptCamera::Game:
      camera_input_.select = preview::PreviewCameraMode::Game;
      break;
    case bw::dev_viewer::ScriptCamera::Orbit:
      camera_input_.select = preview::PreviewCameraMode::Orbit;
      break;
    case bw::dev_viewer::ScriptCamera::Front:
      camera_input_.preset = preview::OrbitPreset::Front;
      break;
    case bw::dev_viewer::ScriptCamera::Side:
      camera_input_.preset = preview::OrbitPreset::Side;
      break;
    case bw::dev_viewer::ScriptCamera::Back:
      camera_input_.preset = preview::OrbitPreset::Back;
      break;
    }
    return EventOutcome::Continue;
  case ScriptCommandKind::Frame:
    camera_input_.frame = true;
    return EventOutcome::Continue;
  case ScriptCommandKind::Set:
    if (const bw::development::ConsoleFailure set = registry_->set_text(command.name, command.text);
        !set.ok()) {
      return refused(set);
    }
    return EventOutcome::Continue;
  case ScriptCommandKind::Command:
    if (const bw::development::ConsoleFailure queued = registry_->command(command.name);
        !queued.ok()) {
      return refused(queued);
    }
    if (command.name == bw::dev_viewer::kCommandStep) {
      pending_step_ = command;
    }
    return EventOutcome::Continue;
  default:
    return EventOutcome::Continue;
  }
}

void Host::switch_key(const bw::development::ConsoleFailure& edit) {
  if (edit.ok()) {
    switch_error_.clear();
    return;
  }
  switch_error_ = bw::dev_viewer::console_error_name(edit.error);
  std::cerr << "dev_viewer: the switch " << edit.name << ": " << switch_error_ << '\n';
}

// Contract 9: the commit, once a preview frame, before its controls. A
// step a script asked for while running ends the run; one a key asked for
// is a stderr line and the title's error.
bool Host::commit_switches(bw::dev_viewer::SwitchEffects& effects) {
  effects = switches_->commit();
  if (effects.step_refused || effects.step_conflict) {
    const std::string error = effects.step_refused
                                  ? "StepRequiresPause: preview.step while running"
                                  : "StepConflict: preview.step twice before one frame";
    if (pending_step_.has_value()) {
      animation_failed(*pending_step_, error);
      return false;
    }
    switch_error_ = effects.step_refused ? "StepRequiresPause" : "StepConflict";
    std::cerr << "dev_viewer: " << error << '\n';
  }
  pending_step_.reset();
  if (effects.reset) {
    reset_due_ = true;
    reset_frames_camera_ = true;
  }
  if (effects.gust_cancel) {
    wind_.cancel_gust();
    gust_live_ = false;
  }
  if (effects.gust_start) {
    if (!wind_.has_values()) {
      std::cerr << "dev_viewer: preview.gust: the asset has no wind\n";
      switches_->gust_ended();
    } else {
      wind_.gust(wind_.idle_direction(), 1.0F);
      gust_live_ = false;
    }
  }
  if (effects.options_changed) {
    preview_->set_options(switches_->options());
  }
  return true;
}

// Scene.hpp, contract 4: the frame's controls, then the facts it left.
bool Host::frame_preview(double step) {
  // The steered intent's yaw: the displayed camera's horizontal view, as
  // the last frame left it, sampled before this tick's movement. The
  // orbit's eye lies at (-cos y, sin y) about its target, so its view is
  // along the yaw -y.
  // A script's steering_yaw fixes it instead (contract 9).
  if (steering_yaw_.has_value()) {
    intent_.set_yaw(*steering_yaw_);
  } else if (frames_ > 0U) {
    intent_.set_yaw(-orbit_.yaw * (180.0F / std::numbers::pi_v<float>));
  }
  // LeftShift held is the walk: the move scaled by the walk speed over the
  // run speed (script.hpp, contract 5).
  intent_.set_move_scale(held(platform::Key::LeftShift)
                             ? bw::game::alicia::kWalkSpeed / bw::game::alicia::kRunSpeed
                             : 1.0F);
  // The pad's left stick is the game's Move action: polled once per preview
  // frame, as game_host polls it once per tick, so a frame drawn again
  // without a frame of its own does not hand the stick's position twice.
  if (pad_ != nullptr) {
    std::array<platform::InputSample, platform::kPadElementCount> samples{};
    const std::size_t count = pad_->poll(samples);
    for (std::size_t index = 0; index < count; ++index) {
      if (samples[index].element == platform::InputElement::PadLeftX ||
          samples[index].element == platform::InputElement::PadLeftY) {
        keys_.accumulate(samples[index]);
      }
    }
    const bool connected = pad_->connected();
    if (connected != pad_connected_) {
      pad_connected_ = connected;
      std::cout << "pad connected=" << (connected ? 1 : 0) << '\n';
    }
  }
  keys_.begin_frame();
  bw::dev_viewer::SwitchEffects effects{};
  if (!commit_switches(effects)) {
    return false;
  }
  preview::PreviewControls controls{};
  controls.reset = reset_due_;
  // A frame of no real time (the clock's first) admits no tick: a tick of
  // step 0 is not a simulation step. A frame the clock lets run long is
  // taken at the host's longest step, as game_host takes it. Pause,
  // dilation and the one step are the switches' (contract 9): a step is
  // --fixed-step's whatever the dilation.
  controls.playback.paused = switches_->paused() || !(step > 0.0);
  controls.playback.dilation = switches_->dilation();
  controls.playback.step = effects.step ? fixed_step() : 0.0;
  // A frame that admits no tick still evaluates the player's input, so
  // the game camera's look and view stay live while paused.
  if (controls.playback.paused && !(controls.playback.step > 0.0)) {
    game_view_.evaluate_paused();
  }
  // A fixed step (--fixed-step, or a script's) is taken whole; only a real
  // clock's frame is held to the host's longest step.
  const bool fixed = !options_.script.empty() || options_.fixed_step > 0.0;
  const double delta = fixed ? step : std::min(step, bw::hosts::kLongestStep);
  [[maybe_unused]] const bool rebuilt = reset_due_ || replaced_due_;
  [[maybe_unused]] const bool was_attached = preview_->character().rig().attached();
  reset_due_ = false;
  replaced_due_ = false;
#if BW_CAPTURE_TRACE
  rebuilding_ = rebuilt;
#endif
  const preview::PreviewFailure framed = preview_->frame(delta, controls);
#if BW_CAPTURE_TRACE
  rebuilding_ = false;
#endif
  if (!framed.ok()) {
    std::cerr << "dev_viewer: " << options_.assets[current_]
              << ": the preview frame failed: " << preview::preview_error_name(framed.error) << " "
              << framed.owner << ": " << framed.detail << '\n';
    return false;
  }
  const preview::PreviewSnapshot& snapshot = preview_->snapshot();
  preview::PreviewCharacter& character = preview_->character();
  if (snapshot.simulated) {
    last_simulation_tick_ = snapshot.ticks;
    last_simulation_delta_ = snapshot.simulation_step;
    last_rig_reset_ = snapshot.character.rig_reset;
  } else if (snapshot.camera_reset) {
    // A reset or replacement starts the count again.
    last_simulation_tick_ = 0U;
    last_simulation_delta_ = 0.0;
    last_rig_reset_ = false;
  }
  // The game camera's failure is named once when it changes; the orbit is
  // then what is shown, and the title says so (camera.hpp, contract 1).
  if (snapshot.camera_error != camera_error_) {
    camera_error_ = snapshot.camera_error;
    if (camera_error_ != bw::camera::CameraError::None) {
      std::cerr << "dev_viewer: the game camera's evaluation failed: camera error "
                << static_cast<unsigned>(camera_error_) << '\n';
    }
  }
  // A preview reset frames the camera after resetting it (contract 9); a
  // replacement frames it again when the orbit was showing.
  if (snapshot.camera_reset) {
    camera_reset_due_ = reset_frames_camera_ || camera_.mode() == preview::PreviewCameraMode::Orbit;
    camera_.reset();
  }
  reset_frames_camera_ = false;
  // preview.gust returns to false when its gust ends (contract 9).
  if (switches_->gust() && snapshot.simulated) {
    if (wind_.last().gust_left > 0.0F) {
      gust_live_ = true;
    } else if (gust_live_) {
      gust_live_ = false;
      switches_->gust_ended();
    }
  }
  exposure_reset_ = exposure_reset_ || snapshot.exposure_reset;
  if (character.rig().present()) {
    wind_.give_values(character.rig().asset().header().wind);
  }
  // A replacement the game's locomotion refuses leaves the character to
  // the manual motion (script.hpp, contract 5: its locomotion checked).
  if (!locomotion_->on() && character.mode() == preview::PreviewMotionMode::Steered) {
    std::cout << "locomotion off: " << locomotion_->refused() << '\n';
    if (const preview::PreviewCharacterFailure manual =
            character.set_mode(preview::PreviewMotionMode::Manual);
        !manual.ok()) {
      std::cerr << "dev_viewer: the manual motion: " << manual.detail << '\n';
      return false;
    }
  }
#if BW_CAPTURE_TRACE
  // A reset or replacement made the player again: its clock starts again.
  if (rebuilt) {
    const rendering::ModelScene& model = character.model();
    const std::uint32_t layers = model.has_player ? model.bound_rig.view.layer_count() : 0U;
    clock_ = TraceClock{};
    clock_.sources.resize(layers);
    clock_.played.resize(layers);
  }
  if (snapshot.simulated) {
    ++clock_.ticks;
    ++replay_ticks_;
  }
  // The replay reads the rig and the player after the frame: the finish
  // writes the palette alone, so the published model pose is still the
  // clean pose the step read (secondary_rig.hpp, contract 4).
  if (replay_live_ && snapshot.simulated) {
    const bw::world::Transform& object = snapshot.character.transform;
    const bw::math::Vector3f offset{0.0F, 0.0F, -bw::game::alicia::kBodyBelowPlace};
    const bw::math::Matrix4f placed =
        bw::math::Matrix4f::rotation_translation(object.rotation, object.location);
    const bw::math::Matrix4f model = bw::math::Matrix4f::translation(offset);
    const bw::animation::Publication& published = character.model().player.publication();
    // A run without the simulation records the clean pose; a tick with the
    // simulation switched off (secondary_rig.hpp, contract 6c) consumes no
    // step and records nothing.
    if (!options_.secondary) {
      if (!published.model.empty()) {
        replay_.clean(replay_ticks_, published.model, placed, model);
      }
    } else if (!snapshot.character.rig_simulated) {
      // No step was consumed.
    } else if (!rebuilt && !was_attached && character.rig().attached()) {
      // Attached at rest in this tick, which takes no step: the published
      // pose is the one it was attached at.
      replay_.begin(replay_ticks_, character.rig(), character.model().skeleton, published.model,
                    placed, model);
    } else if (snapshot.character.rig_reset) {
      replay_.reset(replay_ticks_);
    } else if (character.rig().attached()) {
      const bw::game::wind::WindDriverStep& blown = wind_.last();
      replay_.before(published.model, static_cast<float>(snapshot.simulation_step), placed, model,
                     mesh_to_world(object, offset).m[3][2],
                     bw::hosts::ReplayWind{snapshot.options.wind && blown.ok, rig_time_,
                                           blown.gust_left, blown.gust_duration,
                                           blown.gust_strength, blown.gust_direction,
                                           blown.source.speed, blown.source.direction});
      replay_.after(character.rig(), published);
    }
  }
  rig_time_ = character.rig().motion().time();
#endif // BW_CAPTURE_TRACE
  return true;
}

#if BW_CAPTURE_TRACE
// A rebuild attached the rig at rest at the spawn pose inside this frame:
// its begin is written now, before this frame's tick drives it, at the
// ticks so far, and the bridge's clock read again (an attach restarts it).
void Host::replay_rebuilt() {
  if (!rebuilding_ || !replay_live_) {
    return;
  }
  const preview::PreviewCharacter& character = preview_->character();
  rig_time_ = character.rig().motion().time();
  const preview::PreviewCharacterState& state = character.state();
  if (!options_.secondary || !character.rig().attached()) {
    return;
  }
  const bw::math::Vector3f offset{0.0F, 0.0F, -bw::game::alicia::kBodyBelowPlace};
  const bw::math::Matrix4f placed =
      bw::math::Matrix4f::rotation_translation(state.transform.rotation, state.transform.location);
  const bw::math::Matrix4f model = bw::math::Matrix4f::translation(offset);
  replay_.begin(replay_ticks_, character.rig(), character.model().skeleton,
                character.model().player.publication().model, placed, model);
}
#endif // BW_CAPTURE_TRACE

// The camera shows the game camera first and Semicolon switches it to the
// orbit and back (camera.hpp, contract 3). A preview reset or replacement
// resets it to the game camera, and frames the orbit again when the orbit
// was showing (camera.hpp, contracts 4 and 7). The dump line's camera is
// the orbit's, or the game camera's as an orbit about the envelope's
// centre (script.hpp, contract 4).
bool Host::update_camera() {
  const preview::PreviewSnapshot& snapshot = preview_->snapshot();
  const bw::world::Publication published = preview_->publication();
  preview::PreviewCameraFacts facts{};
  facts.bounds = snapshot.character.bounds;
  facts.character = snapshot.character.transform;
  facts.game = published.camera;
  facts.game_valid = published.camera_valid;
  facts.game_cut = published.camera_cut;
  facts.aspect = aspect_of(viewport_->size());
  facts.viewport_height = static_cast<float>(viewport_->size().height);
  preview_->clear_camera_cut();
  preview::PreviewCameraInput input = camera_input_;
  camera_input_ = preview::PreviewCameraInput{};
  if (camera_reset_due_) {
    input.frame = true;
    camera_reset_due_ = false;
  }
  view_ = camera_.update(input, facts);
  if (view_.mode == preview::PreviewCameraMode::Game) {
    if (const std::optional<scene::OrbitCamera> game = game_as_orbit(view_.view, facts.bounds)) {
      orbit_ = *game;
      camera_cut_ = camera_cut_ || view_.cut;
      return true;
    }
  }
  if (!view_.orbit) {
    const preview::PreviewEnvelope& box = snapshot.character.bounds;
    std::cerr << "dev_viewer: the character's envelope (" << box.min.x << ", " << box.min.y << ", "
              << box.min.z << ") to (" << box.max.x << ", " << box.max.y << ", " << box.max.z
              << ") cannot be framed\n";
    return false;
  }
  orbit_ = *view_.orbit;
  camera_cut_ = camera_cut_ || view_.cut;
  return true;
}

// Without --script, what the capture policy asks of the window, from its
// actual state (cursor_capture.hpp, contract 7): a refused capture is
// asked again only while still wanted; a release never makes one wanted.
void Host::apply_capture() {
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
    break;
  }
  case platform::CaptureRequest::Release:
    static_cast<void>(window_->set_cursor_captured(false));
    break;
  case platform::CaptureRequest::None:
    return;
  }
  capture_.actual(window_->cursor_captured());
}

// The window's title: the costume (the mesh id's second word in capitals),
// the camera's mode, her planar speed to two decimals, whether locomotion
// steers her and why not when off (viewer_options.hpp, --script), the
// switches' effective values, the run state (`run x<dilation>`, or `paused
// step:<ticks since the reset>`), the window's actual capture, and the
// last switch a key had refused. Set only when the text changes, so a
// speed that rounds the same sets nothing.
void Host::update_title() {
  const std::string& asset = options_.assets[current_];
  const std::size_t first = asset.find('.');
  const std::size_t second = asset.find('.', first + 1U);
  std::string costume =
      first == std::string::npos
          ? asset
          : asset.substr(first + 1U,
                         second == std::string::npos ? std::string::npos : second - first - 1U);
  std::ranges::transform(costume, costume.begin(), [](char c) {
    return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
  });
  const bw::math::Vector3f& velocity = preview_->snapshot().character.velocity;
  std::array<char, 32> speed{};
  const auto [end, error] =
      std::to_chars(speed.data(), speed.data() + speed.size(), std::hypot(velocity.x, velocity.y),
                    std::chars_format::fixed, 2);
  std::string title =
      "Dev Viewer | " + costume + " | " +
      (view_.mode == preview::PreviewCameraMode::Game ? "game" : "orbit") + " | " +
      (error == std::errc{} ? std::string(speed.data(), end) : std::string("?")) + " m/s | " +
      (locomotion_->on() && preview_->character().mode() == preview::PreviewMotionMode::Steered
           ? std::string("loco:on")
           : "loco:off (" +
                 (locomotion_->refused().empty() ? std::string("manual") : locomotion_->refused()) +
                 ")") +
      " | " + switches_->title_slot() + " | " +
      (switches_->paused() ? "paused step:" + std::to_string(preview_->snapshot().ticks)
                           : "run x" + bw::dev_viewer::shortest_float(switches_->dilation())) +
      " | mouse:" + (window_->cursor_captured() ? "captured" : "free") +
      (preview_->snapshot().camera_error == bw::camera::CameraError::None
           ? std::string{}
           : " | camera error " +
                 std::to_string(static_cast<unsigned>(preview_->snapshot().camera_error))) +
      (switch_error_.empty() ? std::string{} : " | error:" + switch_error_);
  if (title == title_) {
    return;
  }
  if (!window_->set_title(title)) {
    std::cerr << "dev_viewer: the window refused the title " << title << '\n';
  }
  title_ = std::move(title);
}

Host::FrameOutcome Host::draw_frame() {
  rhi::Texture& back_buffer = viewport_->back_buffer();
  const rhi::Extent2 size = viewport_->size();

  rhi::CommandList& list = *list_;
  list.reset();
  if (!record_frame(back_buffer, size)) {
    return FrameOutcome::Failed;
  }

  const rhi::Status<rhi::ExecuteError> executed = device_->execute(list);
  if (!executed.ok()) {
    if (executed.error() == rhi::ExecuteError::BackBufferSizeMismatch) {
      // The replay stopped before the pass, so the readback was not
      // recorded; the request stays for the next frame drawn.
      dump_in_frame_ = false;
      export_in_frame_ = false;
      // The frame's graph did not run to its end (model_scene.hpp,
      // contract 2; post_chain.hpp, contract 3).
      preview_->frame_dropped();
      postprocess::post_frame_dropped(*chain_);
      return resize_after_mismatch();
    }
    fail("frame execute", executed.error(), executed.detail());
    return FrameOutcome::Failed;
  }
  const rhi::EndFrameResult ended = device_->end_frame();
  ++frames_;
  ticked_ = false;
  camera_cut_ = false;
  exposure_reset_ = false;
  post_seconds_ = 0.0;
  resized_after_mismatch_ = false;
  if (ended.waited) {
    ++waited_frames_;
  }
  if (ended.gpu_fault) {
    std::cerr << "dev_viewer: the GPU reported a fault in work completed by frame "
              << ended.completed << '\n';
    return FrameOutcome::Failed;
  }
  if (dump_in_frame_) {
    dump_in_frame_ = false;
    if (!write_dump()) {
      return FrameOutcome::Failed;
    }
  }
  if (export_in_frame_) {
    export_in_frame_ = false;
    if (!write_export()) {
      return FrameOutcome::Failed;
    }
  }
#if BW_CAPTURE_TRACE
  if (!frame_marks_.empty() && !record_trace()) {
    return FrameOutcome::Failed;
  }
  if (surface_in_frame_) {
    surface_in_frame_ = false;
    if (!record_surface()) {
      return FrameOutcome::Failed;
    }
  }
#endif // BW_CAPTURE_TRACE
  return FrameOutcome::Drawn;
}

// game_host's asset frame with the orbit camera's view and, on a dump frame,
// the readback mark on the back buffer beside the presented mark.
bool Host::record_frame(rhi::Texture& back_buffer, rhi::Extent2 size) {
  graph_.reset();
  const graph::TextureHandle target = graph_.import_texture(
      graph::ImportedTexture{&back_buffer, rhi::Access::Present, rhi::Access::Present});
  graph_.mark_presented(target);
  if (dump_requested_ || !script_dump_.empty()) {
    if (!prepare_dump(back_buffer.description())) {
      return false;
    }
    graph_.mark_readback(target, graph::ReadBack{staging_.get(), fence_.get(), 0});
    dump_in_frame_ = true;
  }
#if BW_CAPTURE_TRACE
  frame_dump_ = script_dump_;
#endif // BW_CAPTURE_TRACE
  // The scene's clock: under --script the frame index times the script's
  // fixed frame time, so a scripted run is the same every time; otherwise
  // the viewer's clock.
  const bool fixed = !options_.script.empty() || options_.fixed_step > 0.0;
  const double seconds = fixed ? static_cast<double>(frames_) * fixed_step() : time_.seconds();
  postprocess::PostFrame post{};
  const postprocess::PostChainFailure begun =
      postprocess::begin_post_frame(*chain_, *device_, graph_, post);
  if (!begun.ok()) {
    std::cerr << "dev_viewer: " << postprocess::post_chain_failure_text(begun) << '\n';
    return false;
  }
  const graph::TextureHandle scene_color =
      graph_.create_texture(postprocess::scene_color_description(size));
  // Contract 3a: the frame's preview frame, once per frame drawn, before
  // the declaration: the script's fixed step, or the clock's time since the
  // last frame drawn.
  if (!ticked_) {
    if (!frame_preview(fixed ? fixed_step() : post_seconds_)) {
      return false;
    }
    ticked_ = true;
  }
  if (!update_camera()) {
    return false;
  }
  const preview::PreviewFailure declared =
      preview_->declare(*device_, graph_, scene_color, size, view_.view, camera_cut_, seconds,
                        post.exposure.pre_exposure);
  if (!declared.ok()) {
    std::cerr << "dev_viewer: " << declared.owner << ": " << declared.detail << '\n';
    return false;
  }
  bool reads_back = !export_dir_.empty();
#if BW_CAPTURE_TRACE
  surface_in_frame_ = surface_reads_back();
  reads_back = reads_back || trace_reads_back() || surface_in_frame_;
#endif // BW_CAPTURE_TRACE
  if (reads_back && !prepare_export()) {
    return false;
  }
  postprocess::PostFrameInputs inputs{};
  inputs.grade = preview::preview_grade();
  inputs.display = viewport_->display_report();
  // Under --script a drawn frame is one script step after the drawn frame
  // before it, as the scene's clock above is, whatever frames the surface
  // dropped between them.
  inputs.delta_seconds =
      fixed ? static_cast<float>(fixed_step()) : static_cast<float>(post_seconds_);
  // The exposure resets on the first frame and after a preview reset or
  // replacement (scene.hpp, contract 5), not on a camera turn or move: the
  // preview's exposure is pinned (preview_grade).
  inputs.reset = exposure_reset_;
  // The chain reads the index modulo 8 (tone_mapping.hpp, contract 4), which
  // the narrowing keeps.
  inputs.frame_index = static_cast<std::uint32_t>(frames_);
  const postprocess::PostChainFailure chained = postprocess::declare_post_chain(
      *chain_, *device_, graph_, post, scene_color, target, size, inputs);
  if (!chained.ok()) {
    std::cerr << "dev_viewer: " << postprocess::post_chain_failure_text(chained) << '\n';
    return false;
  }
  const graph::CompileResult compiled =
      graph_.compile(*policy_, device_->capabilities(), compiled_);
  if (!compiled.ok()) {
    std::cerr << "dev_viewer: the frame graph did not compile: "
              << graph::graph_error_name(compiled.error) << " at pass '" << compiled.pass
              << "' resource '" << compiled.resource << "'\n";
    return false;
  }
  const graph::ExecuteFailure executed = graph::execute(compiled_, graph_, *device_, *list_);
  if (!executed.ok()) {
    std::cerr << "dev_viewer: the frame graph's execute failed: error "
              << static_cast<unsigned>(executed.error) << " resource error "
              << static_cast<unsigned>(executed.resource_error) << ": " << executed.detail << '\n';
    return false;
  }
  // A pass that recorded less than it declared: the list is never executed,
  // so the frame is neither presented, counted nor dumped, and the run ends.
  const postprocess::PostChainFailure recorded = postprocess::end_post_frame(*chain_);
  if (!recorded.ok()) {
    std::cerr << "dev_viewer: " << postprocess::post_chain_failure_text(recorded) << '\n';
    dump_in_frame_ = false;
    export_in_frame_ = false;
    preview_->frame_dropped();
    postprocess::post_frame_dropped(*chain_);
    return false;
  }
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
        device_->create_staging_buffer(layout.total_bytes, "dev_viewer dump staging");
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

bool Host::write_dump() {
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
  if (dump_requested_) {
    if (!write_dump_file(options_.dump)) {
      return false;
    }
    dump_requested_ = false;
  }
  if (!script_dump_.empty()) {
    if (!write_dump_file(script_dump_)) {
      return false;
    }
    script_dump_.clear();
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
    std::cerr << "dev_viewer: writing the dump " << path.string()
              << " failed: " << (error != 0 ? std::strerror(error) : "the stream reported an error")
              << '\n';
    return false;
  }
  // The orbit the frame was drawn from.
  const scene::OrbitCamera& orbit = orbit_;
  const std::array<float, 6> numbers{orbit.yaw,      orbit.pitch,    orbit.distance,
                                     orbit.offset.x, orbit.offset.y, orbit.offset.z};
  std::array<std::string, 6> text{};
  for (std::size_t i = 0; i < numbers.size(); ++i) {
    const std::optional<std::string> written = shortest_decimal(numbers[i]);
    if (!written.has_value()) {
      std::cerr << "dev_viewer: writing the dump line for " << path.string()
                << " failed: a camera float did not fit its text buffer\n";
      return false;
    }
    text[i] = *written;
  }
  // Flushed so the line survives a process ended by a signal.
  std::cout << "dump=" << path.string() << " size=" << staging_layout_.width << "x"
            << staging_layout_.height << " yaw=" << text[0] << " pitch=" << text[1]
            << " distance=" << text[2] << " offset=" << text[3] << ',' << text[4] << ',' << text[5]
            << '\n'
            << std::flush;
  return write_sidecar(path);
}

// Script.hpp, contract 4b: the frame's facts beside the dump. The frame's
// preview frame is the last one run: the dump is written after its frame.
bool Host::write_sidecar(const std::filesystem::path& dump) {
  const preview::PreviewCharacter& character = preview_->character();
  const rendering::ModelScene& model = character.model();
  bw::dev_viewer::SidecarFacts facts{};
  facts.snapshot = &preview_->snapshot();
  facts.move = intent_.last_move();
  facts.drive = drive_set_;
  facts.steering_yaw = intent_.yaw();
  facts.steering_fixed = steering_yaw_.has_value();
  facts.locomotion = locomotion_->on() && character.mode() == preview::PreviewMotionMode::Steered;
  facts.animation = locomotion_->state();
  facts.phase = model.has_player ? model.player.layer_report(0).phase : 0.0F;
  facts.camera = &view_;
  facts.switches = switches_->json_members();
  facts.rig_attached = character.rig().attached();
  facts.rig_time = character.rig().motion().time();
  facts.wind = &wind_.last();
  facts.last_simulation_tick = last_simulation_tick_;
  facts.last_simulation_delta = last_simulation_delta_;
  facts.last_rig_reset = last_rig_reset_;
  const std::filesystem::path path = bw::dev_viewer::sidecar_path(dump);
  const std::string json = bw::dev_viewer::sidecar_json(facts);
  errno = 0;
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (file) {
    file.write(json.data(), static_cast<std::streamsize>(json.size()));
    file.close();
  }
  if (!file) {
    const int error = errno;
    std::cerr << "dev_viewer: writing the state sidecar " << path.string()
              << " failed: " << (error != 0 ? std::strerror(error) : "the stream reported an error")
              << '\n';
    return false;
  }
  return true;
}

bool Host::export_failed(std::string_view step, std::string_view detail) {
  std::cerr << "dev_viewer: script " << options_.script.string() << " line " << export_line_
            << ": export: " << step << " failed: " << detail << '\n';
  return false;
}

// A scene with a feed: its copy buffer, imported into this frame's graph by
// the declaration, marked for readback after its last pass, so the bytes
// are what this frame's skinning left there. A scene with none has no
// deformation output and nothing is read back. The fence has no write
// pending here, for the reasons prepare_dump gives.
bool Host::prepare_export() {
  export_in_frame_ = true;
  const rendering::ModelScene& model = preview_->character().model();
  export_reads_back_ = model.has_feed && model.feed_frame.copies.valid();
  if (!export_reads_back_) {
    return true;
  }
  const graph::ImportedBuffer* copies = graph_.imported_buffer(model.feed_frame.copies);
  if (copies == nullptr || copies->buffer == nullptr) {
    return export_failed("finding the copy buffer in the frame", "the handle names no import");
  }
  const std::uint64_t size = copies->buffer->description().size;
  if (export_fence_.get() == nullptr) {
    rhi::GpuFenceResult fence = device_->create_fence("dev_viewer export fence");
    if (!fence.ok()) {
      return export_failed("creating the readback fence", fence.detail());
    }
    export_fence_ = std::move(fence.value());
  }
  if (export_staging_.get() == nullptr || export_staging_->size() != size) {
    export_staging_.reset();
    rhi::StagingBufferResult staging =
        device_->create_staging_buffer(size, "dev_viewer export staging");
    if (!staging.ok()) {
      return export_failed("creating the readback staging buffer", staging.detail());
    }
    export_staging_ = std::move(staging.value());
  }
  export_fence_->reset();
  graph_.mark_readback(model.feed_frame.copies,
                       graph::ReadBack{export_staging_.get(), export_fence_.get(), 0});
  return true;
}

bool Host::write_export() {
  export_copy_.clear();
  if (export_reads_back_) {
    const rhi::StagingLockResult locked =
        device_->lock_staging(*export_staging_, *export_fence_, rhi::WaitPolicy::Block);
    if (!locked.ok()) {
      return export_failed("locking the readback",
                           "staging error " +
                               std::to_string(static_cast<unsigned>(locked.error())));
    }
    export_copy_.assign(locked.value().bytes.begin(), locked.value().bytes.end());
    const rhi::StagingError unlocked = device_->unlock_staging(*export_staging_);
    if (unlocked != rhi::StagingError::None) {
      return export_failed("unlocking the readback",
                           "staging error " + std::to_string(static_cast<unsigned>(unlocked)));
    }
  }
  // A frame read back for the trace alone writes no files.
  if (export_dir_.empty()) {
    return true;
  }
  bw::dev_viewer::ExportCounts counts{};
  const bw::dev_viewer::ExportFailure written = bw::dev_viewer::write_export(
      export_dir_, preview_->character().model(), export_copy_, counts);
  if (!written.ok()) {
    return export_failed(written.step, written.detail);
  }
  // Flushed so the line survives a process ended by a signal.
  std::cout << "export=" << export_dir_.string() << " draws=" << counts.draws
            << " vertices=" << counts.vertices << '\n'
            << std::flush;
  export_dir_.clear();
  return true;
}

#if BW_CAPTURE_TRACE
bool Host::trace_reads_back() const {
  return std::any_of(frame_marks_.begin(), frame_marks_.end(), [](const ScriptCommand& mark) {
    return mark.trace.mark == bw::dev_viewer::TraceMark::Sample;
  });
}

bool Host::surface_reads_back() const {
  return (!options_.surface.empty() || !options_.surface_baseline.empty()) && !frame_dump_.empty();
}

// The dump frame's final surface of the character's copy 0, at the
// character's transform, from the copy read back above.
bool Host::record_surface() {
  const auto failed = [this](const std::string& detail) {
    std::cerr << "dev_viewer: the surface probe of " << frame_dump_.string() << ": " << detail
              << '\n';
    return false;
  };
  const rendering::ModelScene& model = preview_->character().model();
  const std::span<const float> skinning =
      model.has_player ? model.player.publication().skinning : std::span<const float>{};
  bw::hosts::SurfaceLayout layout;
  std::vector<bw::hosts::SurfaceVertex> vertices;
  if (const std::string captured = bw::hosts::capture_surface(
          model, model.has_feed, export_copy_, skinning,
          mesh_to_world(preview_->character().state().transform,
                        bw::math::Vector3f{0.0F, 0.0F, -bw::game::alicia::kBodyBelowPlace}),
          layout, vertices);
      !captured.empty()) {
    return failed(captured);
  }
  const std::string file = frame_dump_.stem().string() + ".surface.bin";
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
  trace_.add_surface(
      {frame_dump_.generic_string(), options_.assets[current_],
       bw::hosts::surface_probe_text(layout, model.skeleton,
                                     preview_->character().rig().motion().output_bones(), baseline,
                                     vertices)});
  return true;
}

bool Host::trace_failed(const ScriptCommand& mark, std::string_view detail) {
  std::cerr << "dev_viewer: script " << options_.script.string() << " line " << mark.line
            << ": trace: " << detail << '\n';
  return false;
}

// Contract 7: the drawn frame's marks, read from the character, its
// clock, its live layers and the copy read back above.
bool Host::record_trace() {
  const rendering::ModelScene& model = preview_->character().model();
  const TraceClock& clock = clock_;
  bw::dev_viewer::TraceFrame frame{};
  frame.mesh_id = options_.assets[current_];
  frame.tick = clock.played.empty() ? clock.ticks : clock.ticks - clock.played[0];
  frame.step = fixed_step();
  frame.copy = export_copy_;
  frame.screenshot = frame_dump_.generic_string();
  for (std::uint32_t layer = 0; layer < clock.sources.size(); ++layer) {
    const bw::animation::LayerReport report = model.player.layer_report(layer);
    if (report.source_count == 0U || report.weight <= bw::animation::kWeightThreshold) {
      continue;
    }
    if (clock.sources[layer].empty()) {
      // A play the player made from a FAC event (bw/animation/player.hpp,
      // contract 9): the script requested no clip there. The sample's
      // `sources` name it, with its time and weight (trace.cpp).
      continue;
    }
    if (report.source_count > 1U) {
      trace_.warn("layer " + std::string(model.bound_rig.view.layer_name(layer)) + " holds " +
                  std::to_string(report.source_count) + " sources at tick " +
                  std::to_string(frame.tick) + "; the trace names the last played");
    }
    frame.clips.push_back(clock.sources[layer]);
  }
  for (const ScriptCommand& mark : frame_marks_) {
    std::string failure;
    if (mark.trace.mark == bw::dev_viewer::TraceMark::Sample) {
      failure = trace_.add_sample(mark.trace, model, frame);
    } else {
      const auto point =
          std::find_if(clock.aims.begin(), clock.aims.end(),
                       [&mark](const auto& entry) { return entry.first == mark.name; });
      if (mark.trace.mark == bw::dev_viewer::TraceMark::AimAfter && point == clock.aims.end()) {
        failure = "the aim " + mark.name + " has no point";
      } else {
        failure =
            trace_.mark_aim(mark.trace.mark, mark.name, model,
                            point == clock.aims.end() ? std::array<float, 3>{} : point->second);
      }
    }
    if (!failure.empty()) {
      return trace_failed(mark, failure);
    }
  }
  frame_marks_.clear();
  return true;
}

bool Host::write_trace() {
  if (options_.trace.empty()) {
    return true;
  }
  if (!pending_marks_.empty() || !frame_marks_.empty()) {
    const ScriptCommand& mark = pending_marks_.empty() ? frame_marks_[0] : pending_marks_[0];
    return trace_failed(mark, "the command marks no frame drawn");
  }
  const std::string failure = trace_.write(options_.trace);
  if (!failure.empty()) {
    std::cerr << "dev_viewer: the trace: " << failure << '\n';
    return false;
  }
  return true;
}
#endif // BW_CAPTURE_TRACE

// As game_host's: the frame is not drawn, the viewport takes the window's
// current pixel size, and a second mismatch before a drawn frame is a
// named failure.
Host::FrameOutcome Host::resize_after_mismatch() {
  if (resized_after_mismatch_) {
    std::cerr << "dev_viewer: frame execute failed: the back buffer's size still differs "
                 "from the viewport's after the viewport was resized to the window's pixel "
                 "size\n";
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
  preview_.reset();
  chain_.reset();
  staging_.reset();
  fence_.reset();
  export_staging_.reset();
  export_fence_.reset();
  viewport_.reset();
  device_.reset();
  window_.reset();
}

// The usage error line, then the usage line; exit 2. The argument and the
// reason in the order the line prints them.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
int usage_error(bw::hosts::OptionError error, std::string_view argument, std::string_view reason) {
  std::cerr << "dev_viewer: usage error " << static_cast<unsigned>(error) << ": " << argument;
  if (!reason.empty()) {
    std::cerr << " " << reason;
  }
  std::cerr << '\n' << bw::dev_viewer::viewer_usage() << '\n';
  return 2;
}

const char* script_error_name(bw::dev_viewer::ScriptError error) {
  using bw::dev_viewer::ScriptError;
  switch (error) {
  case ScriptError::None:
    return "None";
  case ScriptError::UnknownCommand:
    return "UnknownCommand";
  case ScriptError::ArgumentCount:
    return "ArgumentCount";
  case ScriptError::InvalidNumber:
    return "InvalidNumber";
  case ScriptError::UnknownKey:
    return "UnknownKey";
  case ScriptError::UnknownButton:
    return "UnknownButton";
  case ScriptError::EmptyDumpFile:
    return "EmptyDumpFile";
  case ScriptError::EmptyExportDirectory:
    return "EmptyExportDirectory";
  case ScriptError::InvalidOption:
    return "InvalidOption";
  case ScriptError::InvalidSource:
    return "InvalidSource";
  case ScriptError::InvalidCount:
    return "InvalidCount";
  case ScriptError::StepConflict:
    return "StepConflict";
  }
  return "unknown";
}

// --script's commands into `commands`; 0, or the exit code after the
// failure line: 1 when the file cannot be opened or read, 2 when it does
// not parse.
int read_script(const std::filesystem::path& path, std::vector<ScriptCommand>& commands) {
  const auto read_failed = [&path](std::string_view reason) {
    std::cerr << "dev_viewer: reading the script " << path.string() << " failed: " << reason
              << '\n';
    return 1;
  };
  const auto os_text = [](int error) {
    return error != 0 ? std::string(std::strerror(error))
                      : std::string("the stream reported an error");
  };
  // A directory opens as a stream that reads as empty, so it is refused
  // here with the OS's text for the condition.
  std::error_code kind;
  if (std::filesystem::is_directory(path, kind)) {
    return read_failed(std::strerror(EISDIR));
  }
  // The whole file in one read of its size, so a short or failed read is a
  // failure rather than a truncated script.
  std::error_code sized;
  const std::uintmax_t size = std::filesystem::file_size(path, sized);
  if (sized) {
    return read_failed(sized.message());
  }
  errno = 0;
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) {
    return read_failed(os_text(errno));
  }
  std::string text(static_cast<std::size_t>(size), '\0');
  errno = 0;
  file.read(text.data(), static_cast<std::streamsize>(size));
  if (std::cmp_not_equal(file.gcount(), size)) {
    const int error = errno;
    return read_failed("read " + std::to_string(file.gcount()) + " of " + std::to_string(size) +
                       " bytes" + (error != 0 ? ": " + os_text(error) : std::string()));
  }
  bw::dev_viewer::ScriptParse parse = bw::dev_viewer::parse_script(text);
  if (!parse.ok()) {
    std::cerr << "dev_viewer: script " << path.string() << " line " << parse.line << ": "
              << script_error_name(parse.error) << " at '" << parse.word << "'\n";
    return 2;
  }
  commands = std::move(parse.commands);
  return 0;
}

} // namespace

// An exception (allocation, path handling) is a failure like any other: one
// line on stderr and exit 1. The host's members are declared in teardown
// order, so leaving by an exception destroys them in shut_down's order.
int main(int argc, char** argv) {
  try {
    const std::span<char*> raw(argv, static_cast<std::size_t>(argc));
    std::vector<std::string_view> arguments;
    arguments.reserve(raw.size());
    for (std::size_t i = 1; i < raw.size(); ++i) {
      arguments.emplace_back(raw[i]);
    }
    bw::dev_viewer::ViewerParse parse = bw::dev_viewer::parse_viewer_options(arguments);
    if (parse.error != bw::hosts::OptionError::None) {
      return usage_error(parse.error, parse.argument, parse.reason);
    }
    // viewer_options.hpp: at least one --asset, checked after the parse.
    if (parse.options.assets.empty()) {
      return usage_error(bw::hosts::OptionError::RequiredOptionMissing, "--asset",
                         "is required at least once");
    }
    ViewerOptions options = std::move(parse.options);
    if (options.shaders.empty()) {
      std::filesystem::path directory;
      std::string detail;
      if (!bw::platform::executable_directory(directory, detail)) {
        std::cerr << "dev_viewer: resolving the executable's directory for the default "
                     "--shaders failed: "
                  << detail << '\n';
        return 1;
      }
      options.shaders = directory / "shaders" / "metal";
    }
    std::vector<ScriptCommand> script;
    if (!options.script.empty()) {
      const int code = read_script(options.script, script);
      if (code != 0) {
        return code;
      }
    }
    Host host(std::move(options), std::move(script));
    const int code = host.run();
    host.shut_down();
    return code;
  } catch (const std::exception& error) {
    std::cerr << "dev_viewer: unexpected exception: " << error.what() << '\n';
    return 1;
  } catch (...) {
    std::cerr << "dev_viewer: unexpected exception of unknown type\n";
    return 1;
  }
}

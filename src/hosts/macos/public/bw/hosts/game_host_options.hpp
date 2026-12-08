#ifndef BW_HOSTS_GAME_HOST_OPTIONS_HPP
#define BW_HOSTS_GAME_HOST_OPTIONS_HPP

#include "bw/hosts/option_table.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

// Responsibility: game_host's command line: its options and the table that
// parses them (bw/hosts/option_table.hpp, whose grammar, errors and usage
// line apply as stated there). A new option is a member of GameHostOptions
// and a row of the table; the parse loop and the usage text do not change.
//
// BW_CAPTURE_TRACE, the CMake option of that name (off by default, on for
// development and capture builds), is 1 when the development trace is
// compiled: only then do the --trace, --trace-fixture and --trace-view
// rows, their members and kTraceFixturePlace exist, and game_host holds the trace's
// state and calls; with 0 a game build carries none of it and the table has
// fourteen rows.
//
// The rows, in table order:
//   --seconds N       N a finite, non-negative decimal number spelled by the
//                     whole argument; 0, the default, means the host runs
//                     until the window is asked to close
//                     (seconds_limit_reached). Refused when it is not such
//                     a number.
//   --fullscreen      a flag: the window starts in borderless fullscreen.
//   --shaders DIR     the Metal shader artifact directory. Refused when
//                     empty. Absent, shaders stays empty and the host
//                     resolves its default from the executable's location.
//   --cache DIR       the converted-originals cache directory
//                     (content/layers.hpp, the converted layer). Refused
//                     when empty.
//   --overrides DIR   the local overrides directory. Refused when empty.
//                     Absent, the overrides layer is not searched.
//   --asset ID        the mesh the host draws in place of the fixture cube.
//                     Refused when the id does not validate
//                     (content/asset_id.hpp). Needs --cache. Without
//                     --asset the host draws the cube and ignores --cache
//                     and --overrides.
//   --fixed-step S    S a finite decimal number above 0, spelled by the
//                     whole argument: every tick's step is S seconds,
//                     whatever the clock reads (bw/runtime/step.hpp).
//                     Absent, the step is measured and held to
//                     kLongestStep. Needs --asset.
//   --script FILE     a scripted device
//                     (bw/platform/input/scripted_device.hpp). Refused
//                     when empty. Needs --fixed-step, and through it
//                     --asset.
//   --dump DIR        the directory the marks of a script are written
//                     to. Refused when empty. Needs --script.
//   --action-log      a flag: one stdout line per action event. Needs
//                     --asset.
//   --stage ID        a stage package, `stage.<namespace>.<variant>`
//                     (bw/content/stage_asset.hpp), drawn whole: its
//                     placed instances and its sky (bw/rendering/
//                     stage_scene.hpp), and its collision pieces loaded
//                     into the physics scene (bw/game/physics/
//                     stage_collision.hpp). Refused when the id does not
//                     validate. Needs --asset. With it the grid of copies
//                     is not drawn: the model is drawn once, at her
//                     place.
//   --collision ID    one collision asset loaded into the physics scene in
//                     place of the package's pieces. Refused when the id
//                     does not validate. Needs --stage.
//   --place X,Y,Z,D   where she is put: four finite decimal numbers with
//                     no exponent, separated by commas and spelled by the
//                     whole argument, D above 0. Refused otherwise. Needs
//                     --stage (its pieces, or --collision's).
//   --spawn           a flag: she is put at the package's start
//                     (bw/game/stage/stage_package.hpp, contracts 6 and
//                     6b: its script start, or the unscripted preview
//                     policy's placement for a package no script places
//                     the player in), by stage_spawn_trace's line, in
//                     place of --place's numbers. Refused with --place.
//                     Needs --stage.
//   --clip ID         an animation clip the model plays from the start on
//                     its rig's base layer. Refused when the id does not
//                     validate. Needs --asset.
//   --trace FILE      BW_CAPTURE_TRACE only: one JSON line per mark of the
//                     state the dumped frame was drawn from (the evaluated
//                     tick, the camera, the object and model transforms,
//                     every bone, final vertices read back from the frame's
//                     deformation copy), and one last line of the run's
//                     probes (the frame's axes, a +90 degree yaw and a
//                     positive pitch, the base layer's root motion summed
//                     over the clip's frames 0 to 59, the placing traces,
//                     and the root frames of a synthetic control-point
//                     fixture). Refused when empty. Needs --dump.
//   --trace-fixture   BW_CAPTURE_TRACE only, a flag: every frame also draws
//                     the fixture cube (its faces coloured by axis) a
//                     quarter metre a side at kTraceFixturePlace, after the
//                     post chain, culling clockwise faces, so a dump shows
//                     which faces the view keeps. Needs --trace.
//   --trace-view X,Y,Z,YAW,PITCH
//                     BW_CAPTURE_TRACE only: the frames are drawn from a
//                     fixed inspection view at (X, Y, Z) in the world with
//                     that yaw and pitch in degrees, the published camera's
//                     field and planes, and the model drawn once, not in a
//                     grid; the world, its camera and her aim run as
//                     without it. Five finite decimal numbers with no
//                     exponent, separated by commas and spelled by the
//                     whole argument; refused otherwise. Needs --trace.
//   --inspect         BW_CAPTURE_TRACE only, a flag: the frames are drawn,
//                     as with --trace-view, from the stage's inspection
//                     view (bw/game/stage/stage_package.hpp,
//                     stage_inspection_view): of the package's start, the
//                     same point --spawn puts her at, over the stage
//                     scene's placed draws (bw/rendering/stage_scene.hpp,
//                     stage_draw_boxes), her standard view's lens and the
//                     stage's far distance and class cutoffs. No draw near
//                     the start is a named failure, exit 1. Refused with
//                     --trace-view. Needs --trace and, at run time,
//                     --stage.
//   --start-gimmick TICK,SLOT
//                     BW_CAPTURE_TRACE only: before tick TICK's world
//                     tick the stage's gimmick of slot SLOT is started
//                     (bw/game/stage/gimmicks.hpp, start), and the run
//                     prints `gimmick_start slot=<S> tick=<T> parts=<P>
//                     collisions=<C>` after the update that activates it;
//                     a refused start is a named failure. Two whole
//                     numbers separated by a comma; refused otherwise.
//                     Needs --trace and, at run time, --stage.
//   --secondary MODE  BW_CAPTURE_TRACE only: her secondary rig simulated
//                     in the game's wind (on, the default), with no wind
//                     and no gusts (nowind, the diagnostic) or not made
//                     (off, the no-simulation baseline). Refused for
//                     another word. Needs --trace.
//   --gust TICK,X,Y,Z,STRENGTH
//                     BW_CAPTURE_TRACE only: a gust of the game's wind
//                     (bw/game/wind/wind_driver.hpp, contract 2) along
//                     (X, Y, Z) at the game's STRENGTH from tick TICK, for
//                     the asset's gust time. Refused unless TICK is whole
//                     and not negative and STRENGTH above 0. Needs --trace.
//   --secondary-reset TICK
//                     BW_CAPTURE_TRACE only: her rig put at rest at tick
//                     TICK's pose, where she stands. Refused unless whole.
//                     Needs --trace.
//   --replay FILE     BW_CAPTURE_TRACE only: her secondary rig's dense
//                     replay trace (surface_probe/replay_trace.hpp) is
//                     written to FILE: a line at the rig's attach, one a
//                     consumed step, one a reset; with --secondary off a
//                     clean line a tick. Needs --trace.
//   --surface DIR     BW_CAPTURE_TRACE only: at each mark the frame's final
//                     vertices (surface_probe.hpp, the order of its layout)
//                     are written to DIR/<mark>.surface.bin, per vertex its
//                     position then its normal in the world, six
//                     little-endian float32. Needs --trace.
//   --surface-baseline DIR
//                     BW_CAPTURE_TRACE only: at each mark the trace line
//                     gains "surface", the final-surface probes of the
//                     frame against DIR/<mark>.surface.bin, the baseline a
//                     --surface run of the same costume, clip and script
//                     wrote; a missing file or one of another size ends the
//                     run with exit 1 and a line naming it. Needs --trace.
//   --light-trace DIR BW_CAPTURE_TRACE only, with --stage: at each mark the
//                     frame's light is written to DIR/<mark>.light.json
//                     (the environment the camera selected, the light
//                     block as submitted, the frame's exposures, histogram
//                     and vignette) and its scene colour, before the post
//                     chain, to DIR/<mark>.scene_color.f32 with the
//                     sidecar DIR/<mark>.scene_color.json (light_trace.hpp).
//                     Needs --dump.
//   --fixed-exposure E
//                     BW_CAPTURE_TRACE only: every frame's pre-exposure and
//                     grade exposure are E, a finite number above 0, and
//                     nothing adapts (bw/rendering/postprocess/
//                     exposure.hpp, contract 11). Needs --stage.
//   --light-components LIST
//                     BW_CAPTURE_TRACE only: the light block's component
//                     scales (bw/rendering/stage_scene.hpp, contract 9) are
//                     1 for the components LIST names and 0 for the rest;
//                     LIST is `all`, `none` or names from direct, baked,
//                     ambient, reflection, emissive, sky, fog-inscattering
//                     and fog-transmittance separated by commas, each at
//                     most once. Needs --stage.
//   --character-components LIST
//                     BW_CAPTURE_TRACE only: her draws take the stage's
//                     block with these components (LIST as for
//                     --light-components) in place of --light-components';
//                     the stage keeps its own. Needs --stage.
//
// A played clip (--clip). Before the first tick the host gives the clip to
// the model scene's player (bw/rendering/model_scene.hpp, contract 1b)
// and requests it on the first layer of kind Base, from time 0, looping
// as the clip states, with the clip's blend-in time when it has one and
// otherwise none. A model with no player, a clip that does not load or
// decode, a clip that does not state whether it loops
// (bw/animation/clip_asset.hpp, has_loop), a rig with no base layer, or a
// refused request, is a named failure, exit 1. With --stage she plays it
// at her place on the stage, her secondary rig meeting its collision.
// Each world tick then ticks the model scene once by the tick's step at
// the model's place, before the frame is drawn (model_scene.hpp, contract
// 1c, tick_model_scene): the clip plays in place, its root motion not
// applied, and the frames and dumps show its pose; with --place or
// --spawn her movement takes the advance half and its root motion (below). Without --clip the
// model scene is not ticked and the model is drawn as before.
//
// The start (--spawn, and --inspect). After the stage scene is built and
// before the first tick the host takes the package's start
// (stage_package.hpp, stage_scripted_start) and prints
//   stage_start source=script point=<x>,<y>,<z> facing=<deg>
// or, for a package no script places the player in, the unscripted
// preview policy's (stage_preview_start, over the stage's collision
// pieces, the stage scene's placed draws, alicia/movement.hpp's values and
// the character channel) and prints
//   stage_start source=unscripted_preview_policy point=<x>,<y>,<z>
//   facing=0 support=<piece>,<part>,<face> ranked=<N> tried=<T>
// on one line; a policy that places nothing is a named failure, exit 1,
// whose line holds the counts and each reported candidate's triangle,
// centroid and refusing step. With --inspect it then prints
//   stage_inspection eye=<x>,<y>,<z> target=<x>,<y>,<z> near=<N>
// the view's eye, its target (the start's point) and the draws it was
// fitted to.
//
// Her place (--place or --spawn). Before the first tick the host asks
// the scene one line trace from (X, Y, Z), in the engine's frame
// (bw/math/frame/basis.hpp), straight down -z D metres (with --spawn,
// from and to stage_spawn_trace's line), by the character channel with every
// response Block, reading simple collision, with the face and the
// surface, for the first blocking hit. Her feet are put at the hit and
// her object alicia::kBodyBelowPlace above it, at the identity rotation;
// with --spawn the host prints
//   stage_floor body=<body> face=<face> point=<x>,<y>,<z>
// the hit's body, face and location.
// From then her movement moves her (bw/characters/character_movement.hpp,
// with alicia/movement.hpp's values), a movement part of the world
// registered after the player's controller: each tick the model scene's
// advance half runs inside it and its root motion is her move, the move
// action off zero turns her toward the stick's direction against the
// control rotation, and the evaluate half follows the tick at the place
// movement left her. Her first tick finds the floor and lifts her into
// the floor band (character_movement.hpp, contract 2); then with no root
// motion and no stick she stays where she is. With --spawn she is put at
// the start's facing and her view starts behind it. A trace that meets nothing is a named
// failure, exit 1. The host asks the same trace once more reading complex
// collision, for the state line only. Without --place she stands at the
// world's origin as without --stage.
//
// A scripted run (--script). The host parses FILE before the first tick; a
// parse error, or a file it cannot read, is a named failure with the
// line. It prints `scripted_device script=<FILE>` first. The window's and
// the pad's own samples are not read and the cursor is not captured, so
// the run is a function of the script and the step alone. Before tick N
// the script's samples of tick N are handed to key state; after the
// script's last tick is drawn the run ends, exit 0. A scripted run that
// the window's close request or --seconds ends before the script's last
// tick is a named failure, exit 1. For each mark of a
// tick the host prints, after that tick's frame is drawn, one line:
//   mark=<name> tick=<N> time=<world seconds> pose=<x>,<y>,<z> yaw=<deg>
//   pitch=<deg> fov=<vertical deg> cut=<0|1> rigs=<rig>:<weight>[,<rig>:<weight>]
//   actions=<action>[,<action>]
// on one line: the published camera that tick's frame was drawn with, its
// `cut` read before the host clears the flag, the main stack bottom
// first, and the actions that fired in that tick, in load order (empty
// after `actions=` when none). Each number is the shortest decimal of up
// to nine significant digits that reads back as the float. With --dump
// the frame of that tick is also written to <DIR>/<name>.png, 8-bit RGBA
// of the back buffer, and the line ends with ` dump=<file>`; a file that
// cannot be written is a named failure.
// With --place the line holds, after `actions=...` and before ` dump=`:
//   place=<x>,<y>,<z> floor=<hit> floor_complex=<hit> push=<f>[,<f>]
//   arm=<metres>
// `place` is her object's location. `floor` is the placing trace's hit
// and `floor_complex` the same trace's hit reading complex collision,
// each as <distance>,<nx>,<ny>,<nz>,<face>,<surface>: the hit's distance
// from the trace's start, its surface normal, its face and its surface
// type (bw/physics/hit.hpp); `floor_complex=none` when that trace meets
// nothing. `push` is the camera evaluation's push factors of that tick,
// in node order (bw/camera/evaluator.hpp, contract 9), empty after
// `push=` when the active rig has no such node. `arm` is the distance
// from the published camera to the point alicia::kPivotHeight above her
// object.
// With --stage the line holds, after those and before ` dump=`:
//   stage=<placed>,<instances>,<sky> volumes=<shown>,<tested>
// `placed` is the package's placed instances, `instances` the stage
// scene's instances (one per draw of each placed instance's mesh, then the
// sky's) and `sky` the sky's draws, 0 for a package with no sky. `tested`
// is the draws its visibility volumes test and `shown` those of them
// shown in that tick (bw/rendering/stage_scene.hpp, contract 3b).
//
// The action log (--action-log), scripted or not: after each tick, for
// each action with an event in that tick, in load order,
//   action tick=<N> name=<action> events=<Started|Fired|Completed joined
//   by '+'> value=<x>,<y>,<z>
// A Fired with no Started or Completed beside it is printed only when
// the action's value differs from the tick before's, so a held button is
// two lines and a moving stick one a tick.
//
// With --asset the host runs the world's tick: her object stands
// alicia::kBodyBelowPlace above the world's origin and the model is drawn
// that far below it, feet on the origin, as a grid of kModelGrid copies a
// side (once, with --stage), the host's physics scene holds, with
// --stage, the bodies of --collision's piece or else of every piece the
// package names, and is empty otherwise, the
// camera's sweeps are asked of that scene, the player's
// controller possesses the model's object, and the view is the player's
// camera (bw/game/characters/alicia/view.hpp). Without --script the host
// reads the window's device samples and the pad, and captures the cursor
// while the window is key.
//
// On any error the host prints game_host_usage() and exits 2.
namespace bw::hosts {

struct GameHostOptions {
  double seconds{};
  bool fullscreen{};
  std::filesystem::path shaders{};
  std::filesystem::path cache{};
  std::filesystem::path overrides{};
  // Empty when --asset is absent.
  std::string asset{};
  // 0 when --fixed-step is absent.
  double fixed_step{};
  // Empty when absent.
  std::filesystem::path script{};
  std::filesystem::path dump{};
  bool action_log{};
  // Empty when --stage is absent.
  std::string stage{};
  // Empty when --collision is absent.
  std::string collision{};
  // --place: the trace's start and its length down; `placed` says the
  // option was given.
  bool placed{};
  // --spawn.
  bool spawn{};
  float place_x{};
  float place_y{};
  float place_z{};
  float place_drop{};
  // Empty when --clip is absent.
  std::string clip{};
#if BW_CAPTURE_TRACE
  // Empty when --trace is absent.
  std::filesystem::path trace{};
  bool trace_fixture{};
  // --inspect.
  bool inspect{};
  // --trace-view: X, Y, Z, yaw and pitch; empty when absent.
  std::optional<std::array<float, 5>> trace_view{};
  // --start-gimmick TICK,SLOT; empty when absent.
  std::optional<std::array<std::uint32_t, 2>> start_gimmick{};
  // --secondary MODE: the secondary rig simulated in the game's wind (on),
  // with no wind (nowind, the diagnostic), or not made at all (off, the
  // no-simulation baseline).
  std::string secondary_mode{"on"};
  // --gust TICK,X,Y,Z,STRENGTH: a gust of the game's wind started at that
  // tick, for the asset's gust duration; empty when absent.
  std::optional<std::array<float, 5>> gust{};
  // --secondary-reset TICK: the rig put at rest at that tick's pose, as a
  // teleport does; empty when absent.
  std::optional<std::uint64_t> secondary_reset{};
  // --surface DIR and --surface-baseline DIR; empty when absent.
  std::filesystem::path surface{};
  std::filesystem::path surface_baseline{};
  // --replay FILE; empty when absent.
  std::filesystem::path replay{};
  // --light-trace DIR; empty when absent.
  std::filesystem::path light_trace{};
  // --fixed-exposure E; empty when absent.
  std::optional<float> fixed_exposure{};
  // --light-components and --character-components: bit i set for the
  // component kLightComponentNames[i]; empty when absent.
  std::optional<std::uint32_t> light_components{};
  std::optional<std::uint32_t> character_components{};
#endif // BW_CAPTURE_TRACE
};

#if BW_CAPTURE_TRACE
// --trace-fixture's cube centre: ahead of her, to her right, above her head.
inline constexpr std::array<float, 3> kTraceFixturePlace{2.5F, 1.5F, 1.8F};
// The names --light-components takes, bit i for name i.
inline constexpr std::array<std::string_view, 8> kLightComponentNames{
    "direct",   "baked", "ambient",          "reflection",
    "emissive", "sky",   "fog-inscattering", "fog-transmittance"};
inline constexpr std::uint32_t kAllLightComponents = 0xFFU;
#endif // BW_CAPTURE_TRACE

// The longest step of a measured run, seconds: the shipped game holds its
// frame time to this.
inline constexpr double kLongestStep = 0.1;
// Copies of the model a side, so the view has fixed things in it besides
// her.
inline constexpr std::uint32_t kModelGrid = 3;

using GameHostParse = OptionParse<GameHostOptions>;

// The rows above: seventeen with BW_CAPTURE_TRACE, else fourteen. The span
// views static storage.
[[nodiscard]] std::span<const OptionRow<GameHostOptions>> game_host_option_rows() noexcept;

// parse_options over game_host_option_rows(): the arguments after the
// program name.
[[nodiscard]] GameHostParse parse_game_host_options(std::span<const std::string_view> arguments);

// usage_line("game_host", game_host_option_rows()).
[[nodiscard]] std::string game_host_usage();

// Whether a run that has lasted `elapsed_seconds` has reached the --seconds
// limit `limit_seconds` (GameHostOptions::seconds): never when the limit is
// 0 (the run lasts until the window is asked to close), otherwise once
// elapsed_seconds is at least the limit.
[[nodiscard]] constexpr bool seconds_limit_reached(double limit_seconds,
                                                   double elapsed_seconds) noexcept {
  return limit_seconds > 0.0 && elapsed_seconds >= limit_seconds;
}

} // namespace bw::hosts
#endif

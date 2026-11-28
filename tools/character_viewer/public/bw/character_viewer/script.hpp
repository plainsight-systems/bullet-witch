#ifndef BW_CHARACTER_VIEWER_SCRIPT_HPP
#define BW_CHARACTER_VIEWER_SCRIPT_HPP

#include "bw/platform/window/window.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: scripted input for character_viewer: a text file whose
// lines become the same WindowEvents the window produces, plus a dump
// command, a tick command and the animation commands, so a test or an
// agent drives the viewer, and the model's animation, with no hand on the
// mouse. The parse is a pure function of the text; applying the commands
// is the viewer's (main.cpp), through the one handler the window's events
// reach. An OS adapter's own conversions are tested apart
// (bw/platform/os/macos/window.hpp).
//
// Grammar. One command per line; lines end in '\n', with a '\r' before it
// dropped, so a file written on Windows parses the same; words separated
// by spaces or tabs; a blank line or one whose first word starts with '#'
// is skipped. Numbers
// are decimal, X and Y integers, LINES a finite float with no exponent,
// each spelled by the whole word. A button named twice in one move counts
// once.
//   move X Y [left] [right] [middle]   MouseMoved at (X, Y) with the named
//                                      buttons held
//   button left|right|middle down|up X Y
//                                      MouseButton pressed (down) or
//                                      released (up) at (X, Y)
//   scroll LINES                       Scrolled by LINES
//   key NAME [down|up]                 Key pressed (down, the default) or
//                                      released; NAME one of Escape, R, P,
//                                      W, A, S, D, Left, Right, Up, Down,
//                                      Equal, Minus, LeftBracket,
//                                      RightBracket, Other
//   dump FILE                          the frame this command is applied to
//                                      is written to FILE, the rest of the
//                                      line after the command word
//   tick N                             N frames are drawn, N a positive
//                                      integer
//   export DIR                         the geometry of the frame this
//                                      command is applied to is written
//                                      into DIR, the rest of the line
//                                      after the command word (contract 6)
// The animation commands, each a request on the current asset's player
// (bw/animation/layers.hpp, bw/animation/player.hpp). LAYER and AIM are
// names of the model's rig, SOURCE the asset id of a clip or a clip set;
// numbers are finite floats with no exponent:
//   play LAYER SOURCE [OPTION]...      a PlayRequest; options, each at most
//                                      once, in any order: `loop`; `blend
//                                      SECONDS`; `linear` (the curve);
//                                      `rate R`; one of `at SECONDS`,
//                                      `phase P` and `layer_phase` (the
//                                      start; `at 0` when none); `out
//                                      SECONDS` (the blend-out time);
//                                      `hold`
//   stop LAYER [blend SECONDS] [linear]
//   rate LAYER R
//   coordinate LAYER VALUE
//   aim AIM X Y Z                      the aim's point, in world space
//   aim AIM off                        the aim has no point
//   gust X Y Z SPEED SECONDS           a gust of the scene, SPEED in m/s
//                                      (bw/rendering/model_scene.hpp, 1d)
//   teleport                           every chain restarts and the
//                                      cloth resets
//                                      (bw/rendering/model_scene.hpp, 1d)
//   show NUMBER                        the model's draws of that visibility
//   hide NUMBER                        number are shown, or hidden
//                                      (bw/rendering/model_scene.hpp,
//                                      contract 1g); NUMBER a decimal
//                                      integer from 0
//
// Contract.
//   1. parse_script(text) returns the commands in line order; an Event
//      command's `event` is the constructor's value for the line
//      (window.hpp, the four input constructors); a Dump command's `file`
//      is the line's remainder with no leading or trailing blanks; a Tick
//      command's `count` is N; an animation command carries its words as
//      the fields ScriptCommand names for its kind, a play's absent
//      options at PlayRequest's defaults; a Show or Hide command's `count`
//      is NUMBER.
//   2. The first line in error ends the parse: UnknownCommand (a first
//      word not in the grammar), ArgumentCount (a word count the command
//      does not take), InvalidNumber (a number word not spelled as above,
//      or an integer outside int32), UnknownKey, UnknownButton (a name not
//      in its list, including down|up misspelled), EmptyDumpFile,
//      EmptyExportDirectory (an `export` with no directory),
//      InvalidOption (a play or stop option not in the grammar, given
//      twice, or two starts), InvalidSource (a SOURCE that is not an asset
//      id), InvalidCount (a tick count spelled as an integer that is below 1; one
//      not spelled as an integer is InvalidNumber).
//      `line`
//      is the 1-based line and `word` the offending word, viewing `text`;
//      the commands are then not meaningful.
//   3. Applied by the viewer in file order. An Event or a Dump command
//      takes one drawn frame and a Tick command N, after the window's
//      events of the frame: an Event command is handled as if the window
//      had produced it; a Dump command dumps that frame to its file, as P
//      does to --dump's, with the same stdout line. An animation command
//      takes no frame: it is applied, in order, before the next drawn
//      frame's tick. The run ends after the last command's frame is drawn
//      (after the first drawn frame when the script has no frame-taking
//      command), or earlier on Escape or --seconds. A script needs
//      --asset, as --dump does.
//   3a. Every drawn frame ticks the current asset's animation once before
//      it is declared (bw/rendering/model_scene.hpp, contract 1c), by
//      kScriptFrameSeconds in a scripted run and by the clock's frame time
//      otherwise, with the frame's turn as the character's transform. An
//      animation command the model cannot take ends the run with exit 1
//      and one line on stderr naming the script line, the command and the
//      error by name: the asset has no player; the source does not load
//      (the id and the layer's error); a LAYER or AIM the rig does not
//      name; a request the player refuses (the RequestError); a gust the
//      scene refuses (GustRefused, with the scene's detail). Nothing is
//      skipped. A show or hide is applied the same way, in order, and a
//      number the scene refuses ends the run the same way; it needs no
//      player.
//   4. A scripted run is a pure function of the script: with --script the
//      seconds a held key is applied for each frame are kScriptFrameSeconds,
//      not the clock (the window's own events still arrive and are handled
//      first). Every dump line, scripted or not, carries the camera after
//      that frame's commands and held keys:
//      `dump=<file> size=<w>x<h> yaw=<y> pitch=<p> distance=<d>
//      offset=<x>,<y>,<z>` on one line, each of the six numbers the
//      shortest decimal of up to nine significant digits that rounds to
//      the float (a zero is `0`), so a test reads the camera the frame was
//      drawn from.
//   5. The viewer's handling of the events, which a script relies on
//      (bw/rendering/scene/orbit.hpp for the camera functions): a move with
//      Left held turns the camera by the pixels since the press or the
//      last such move at kOrbitRadiansPerPixel; otherwise a move with Right
//      held pans it by those pixels at world_per_pixel of the viewport's
//      height in pixels (nothing when that height is 0); a scroll dollies
//      by its lines. Held keys act each drawn frame for dt of contract 4:
//      Right minus Left and Down minus Up held are a drag of
//      kOrbitKeyPixelsPerSecond * dt pixels that turns, D minus A and S
//      minus W held one that pans, Minus minus Equal held is a dolly of
//      kOrbitKeyLinesPerSecond * dt lines. R resets the camera to the
//      current asset's rest camera, LeftBracket and RightBracket step to
//      the previous and next --asset (wrapping) and reset, P dumps the
//      next frame drawn, Escape ends the run; Other does nothing. A key is
//      held from its pressed event to its released event or the window
//      losing focus.
//   6. An Export command's `file` is DIR, the line's remainder with no
//      leading or trailing blanks. It takes one drawn frame, as a Dump
//      does, and needs --asset. When that frame's commands have run on the
//      GPU the viewer reads back what the frame's draws were given and
//      writes, into DIR (made when it is missing; files of the same names
//      replaced), for the current asset's copy 0, in the model's space
//      (metres, y up):
//        drawn.obj     one object per draw, in draw order, named
//                      draw_<n>_m<material>_v<visibility number>: the
//                      vertices the draw's triangles name, with position
//                      and normal as the deformation output holds them
//                      this frame (after shapes, skinning and cloth), or
//                      as cooked for a draw with no deformation output;
//                      the first texture coordinates; the draw's triangles
//                      in the mesh's winding. Hidden draws are written too.
//                      A draw bound whole to one bone is named
//                      draw_<n>_m<material>_v<visibility number>_b<bone>,
//                      <bone> its skeleton bone: the frame moves it by that
//                      bone when it draws, after the deformation output,
//                      so its vertices here are where that output holds
//                      them, before the bone, and a reader places it with
//                      that bone's matrix of physics.json's `skinning`
//                      (for a model with no cloth, `pose` and `skinning`
//                      alone are written).
//                      A texture coordinate that is not finite in the
//                      cooked mesh is written as 0 0.
//        sheet.obj     a model with cloth: object `sheet`, the particles
//                      of the cloth's last step and the sheet's triangles.
//        collider.obj  a model with cloth and a body collider: object
//                      `collider`, the collider's vertices at the bind
//                      pose and its triangles.
//        physics.json  a model with cloth: `particles`, per particle
//                      `fixed`, `max_distance` and `collision_thickness`;
//                      `capsules`, per body its `bone`, `center`, `axis`,
//                      `radius` and `length` in the bone's space as the
//                      bodies asset states them; `collider`, per collider
//                      vertex its up to four `bones` and `weights`;
//                      `pose`, per skeleton bone the twelve floats of its
//                      model-space matrix in the pose the player published
//                      for this frame, which this frame's cloth step read:
//                      a capsule, stated in its bone's space, is placed by
//                      its bone's `pose`; `skinning`, per skeleton bone
//                      the twelve floats of that matrix times the bone's
//                      inverse bind matrix, the palette the frame skinned
//                      with: a collider vertex, stated at the bind pose,
//                      is placed by the weighted sum of its bones'
//                      `skinning`, and a draw bound whole to one bone by
//                      that bone's. So a reader places the capsules, the
//                      collider and those draws as the frame did.
//      A file of an earlier export that this export does not write
//      (sheet.obj and collider.obj for a model without them) is removed
//      from DIR, so DIR never holds another model's geometry.
//      and one stdout line `export=<dir> draws=<d> vertices=<v>
//      particles=<p>` (particles 0 with no cloth). drawn.obj's positions
//      and normals are the bytes read back from the GPU, not computed
//      again by the viewer: the file states what the frame drew. A
//      directory or file that cannot be written, or a readback the device
//      refuses, ends the run with exit 1 and one line on stderr naming the
//      script line and the step; nothing is skipped.
//
// Core guidelines read: I.1 and Con.5 (the parse reads the text and nothing
// else), E.27 (named errors with the line and word), F.20 (commands by
// value), Enum.3.
namespace bw::character_viewer {

// The frame time a scripted run applies held keys for (contract 4).
inline constexpr double kScriptFrameSeconds = 1.0 / 60.0;

enum class ScriptCommandKind : std::uint8_t {
  Event,
  Dump,
  Tick,
  Export,
  Play,
  Stop,
  Rate,
  Coordinate,
  Aim,
  Gust,
  Teleport,
  Show,
  Hide,
};

enum class ScriptStart : std::uint8_t { Time, Phase, LayerPhase };

struct ScriptCommand {
  ScriptCommandKind kind{ScriptCommandKind::Event};
  // The command's 1-based line in the script.
  std::size_t line{};
  platform::WindowEvent event{};
  // Dump: the file. Export: the directory.
  std::string file{};
  // Tick: the frames. Show, Hide: the number.
  std::uint32_t count{};
  // Play, Stop, Rate, Coordinate: the layer's name. Aim: the aim's name.
  std::string name{};
  // Play: the source's asset id.
  std::string source{};
  // Play.
  bool loop{};
  bool linear{};
  bool hold{};
  ScriptStart start{ScriptStart::Time};
  float start_value{};
  float blend_out_seconds{};
  // Play and Stop: the blend time. Rate: the rate, and Play's, 1 when not
  // given. Coordinate: the value.
  float blend_seconds{};
  float value{1.0F};
  // Aim: the point, `has_point` clear for `off`. Gust: the direction,
  // with `strength` (its speed) and `seconds`.
  bool has_point{};
  std::array<float, 3> vector{};
  float strength{};
  float seconds{};
};

enum class ScriptError : std::uint8_t {
  None,
  UnknownCommand,
  ArgumentCount,
  InvalidNumber,
  UnknownKey,
  UnknownButton,
  EmptyDumpFile,
  EmptyExportDirectory,
  InvalidOption,
  InvalidSource,
  InvalidCount,
};

struct ScriptParse {
  std::vector<ScriptCommand> commands{};
  ScriptError error{ScriptError::None};
  std::size_t line{};
  std::string_view word{};
  [[nodiscard]] bool ok() const noexcept { return error == ScriptError::None; }
};

[[nodiscard]] ScriptParse parse_script(std::string_view text);

} // namespace bw::character_viewer

#endif

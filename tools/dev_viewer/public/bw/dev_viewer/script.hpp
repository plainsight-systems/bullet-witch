#ifndef BW_DEV_VIEWER_SCRIPT_HPP
#define BW_DEV_VIEWER_SCRIPT_HPP

#include "bw/platform/window/window.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: scripted input for dev_viewer: a text file whose
// lines become the same WindowEvents the window produces, plus a dump
// command, a tick command, the animation commands and the preview's
// commands (steering, camera, switches), so a test or an agent drives the
// viewer, the character and the model's animation, with no hand on the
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
//                                      RightBracket, F, Q, E, Semicolon,
//                                      Space, LeftShift, F1, F2, F3, F4,
//                                      F5, F7, F8, Other
//   dump FILE                          the frame this command is applied to
//                                      is written to FILE, the rest of the
//                                      line after the command word
//   tick N                             N frames are drawn, N a positive
//                                      integer (contract 3a: N admitted
//                                      world ticks while running, none
//                                      while paused)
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
//   show NUMBER                        the model's draws of that visibility
//   hide NUMBER                        number are shown, or hidden
//                                      (bw/rendering/model_scene.hpp,
//                                      contract 1g); NUMBER a decimal
//                                      integer from 0
//// The character commands (contract 8); numbers are finite floats with no
// exponent:
//   gust X Y Z STRENGTH                a gust of the game's wind
//                                      (bw/game/wind/wind_driver.hpp,
//                                      contract 2) along (X, Y, Z), in
//                                      world space, at the game's gust
//                                      STRENGTH, for the asset's gust
//                                      time; the current asset needs a
//                                      secondary rig
//   teleport X Y Z YAW                 the character placed at (X, Y, Z),
//                                      facing YAW degrees, its rig reset
//                                      there
//   reset                              the preview reset, the same as
//                                      `command preview.reset` (contract 9)
//   turn DEGREES SECONDS               the character turns by DEGREES over
//                                      the next SECONDS of ticks; manual
//                                      motion only (locomotion off)
//   advance SPEED                      the character moves along its
//                                      facing at SPEED metres a second;
//                                      manual motion only (locomotion off)
// The preview's commands (contract 9); numbers are finite floats with no
// exponent:
//   locomotion on|off                  the game's locomotion owns the base
//                                      layer and steers the character (on),
//                                      or the manual commands do (off)
//   drive RIGHT FORWARD                the processed move action, made unit
//                                      when longer than 1
//   steering_yaw DEGREES|camera        the yaw the move action is turned
//                                      through: fixed, or the displayed
//                                      camera's
//   camera game|orbit|front|side|back  the camera's mode, or an orbit preset
//   frame                              the camera frames the character (F)
//   set NAME VALUE                     a console variable's assignment; NAME
//                                      and VALUE each one word
//   command NAME                       a console command
//
// Contract.
//   1. parse_script(text) returns the commands in line order; an Event
//      command's `event` is the constructor's value for the line
//      (window.hpp, the four input constructors); a Dump command's `file`
//      is the line's remainder with no leading or trailing blanks; a Tick
//      command's `count` is N; an animation command carries its words as
//      the fields ScriptCommand names for its kind, a play's absent
//      options at PlayRequest's defaults; a Show or Hide command's `count`
//      is NUMBER. A gust's direction and a teleport's place are in
//      `vector`, the strength and the yaw in `value`; a turn's degrees in
//      `value` and its seconds in `blend_seconds`; an advance's speed in
//      `value`.
//   2. The first line in error ends the parse: UnknownCommand (a first
//      word not in the grammar), StepConflict (a second `command
//      preview.step` before a frame-taking command: a frame admits one
//      step), ArgumentCount (a word count the command does not take), InvalidNumber (a number word
//      not spelled as above, or an integer outside int32), UnknownKey, UnknownButton (a name not in
//      its list, including down|up misspelled), EmptyDumpFile, EmptyExportDirectory (an `export`
//      with no directory), InvalidOption (a play or stop option not in the grammar, given twice, or
//      two starts; a locomotion or camera word not in its list; a steering_yaw word that is neither
//      `camera` nor a number is InvalidNumber), InvalidSource (a
//      SOURCE that is not an asset id), InvalidCount (a tick count spelled as an integer that is
//      below 1; one not spelled as an integer is InvalidNumber). A preview command's words go in
//      the fields ScriptCommand names for it.
//      `line`
//      is the 1-based line and `word` the offending word, viewing `text`;
//      the commands are then not meaningful.
//   3. Applied by the viewer in file order. An Event or a Dump command
//      takes one drawn frame and a Tick command N, after the window's
//      events of the frame: an Event command is handled as if the window
//      had produced it, except that the cursor-capture policy's requests
//      (contract 5) are kept by the viewer and never made of the OS: a
//      scripted run does not capture the OS cursor, and its drags read the
//      script's moves; a Dump command dumps that frame to its file, as P
//      does to --dump's, with the same stdout line. An animation command
//      takes no frame: it is applied, in order, before the next drawn
//      frame's tick. The run ends after the last command's frame is drawn
//      (after the first drawn frame when the script has no frame-taking
//      command), or earlier on Q, the window's close or --seconds; Escape
//      releases the mouse and does not end the run. A script needs
//      --asset, as --dump does. Non-frame commands accumulate in file order
//      and are applied before the next frame-taking command's frame, at the
//      preview's frame boundary (bw/development/preview/scene.hpp, contract
//      4a); interactive movement does not perturb a scripted drive.
//   3a. Every drawn frame is one preview frame (scene.hpp, contract 4) of
//      real delta --fixed-step's step when given (viewer_options.hpp), else
//      kScriptFrameSeconds in a scripted run and the clock's frame time
//      otherwise: while running it admits exactly one world tick of that
//      delta times the dilation, which moves the character, advances and
//      evaluates its animation once and steps its rig once; while paused it
//      draws without a simulation tick, the camera and the switches live. An
//      animation command the model cannot take ends the run with exit 1
//      and one line on stderr naming the script line, the command and the
//      error by name: the asset has no player; the source does not load
//      (the id and the layer's error); a LAYER or AIM the rig does not
//      name; a request the player refuses (the RequestError). Nothing is
//      skipped. A show or hide is applied the same way, in order, and a
//      number the scene refuses ends the run the same way; it needs no
//      player.
//   4. A scripted run is a pure function of the script and its step: with
//      --script the seconds a held key is applied for each frame are the
//      step of --fixed-step, or kScriptFrameSeconds without it, not the
//      clock (the window's own events still arrive and are handled
//      first). Every dump line, scripted or not, carries the camera after
//      that frame's commands and held keys (the orbit's, or the game
//      camera's as an orbit about the envelope's centre when the game
//      camera shows):
//      `dump=<file> size=<w>x<h> yaw=<y> pitch=<p> distance=<d>
//      offset=<x>,<y>,<z>` on one line, each of the six numbers the
//      shortest decimal of up to nine significant digits that rounds to
//      the float (a zero is `0`), so a test reads the camera the frame was
//      drawn from.
//   4b. Beside each dump the viewer writes its state sidecar, the dump's
//      path with its extension replaced by `.json`: the world's tick count
//      and time, the four clocks, the admitted simulation step, the
//      character's transform, movement velocity and falling, the processed
//      move action and the steering yaw with its basis (fixed or camera),
//      the locomotion's sample weights, common rate and phase, the camera's
//      mode, pose and the preview envelope, the effective switches (every
//      console variable of contract 9 by name), whether the rig was reset
//      at the frame's tick, and the rig's available state. During a pause
//      it is the unchanged simulation's state; the camera's may change. It
//      needs no BW_CAPTURE_TRACE. A sidecar that cannot be written ends the
//      run as a dump that cannot be written does.
//   5. The viewer's handling of the events, which a script relies on
//      (bw/development/preview/camera.hpp for the camera). Mouse drags in
//      the orbit, the chord resolved before a single button: Right, or
//      Left and Middle together, dollies toward the pivot; otherwise Middle
//      pans in the view plane at world_per_pixel of the viewport's height
//      (nothing when that height is 0); otherwise Left turns at
//      kOrbitRadiansPerPixel. A drag reads the window's relative motion
//      samples while the cursor is captured; a script's absolute moves are
//      turned into the same relative drag by the pixels since the press or
//      the last move, and one OS motion never reaches both paths. A scroll
//      dollies by its lines. In the game camera a Right drag is the game's
//      Look action and a Left drag does nothing; while paused the game's
//      input is still evaluated each frame, so Look and View act on the
//      game camera and a look not given in a frame turns nothing. The
//      cursor is captured while a button is held
//      (bw/platform/window/cursor_capture.hpp) and never otherwise; under
//      --script the policy runs on the script's events but the OS cursor
//      is not captured (contract 3). Keys, each on its pressed event (never the OS's
//      repeat): W, A, S and D steer the character through the game's Move
//      action (diagonals made unit) and LeftShift held scales the move by
//      the walk speed over the run speed; the arrows turn the orbit and
//      Minus and Equal dolly it, held, for dt of contract 4
//      (kOrbitKeyPixelsPerSecond, kOrbitKeyLinesPerSecond); E is the game's
//      View action; F frames the character; Semicolon switches the camera;
//      F1 to F5, F7, F8 and Space are the switches of contract 9; R is the
//      preview reset; LeftBracket and RightBracket step to the previous
//      and next --asset (wrapping), its locomotion checked and the old rig
//      removed first; P dumps the next frame drawn; Q ends the run; Escape
//      releases the mouse, cancels a drag in progress and ends nothing;
//      Other does nothing. A key is held from its pressed event to its
//      released event or the window losing focus.
//   6. An Export command's `file` is DIR, the line's remainder with no
//      leading or trailing blanks. It takes one drawn frame, as a Dump
//      does, and needs --asset. When that frame's commands have run on the
//      GPU the viewer reads back what the frame's draws were given and
//      writes, into DIR (made when it is missing; files of the same names
//      replaced), for the current asset's copy 0, in the model's space
//      (metres, the engine's frame: +x forward, +y right, +z up):
//        drawn.obj     one object per draw, in draw order, named
//                      draw_<n>_m<material>_v<visibility number>: the
//                      vertices the draw's triangles name, with position
//                      and normal as the deformation output holds them
//                      this frame (after shapes and skinning), or
//                      as cooked for a draw with no deformation output;
//                      the first texture coordinates; the draw's triangles
//                      in the mesh's winding. Hidden draws are written too.
//                      A draw bound whole to one bone is named
//                      draw_<n>_m<material>_v<visibility number>_b<bone>,
//                      <bone> its skeleton bone: the frame moves it by that
//                      bone when it draws, after the deformation output,
//                      so its vertices here are where that output holds
//                      them, before the bone, and a reader places it with
//                      that bone's matrix of physics.json's `skinning`.
//                      A texture coordinate that is not finite in the
//                      cooked mesh is written as 0 0.
//        physics.json  `bones`, the skeleton's bone names in order;
//                      `pose`, per skeleton bone the twelve floats of its
//                      model-space matrix in the pose the player published
//                      for this frame; `skinning`, per skeleton bone the
//                      twelve floats of that matrix times the bone's
//                      inverse bind matrix, the palette the frame skinned
//                      with: a draw bound whole to one bone is placed by
//                      that bone's, as the frame placed it.
//                      physics.json also holds the frame's published
//                      weight tracks (bw/animation/player.hpp, contract
//                      6), each `name: value` in publication order, in
//                      one of three objects: `morph_weights`, a track that
//                      names a target of one of the model's morph sets;
//                      `material_values`, a track a track binding of the
//                      mesh names (geometry/mesh_asset.hpp, rule 14); and
//                      `unbound_tracks`, a track that names neither.
//      and one stdout line `export=<dir> draws=<d> vertices=<v>`.
//      drawn.obj's positions
//      and normals are the bytes read back from the GPU, not computed
//      again by the viewer: the file states what the frame drew. A
//      directory or file that cannot be written, or a readback the device
//      refuses, ends the run with exit 1 and one line on stderr naming the
//      script line and the step; nothing is skipped.
//   7. BW_CAPTURE_TRACE only (bw/hosts/game_host_options.hpp states the
//      macro); without it the commands below do not parse
//      (UnknownCommand). Each takes no frame and marks the next
//      frame-taking command's frame for the development trace of
//      --trace (viewer_options.hpp), which a script with one of them
//      needs (the run ends with exit 1 and contract 3a's line otherwise):
//        trace sample DRAW ID [face POOL STATE]
//                    the frame is a sample of the mesh's draw DRAW (its
//                    index in the cooked mesh), named ID, the draw's
//                    number in the exported model the mesh was imported
//                    from, which the cooked mesh does not hold; with
//                    `face`, a sample of face pool POOL (0 or 1) in STATE,
//                    one of neutral, active and return. The frame must
//                    carry a Dump, its screenshot.
//        trace aim AIM before|after
//                    the frame's pose is the aim AIM's `before` (the
//                    pose with the aim at no weight) or `after` (at full
//                    weight).
//      DRAW and ID are decimal integers from 0 and POOL 0 or 1
//      (InvalidNumber otherwise); a
//      word other than sample, aim, face, before, after or a state is
//      InvalidOption. The trace file, written whole when the run ends
//      (a file that cannot be written is a failure line and exit 1):
//        {"warnings": [...], "samples": [...], "aim": {...}}
//      Each sample: `asset`, the mesh id's second word in capitals;
//      `tick`, the ticks the scene has taken since its first layer's
//      current source was played, and `time_seconds`, tick times the
//      frame step; `draw`, ID, and `cooked_draw`, DRAW; `vertex_indices`,
//      from the draw's first vertex, for each target of the draw's
//      group's morph set that moves a vertex the vertex it moves furthest,
//      once each, ascending;
//      `final_vertices`, those vertices in the model's space as the frame
//      drew them: the copy read back as contract 6 reads it, and for a
//      draw bound whole to one bone that bone's skinning transform applied
//      after; `bone_model_matrices`, each bone's model-space matrix as the
//      player published it, four rows of a matrix that takes a column
//      vector; `morph_weights` and `material_values` as contract 6's
//      physics.json; `clips`, the id the script last played on each layer
//      that holds a source at a weight above kWeightThreshold
//      (bw/animation/pose.hpp), in layer order; `sources`, every source
//      each layer holds (bw/animation/layers.hpp, contract 8), those a FAC
//      event started included: {id, layer, seconds, weight, leaving,
//      tracks}, `tracks` its clip's weight tracks at its time;
//      `screenshot`, the frame's dump as the script names it; and with `face`, `face_pool` and
//      `state`. `aim`, when the script marks both, is AIM's at its after
//      frame: `blend`, its weight; `target`, its point; `origin`, its end
//      bone's model position; `end_axis`, its axis turned by that bone's
//      model rotation; `bound_bones`, the names of the bones it turns; and
//      `before` and `after`, each bone's local matrix by name, three rows
//      of four, from the two frames' published model matrices. A warning
//      names a track that binds to nothing, a layer the script played on
//      holding more than one source at a sample, or a sample whose draw's
//      morph set moves no vertex. A sample whose frame has no dump, a draw past the mesh, a
//      screenshot path that is absolute or climbs with "..", a sample with
//      no player, an aim marked twice, or one half of an aim marked
//      without the other, is a failure line and exit 1.
//   8. The character commands, applied like an animation command (3, 3a),
//      on the preview's character (bw/development/preview/character.hpp),
//      at its spawn until one moves it. turn and advance are its manual
//      motion and need locomotion off (LocomotionOwnsLayer otherwise);
//      reset is contract 9's. With the asset's skeleton naming a secondary
//      rig (bw/world/secondary_rig.hpp), each admitted tick is the scene's
//      tick at the character's transform, then the rig's: made at rest at
//      the first pose the player publishes, reset at the pose of the tick
//      after a teleport or reset, otherwise driven, the preview's physics
//      scene stepped once by the tick's step and the rig read into the
//      palette the frame draws; a failure of the rig or the step ends the
//      run with exit 1 and a line naming it. Stepping to another --asset
//      takes the drawn asset's rig out and makes the next one's at its
//      next tick's pose (a costume replacement). A turn spreads its
//      degrees over its seconds of the ticks' steps (positive turns
//      forward from +x toward +y); an advance moves the character each
//      tick by its facing times SPEED times the step, until the next
//      advance. A gust or teleport on an asset with no secondary rig, or a
//      turn whose SECONDS is not above 0, ends the run as contract 3a does
//      (NoSecondaryRig, TurnTimeInvalid); nothing is skipped.
//   9. The preview's commands, applied like an animation command (3, 3a)
//      at the next frame boundary, through the same admitted controls as
//      the keys of 5:
//        locomotion on selects the game's locomotion and its looping speed
//        set on the base layer; off suspends it, the base layer then the
//        manual animation commands' alone. While on, play, stop, rate,
//        coordinate, aim, turn and advance end the run with
//        LocomotionOwnsLayer; no two requesters race. The run's start is
//        viewer_options.hpp's --script rule.
//        drive sets the persistent move action the same intent takes from
//        the keys and the pad, after their dead zones (the action is
//        already processed); zero brakes. It sets no position, speed or
//        yaw.
//        steering_yaw DEGREES fixes the yaw the move action is turned
//        through; steering_yaw camera returns it to the displayed camera's
//        yaw sampled before the tick's movement. A camera preset never
//        steers the character.
//        camera game and orbit select the mode; front, side and back snap
//        an orbit preset (camera.hpp, contract 5); each a cut. frame is F.
//        set NAME VALUE assigns a console variable and command NAME runs a
//        console command (bw/development/console.hpp: checked when
//        applied, effective together at the frame boundary, even while
//        paused); a name, type or value the registry refuses ends the run
//        as contract 3a does, naming the registry's error. The variables,
//        each published in the title and the sidecar:
//          preview.wind (true; F1): the game's wind reaches the rig.
//          preview.gust (false; F2): true starts one gust along the idle
//            direction at strength 1, false when it ends; true to false
//            cancels it. command preview.gust.restart starts it again.
//          p.RigidBodyNode.EnableComponentAcceleration (true; F3): the
//            rig's space push (title `carryPush`).
//          p.RigidBodyNode.EnableSimulation (true; F4): the rig simulated.
//          p.RigidBodyNode.GravityScale (1; F5 cycles 1, 0, 0.25, 0.5):
//            the rig's gravity scale, finite and not below 0.
//          preview.pause (false; Space).
//          preview.timeDilation (1; F8 cycles 1, 0.25, 0.1): finite, above
//            0, at most 1.
//        The commands: preview.step (F7): while paused, the next frame
//        admits one world tick of --fixed-step (kScriptFrameSeconds
//        without it), whatever the dilation, and stays paused; while
//        running it ends the run with StepRequiresPause. preview.reset (R,
//        `reset`): the preview's reset (scene.hpp, contract 8), the camera
//        reset and framed, the effective switches kept.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/UnrealEd/Private/EditorViewportClient.cpp:2981-3006 (orbit chords: left
// turns, middle pans, right or left and middle dolly).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Private/AnimationEditorPreviewScene.cpp:1326 (one world tick a
// preview frame); Engine/Source/Runtime/Core/Public/HAL/IConsoleManager.h:1121,1213 (console
// commands and variables found by name).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/UnrealEd/Private/EditorViewportCommands.cpp:204-205 (F frames).
// The script language itself is this tool's; the source has none of it.
//
// Core guidelines read: I.1 and Con.5 (the parse reads the text and nothing
// else), E.27 (named errors with the line and word), F.20 (commands by
// value), Enum.3.
namespace bw::dev_viewer {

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
  Show,
  Hide,
  Gust,
  Teleport,
  Reset,
  Turn,
  Advance,
  // Contract 9.
  Locomotion,
  Drive,
  SteeringYaw,
  Camera,
  Frame,
  Set,
  Command,
#if BW_CAPTURE_TRACE
  Trace,
#endif // BW_CAPTURE_TRACE
};

// Contract 9: camera's word.
enum class ScriptCamera : std::uint8_t { Game, Orbit, Front, Side, Back };

enum class ScriptStart : std::uint8_t { Time, Phase, LayerPhase };

#if BW_CAPTURE_TRACE
// Contract 7.
enum class TraceMark : std::uint8_t { Sample, AimBefore, AimAfter };
enum class FaceState : std::uint8_t { Neutral, Active, Return };

struct TraceRequest {
  TraceMark mark{TraceMark::Sample};
  // Sample: the cooked draw and the exported draw's number.
  std::uint32_t draw{};
  std::uint32_t exported_draw{};
  // Sample with `face`.
  bool face{};
  std::uint32_t face_pool{};
  FaceState state{FaceState::Neutral};
};
#endif // BW_CAPTURE_TRACE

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
  // Play and Stop: the blend time; Turn: its time. Rate: the rate, and
  // Play's, 1 when not given. Coordinate: the value. Gust: the strength.
  // Teleport: the yaw. Turn: the degrees. Advance: the speed.
  float blend_seconds{};
  float value{1.0F};
  // Aim: the point, `has_point` clear for `off`. Gust: the direction.
  // Teleport: the place.
  bool has_point{};
  std::array<float, 3> vector{};
#if BW_CAPTURE_TRACE
  // Trace: the mark; AimBefore and AimAfter name the aim in `name`.
  TraceRequest trace{};
#endif // BW_CAPTURE_TRACE
  // Contract 9. Locomotion: on. SteeringYaw: `on` false for `camera`,
  // true for DEGREES, the degrees in `value`. Drive: right and forward in
  // vector[0] and [1].
  // Set and Command: the name in `name`; Set: the value's word in `text`.
  bool on{};
  ScriptCamera camera{ScriptCamera::Game};
  std::string text{};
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
  // Contract 2.
  StepConflict,
};

struct ScriptParse {
  std::vector<ScriptCommand> commands{};
  ScriptError error{ScriptError::None};
  std::size_t line{};
  std::string_view word{};
  [[nodiscard]] bool ok() const noexcept { return error == ScriptError::None; }
};

[[nodiscard]] ScriptParse parse_script(std::string_view text);

} // namespace bw::dev_viewer

#endif

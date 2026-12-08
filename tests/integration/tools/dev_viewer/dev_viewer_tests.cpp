// Integration test: the dev_viewer executable's dump, script and
// usage contracts, probed by running it as a child process (the grammars are
// viewer_options.hpp's and script.hpp's unit tests, the PNG bytes png.hpp's).
// The dump and script runs open a window, draw the cache the CTest fixture
// pw0_cache converted (PW0 and M20) and need a GUI session; the usage probe
// opens no window. animation_frames runs one scenario script of
// tools/scenarios/animation.
#include "bw/characters/character_movement.hpp"
#include "bw/dev_viewer/script.hpp"
#include "bw/game/characters/alicia/movement.hpp"
#include "bw/game/characters/alicia/view.hpp"
#include "bw/rendering/scene/orbit.hpp"
#include "bw/testing/harness.hpp"

#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

extern char** environ;

namespace {

using bw::testing::require;

// The overrides layer content_converter --dev-viewer-assets wrote at build
// time (the preview's floor and the game's locomotion set), which every
// viewer run with a cache mounts: the preview scene draws on that floor.
constexpr const char* kPreviewAssets = BW_PREVIEW_ASSETS;

// cache is given to the dump and script runs alone, which need it
// non-empty; the usage probe takes three arguments; image_unchanged takes
// the reference frame fifth; animation_frames takes a scenario script
// fifth, for the comparison a directory of reference frames sixth (empty
// for none when a seventh follows) and, to run the script on another
// model than its first play names, that model's mesh id seventh.
struct Arguments {
  std::string viewer;
  std::string shaders;
  std::string output;
  std::string cache;
  std::string reference;
  std::string script;
  std::string asset;
};

struct ChildResult {
  std::string out, err, transcript;
};

std::string read_file(const std::string& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

// Runs `executable` with `options`, stdout and stderr in
// `<output>/<name>.stdout` and `.stderr`, and reads both; fails unless it
// exits normally with `expected`.
ChildResult run_child(const std::string& executable, const std::string& output,
                      std::vector<const char*> options, const std::string& name, int expected) {
  const std::string path = output + "/" + name;
  posix_spawn_file_actions_t actions{};
  require(posix_spawn_file_actions_init(&actions) == 0, "posix_spawn_file_actions_init failed");
  // A refused addopen is a failed requirement naming the call and the
  // stream; the actions are destroyed first.
  const auto add_open = [&actions](int descriptor, const std::string& file,
                                   std::string_view stream) {
    const int opened = posix_spawn_file_actions_addopen(&actions, descriptor, file.c_str(),
                                                        O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (opened != 0) {
      posix_spawn_file_actions_destroy(&actions);
    }
    require(opened == 0, "posix_spawn_file_actions_addopen for " + std::string(stream) +
                             " failed: errno " + std::to_string(opened));
  };
  add_open(STDOUT_FILENO, path + ".stdout", "stdout");
  add_open(STDERR_FILENO, path + ".stderr", "stderr");
  options.insert(options.begin(), executable.c_str());
  options.push_back(nullptr);
  pid_t child = 0;
  const int spawned = posix_spawn(&child, options[0], &actions, nullptr,
                                  const_cast<char* const*>(options.data()), environ);
  posix_spawn_file_actions_destroy(&actions);
  require(spawned == 0,
          "posix_spawn of " + executable + " failed: errno " + std::to_string(spawned));
  int status = 0;
  while (waitpid(child, &status, 0) < 0) {
    require(errno == EINTR, "waitpid failed for " + executable);
  }
  require(WIFEXITED(status), executable + " did not exit normally");
  ChildResult result{read_file(path + ".stdout"), read_file(path + ".stderr"), {}};
  result.transcript = "exit " + std::to_string(WEXITSTATUS(status)) + "; stdout: " + result.out +
                      "; stderr: " + result.err;
  require(WEXITSTATUS(status) == expected,
          "expected exit " + std::to_string(expected) + ": " + result.transcript);
  return result;
}

std::vector<std::string_view> lines_starting_with(std::string_view text, std::string_view prefix) {
  std::vector<std::string_view> found;
  for (std::size_t at = 0, end = 0; at < text.size(); at = end + 1) {
    end = std::min(text.find('\n', at), text.size());
    if (text.substr(at, end - at).starts_with(prefix)) {
      found.push_back(text.substr(at, end - at));
    }
  }
  return found;
}

std::uint32_t u32_be(const std::string& bytes, std::size_t at) {
  const auto byte = [&bytes](std::size_t i) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes.at(i)));
  };
  return (byte(at) << 24U) | (byte(at + 1U) << 16U) | (byte(at + 2U) << 8U) | byte(at + 3U);
}

// One `dump=<file> size=<w>x<h> yaw=<y> pitch=<p> distance=<d>
// offset=<x>,<y>,<z>` line (script.hpp, contract 4), read whole; a
// requirement fails when the line is not one.
struct DumpLine {
  std::string file;
  std::uint32_t width{}, height{};
  double yaw{}, pitch{}, distance{};
  std::array<double, 3> offset{};
};

DumpLine read_dump_line(std::string_view line) {
  const std::size_t size_at = line.rfind(" size=");
  require(line.starts_with("dump=") && size_at != std::string_view::npos,
          "the dump line has a file and a size: " + std::string(line));
  DumpLine parsed{std::string(line.substr(5, size_at - 5))};
  const char* at = line.data() + size_at + 6;
  const char* const end = line.data() + line.size();
  const auto number = [&at, end](auto& value, std::string_view head) {
    if (!std::string_view(at, static_cast<std::size_t>(end - at)).starts_with(head)) {
      return false;
    }
    const auto read = std::from_chars(at + head.size(), end, value);
    at = read.ptr;
    return read.ec == std::errc{};
  };
  const bool ok = number(parsed.width, "") && number(parsed.height, "x") &&
                  number(parsed.yaw, " yaw=") && number(parsed.pitch, " pitch=") &&
                  number(parsed.distance, " distance=") && number(parsed.offset[0], " offset=") &&
                  number(parsed.offset[1], ",") && number(parsed.offset[2], ",") && at == end &&
                  parsed.width > 0U && parsed.height > 0U;
  require(ok, "the dump line has a size and a camera: " + std::string(line));
  return parsed;
}

bool near(double value, double expected, double tolerance) {
  return std::fabs(value - expected) <= tolerance;
}

// The offset a pan of (dx, dy) pixels at `line`'s camera and size moves
// `line`'s offset to (orbit.hpp, contracts 4 and 5): -dx pixel widths
// along the right vector and dy along the up vector, the pixel width at
// the target's depth for the dump's height.
std::array<double, 3> panned_offset(const DumpLine& line, double dx, double dy) {
  const double wpp = 2.0 * line.distance * std::tan(bw::scene::kFrameVerticalFov / 2.0) /
                     static_cast<double>(line.height);
  const std::array<double, 3> right{std::sin(line.yaw), std::cos(line.yaw), 0.0};
  const std::array<double, 3> forward{std::cos(line.pitch) * std::cos(line.yaw),
                                      -std::cos(line.pitch) * std::sin(line.yaw),
                                      -std::sin(line.pitch)};
  const std::array<double, 3> up{forward[1] * right[2] - forward[2] * right[1],
                                 forward[2] * right[0] - forward[0] * right[2],
                                 forward[0] * right[1] - forward[1] * right[0]};
  std::array<double, 3> moved{};
  for (std::size_t i = 0; i < moved.size(); ++i) {
    moved[i] = line.offset[i] - dx * wpp * right[i] + dy * wpp * up[i];
  }
  return moved;
}

// Each component within 1e-5 of the expected offset's largest component.
bool near_offset(const std::array<double, 3>& value, const std::array<double, 3>& expected) {
  const double scale =
      std::max({std::fabs(expected[0]), std::fabs(expected[1]), std::fabs(expected[2]), 1e-6});
  return near(value[0], expected[0], 1e-5 * scale) && near(value[1], expected[1], 1e-5 * scale) &&
         near(value[2], expected[2], 1e-5 * scale);
}

// (viewer_options.hpp, --asset repeatable and --dump; the dump contract of
// the viewer; script.hpp, contract 4): two scenes of the PW0 mesh, --dump
// and --seconds 1 exit 0 with exactly one dump line, and the file
// begins with the PNG signature and an IHDR whose width and height are the
// printed size. Alone catches the dump path unwired: the readback mark, the
// staging lock, the row packing, the writer or the file.
void dumps_first_frame(const Arguments& args) {
  const std::string file = args.output + "/first_frame.png";
  std::error_code removed;
  std::filesystem::remove(file, removed);
  require(!std::filesystem::exists(file), "the previous dump is removed: " + file);
  const ChildResult result =
      run_child(args.viewer, args.output,
                {"--cache", args.cache.c_str(), "--overrides", kPreviewAssets, "--asset",
                 "model.pw0.mesh", "--asset", "model.pw0.mesh", "--seconds", "1", "--shaders",
                 args.shaders.c_str(), "--size", "320x200", "--dump", file.c_str()},
                "dumps_first_frame", 0);
  const std::vector<std::string_view> dumps = lines_starting_with(result.out, "dump=");
  require(dumps.size() == 1U, "stdout has " + std::to_string(dumps.size()) +
                                  " dump lines, not one: " + result.transcript);
  const DumpLine line = read_dump_line(dumps.front());
  require(line.file == file, "the dump line names the file: " + std::string(dumps.front()));
  const std::uint32_t width = line.width;
  const std::uint32_t height = line.height;

  const std::string bytes = read_file(file);
  constexpr std::array<unsigned char, 8> kSignature{0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  require(bytes.size() >= 24U, "the dump holds a signature and an IHDR header: " +
                                   std::to_string(bytes.size()) + " bytes");
  require(std::equal(kSignature.begin(), kSignature.end(), bytes.begin(),
                     [](unsigned char a, char b) { return a == static_cast<unsigned char>(b); }),
          "the dump starts with the PNG signature");
  require(bytes.substr(12, 4) == "IHDR", "the first chunk is IHDR");
  require(u32_be(bytes, 16) == width && u32_be(bytes, 20) == height,
          "the IHDR size " + std::to_string(u32_be(bytes, 16)) + "x" +
              std::to_string(u32_be(bytes, 20)) + " is the printed size");
}

// (script.hpp, contracts 3, 4 and 5; camera.hpp, contracts 1, 3, 4 and 7;
// orbit.hpp, turn, dolly and pan through the viewer): a script that
// switches to the orbit with Semicolon and the scene with ], dumps the rest
// camera, drags left, presses Escape, dumps, switches scene again, dumps,
// scrolls, dumps, holds Up across a dump, holds = across a dump, drags with
// the right button and dumps, drags with the middle button and dumps, run
// with no --seconds, exits 0 when its last command's frame is drawn, with
// the first frame's dump and the script's eight, in order and of one size;
// Escape releases the mouse and ends nothing. The model is M20 with nothing
// playing. The first frame shows the game camera (camera.hpp, contract 1),
// its dump line that camera as an orbit about the envelope's centre. A
// replacement while the orbit shows resets the camera and frames the orbit
// again from the game camera's angles, so the rest camera has the first
// dump's yaw and pitch and no offset. The rest, the drag, the second switch
// and the scroll dumps are at frames 8, 16, 24 and 32, padded by moves
// with no button held, which change nothing. From the bytes: past the
// first frame a frame's bytes depend on its camera and on its frame index
// modulo 8 (tone_mapping.hpp, contract 4), and the model does not change
// between frames, so the second switch, which frames the same model again,
// dumps the rest's bytes. From the dump lines' cameras: the 60 pixel left
// drag right lowers yaw by 60 drag pixels' radians; the second switch gives
// the rest camera again; the scroll of -3 lines scales distance by kOrbitDollyPerLine^-3; Up, held
// in two frames of kScriptFrameSeconds, lowers pitch by two frames of kOrbitKeyPixelsPerSecond (Up
// is a drag upward), and = held in two frames scales distance by kOrbitDollyPerLine to minus two
// frames of kOrbitKeyLinesPerSecond, each leaving the other two fields; the right drag 20 pixels
// down dollies out, leaving yaw and pitch; the middle drag of 30 pixels right and 20 down moves the
// offset by -30 pixel widths along orbit.hpp contract 4's right vector and 20 along its up, from
// the printed yaw and pitch and contract 5's pixel width with that dump's distance and height, and
// leaves yaw, pitch and distance. An end of script that does not end the run is a CTest timeout.
// Alone catches: the apply path or the end of script unwired; a start in the orbit; Escape ending
// the run; a replacement that does not reset the camera or its offset; a left drag or dolly that
// does not change the frame; held turn and dolly keys that do not act each frame or act with the
// wrong sign, rate or frame time; a right drag that does not dolly out; a middle drag that does not
// pan, or pans with the wrong sign, scale or axis; and a dump line that does not carry the drawn
// camera. The scene index itself is not observable: both scenes are the one mesh the fixture
// converts.
void scripted_input_dumps(const Arguments& args) {
  const std::array<std::string, 9> files{
      args.output + "/first.png", args.output + "/rest.png", args.output + "/a.png",
      args.output + "/b.png",     args.output + "/c.png",    args.output + "/d.png",
      args.output + "/e.png",     args.output + "/f.png",    args.output + "/g.png"};
  for (const std::string& file : files) {
    std::error_code removed;
    std::filesystem::remove(file, removed);
    require(!std::filesystem::exists(file), "the previous dump is removed: " + file);
  }
  const std::string script = args.output + "/scripted_input.txt";
  {
    std::ofstream stream(script, std::ios::binary | std::ios::trunc);
    // Line k is applied in frame k; moves with no button held up to `frame`.
    std::uint32_t line = 0;
    const auto pad_to = [&stream, &line](std::uint32_t frame) {
      for (; line < frame; ++line) {
        stream << "move 0 0\n";
      }
    };
    const auto put = [&stream, &line](const std::string& command) {
      stream << command << "\n";
      ++line;
    };
    pad_to(1);
    put("key Semicolon");
    put("key RightBracket");
    pad_to(8);
    put("dump " + files[1]);
    put("button left down 200 100");
    put("move 260 100 left");
    put("button left up 260 100");
    put("key Escape");
    pad_to(16);
    put("dump " + files[2]);
    put("key RightBracket");
    pad_to(24);
    put("dump " + files[3]);
    put("scroll -3");
    pad_to(32);
    put("dump " + files[4]);
    stream << "key Up down\n"
           << "dump " << files[5] << "\n"
           << "key Up up\n"
           << "key Equal down\n"
           << "dump " << files[6] << "\n"
           << "key Equal up\n"
           << "button right down 300 60\n"
           << "move 300 80 right\n"
           << "button right up 300 80\n"
           << "dump " << files[7] << "\n"
           << "button middle down 300 60\n"
           << "move 330 80 middle\n"
           << "button middle up 330 80\n"
           << "dump " << files[8] << "\n";
    stream.close();
    require(static_cast<bool>(stream), "the script is written: " + script);
  }
  const ChildResult result =
      run_child(args.viewer, args.output,
                {"--cache", args.cache.c_str(), "--overrides", kPreviewAssets, "--asset",
                 "model.pw1.mesh", "--asset", "model.pw1.mesh", "--size", "160x90", "--shaders",
                 args.shaders.c_str(), "--dump", files[0].c_str(), "--script", script.c_str()},
                "scripted_input_dumps", 0);
  const std::vector<std::string_view> dumps = lines_starting_with(result.out, "dump=");
  require(dumps.size() == files.size(), "stdout has " + std::to_string(dumps.size()) +
                                            " dump lines, not nine: " + result.transcript);
  std::vector<DumpLine> camera;
  for (std::size_t i = 0; i < files.size(); ++i) {
    DumpLine line = read_dump_line(dumps[i]);
    require(line.file == files[i],
            "dump line " + std::to_string(i) + " names its file: " + std::string(dumps[i]));
    require(i == 0U || (line.width == camera[0].width && line.height == camera[0].height),
            "dump line " + std::to_string(i) + " is at the first's size: " + std::string(dumps[i]));
    camera.push_back(std::move(line));
  }
  const std::string rest = read_file(files[1]);
  const std::string a = read_file(files[2]);
  const std::string b = read_file(files[3]);
  const std::string c = read_file(files[4]);
  require(!rest.empty() && a != rest, "the drag changed the frame");
  require(b == rest, "the switch reset the camera: b.png is the rest frame's bytes");
  require(c != b, "the scroll changed the frame");

  namespace scene = bw::scene;
  const DumpLine& first_camera = camera[0];
  const DumpLine& rest_camera = camera[1];
  const DumpLine& a_camera = camera[2];
  const DumpLine& b_camera = camera[3];
  const DumpLine& c_camera = camera[4];
  const DumpLine& d_camera = camera[5];
  const DumpLine& e_camera = camera[6];
  const DumpLine& f_camera = camera[7];
  const DumpLine& g_camera = camera[8];
  const double radians_per_pixel = scene::kOrbitRadiansPerPixel;
  const double frame = bw::dev_viewer::kScriptFrameSeconds;
  require(first_camera.offset != std::array<double, 3>{} &&
              near(rest_camera.yaw, first_camera.yaw, 1e-5) &&
              near(rest_camera.pitch, first_camera.pitch, 1e-5) &&
              rest_camera.offset == std::array<double, 3>{},
          "the first frame is the game camera's and the orbit takes its angles: " +
              std::string(dumps[0]) + " " + std::string(dumps[1]));
  require(near(a_camera.yaw - rest_camera.yaw, -60.0 * radians_per_pixel, 1e-5),
          "the 60 pixel drag right lowered yaw: " + std::string(dumps[2]));
  require(b_camera.yaw == rest_camera.yaw && b_camera.pitch == rest_camera.pitch &&
              b_camera.distance == rest_camera.distance,
          "the switch gave the rest camera: " + std::string(dumps[3]));
  require(b_camera.offset == std::array<double, 3>{},
          "the switch zeroed the offset: " + std::string(dumps[3]));
  require(
      near(c_camera.distance / b_camera.distance, std::pow(scene::kOrbitDollyPerLine, -3.0), 1e-4),
      "the scroll of -3 lines scaled distance: " + std::string(dumps[4]));
  const double up_turn = 2.0 * scene::kOrbitKeyPixelsPerSecond * frame * radians_per_pixel;
  require(near(d_camera.pitch, c_camera.pitch - up_turn, 1e-5),
          "Up held for two frames lowered pitch: " + std::string(dumps[5]));
  require(near(d_camera.yaw, c_camera.yaw, 1e-6) &&
              near(d_camera.distance, c_camera.distance, 1e-6),
          "Up held left yaw and distance: " + std::string(dumps[5]));
  const double equal_scale =
      std::pow(scene::kOrbitDollyPerLine, -2.0 * scene::kOrbitKeyLinesPerSecond * frame);
  require(near(e_camera.distance / d_camera.distance, equal_scale, 1e-4),
          "= held for two frames moved in: " + std::string(dumps[6]));
  require(e_camera.yaw == d_camera.yaw && e_camera.pitch == d_camera.pitch,
          "= held left yaw and pitch: " + std::string(dumps[6]));
  require(f_camera.distance > e_camera.distance && f_camera.yaw == e_camera.yaw &&
              f_camera.pitch == e_camera.pitch && f_camera.offset == e_camera.offset,
          "the right drag down dollied out alone: " + std::string(dumps[7]));
  require(near_offset(g_camera.offset, panned_offset(f_camera, 30.0, 20.0)),
          "the 30 by 20 pixel middle drag panned by its pixel widths: " + std::string(dumps[8]));
  require(g_camera.yaw == f_camera.yaw && g_camera.pitch == f_camera.pitch &&
              g_camera.distance == f_camera.distance,
          "the middle drag left yaw, pitch and distance: " + std::string(dumps[8]));
}

// The parse's wiring (viewer_options.hpp, --dump needs --asset): `--dump`
// alone exits 2 with the usage line on stderr.
void dump_without_asset_exits_2(const Arguments& args) {
  const ChildResult result =
      run_child(args.viewer, args.output, {"--dump", "x.png"}, "dump_without_asset", 2);
  require(!lines_starting_with(result.err, "Usage: dev_viewer").empty(),
          "stderr has no usage line: " + result.transcript);
}

// (post_chain.hpp, contract 4; model_scene.hpp, contract 2a): a scripted
// switch to the orbit and a left drag of 200 pixels turn the PW0 asset, the frame three frames
// after the drag is dumped, and two runs of the script dump the same bytes. Alone catches a time
// step or a frame index the viewer reads from a clock instead of the script's fixed frame time and
// its frame count. (script.hpp, contract 6): the script then exports the bind pose (no clip plays),
// with the export line, one `o ` line of drawn.obj per draw the line counts and physics.json. Alone
// catches the export unwired.
void dump_through_chain(const Arguments& args) {
  const std::string script = args.output + "/dump_through_chain.script";
  const std::string exported = args.output + "/dump_through_chain_export";
  std::error_code cleared;
  std::filesystem::remove_all(exported, cleared);
  std::array<std::string, 2> bytes{};
  ChildResult result;
  for (std::size_t run = 0; run < bytes.size(); ++run) {
    const std::string file = args.output + "/dump_through_chain_" + std::to_string(run) + ".png";
    std::error_code removed;
    std::filesystem::remove(file, removed);
    {
      std::ofstream stream(script, std::ios::binary | std::ios::trunc);
      stream << "key Semicolon\nbutton left down 100 90\nmove 300 90 left\nbutton left up 300 90\n"
             << "key Other\ndump " << file << "\nexport " << exported << "\n";
      stream.close();
      require(static_cast<bool>(stream), "the script is written: " + script);
    }
    result = run_child(args.viewer, args.output,
                       {"--cache", args.cache.c_str(), "--overrides", kPreviewAssets, "--shaders",
                        args.shaders.c_str(), "--asset", "model.pw0.mesh", "--size", "320x180",
                        "--script", script.c_str()},
                       "dump_through_chain", 0);
    bytes[run] = read_file(file);
    require(!bytes[run].empty(), "run " + std::to_string(run) + " dumped " + file);
  }
  require(bytes[0] == bytes[1], "two runs of the script dump the same bytes");
  const std::vector<std::string_view> lines = lines_starting_with(result.out, "export=");
  const std::string head = "export=" + exported + " draws=";
  require(lines.size() == 1U && lines[0].starts_with(head),
          "one export line: " + result.transcript);
  const std::size_t draws = std::stoul(std::string(lines[0].substr(head.size())));
  const std::string obj = read_file(exported + "/drawn.obj");
  require(draws > 0U && lines_starting_with(obj, "o ").size() == draws,
          "drawn.obj has one object per draw: " + std::string(lines[0]));
  require(std::filesystem::exists(exported + "/physics.json"), "physics.json is exported");
}

// (model_scene.hpp, contract 2a, its last sentence): the PW0 asset drawn
// at 320 by 180 points under an empty script dumps the same bytes as the
// reference frame this path dumped at an earlier run.
void image_unchanged(const Arguments& args) {
  const std::string file = args.output + "/image_unchanged.png";
  const std::string script = args.output + "/image_unchanged.script";
  std::error_code removed;
  std::filesystem::remove(file, removed);
  std::ofstream(script, std::ios::trunc).close();
  run_child(args.viewer, args.output,
            {"--cache", args.cache.c_str(), "--overrides", kPreviewAssets, "--shaders",
             args.shaders.c_str(), "--asset", "model.pw0.mesh", "--size", "320x180", "--script",
             script.c_str(), "--dump", file.c_str()},
            "image_unchanged", 0);
  require(read_file(file) == read_file(args.reference),
          "the dump " + file + " equals the reference " + args.reference);
}

// (script.hpp, contracts 3 and 3a; model_scene.hpp, contracts 1b, 1c and
// 2c): a scenario script of tools/scenarios/animation, run with the model
// given, or else the model its first play names (`model.<name>.` or
// `remaster.chara.<name>.` gives `model.<name>.mesh`), from the
// output directory, which is the child's working directory, exits 0 with
// one dump line per dump command; with a reference directory, each dump
// equals the reference of its file name. The scripts are the slice's
// frames, so the comparison alone catches a stage that changes one of
// them.
void animation_frames(const Arguments& args) {
  const bw::dev_viewer::ScriptParse parse = bw::dev_viewer::parse_script(read_file(args.script));
  require(parse.ok(), "the script parses: " + args.script);
  std::string asset = args.asset;
  std::vector<std::string> dumps;
  for (const bw::dev_viewer::ScriptCommand& command : parse.commands) {
    if (command.kind == bw::dev_viewer::ScriptCommandKind::Play && asset.empty()) {
      // A source is `model.<name>.` or `remaster.chara.<name>.`.
      std::string_view rest = command.source;
      for (const std::string_view prefix : {"model.", "remaster.chara."}) {
        rest = rest.starts_with(prefix) ? rest.substr(prefix.size()) : rest;
      }
      asset = "model." + std::string(rest.substr(0, rest.find('.'))) + ".mesh";
    }
    if (command.kind == bw::dev_viewer::ScriptCommandKind::Dump) {
      std::error_code removed;
      std::filesystem::remove(args.output + "/" + command.file, removed);
      dumps.push_back(command.file);
    }
  }
  require(!asset.empty(), "the script plays a clip of a model: " + args.script);
  const ChildResult result =
      run_child(args.viewer, args.output,
                {"--cache", args.cache.c_str(), "--overrides", kPreviewAssets, "--shaders",
                 args.shaders.c_str(), "--asset", asset.c_str(), "--size", "320x180", "--script",
                 args.script.c_str()},
                std::filesystem::path(args.script).stem().string(), 0);
  require(lines_starting_with(result.out, "dump=").size() == dumps.size(),
          "one dump line per dump command: " + result.transcript);
  for (const std::string& dump : dumps) {
    const std::string bytes = read_file(args.output + "/" + dump);
    require(!bytes.empty(), "the dump is written: " + dump);
    require(args.reference.empty() || bytes == read_file(args.reference + "/" + dump),
            "the dump " + dump + " equals the reference in " + args.reference);
  }
}

// (player.hpp, 5d, 8): aim.txt's end bone +x within 0.1 degree of its point; released, as before.
void aim_reaches_and_releases(const Arguments& args) {
  animation_frames(args);
  const std::string text = read_file(args.output + "/aim_reached/physics.json");
  const std::string_view row = lines_starting_with(text, "[").at(static_cast<std::size_t>(
      std::ranges::count(std::string_view(text).substr(0, text.find("\"Shoots_direction")), ',')));
  std::array<double, 12> m{};
  for (const char* p = row.data(); double& v : m) {
    p = std::from_chars(p + 1, row.data() + row.size(), v).ptr;
  }
  // The script's point is in world space and the pose in the model's: the
  // preview places the model's origin kBodyBelowPlace below the character's
  // place, which stands the capsule's radius and the middle of its floor
  // band above the floor at z = 0 (bw/game/characters/alicia/view.hpp,
  // contract 1; bw/characters/character_movement.hpp, contract 3).
  const double origin = static_cast<double>(bw::game::alicia::kMovement.radius) +
                        ((static_cast<double>(bw::characters::kMinFloorDistance) +
                          static_cast<double>(bw::characters::kMaxFloorDistance)) /
                         2.0) -
                        static_cast<double>(bw::game::alicia::kBodyBelowPlace);
  const std::array<double, 3> to{10.0 - m[3], -m[7], 1.3 - origin - m[11]};
  require((m[0] * to[0]) + (m[4] * to[1]) + (m[8] * to[2]) >=
                  0.9999984769 * std::hypot(m[0], m[4], m[8]) * std::hypot(to[0], to[1], to[2]) &&
              read_file(args.output + "/aim_released/physics.json") ==
                  read_file(args.output + "/aim_before/physics.json"),
          "the aimed axis reaches the point and the pose returns");
}

// (model_scene.hpp, 2c; script.hpp, 6): face.txt's final skinned face vertices move with pw0_1,
// return without it, and the move turns with the pose: shapes go in before skinning.
void face_reaches_final_vertices(const Arguments& args) {
  animation_frames(args);
  const auto face = [&args](std::string_view name) {
    std::vector<double> kept;
    bool in = false;
    const std::string obj = read_file(args.output + "/" + std::string(name) + "/drawn.obj");
    for (const std::string_view line : lines_starting_with(obj, "")) {
      in = line.starts_with("o ") ? line.starts_with("o draw_20_") : in;
      const char* p = line.data() + 1;
      for (int k = 0; in && line.starts_with("v ") && k < 3; ++k) {
        p = std::from_chars(p + 1, line.data() + line.size(), kept.emplace_back()).ptr;
      }
    }
    return kept;
  };
  const std::vector<double> n = face("face_neutral"), a = face("face_active");
  const std::vector<double> nb = face("face_neutral_b"), ab = face("face_active_b");
  double moved = 0.0, turned = 0.0;
  for (std::size_t i = 0; i < n.size() && n.size() == nb.size(); ++i) {
    moved = std::max(moved, std::abs(a[i] - n[i]));
    turned = std::max(turned, std::abs((a[i] - n[i]) - (ab[i] - nb[i])));
  }
  require(moved > 1e-4 && turned > 1e-5 && face("face_return") == n,
          "the shape moves final vertices, turned with the pose, and they return");
}

// (player.hpp, contract 6; model_scene.hpp, contracts 1b and 2c; script.hpp,
// contract 6): m20.txt's exports: between checkpoints the pose, the shape
// weights and the material values each change.
void m20_three_tracks(const Arguments& args) {
  animation_frames(args);
  const auto member = [&args](int tick, const std::string& key) {
    const std::string text =
        read_file(args.output + "/tick_" + std::to_string(tick) + "/physics.json");
    const std::size_t at = text.find("\"" + key + "\":");
    require(at != std::string::npos, "physics.json holds " + key);
    return text.substr(at, text.find("\n\"", at) - at);
  };
  for (const int tick : {2, 152, 302}) {
    for (const std::string key : {"pose", "morph_weights", "material_values"}) {
      require(member(tick, key) != member(tick + 150, key),
              key + " changes after tick " + std::to_string(tick));
    }
  }
}

// (script.hpp, contract 8; bw/world/secondary_rig.hpp, contracts 2-4):
// chain.txt on a costume whose skeleton names a secondary rig (the entry
// gives PW0): the gust and
// the teleport need the rig (NoSecondaryRig and exit 1 otherwise), every
// frame drives, steps and reads it, the exported poses hold no value that
// is not finite, and a second run draws and exports the same bytes.
void chain(const Arguments& args) {
  std::array<std::string, 2> runs{};
  for (std::string& bytes : runs) {
    animation_frames(args);
    for (const char* name : {"chain_120.png", "chain_gust.png", "chain_teleport.png",
                             "chain_gust/physics.json", "chain_teleport/physics.json"}) {
      bytes += read_file(args.output + "/" + name);
    }
    for (const char* name : {"chain_gust", "chain_teleport"}) {
      const std::string pose = read_file(args.output + "/" + name + "/physics.json");
      require(!pose.empty() && pose.find("nan") == std::string::npos &&
                  pose.find("inf") == std::string::npos,
              std::string("the exported pose is finite: ") + name);
    }
  }
  require(runs[0] == runs[1], "two runs draw and export the same bytes");
}

// (script.hpp, contract 3a): a play on a layer PW0's rig does not name ends
// the run with exit 1 and a line naming the script line and the error.
void animation_command_refused(const Arguments& args) {
  const std::string script = args.output + "/animation_command_refused.txt";
  {
    std::ofstream stream(script, std::ios::binary | std::ios::trunc);
    stream << "hide 1\nplay nolayer model.pw0.motion.compress.pw0_stay\ntick 1\n";
    stream.close();
    require(static_cast<bool>(stream), "the script is written: " + script);
  }
  const ChildResult result =
      run_child(args.viewer, args.output,
                {"--cache", args.cache.c_str(), "--overrides", kPreviewAssets, "--shaders",
                 args.shaders.c_str(), "--asset", "model.pw0.mesh", "--size", "160x90", "--script",
                 script.c_str()},
                "animation_command_refused", 1);
  require(result.err.find(" line 2: ") != std::string::npos &&
              result.err.find("LayerUnknown") != std::string::npos,
          "stderr names the line and the error: " + result.transcript);
}

using Scenario = bw::testing::Scenario<Arguments>;
constexpr std::array kScenarios{
    Scenario{"animation_frames", &animation_frames},
    Scenario{"aim", &aim_reaches_and_releases},
    Scenario{"face", &face_reaches_final_vertices},
    Scenario{"m20", &m20_three_tracks},
    Scenario{"chain", &chain},
    Scenario{"animation_command_refused", &animation_command_refused},
    Scenario{"image_unchanged", &image_unchanged},
    Scenario{"dumps_first_frame", &dumps_first_frame},
    Scenario{"dump_without_asset_exits_2", &dump_without_asset_exits_2},
    Scenario{"scripted_input_dumps", &scripted_input_dumps},
    Scenario{"dump_through_chain", &dump_through_chain},
};

// The scenarios that take the PW0 cache.
constexpr std::array<std::string_view, 4> kCacheScenarios{
    "dumps_first_frame", "scripted_input_dumps", "dump_through_chain", "animation_command_refused"};

} // namespace

// The harness has matched argv[1] to a scenario before it calls the parse,
// so the parse reads the scenario's name from it: the dump and script runs
// take exactly four arguments with a non-empty cache, the usage probe
// exactly three.
int main(int argc, char** argv) {
  const std::string_view scenario =
      argc >= 2 ? std::string_view(std::span(argv, static_cast<std::size_t>(argc))[1])
                : std::string_view{};
  return bw::testing::run_scenario(
      argc, argv, kScenarios,
      "<dev_viewer> <metal artifact directory> <output directory>, then for "
      "dumps_first_frame, scripted_input_dumps, dump_through_chain and "
      "animation_command_refused only <PW0 cache>, for image_unchanged <PW0 cache> <reference "
      "frame>, and for animation_frames and the script scenarios <cache> <script> [<reference "
      "directory> [<mesh id>]]",
      [scenario](std::span<char* const> rest, Arguments& out) {
        if (scenario == "image_unchanged") {
          if (rest.size() != 5U || std::string_view(rest[3]).empty() ||
              std::string_view(rest[4]).empty()) {
            return false;
          }
          out = Arguments{rest[0], rest[1], rest[2], rest[3], rest[4], {}, {}};
          return true;
        }
        if (scenario == "animation_frames" || scenario == "aim" || scenario == "face" ||
            scenario == "m20" || scenario == "chain") {
          if (rest.size() < 5U || rest.size() > 7U || std::string_view(rest[3]).empty() ||
              std::string_view(rest[4]).empty() ||
              (rest.size() == 6U && std::string_view(rest[5]).empty()) ||
              (rest.size() == 7U && std::string_view(rest[6]).empty())) {
            return false;
          }
          out = Arguments{rest[0],
                          rest[1],
                          rest[2],
                          rest[3],
                          rest.size() >= 6U ? rest[5] : "",
                          rest[4],
                          rest.size() == 7U ? rest[6] : ""};
          return true;
        }
        if (std::find(kCacheScenarios.begin(), kCacheScenarios.end(), scenario) !=
            kCacheScenarios.end()) {
          if (rest.size() != 4U || std::string_view(rest[3]).empty()) {
            return false;
          }
          out = Arguments{rest[0], rest[1], rest[2], rest[3], {}, {}, {}};
          return true;
        }
        if (rest.size() != 3U) {
          return false;
        }
        out = Arguments{rest[0], rest[1], rest[2], {}, {}, {}, {}};
        return true;
      });
}

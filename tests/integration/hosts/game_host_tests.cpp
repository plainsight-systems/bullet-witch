// Integration test: the game_host executable's exit contract, probed by
// running it as a child process (the grammar is game_host_options.hpp's unit
// test). The artifact directory is the build's for the run, a missing one for
// the missing-artifact probe; both open a window and need a GUI session. The
// asset run and the scripted turn read the PW0 cache the CTest fixture
// pw0_cache converted.
#include "bw/game/characters/alicia/view.hpp"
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
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

extern char** environ;

namespace {

using bw::testing::require;

// cache is given to the asset run alone, which needs it non-empty; the
// other scenarios take three arguments.
struct Arguments {
  std::string game_host;
  std::string shaders;
  std::string output;
  std::string cache;
  // stage_line only: the overrides layer holding the collision asset.
  std::string overrides;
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

// run_child for game_host.
ChildResult run_expecting(const Arguments& args, std::vector<const char*> options,
                          const std::string& name, int expected) {
  return run_child(args.game_host, args.output, std::move(options), name, expected);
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

// The exit line of a `--seconds 1` run: exactly one stdout line `frames=N
// elapsed=S waited=W`, W the end_frame calls that blocked: at least one
// frame at any display rate, at least the second given, the blocked calls
// among the frames.
void require_one_second_exit_line(const ChildResult& result) {
  const std::vector<std::string_view> lines = lines_starting_with(result.out, "frames=");
  require(lines.size() == 1U, "stdout has " + std::to_string(lines.size()) +
                                  " frames lines, not one: " + result.transcript);
  std::string_view rest = lines.front();
  const auto take = [&rest](std::string_view key, auto& value) {
    const char* first = rest.data() + std::min(key.size(), rest.size());
    const auto parsed = std::from_chars(first, rest.data() + rest.size(), value);
    const bool ok = rest.starts_with(key) && parsed.ec == std::errc{};
    rest.remove_prefix(static_cast<std::size_t>(parsed.ptr - rest.data()));
    return ok;
  };
  std::uint64_t frames = 0, waited = 0;
  double elapsed = 0.0;
  require(take("frames=", frames) && take(" elapsed=", elapsed) && take(" waited=", waited) &&
              rest.empty(),
          "the exit line is not `frames=N elapsed=S waited=W`: " + std::string(lines.front()));
  require(frames >= 1U && elapsed >= 1.0 && waited <= frames,
          "want frames >= 1, elapsed >= 1 and waited <= frames: " + result.transcript);
}

// `--seconds 1` exits 0 with the exit line above.
void game_host_runs_one_second(const Arguments& args) {
  require_one_second_exit_line(
      run_expecting(args, {"--seconds", "1", "--shaders", args.shaders.c_str()}, "runs", 0));
}

// (game_host_options.hpp, --cache and --asset; content.md, invariant 6):
// `--cache <the PW0 cache> --asset model.pw0.mesh --seconds 1` loads and
// draws the converted mesh and exits 0 with the exit line above. Alone
// catches the host no longer reaching the loader, the decoders or the
// model draw from its options.
void draws_asset_one_second(const Arguments& args) {
  const ChildResult result =
      run_expecting(args,
                    {"--cache", args.cache.c_str(), "--asset", "model.pw0.mesh", "--seconds", "1",
                     "--shaders", args.shaders.c_str()},
                    "draws_asset", 0);
  require_one_second_exit_line(result);
}

// The value of `key` in a mark line (`key=value`, up to the next space).
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::string_view field(std::string_view line, std::string_view key) {
  const std::string needle = " " + std::string(key) + "=";
  const std::size_t at = (" " + std::string(line)).find(needle);
  if (at == std::string::npos) {
    return {};
  }
  const std::size_t first = at + needle.size() - 1;
  const std::size_t end = std::min(line.find(' ', first), line.size());
  return line.substr(first, end - first);
}

// (game_host_options.hpp, the scripted run and the mark line): a script
// turning the right stick full right from tick 1 marks tick 0 and tick 30;
// the first stdout line names the script; at 1/60 the first mark is the
// standard view behind her place with the cut, one rig at weight 1, and the
// second is 85 degrees to the right, no cut, both at a vertical field of 44;
// each mark's frame is dumped as a PNG, kept for the architect to look at,
// and its line ends with the file. Alone
// catches the host's wiring from script to key state, tick, publication,
// mark line and dump.
void scripted_turn(const Arguments& args) {
  const std::filesystem::path script = std::filesystem::path(args.output) / "scripted_turn.script";
  const std::filesystem::path dump = std::filesystem::path(args.output) / "scripted_turn_dump";
  std::filesystem::create_directories(dump);
  {
    std::ofstream file(script, std::ios::binary | std::ios::trunc);
    file << "0 mark standard\n1 set PadRightX 1\n30 mark turn\n30 end\n";
    require(static_cast<bool>(file), "the script is written");
  }
  for (const std::string_view name : {"standard.png", "turn.png"}) {
    std::filesystem::remove(dump / name);
  }
  const std::string script_text = script.string();
  const std::string dump_text = dump.string();
  const ChildResult result =
      run_expecting(args,
                    {"--cache", args.cache.c_str(), "--asset", "model.pw0.mesh", "--fixed-step",
                     "0.016666666666666666", "--script", script_text.c_str(), "--dump",
                     dump_text.c_str(), "--shaders", args.shaders.c_str()},
                    "scripted_turn", 0);
  require(result.out.starts_with("scripted_device script=" + script_text + "\n"),
          "the first stdout line names the script: " + result.transcript);
  const std::vector<std::string_view> marks = lines_starting_with(result.out, "mark=");
  require(marks.size() == 2U, "two mark lines: " + result.transcript);
  const std::array<std::string_view, 2> names{"standard", "turn"};
  for (std::size_t index = 0; index < marks.size(); ++index) {
    double fov = 0.0;
    const std::string_view fov_text = field(marks[index], "fov");
    const auto fov_parsed =
        std::from_chars(fov_text.data(), fov_text.data() + fov_text.size(), fov);
    const std::string dump_field =
        " dump=" + (dump / (std::string(names[index]) + ".png")).string();
    require(fov_parsed.ec == std::errc{} && std::abs(fov - 44.0) <= 0.001 &&
                marks[index].ends_with(dump_field),
            "the vertical field and the dump: " + std::string(marks[index]));
  }
  const std::string_view standard = marks[0];
  require(field(standard, "mark") == "standard" && field(standard, "pose") == "0.5,1.1,3" &&
              field(standard, "yaw") == "0" && field(standard, "cut") == "1" &&
              field(standard, "rigs") == "alicia.standard:1",
          "the standard mark: " + std::string(standard));
  const std::string_view turn = marks[1];
  double yaw = 0.0;
  const std::string_view yaw_text = field(turn, "yaw");
  const auto parsed = std::from_chars(yaw_text.data(), yaw_text.data() + yaw_text.size(), yaw);
  require(field(turn, "mark") == "turn" && parsed.ec == std::errc{} &&
              std::abs(yaw - 85.0) <= 0.01 && field(turn, "cut") == "0",
          "the turn mark: " + std::string(turn));
  for (const std::string_view name : {"standard.png", "turn.png"}) {
    std::error_code error;
    const std::uintmax_t size = std::filesystem::file_size(dump / name, error);
    require(!error && size > 0U, "the dump " + (dump / name).string() + " exists and is not empty");
  }
}

// (game_host_options.hpp, her place and the mark line's fields): with
// --collision and --place at the read's surface-1 spot, the host loads the
// collision and asks the placing trace, so her object stands kBodyBelowPlace
// above where the trace from y 37.15 met the ground, the line's own floor
// distance below that start, and the line carries every field.
void stage_line(const Arguments& args) {
  const std::filesystem::path script = std::filesystem::path(args.output) / "stage_line.script";
  std::ofstream(script, std::ios::binary | std::ios::trunc) << "3 mark ground\n3 end\n";
  const std::string script_text = script.string();
  const ChildResult result =
      run_expecting(args,
                    {"--cache", args.cache.c_str(), "--overrides", args.overrides.c_str(),
                     "--asset", "model.pw0.mesh", "--stage", "model.pw0.mesh", "--collision",
                     "data.data.stable.graphics.bg.01.terrain.st01_a.hit.cpe_hit.collision",
                     "--place", "236.097,37.15,313.162,5", "--fixed-step", "0.016666666666666666",
                     "--script", script_text.c_str(), "--shaders", args.shaders.c_str()},
                    "stage_line", 0);
  const std::vector<std::string_view> marks = lines_starting_with(result.out, "mark=");
  require(marks.size() == 1U, "one mark line: " + result.transcript);
  const std::string line(marks[0]);
  // The second comma-separated number of a field.
  const auto second = [&](std::string_view value, std::size_t skip) {
    for (std::size_t count = 0; count < skip; ++count) {
      value = value.substr(std::min(value.find(',') + 1, value.size()));
    }
    const std::string_view text = value.substr(0, std::min(value.find(','), value.size()));
    double number = 0.0;
    const auto parsed = std::from_chars(text.begin(), text.end(), number);
    require(parsed.ec == std::errc{} && parsed.ptr == text.end(), "a number: " + line);
    return number;
  };
  const double place_y = second(field(line, "place"), 1);
  const double floor_distance = second(field(line, "floor"), 0);
  require(std::abs(place_y - (37.15 - floor_distance + bw::game::alicia::kBodyBelowPlace)) <=
              1.0e-4,
          "her object kBodyBelowPlace above the ground the trace met: " + line);
  for (const auto& [key, commas] : {std::pair{"floor", 5}, std::pair{"floor_complex", 5},
                                    std::pair{"push", 1}, std::pair{"arm", 0}}) {
    const std::string_view value = field(line, key);
    require(!value.empty() && std::ranges::count(value, ',') == commas,
            std::string("the field ") + key + ": " + line);
  }
}

// The parse's wiring (game_host_options.hpp, game_host_usage): an unknown
// option exits 2 with the usage line on stderr.
void game_host_unknown_option_exits_2(const Arguments& args) {
  const ChildResult result = run_expecting(args, {"--no-such-option"}, "usage", 2);
  require(!lines_starting_with(result.err, "Usage: game_host").empty(),
          "stderr has no usage line: " + result.transcript);
}

// A shader directory without the artifacts exits 1 with a stderr line naming
// the artifact it could not read, in the directory given.
void game_host_missing_shaders_exits_1(const Arguments& args) {
  const ChildResult result =
      run_expecting(args, {"--seconds", "1", "--shaders", args.shaders.c_str()}, "missing", 1);
  require(std::ranges::any_of(lines_starting_with(result.err, "game_host: "),
                              [&](std::string_view l) { return l.find(args.shaders) != l.npos; }),
          "no stderr line names an artifact in " + args.shaders + ": " + result.transcript);
}

using Scenario = bw::testing::Scenario<Arguments>;
constexpr std::array kScenarios{
    Scenario{"game_host_runs_one_second", &game_host_runs_one_second},
    Scenario{"game_host_unknown_option_exits_2", &game_host_unknown_option_exits_2},
    Scenario{"game_host_missing_shaders_exits_1", &game_host_missing_shaders_exits_1},
    Scenario{"draws_asset_one_second", &draws_asset_one_second},
    Scenario{"scripted_turn", &scripted_turn},
    Scenario{"stage_line", &stage_line},
};

// The scenarios that take a cache: the PW0 cache, or for stage_line the
// stage cache.
constexpr std::array<std::string_view, 3> kAssetScenarios{"draws_asset_one_second", "scripted_turn",
                                                          "stage_line"};

} // namespace

// The harness has matched argv[1] to a scenario before it calls the parse,
// so the parse reads the scenario's name from it: stage_line takes five
// arguments with a non-empty cache and layer, the asset run and the
// scripted turn exactly four with a non-empty cache, every
// other scenario exactly three. Anything else is a usage error (exit 2 and
// the usage line, harness.hpp).
int main(int argc, char** argv) {
  const std::string_view scenario =
      argc >= 2 ? std::string_view(std::span(argv, static_cast<std::size_t>(argc))[1])
                : std::string_view{};
  return bw::testing::run_scenario(
      argc, argv, kScenarios,
      "<game_host> <metal artifact directory> <output directory>, then for "
      "draws_asset_one_second and scripted_turn only <PW0 cache>, for stage_line <PW0 cache> "
      "<collision layer>",
      [scenario](std::span<char* const> rest, Arguments& out) {
        if (scenario == "stage_line") {
          if (rest.size() != 5U || std::string_view(rest[3]).empty() ||
              std::string_view(rest[4]).empty()) {
            return false;
          }
          out = Arguments{rest[0], rest[1], rest[2], rest[3], rest[4]};
          return true;
        }
        if (std::ranges::find(kAssetScenarios, scenario) != kAssetScenarios.end()) {
          if (rest.size() != 4U || std::string_view(rest[3]).empty()) {
            return false;
          }
          out = Arguments{rest[0], rest[1], rest[2], rest[3], {}};
          return true;
        }
        if (rest.size() != 3U) {
          return false;
        }
        out = Arguments{rest[0], rest[1], rest[2], {}, {}};
        return true;
      });
}

// Unit test: dev_viewer's input script
// (bw/dev_viewer/script.hpp, parse_script), one table scenario over
// every command form and one error row per error name.
#include "bw/dev_viewer/script.hpp"

#include "bw/platform/window/window.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using bw::dev_viewer::ScriptCommand;
using bw::dev_viewer::ScriptCommandKind;
using bw::dev_viewer::ScriptError;
using bw::platform::Key;
using bw::platform::MouseButton;
using bw::platform::PixelPoint;
using bw::testing::require;

ScriptCommand event_of(bw::platform::WindowEvent event) {
  return ScriptCommand{ScriptCommandKind::Event, 0, event, {}};
}

// (script.hpp, contracts 1 and 2, ScriptCommand::line): each form parses
// to its constructor's event, or to the dump's or export's trimmed remainder, with its
// 1-based line, in line order, past a comment,
// a blank line, a tab and a CRLF ending, a button named twice counting once; then each error name,
// with its 1-based line and the word it views in the text.
void parse_table() {
  const std::uint8_t left = bw::platform::mouse_button_bit(MouseButton::Left);
  const std::uint8_t all =
      static_cast<std::uint8_t>(left | bw::platform::mouse_button_bit(MouseButton::Right) |
                                bw::platform::mouse_button_bit(MouseButton::Middle));
  constexpr std::string_view kText = "move 10 20\n"
                                     "move -5 7 left\n"
                                     "move 1 2 left right middle\n"
                                     "move 1 2 left left\n"
                                     "# a comment\n"
                                     "\n"
                                     "button right down 3 4\n"
                                     "button middle up 5 6\n"
                                     "scroll\t-2.5\n"
                                     "key Escape\n"
                                     "key R down\r\n"
                                     "key Left up\n"
                                     "key Up down\n"
                                     "key Down up\n"
                                     "key Equal\n"
                                     "key Minus down\n"
                                     "key LeftBracket up\n"
                                     "key RightBracket\n"
                                     "key W\n"
                                     "key A up\n"
                                     "key S down\n"
                                     "key D\n"
                                     "dump  out dir/f.png \n"
                                     "export some dir\n";
  const std::vector<ScriptCommand> expected{
      event_of(bw::platform::mouse_moved_event(PixelPoint{10, 20}, 0)),
      event_of(bw::platform::mouse_moved_event(PixelPoint{-5, 7}, left)),
      event_of(bw::platform::mouse_moved_event(PixelPoint{1, 2}, all)),
      event_of(bw::platform::mouse_moved_event(PixelPoint{1, 2}, left)),
      event_of(bw::platform::mouse_button_event(MouseButton::Right, true, PixelPoint{3, 4})),
      event_of(bw::platform::mouse_button_event(MouseButton::Middle, false, PixelPoint{5, 6})),
      event_of(bw::platform::scrolled_event(-2.5F)),
      event_of(bw::platform::key_event(Key::Escape, true)),
      event_of(bw::platform::key_event(Key::R, true)),
      event_of(bw::platform::key_event(Key::Left, false)),
      event_of(bw::platform::key_event(Key::Up, true)),
      event_of(bw::platform::key_event(Key::Down, false)),
      event_of(bw::platform::key_event(Key::Equal, true)),
      event_of(bw::platform::key_event(Key::Minus, true)),
      event_of(bw::platform::key_event(Key::LeftBracket, false)),
      event_of(bw::platform::key_event(Key::RightBracket, true)),
      event_of(bw::platform::key_event(Key::W, true)),
      event_of(bw::platform::key_event(Key::A, false)),
      event_of(bw::platform::key_event(Key::S, true)),
      event_of(bw::platform::key_event(Key::D, true)),
      ScriptCommand{ScriptCommandKind::Dump, 0, {}, "out dir/f.png"},
      ScriptCommand{ScriptCommandKind::Export, 0, {}, "some dir"},
  };
  const bw::dev_viewer::ScriptParse parsed = bw::dev_viewer::parse_script(kText);
  require(parsed.ok(), "the forms parse: error " +
                           std::to_string(static_cast<unsigned>(parsed.error)) + " at line " +
                           std::to_string(parsed.line) + " '" + std::string(parsed.word) + "'");
  require(parsed.commands.size() == expected.size(),
          "commands: " + std::to_string(parsed.commands.size()));
  for (std::size_t i = 0; i < expected.size(); ++i) {
    const ScriptCommand& got = parsed.commands[i];
    // The comment and the blank line are lines 5 and 6.
    const std::size_t line = i < 4U ? i + 1U : i + 3U;
    require(got.kind == expected[i].kind && got.event == expected[i].event &&
                got.file == expected[i].file && got.line == line,
            i, "the command is the line's, with its line");
  }

  struct Row {
    std::string_view text;
    ScriptError error;
    std::size_t line;
    std::string_view word;
  };
  constexpr std::array rows{
      Row{"# c\n\nkey R\njump 1", ScriptError::UnknownCommand, 4, "jump"},
      Row{"scroll", ScriptError::ArgumentCount, 1, "scroll"},
      Row{"move 10 2x", ScriptError::InvalidNumber, 1, "2x"},
      Row{"hide -1", ScriptError::InvalidNumber, 1, "-1"},
      Row{"key F6", ScriptError::UnknownKey, 1, "F6"},
      Row{"button left press 1 2", ScriptError::UnknownButton, 1, "press"},
      Row{"dump \t ", ScriptError::EmptyDumpFile, 1, "dump"},
      Row{"play base model.a.motion loop loop", ScriptError::InvalidOption, 1, "loop"},
      Row{"play base model..a", ScriptError::InvalidSource, 1, "model..a"},
      Row{"tick 0", ScriptError::InvalidCount, 1, "0"},
      Row{"export", ScriptError::EmptyExportDirectory, 1, "export"},
  };
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const Row& row = rows[i];
    const bw::dev_viewer::ScriptParse parse = bw::dev_viewer::parse_script(row.text);
    require(parse.error == row.error, i,
            "error " + std::to_string(static_cast<unsigned>(parse.error)));
    require(parse.line == row.line, i, "line " + std::to_string(parse.line));
    const std::less_equal<const char*> at_or_before;
    require(
        parse.word == row.word && at_or_before(row.text.data(), parse.word.data()) &&
            at_or_before(parse.word.data() + parse.word.size(), row.text.data() + row.text.size()),
        i, "the word viewing the text: '" + std::string(parse.word) + "'");
  }
}

// (script.hpp, grammar, contracts 1 and 2): the tick, animation and
// character commands carry their words in the fields ScriptCommand names, a play's
// options in any order and its absent ones at PlayRequest's defaults.
void animation_commands() {
  using bw::dev_viewer::ScriptStart;
  constexpr std::string_view kText = "tick 14\n"
                                     "play base model.pw0.motion.walk\n"
                                     "play upper model.x hold out 0.25 phase 0.5 rate 2 linear "
                                     "blend 0.3 loop\n"
                                     "play face1 model.y layer_phase\n"
                                     "stop upper linear blend 0.5\n"
                                     "rate base 1.5\n"
                                     "coordinate base -45\n"
                                     "aim gun 1 2.5 -3\n"
                                     "aim gun off\n"
                                     "show 3\n"
                                     "hide 0\n"
                                     "gust 0 -1 0 30\n"
                                     "teleport 1 2 3 90\n"
                                     "reset\n"
                                     "turn 90 0.5\n"
                                     "advance 1.5\n";
  const bw::dev_viewer::ScriptParse parsed = bw::dev_viewer::parse_script(kText);
  require(parsed.ok() && parsed.commands.size() == 16U,
          "the forms parse: error " + std::to_string(static_cast<unsigned>(parsed.error)) +
              " at '" + std::string(parsed.word) + "'");
  const std::vector<ScriptCommand>& c = parsed.commands;
  require(c[0].kind == ScriptCommandKind::Tick && c[0].count == 14U, "tick N");
  require(c[1].kind == ScriptCommandKind::Play && c[1].name == "base" &&
              c[1].source == "model.pw0.motion.walk" && !c[1].loop && !c[1].linear && !c[1].hold &&
              c[1].start == ScriptStart::Time && c[1].start_value == 0.0F &&
              c[1].blend_seconds == 0.0F && c[1].value == 1.0F && c[1].blend_out_seconds == 0.0F,
          "a play with no option: the defaults");
  require(c[2].loop && c[2].linear && c[2].hold && c[2].start == ScriptStart::Phase &&
              c[2].start_value == 0.5F && c[2].blend_seconds == 0.3F && c[2].value == 2.0F &&
              c[2].blend_out_seconds == 0.25F,
          "a play's options in any order");
  require(c[3].start == ScriptStart::LayerPhase, "layer_phase");
  require(c[4].kind == ScriptCommandKind::Stop && c[4].name == "upper" && c[4].linear &&
              c[4].blend_seconds == 0.5F,
          "stop LAYER blend S linear");
  require(c[5].kind == ScriptCommandKind::Rate && c[5].value == 1.5F &&
              c[6].kind == ScriptCommandKind::Coordinate && c[6].value == -45.0F,
          "rate and coordinate");
  require(c[7].kind == ScriptCommandKind::Aim && c[7].name == "gun" && c[7].has_point &&
              c[7].vector == std::array<float, 3>{1.0F, 2.5F, -3.0F} && !c[8].has_point,
          "aim X Y Z and aim off");
  require(c[9].kind == ScriptCommandKind::Show && c[9].count == 3U &&
              c[10].kind == ScriptCommandKind::Hide && c[10].count == 0U,
          "show NUMBER and hide NUMBER");
  require(c[11].kind == ScriptCommandKind::Gust &&
              c[11].vector == std::array<float, 3>{0.0F, -1.0F, 0.0F} && c[11].value == 30.0F &&
              c[12].kind == ScriptCommandKind::Teleport &&
              c[12].vector == std::array<float, 3>{1.0F, 2.0F, 3.0F} && c[12].value == 90.0F &&
              c[13].kind == ScriptCommandKind::Reset && c[14].kind == ScriptCommandKind::Turn &&
              c[14].value == 90.0F && c[14].blend_seconds == 0.5F &&
              c[15].kind == ScriptCommandKind::Advance && c[15].value == 1.5F,
          "gust, teleport, reset, turn and advance");
}

using Scenario = bw::testing::Scenario<void>;

constexpr std::array kScenarios{
    Scenario{"parse_table", &parse_table},
    Scenario{"animation_commands", &animation_commands},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

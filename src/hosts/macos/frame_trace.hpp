#ifndef BW_HOSTS_MACOS_FRAME_TRACE_HPP
#define BW_HOSTS_MACOS_FRAME_TRACE_HPP

#include "bw/math/matrix/matrix4.hpp"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

// Responsibility: the pieces of game_host's development trace
// (bw/hosts/game_host_options.hpp, --trace) that need none of the shell's
// state: JSON text of numbers, vectors and row-vector matrices, and the
// synthetic control-point fixture, a two-bone skeleton and a one-root rig
// built in memory, bound and evaluated through the engine's own decode,
// bind and root_frame. The fixture is labelled synthetic: the imported
// preview rigs hold no control points.
//
// Host-private: a source of the game_host target, included by no test.
namespace bw::hosts::trace {

// The shortest decimal of up to nine significant digits that reads back as
// the float; "0" for a zero.
[[nodiscard]] std::string number(float value);
[[nodiscard]] std::string numbers(std::span<const float> values);
// A row-vector 4x4 as four rows.
[[nodiscard]] std::string matrix(const math::Matrix4f& m);

struct ControlFixture {
  // The three points of the root, in the fixture's bind space.
  std::array<float, 9> points{};
  // The root's frame, a 3x3 rotation (rows the frame's x, y and z axes),
  // at the bind pose and with bone 1 turned a quarter about +z.
  std::array<float, 9> bind_frame{};
  std::array<float, 9> turned_frame{};
  // The frame the fixture's own geometry gives at the bind pose: x
  // (0, -1, 0), y (1, 0, 0), z (0, 0, 1).
  std::array<float, 9> expected_bind_frame{};
};

// Empty, with `failure` naming the step, when a decode or a bind refuses
// the fixture.
[[nodiscard]] std::optional<ControlFixture> control_fixture(std::string& failure);

} // namespace bw::hosts::trace

#endif

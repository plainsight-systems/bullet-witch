#ifndef BW_CONTENT_CONVERTER_CONTROL_POINT_READER_HPP
#define BW_CONTENT_CONVERTER_CONTROL_POINT_READER_HPP
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Responsibility: reading a character's control point record (`_CPB`, in
// `controlpoint/controlpoint.cpr`) into the points a rig's chain roots are
// built from (bw/animation/rig_asset.hpp, RigRootRecord).
//
// Framing, little-endian. `_CPB`; a u32 count at word 2; then one u32
// offset per control point from word 3, 0 for an absent one, from the
// record's start. A control point is a u32 point count, a u32 bone count
// n, nine f32 (three points, each x y z, in the character's bind space),
// n u32 skeleton bone positions and n f32 weights.
//
// Contract.
//   read_control_points(payload, out) gives one entry per control point
//   index, `present` clear for an absent one, its points in the engine's
//   space (conversion.hpp, "Space"). Failures, one rule each,
//   with the control point: BadMagic; Truncated; PointCountUnsupported (a
//   point count that is not 3); InfluenceCountInvalid (no bone, or more
//   than three). Bone positions are not checked against a skeleton here;
//   the rig build checks the ones it uses (rig_text.hpp).
//
// Core guidelines read: SL.con.3, C.183, E.27.
namespace bw::content_converter {

struct ControlPointData {
  bool present{};
  std::array<float, 9> points{};
  std::vector<std::uint32_t> bones{};
  std::vector<float> weights{};
};

enum class ControlPointError : std::uint8_t {
  None,
  BadMagic,
  Truncated,
  PointCountUnsupported,
  InfluenceCountInvalid,
};

struct ControlPointFailure {
  ControlPointError error{ControlPointError::None};
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == ControlPointError::None; }
};

[[nodiscard]] ControlPointFailure read_control_points(std::span<const std::byte> payload,
                                                      std::vector<ControlPointData>& out);

} // namespace bw::content_converter

#endif

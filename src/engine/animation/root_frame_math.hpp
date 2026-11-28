#ifndef BW_ANIMATION_ROOT_FRAME_MATH_HPP
#define BW_ANIMATION_ROOT_FRAME_MATH_HPP

#include "bw/animation/controls.hpp"
#include "bw/animation/pose.hpp"

#include <array>
#include <cstdint>
#include <span>

// Responsibility: the one statement of controls.hpp's contract 4, the frame
// a root's three points give under a set of skinning transforms. root_frame
// (controls.cpp) calls it with the pose's transforms; bind_rig
// (bound_rig.cpp) calls it with every transform the identity, which is the
// root's frame at the bind pose (bound_rig.hpp, contract 9b). Private to
// the module; no public header names it.
namespace bw::animation::detail {

// The points' carrier: up to kMaxRootInfluences bones and their weights.
struct RootCarrier {
  std::array<std::uint32_t, kMaxRootInfluences> bones{};
  std::array<float, kMaxRootInfluences> weights{};
  std::uint32_t count{};
};

// Preconditions: every carrier bone is below skinning.size() /
// kTransformFloats; count is at most kMaxRootInfluences.
[[nodiscard]] ChainFrame
carried_frame(const std::array<float, 9>& points, const RootCarrier& carrier,
              std::span<const float> skinning,
              std::span<const float, kTransformFloats> character_to_world) noexcept;

} // namespace bw::animation::detail

#endif

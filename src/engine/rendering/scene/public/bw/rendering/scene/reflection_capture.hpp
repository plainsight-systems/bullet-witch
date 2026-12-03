#ifndef BW_RENDERING_SCENE_REFLECTION_CAPTURE_HPP
#define BW_RENDERING_SCENE_REFLECTION_CAPTURE_HPP

#include "bw/math/vector/vector3.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

// Responsibility: which reflection capture a point takes
// (docs/architecture/lighting.md, "Reflection captures"). A capture is a
// volume, a sphere or an oriented box, in a priority order; the forward
// pass takes the cube of the capture that holds each pixel's own world
// position, and the stage takes the environment set of the capture that
// holds the camera. The shader mirrors this rule per pixel
// (bw/scene/lit_shading.hlsli, bw_capture_at).
//
// Contract.
//   1. A sphere holds a point whose distance from its centre is below its
//      radius; a box holds a point whose offset from its centre, along each
//      of its three unit axes, is at most that axis's half extent in size:
//      the sphere's surface is outside it and the box's faces are inside.
//   2. capture_at(captures, point) is the index of the first capture, in
//      span order (the priority order, highest first), that holds `point`;
//      no value when none holds it, and the caller takes its default.
//   3. Pure: no state, no allocation.
//
// The rule is a capture's influence volume alone: a point a capture holds
// takes all of it, and a point it does not hold takes none of it.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Shaders/Private/ReflectionEnvironmentComposite.ush:38-56,84-131,153-160 (captures applied
// in sorted order under the "under" operator, a point taking a capture only inside its radius,
// `CaptureVectorLength < CaptureRadius`, the first full-weight capture leaving nothing for the
// rest); Engine/Shaders/Private/ReflectionEnvironmentShared.ush:136-165 (a box capture's weight
// from the point's distance to the box, zero inside it, faces included).
// Omitted: the distance fade (a sphere's weight falling from 0.6 of its radius, a box's over
// its transition distance) and the projection of the lookup vector onto the capture's shape.
// The game's capture volumes are hard regions with no transition distance, and its cubes are
// environments sampled along the reflected direction, so a point is inside or outside and the
// cube is looked up along R.
// Omitted: the order by size (Unreal sorts captures smallest first); the order here is the
// content's priority, which the content states.
//
// Read guidance: I.1, F.4 (constexpr-friendly pure function), ES.20.
namespace bw::scene {

enum class CaptureShape : std::uint8_t { Sphere, Box };

struct CaptureVolume {
  CaptureShape shape{CaptureShape::Box};
  math::Vector3f centre{};
  // A box's unit axes, world frame; unused for a sphere.
  std::array<math::Vector3f, 3> axes{};
  // A box's half extents along its axes; a sphere's radius in x.
  math::Vector3f extent{};
};

[[nodiscard]] bool capture_holds(const CaptureVolume& capture,
                                 const math::Vector3f& point) noexcept;

[[nodiscard]] std::optional<std::uint32_t> capture_at(std::span<const CaptureVolume> captures,
                                                      const math::Vector3f& point) noexcept;

} // namespace bw::scene

#endif

// Unit test: which reflection capture a point takes
// (bw/rendering/scene/reflection_capture.hpp). Pure functions over values; no
// device.
#include "bw/rendering/scene/reflection_capture.hpp"

#include "bw/math/vector/vector3.hpp"

#include "bw/testing/harness.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace {

using bw::math::Vector3f;
using bw::scene::CaptureShape;
using bw::scene::CaptureVolume;
using bw::testing::require;

// (reflection_capture.hpp, contracts 1 and 2): a sphere holds a point below
// its radius and not one on its surface; a box, turned 90 degrees about z
// (exact axes, so a face is met exactly), holds a point on a face and not one
// just past it; where two captures
// overlap the earlier in priority order is taken; a point no capture holds
// takes none.
void boundaries_and_priority() {
  const CaptureVolume box{
      CaptureShape::Box,
      Vector3f{10.0F, 0.0F, 0.0F},
      {Vector3f{0.0F, 1.0F, 0.0F}, Vector3f{-1.0F, 0.0F, 0.0F}, Vector3f{0.0F, 0.0F, 1.0F}},
      Vector3f{4.0F, 2.0F, 1.0F}};
  const CaptureVolume sphere{
      CaptureShape::Sphere, Vector3f{10.0F, 0.0F, 0.0F}, {}, Vector3f{3.0F, 0.0F, 0.0F}};
  // A point on the box's +x face: centre + 4 along the turned x axis.
  const Vector3f on_face{10.0F, 4.0F, 0.0F};
  const Vector3f past_face{10.0F, 4.001F, 0.0F};
  const std::array<CaptureVolume, 2> sphere_first{sphere, box};
  const std::array<CaptureVolume, 2> box_first{box, sphere};
  struct Row {
    const char* name;
    std::array<CaptureVolume, 2> captures;
    Vector3f point;
    std::optional<std::uint32_t> expected;
  };
  const std::array<Row, 6> rows{{
      {"inside the sphere, sphere first", sphere_first, Vector3f{12.9F, 0.0F, 0.0F}, 0U},
      // On the sphere's surface: outside it, inside the box behind it.
      {"on the sphere's surface", sphere_first, Vector3f{10.0F, 3.0F, 0.0F}, 1U},
      {"on the box's face", sphere_first, on_face, 1U},
      {"just past the box's face", sphere_first, past_face, std::nullopt},
      // Inside both: the first in priority order.
      {"overlap, box first", box_first, Vector3f{10.5F, 0.0F, 0.0F}, 0U},
      {"held by none", box_first, Vector3f{-5.0F, 0.0F, 0.0F}, std::nullopt},
  }};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    require(bw::scene::capture_at(rows[i].captures, rows[i].point) == rows[i].expected, i,
            rows[i].name);
  }
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"boundaries_and_priority", &boundaries_and_priority},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

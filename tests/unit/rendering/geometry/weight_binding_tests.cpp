// Unit test: bw/rendering/geometry/weight_binding.hpp, contracts 1 and 2,
// and skinned_instances.hpp, contract 8, the box of a draw bound whole to
// one bone. No device.
#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/rendering/geometry/skinned_instances.hpp"
#include "bw/rendering/geometry/weight_binding.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <string_view>

namespace {

namespace geometry = bw::geometry;
using bw::testing::require;

bool near(float a, float b) { return std::fabs(a - b) <= 1e-5F; }

// (skinned_instances.hpp, contract 8): the box of the eight corners under
// the bone, which for a turn of 45 degrees is wider than the box of the
// turned minimum and maximum; an empty box stays empty.
void bone_bound_box() {
  const float c = std::sqrt(0.5F);
  // 45 degrees about z, then (10, 0, 0).
  const std::array<float, geometry::kBoneTransformFloats> bone{c,    -c,   0.0F, 10.0F, c,    c,
                                                               0.0F, 0.0F, 0.0F, 0.0F,  1.0F, 0.0F};
  const geometry::Bounds box{{-1.0F, -2.0F, -3.0F}, {1.0F, 2.0F, 3.0F}};
  const geometry::Bounds placed = geometry::bone_bound_box(box, bone);
  const float reach = 3.0F * c;
  require(near(placed.min[0], 10.0F - reach) && near(placed.max[0], 10.0F + reach) &&
              near(placed.min[1], -reach) && near(placed.max[1], reach) &&
              near(placed.min[2], -3.0F) && near(placed.max[2], 3.0F),
          "the box of the eight corners under the bone");
  const geometry::Bounds empty{{1.0F, 0.0F, 0.0F}, {-1.0F, 0.0F, 0.0F}};
  const geometry::Bounds still = geometry::bone_bound_box(empty, bone);
  require(still.min[0] > still.max[0], "an empty box stays empty");
}

// (weight_binding.hpp, contracts 1 and 2): each row binds the targets
// {a, b} to the tracks {b, a, a} with the values given, max weight 5, and
// compares with the binding of a = 0.001, b = 0 (b inactive); 0.001 is a
// float whose spacing is finer than the threshold.
void binding() {
  constexpr float kAt = geometry::kShapeActiveThreshold;
  constexpr float kA = 0.001F;
  const std::array<std::string_view, 2> targets{"a", "b"};
  const std::array<std::string_view, 3> names{"b", "a", "a"};
  const std::array<float, 3> before_values{0.0F, kA, 9.0F};
  const geometry::ShapeWeights before =
      geometry::bind_shape_weights(targets, names, before_values, 5.0F);
  struct Row {
    std::array<float, 3> values;
    std::array<float, 2> weights;
    std::uint32_t active;
    bool differs;
  };
  const std::array<Row, 5> rows{{
      // The first track of a's name gives its weight; a weight at the
      // threshold is inactive.
      {{kAt, kA, 9.0F}, {kA, 0.0F}, 1U, false},
      {{3.0F * kAt, kA, 9.0F}, {kA, 3.0F * kAt}, 3U, true},
      // The clamp to the maximum, both signs.
      {{-7.0F, 7.0F, 0.0F}, {5.0F, -5.0F}, 3U, true},
      // A change under the threshold is no change; one at it is.
      {{0.0F, kA + (0.5F * kAt), 0.0F}, {kA + (0.5F * kAt), 0.0F}, 1U, false},
      {{0.0F, kA + (2.0F * kAt), 0.0F}, {kA + (2.0F * kAt), 0.0F}, 1U, true},
  }};
  for (std::size_t r = 0; r < rows.size(); ++r) {
    const geometry::ShapeWeights got =
        geometry::bind_shape_weights(targets, names, rows[r].values, 5.0F);
    require(got.active == rows[r].active && got.weights[0] == rows[r].weights[0] &&
                got.weights[1] == rows[r].weights[1],
            r, "the bound weights and active bits");
    require(geometry::shape_weights_differ(got, before) == rows[r].differs, r,
            "differ against the earlier binding");
  }
}

constexpr std::array<bw::testing::Scenario<void>, 2> kScenarios{
    {{"bone_bound_box", bone_bound_box}, {"binding", binding}}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

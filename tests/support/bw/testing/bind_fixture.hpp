#ifndef BW_TESTS_SUPPORT_BW_TESTING_BIND_FIXTURE_HPP
#define BW_TESTS_SUPPORT_BW_TESTING_BIND_FIXTURE_HPP
// The inverse bind matrix of a bone bound at a model-space transform, as
// a skeleton record stores it (bw/animation/skeleton_asset.hpp,
// BoneRecord::inverse_bind: three rows of four, translation in the fourth
// column), for the synthetic skeletons of the animation and converter
// tests. Computed in double from the transform's rotation, translation and
// per-axis scale.
#include "bw/animation/skeleton_asset.hpp"

#include <array>
#include <cstddef>

namespace bw::testing {

inline std::array<float, bw::animation::kInverseBindFloats>
inverse_bind_of(const bw::animation::BoneTransformRecord& bind) {
  const double x = bind.rotation[0];
  const double y = bind.rotation[1];
  const double z = bind.rotation[2];
  const double w = bind.rotation[3];
  // The rotation's matrix, row-major, then each column scaled.
  const std::array<std::array<double, 3>, 3> r{{
      {1.0 - (2.0 * ((y * y) + (z * z))), 2.0 * ((x * y) - (z * w)), 2.0 * ((x * z) + (y * w))},
      {2.0 * ((x * y) + (z * w)), 1.0 - (2.0 * ((x * x) + (z * z))), 2.0 * ((y * z) - (x * w))},
      {2.0 * ((x * z) - (y * w)), 2.0 * ((y * z) + (x * w)), 1.0 - (2.0 * ((x * x) + (y * y)))},
  }};
  // The inverse of R * S is S^-1 * R^T; its translation -(S^-1 R^T) t.
  std::array<float, bw::animation::kInverseBindFloats> out{};
  for (std::size_t row = 0; row < 3; ++row) {
    const double inverse_scale = 1.0 / static_cast<double>(bind.scale[row]);
    double translation = 0.0;
    for (std::size_t column = 0; column < 3; ++column) {
      const double m = r[column][row] * inverse_scale;
      out[(row * 4) + column] = static_cast<float>(m);
      translation -= m * static_cast<double>(bind.translation[column]);
    }
    out[(row * 4) + 3] = static_cast<float>(translation);
  }
  return out;
}

} // namespace bw::testing

#endif

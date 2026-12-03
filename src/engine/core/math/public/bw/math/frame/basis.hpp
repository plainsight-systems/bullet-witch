#ifndef BW_MATH_FRAME_BASIS_HPP
#define BW_MATH_FRAME_BASIS_HPP

#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"

#include <array>
#include <cstdint>

// Responsibility: the engine's one world frame, and the change of a value
// stated in another basis into it.
//
// Frame. Every world, object, skeleton, model, collision, control and
// published render coordinate is in metres on left-handed axes: +x
// forward, +y right, +z up. The arithmetic of a cross product and of a
// quaternion product is the same in every frame (vector3.hpp,
// quaternion.hpp); this frame fixes what the axes mean. As numbers
// forward x right = up, and a rotation by a positive angle about +z
// (Quaternion4::from_axis_angle) turns +x toward +y: a turn to the right
// seen from above. A device's y, a texture coordinate's v and clip
// space's y are not world axes and are stated where they are used.
//
// Contract.
//   1. forward_axis(), right_axis() and up_axis() are (1, 0, 0),
//      (0, 1, 0) and (0, 0, 1).
//   2. An AxisBasis says where the components of a value stated in another
//      basis land: engine component i is sign[i] times source component
//      from[i]. It is valid() when `from` is a permutation of 0, 1, 2 and
//      every sign is +1 or -1. determinant(b) is the determinant of that
//      matrix C, the product of the signs times the permutation's parity,
//      +1 or -1. Every function below has valid() as its precondition.
//   3. to_engine_point(b, v) is C v: a position, or a polar direction such
//      as a normal or a tangent. to_engine_axial(b, v) is determinant(b)
//      C v: an axial vector such as an angular velocity, a torque or a
//      quaternion's vector part. to_engine_scale(b, s) is a per-axis scale
//      with its components moved and no sign: engine component i is
//      s[from[i]].
//   4. to_engine_rotation(b, q) is the same rotation stated in the engine
//      basis, C R C^-1: its x, y, z are to_engine_axial of q's and its w is
//      q's. Converting commutes with rotating: to_engine_point(b,
//      q.rotate(v)) equals to_engine_rotation(b, q).rotate(to_engine_point(b,
//      v)) within rounding, and it commutes with the product of two
//      rotations.
//   5. to_engine_matrix(b, m) is C M C^-1 for a transform in this library's
//      row-vector convention (matrix4.hpp): element [i][j] of its upper 3x3
//      is sign[i] * sign[j] * m[from[i]][from[j]], element [3][j] is
//      sign[j] * m[3][from[j]], element [i][3] is sign[i] * m[from[i]][3],
//      and [3][3] is m[3][3]. The same rule changes a transform written
//      in the column-vector convention (it is the transpose), and the
//      change of an inverse is the inverse of the change, so a skeleton's
//      rest transforms and its inverse binds stay each other's inverse.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Plugins/Enterprise/GLTFExporter/Source/GLTFExporter/Private/Utilities/
//      GLTFCoreUtilities.cpp:11-25 (one basis change for positions and scales), 134-145 (a
//      rotation's vector part negated as handedness changes), 164-176 (a transform's rotation,
//      translation and scale each changed by the same basis)
//
// Read guidance: F.20 (values in, values out), Con.5 (a basis is a plain
// constant), GEN.6 (the arithmetic is visible here).
namespace bw::math {

template <typename T> [[nodiscard]] Vector3<T> forward_axis() { return Vector3<T>{1, 0, 0}; }
template <typename T> [[nodiscard]] Vector3<T> right_axis() { return Vector3<T>{0, 1, 0}; }
template <typename T> [[nodiscard]] Vector3<T> up_axis() { return Vector3<T>{0, 0, 1}; }

struct AxisBasis {
  std::array<std::uint8_t, 3> from{0, 1, 2};
  std::array<std::int8_t, 3> sign{1, 1, 1};
};

[[nodiscard]] constexpr bool valid(const AxisBasis& basis) noexcept {
  const bool permutation = basis.from[0] < 3U && basis.from[1] < 3U && basis.from[2] < 3U &&
                           basis.from[0] != basis.from[1] && basis.from[0] != basis.from[2] &&
                           basis.from[1] != basis.from[2];
  const bool signs = (basis.sign[0] == 1 || basis.sign[0] == -1) &&
                     (basis.sign[1] == 1 || basis.sign[1] == -1) &&
                     (basis.sign[2] == 1 || basis.sign[2] == -1);
  return permutation && signs;
}

// The parity of a permutation of three is +1 for a rotation of 0, 1, 2
// (from[0] then from[1] then from[2] in cyclic order) and -1 for a swap.
[[nodiscard]] constexpr int determinant(const AxisBasis& basis) noexcept {
  const bool cyclic = (basis.from[0] + 1U) % 3U == basis.from[1];
  return (cyclic ? 1 : -1) * basis.sign[0] * basis.sign[1] * basis.sign[2];
}

template <typename T>
[[nodiscard]] Vector3<T> to_engine_point(const AxisBasis& basis, const Vector3<T>& v) {
  const std::array<T, 3> in{v.x, v.y, v.z};
  return Vector3<T>{static_cast<T>(basis.sign[0]) * in.at(basis.from[0]),
                    static_cast<T>(basis.sign[1]) * in.at(basis.from[1]),
                    static_cast<T>(basis.sign[2]) * in.at(basis.from[2])};
}

template <typename T>
[[nodiscard]] Vector3<T> to_engine_axial(const AxisBasis& basis, const Vector3<T>& v) {
  return to_engine_point(basis, v) * determinant(basis);
}

template <typename T>
[[nodiscard]] Vector3<T> to_engine_scale(const AxisBasis& basis, const Vector3<T>& s) {
  const std::array<T, 3> in{s.x, s.y, s.z};
  return Vector3<T>{in.at(basis.from[0]), in.at(basis.from[1]), in.at(basis.from[2])};
}

template <typename T>
[[nodiscard]] Quaternion4<T> to_engine_rotation(const AxisBasis& basis, const Quaternion4<T>& q) {
  const Vector3<T> axis = to_engine_axial(basis, Vector3<T>{q.x, q.y, q.z});
  return Quaternion4<T>{axis.x, axis.y, axis.z, q.w};
}

template <typename T>
[[nodiscard]] Matrix4<T> to_engine_matrix(const AxisBasis& basis, const Matrix4<T>& m) {
  typename Matrix4<T>::Rows rows{};
  for (std::size_t i = 0; i < 3U; ++i) {
    const auto si = static_cast<T>(basis.sign.at(i));
    for (std::size_t j = 0; j < 3U; ++j) {
      rows.at(i).at(j) =
          si * static_cast<T>(basis.sign.at(j)) * m.m.at(basis.from.at(i)).at(basis.from.at(j));
    }
    rows.at(i).at(3) = si * m.m.at(basis.from.at(i)).at(3);
    rows.at(3).at(i) = si * m.m.at(3).at(basis.from.at(i));
  }
  rows.at(3).at(3) = m.m.at(3).at(3);
  return Matrix4<T>{rows};
}

} // namespace bw::math

#endif // BW_MATH_FRAME_BASIS_HPP

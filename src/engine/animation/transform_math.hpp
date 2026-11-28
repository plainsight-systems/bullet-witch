#ifndef BW_ANIMATION_TRANSFORM_MATH_HPP
#define BW_ANIMATION_TRANSFORM_MATH_HPP

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

// Responsibility: the float arithmetic pose.cpp, sampling.cpp, player.cpp
// and controls.cpp share. Private to the module; no public header names it.
//
// Rotations are unit quaternions x y z w under the Hamilton product: a * b
// applies b first, then a. A model-space transform is twelve floats, three
// rows of four (pose.hpp): row r holds the r-th row of the three-by-three
// part in its first three floats and the r-th translation component in its
// fourth.
namespace bw::animation::math {

using Quat = std::array<float, 4>;
using Vec3 = std::array<float, 3>;
using Rows = std::array<float, 12>;

inline constexpr Quat kIdentityQuat{0.0F, 0.0F, 0.0F, 1.0F};

[[nodiscard]] inline Quat multiply(const Quat& a, const Quat& b) noexcept {
  return Quat{a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
              a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
              a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
              a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}

[[nodiscard]] inline Quat conjugate(const Quat& q) noexcept {
  return Quat{-q[0], -q[1], -q[2], q[3]};
}

[[nodiscard]] inline float dot(const Quat& a, const Quat& b) noexcept {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

// A zero quaternion stays zero; no caller passes one but a sum of
// opposite rotations, which the hemisphere rule rules out.
[[nodiscard]] inline Quat normalize(const Quat& q) noexcept {
  const float length = std::sqrt(dot(q, q));
  if (length == 0.0F) {
    return q;
  }
  return Quat{q[0] / length, q[1] / length, q[2] / length, q[3] / length};
}

[[nodiscard]] inline Quat negate(const Quat& q) noexcept {
  return Quat{-q[0], -q[1], -q[2], -q[3]};
}

// v rotated by unit q: q * (v, 0) * conj(q).
[[nodiscard]] inline Vec3 rotate(const Quat& q, const Vec3& v) noexcept {
  const Vec3 u{q[0], q[1], q[2]};
  const float s = q[3];
  const Vec3 t{2.0F * (u[1] * v[2] - u[2] * v[1]), 2.0F * (u[2] * v[0] - u[0] * v[2]),
               2.0F * (u[0] * v[1] - u[1] * v[0])};
  return Vec3{v[0] + s * t[0] + (u[1] * t[2] - u[2] * t[1]),
              v[1] + s * t[1] + (u[2] * t[0] - u[0] * t[2]),
              v[2] + s * t[2] + (u[0] * t[1] - u[1] * t[0])};
}

// From a toward b along the shorter arc by s, normalized: b's sign flipped
// when dot(a, b) is negative; the weights sin((1 - s) theta) / sin(theta)
// and sin(s theta) / sin(theta) with cos(theta) = |dot(a, b)|, and (1 - s,
// s) when |dot(a, b)| is at least `max_cosine` (sampling.hpp, contract 1).
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
[[nodiscard]] inline Quat arc_blend(const Quat& a, const Quat& b, float s,
                                    float max_cosine) noexcept {
  float cosine = dot(a, b);
  Quat end = b;
  if (cosine < 0.0F) {
    end = negate(b);
    cosine = -cosine;
  }
  float wa = 1.0F - s;
  float wb = s;
  if (cosine < max_cosine) {
    const float theta = std::acos(cosine);
    const float sine = std::sin(theta);
    wa = std::sin((1.0F - s) * theta) / sine;
    wb = std::sin(s * theta) / sine;
  }
  return normalize(Quat{wa * a[0] + wb * end[0], wa * a[1] + wb * end[1], wa * a[2] + wb * end[2],
                        wa * a[3] + wb * end[3]});
}

// The rows of rotation q times diag(scale), with translation t.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
[[nodiscard]] inline Rows rows_of(const Quat& q, const Vec3& t, const Vec3& scale) noexcept {
  const float x = q[0];
  const float y = q[1];
  const float z = q[2];
  const float w = q[3];
  const std::array<float, 9> r{
      1.0F - 2.0F * (y * y + z * z), 2.0F * (x * y - w * z),        2.0F * (x * z + w * y),
      2.0F * (x * y + w * z),        1.0F - 2.0F * (x * x + z * z), 2.0F * (y * z - w * x),
      2.0F * (x * z - w * y),        2.0F * (y * z + w * x),        1.0F - 2.0F * (x * x + y * y)};
  Rows out{};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t column = 0; column < 3; ++column) {
      out[row * 4 + column] = r[row * 3 + column] * scale[column];
    }
    out[row * 4 + 3] = t[row];
  }
  return out;
}

// a after b: the transform that applies b and then a.
[[nodiscard]] inline Rows compose(std::span<const float, 12> a,
                                  std::span<const float, 12> b) noexcept {
  Rows out{};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t column = 0; column < 4; ++column) {
      float value = a[row * 4 + 0] * b[column] + a[row * 4 + 1] * b[4 + column] +
                    a[row * 4 + 2] * b[8 + column];
      if (column == 3) {
        value += a[row * 4 + 3];
      }
      out[row * 4 + column] = value;
    }
  }
  return out;
}

// The inverse of an affine transform; false when its three-by-three has a
// zero determinant.
[[nodiscard]] inline bool invert(std::span<const float, 12> m, Rows& out) noexcept {
  const float a = m[0];
  const float b = m[1];
  const float c = m[2];
  const float d = m[4];
  const float e = m[5];
  const float f = m[6];
  const float g = m[8];
  const float h = m[9];
  const float i = m[10];
  const float co0 = e * i - f * h;
  const float co1 = f * g - d * i;
  const float co2 = d * h - e * g;
  const float determinant = a * co0 + b * co1 + c * co2;
  if (determinant == 0.0F) {
    return false;
  }
  const float s = 1.0F / determinant;
  const std::array<float, 9> inverse{co0 * s, (c * h - b * i) * s, (b * f - c * e) * s,
                                     co1 * s, (a * i - c * g) * s, (c * d - a * f) * s,
                                     co2 * s, (b * g - a * h) * s, (a * e - b * d) * s};
  const Vec3 t{m[3], m[7], m[11]};
  for (std::size_t row = 0; row < 3; ++row) {
    out[row * 4 + 0] = inverse[row * 3 + 0];
    out[row * 4 + 1] = inverse[row * 3 + 1];
    out[row * 4 + 2] = inverse[row * 3 + 2];
    out[row * 4 + 3] =
        -(inverse[row * 3 + 0] * t[0] + inverse[row * 3 + 1] * t[1] + inverse[row * 3 + 2] * t[2]);
  }
  return true;
}

// ---- vectors -------------------------------------------------------------

[[nodiscard]] inline Vec3 add(const Vec3& a, const Vec3& b) noexcept {
  return Vec3{a[0] + b[0], a[1] + b[1], a[2] + b[2]};
}

[[nodiscard]] inline Vec3 sub(const Vec3& a, const Vec3& b) noexcept {
  return Vec3{a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

[[nodiscard]] inline Vec3 scale(const Vec3& a, float s) noexcept {
  return Vec3{a[0] * s, a[1] * s, a[2] * s};
}

[[nodiscard]] inline float dot3(const Vec3& a, const Vec3& b) noexcept {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

[[nodiscard]] inline Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
  return Vec3{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

[[nodiscard]] inline float length(const Vec3& a) noexcept { return std::sqrt(dot3(a, a)); }

// A zero vector stays zero.
[[nodiscard]] inline Vec3 normalize3(const Vec3& a) noexcept {
  const float l = length(a);
  return l > 0.0F ? scale(a, 1.0F / l) : a;
}

// The point p under the transform's rows.
[[nodiscard]] inline Vec3 transform_point(std::span<const float, 12> m, const Vec3& p) noexcept {
  return Vec3{m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3],
              m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
              m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11]};
}

// The direction v under the transform's three-by-three part.
[[nodiscard]] inline Vec3 transform_direction(std::span<const float, 12> m,
                                              const Vec3& v) noexcept {
  return Vec3{m[0] * v[0] + m[1] * v[1] + m[2] * v[2], m[4] * v[0] + m[5] * v[1] + m[6] * v[2],
              m[8] * v[0] + m[9] * v[1] + m[10] * v[2]};
}

// The rotation whose matrix has the unit columns x, y and z.
[[nodiscard]] inline Quat from_axes(const Vec3& x, const Vec3& y, const Vec3& z) noexcept {
  const float trace = x[0] + y[1] + z[2];
  Quat q{};
  if (trace > 0.0F) {
    const float s = std::sqrt(trace + 1.0F) * 2.0F;
    q = Quat{(y[2] - z[1]) / s, (z[0] - x[2]) / s, (x[1] - y[0]) / s, 0.25F * s};
  } else if (x[0] > y[1] && x[0] > z[2]) {
    const float s = std::sqrt(1.0F + x[0] - y[1] - z[2]) * 2.0F;
    q = Quat{0.25F * s, (y[0] + x[1]) / s, (z[0] + x[2]) / s, (y[2] - z[1]) / s};
  } else if (y[1] > z[2]) {
    const float s = std::sqrt(1.0F + y[1] - x[0] - z[2]) * 2.0F;
    q = Quat{(y[0] + x[1]) / s, 0.25F * s, (z[1] + y[2]) / s, (z[0] - x[2]) / s};
  } else {
    const float s = std::sqrt(1.0F + z[2] - x[0] - y[1]) * 2.0F;
    q = Quat{(z[0] + x[2]) / s, (z[1] + y[2]) / s, 0.25F * s, (x[1] - y[0]) / s};
  }
  return normalize(q);
}

// The rotation of a transform's three-by-three part, its columns
// normalized (a transform of rotation and positive scale).
[[nodiscard]] inline Quat rotation_of(std::span<const float, 12> m) noexcept {
  return from_axes(normalize3(Vec3{m[0], m[4], m[8]}), normalize3(Vec3{m[1], m[5], m[9]}),
                   normalize3(Vec3{m[2], m[6], m[10]}));
}

// The shortest rotation carrying unit a onto unit b. Opposite vectors turn
// by pi about cross(a, e), e the coordinate axis on which a has its
// smallest absolute component, the first among equals.
[[nodiscard]] inline Quat shortest_rotation(const Vec3& a, const Vec3& b) noexcept {
  const float w = 1.0F + dot3(a, b);
  if (w > 1e-6F) {
    const Vec3 c = cross(a, b);
    return normalize(Quat{c[0], c[1], c[2], w});
  }
  const std::array<float, 3> magnitude{std::abs(a[0]), std::abs(a[1]), std::abs(a[2])};
  std::size_t smallest = 0;
  for (std::size_t k = 1; k < 3; ++k) {
    if (magnitude[k] < magnitude[smallest]) {
      smallest = k;
    }
  }
  Vec3 e{};
  e[smallest] = 1.0F;
  const Vec3 axis = normalize3(cross(a, e));
  return Quat{axis[0], axis[1], axis[2], 0.0F};
}

// An IEEE 754 half-float's value.
[[nodiscard]] inline float half_to_float(std::uint16_t bits) noexcept {
  const std::uint32_t sign = (bits >> 15U) & 1U;
  const std::uint32_t exponent = (bits >> 10U) & 0x1FU;
  const std::uint32_t mantissa = bits & 0x3FFU;
  float value = 0.0F;
  if (exponent == 0U) {
    value = std::ldexp(static_cast<float>(mantissa), -24);
  } else if (exponent == 31U) {
    value = mantissa == 0U ? INFINITY : NAN;
  } else {
    value = std::ldexp(static_cast<float>(mantissa | 0x400U), static_cast<int>(exponent) - 25);
  }
  return sign != 0U ? -value : value;
}

} // namespace bw::animation::math

#endif

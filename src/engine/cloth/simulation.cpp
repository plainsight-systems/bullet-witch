#include "bw/cloth/simulation.hpp"

#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <unordered_map>
#include <vector>

// Responsibility: the out-of-line part of bw/cloth/simulation.hpp: the
// state's construction and the step, each numbered step of the header in
// its order. The steps cite their sources in the header beside each one.
//
// Readings of the header that the code encodes:
//   Working values. The step's per-particle values live in the state's
//   working vectors: `animated` and `animated_normals` from step 1,
//   `acceleration` for step 5, `predicted` (P) from step 4 to step 8, the
//   buckled marks from step 6 and the bodies' transforms from step 4. At
//   step 9 `acceleration` sums each particle's triangle normals. `out` is
//   written at step 9 alone.
//   Space. The stored positions and transforms are in the simulation space
//   of the last step. Step 2 first moves them to this step's origin (a
//   translation by the old origin less the new), then applies the carry.
//   The carry turns about the reference bone's position at the last step:
//   x -> t_prev + c (.) (t_now - t_prev) + R_f (x -
//   t_prev), R_f the rotation of axis and angle the bone's rotation since
//   the last step, its angle in [0, pi], times (1 - angular_velocity_scale),
//   and c, per world axis a, 1 - linear_velocity_scale[a] * (slope * noise +
//   offset).
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//   ChaosClothingSimulationSolver.cpp:1169-1179, 1313-1320 (the delta about
//   the old reference transform)
//   Damping 0 (allowed by cloth_asset.hpp, rule 10) makes step 5's D the
//   limit of its formula, dt.
//   The friction of 7f takes the body's movement at P after the push: P
//   less the place the body's previous transform gives the body-space
//   point now at P.
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/
//   PBDSoftBodyCollisionConstraint.cpp:57-71 (the collider's velocity at P)
//   Undefined directions (step 7) move nothing: an edge of length 0 (7a),
//   an area spring whose d is 0 or whose weights sum to 0 (7c), a bending
//   element with a cross product or an edge of length 0 (7b, and is not
//   buckled), a particle on a body's segment (7f), a tangential move of
//   length 0 (7f); a triangle of area 0 at X adds no normal (9).
namespace bw::cloth {

namespace {

using Vec3 = std::array<float, 3>;
using Transform = std::array<float, kTransformFloats>;
constexpr float kPi = std::numbers::pi_v<float>;
// Step 7b's guards, in this step's metres and kilograms. The source's floor
// is 1e-8 in its own units, centimetres and kilograms (its particle mass is
// an area in cm^2 times a density converted to kg/cm^2, so its inverse
// mass is 1/kg, as here). A wing's cross-product length is an area: 1e-8
// cm^2 = 1e-8 * (1e-2 m)^2 = 1e-12 m^2. sum(w |G|^2) has w in 1/kg and G,
// the angle's gradient, in 1/length: 1e-8 / (kg cm^2) = 1e-8 * 1e4 / (kg
// m^2) = 1e-4 / (kg m^2).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/PBDBendingConstraintsBase.h:255-261,
// 300-305, 312-327
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/ChaosClothingSimulationSolver.cpp:1094-1109,
// 1409-1437
// The source's two normalizes, zero below a squared length of 1e-8 in its
// units: the shared edge's, a length squared, 1e-8 cm^2 = 1e-12 m^2; the
// angle's normals', a cross product (an area) squared, 1e-8 cm^4 = 1e-8 *
// (1e-2 m)^4 = 1e-16 m^4.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/PBDBendingConstraintsBase.h:264-274,
// 312
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Core/Public/Math/Vector.h:2058-2072
constexpr float kBendingWingFloor = 1e-12F;
constexpr float kBendingDenominatorFloor = 1e-4F;
constexpr float kBendingEdgeSquaredFloor = 1e-12F;
constexpr float kBendingNormalSquaredFloor = 1e-16F;
// Step 7g: the source's 1e-4 cm falloff floor and 1e-8 cm friction floor
// in metres, and its depth window of ten heights.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/PBDKinematicTriangleMeshCollisions.cpp:28-30,
// 381-383, 438
constexpr float kBodyFalloffFloor = 1e-6F;
constexpr float kBodyFrictionFloor = 1e-10F;
constexpr float kBodyDepthWindow = 10.0F;
// Step 6's box padding, metres: far above the rounding of a closest-point
// distance at the collider's coordinates (a few metres in single
// precision, about 1e-6), so the box never turns away a triangle the
// distance test would find.
constexpr float kContactBoundsPadding = 1e-4F;
constexpr float kInfinity = std::numeric_limits<float>::infinity();

Vec3 add(const Vec3& a, const Vec3& b) noexcept { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3 sub(const Vec3& a, const Vec3& b) noexcept { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 mul(const Vec3& a, float s) noexcept { return {a[0] * s, a[1] * s, a[2] * s}; }
float dot(const Vec3& a, const Vec3& b) noexcept {
  return (a[0] * b[0]) + (a[1] * b[1]) + (a[2] * b[2]);
}
Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
  return {(a[1] * b[2]) - (a[2] * b[1]), (a[2] * b[0]) - (a[0] * b[2]),
          (a[0] * b[1]) - (a[1] * b[0])};
}
float length(const Vec3& a) noexcept { return std::sqrt(dot(a, a)); }

Vec3 apply_point(const Transform& m, const Vec3& p) noexcept {
  return {(m[0] * p[0]) + (m[1] * p[1]) + (m[2] * p[2]) + m[3],
          (m[4] * p[0]) + (m[5] * p[1]) + (m[6] * p[2]) + m[7],
          (m[8] * p[0]) + (m[9] * p[1]) + (m[10] * p[2]) + m[11]};
}
Vec3 apply_direction(const Transform& m, const Vec3& d) noexcept {
  return {(m[0] * d[0]) + (m[1] * d[1]) + (m[2] * d[2]),
          (m[4] * d[0]) + (m[5] * d[1]) + (m[6] * d[2]),
          (m[8] * d[0]) + (m[9] * d[1]) + (m[10] * d[2])};
}
Vec3 translation(const Transform& m) noexcept { return {m[3], m[7], m[11]}; }
void set_translation(Transform& m, const Vec3& t) noexcept {
  m[3] = t[0];
  m[7] = t[1];
  m[11] = t[2];
}
// a then b: the transform b * a.
Transform then(const Transform& a, const Transform& b) noexcept {
  Transform r{};
  for (std::size_t row = 0; row < 3U; ++row) {
    for (std::size_t col = 0; col < 4U; ++col) {
      float v = col == 3U ? b[(row * 4U) + 3U] : 0.0F;
      for (std::size_t k = 0; k < 3U; ++k) {
        v += b[(row * 4U) + k] * a[(k * 4U) + col];
      }
      r[(row * 4U) + col] = v;
    }
  }
  return r;
}
// The inverse of an affine transform whose 3x3 part is invertible.
Transform inverse(const Transform& m) noexcept {
  const float a = m[0];
  const float b = m[1];
  const float c = m[2];
  const float d = m[4];
  const float e = m[5];
  const float f = m[6];
  const float g = m[8];
  const float h = m[9];
  const float i = m[10];
  const float co0 = (e * i) - (f * h);
  const float co1 = (f * g) - (d * i);
  const float co2 = (d * h) - (e * g);
  const float inv_det = 1.0F / ((a * co0) + (b * co1) + (c * co2));
  Transform r{co0 * inv_det, ((c * h) - (b * i)) * inv_det, ((b * f) - (c * e)) * inv_det, 0.0F,
              co1 * inv_det, ((a * i) - (c * g)) * inv_det, ((c * d) - (a * f)) * inv_det, 0.0F,
              co2 * inv_det, ((b * g) - (a * h)) * inv_det, ((a * e) - (b * d)) * inv_det, 0.0F};
  set_translation(r, mul(apply_direction(r, translation(m)), -1.0F));
  return r;
}
Transform bone_transform(std::span<const float> transforms, std::uint32_t bone) noexcept {
  Transform r{};
  std::copy_n(transforms.begin() + (static_cast<std::ptrdiff_t>(bone) * kTransformFloats),
              kTransformFloats, r.begin());
  return r;
}
// The rotation of `angle` radians about the unit `axis`, no translation.
Transform rotation(const Vec3& axis, float angle) noexcept {
  const float c = std::cos(angle);
  const float s = std::sin(angle);
  const float t = 1.0F - c;
  const auto [x, y, z] = axis;
  return {(t * x * x) + c,       (t * x * y) - (s * z), (t * x * z) + (s * y), 0.0F,
          (t * x * y) + (s * z), (t * y * y) + c,       (t * y * z) - (s * x), 0.0F,
          (t * x * z) - (s * y), (t * y * z) + (s * x), (t * z * z) + c,       0.0F};
}
// The axis times the angle, the angle in [0, pi], of a rotation's 3x3 part.
Vec3 axis_angle(const Transform& m) noexcept {
  const float trace = m[0] + m[5] + m[10];
  std::array<float, 4> q{}; // x, y, z, w
  if (trace > 0.0F) {
    const float s = std::sqrt(trace + 1.0F) * 2.0F;
    q = {(m[9] - m[6]) / s, (m[2] - m[8]) / s, (m[4] - m[1]) / s, 0.25F * s};
  } else if (m[0] > m[5] && m[0] > m[10]) {
    const float s = std::sqrt(1.0F + m[0] - m[5] - m[10]) * 2.0F;
    q = {0.25F * s, (m[1] + m[4]) / s, (m[2] + m[8]) / s, (m[9] - m[6]) / s};
  } else if (m[5] > m[10]) {
    const float s = std::sqrt(1.0F + m[5] - m[0] - m[10]) * 2.0F;
    q = {(m[1] + m[4]) / s, 0.25F * s, (m[6] + m[9]) / s, (m[2] - m[8]) / s};
  } else {
    const float s = std::sqrt(1.0F + m[10] - m[0] - m[5]) * 2.0F;
    q = {(m[2] + m[8]) / s, (m[6] + m[9]) / s, 0.25F * s, (m[4] - m[1]) / s};
  }
  if (q[3] < 0.0F) {
    q = {-q[0], -q[1], -q[2], -q[3]};
  }
  const Vec3 v{q[0], q[1], q[2]};
  const float sine = length(v);
  if (!(sine > 0.0F)) {
    return {};
  }
  return mul(v, 2.0F * std::atan2(sine, q[3]) / sine);
}

// v / |v|, or 0 when |v|^2 is below `floor`.
Vec3 safe_normal(const Vec3& v, float floor) noexcept {
  const float squared = dot(v, v);
  return squared < floor ? Vec3{} : mul(v, 1.0F / std::sqrt(squared));
}

// Contract 7b's angle phi, read by the rest angle (1c), the buckled mark
// (step 6) and the correction: the normals and the edge normalized with
// the source's squared-length floors: a wing below its floor gives c and s
// of magnitude 0, an edge below its floor s of magnitude 0; the angle is
// then 0 or of magnitude pi, by the signs atan2 reads, zeros' signs
// included.
float hinge_angle(const std::array<Vec3, 4>& p) noexcept {
  const Vec3 n1 = safe_normal(cross(sub(p[0], p[2]), sub(p[1], p[2])), kBendingNormalSquaredFloor);
  const Vec3 n2 = safe_normal(cross(sub(p[1], p[3]), sub(p[0], p[3])), kBendingNormalSquaredFloor);
  const Vec3 e = safe_normal(sub(p[1], p[0]), kBendingEdgeSquaredFloor);
  const float c = std::clamp(dot(n1, n2), -1.0F, 1.0F);
  const float s = std::clamp(dot(cross(n2, n1), e), -1.0F, 1.0F);
  return std::atan2(s, c);
}

// Contract 7b's gradients G1 to G4, built apart from the angle as the
// source builds them: each wing's normal and its term divided by l1 or l2
// only when that length is above kBendingWingFloor and 0 otherwise, which
// zeroes every gradient (c and s are then 0); the edge normalized with the
// edge floor.
std::array<Vec3, 4> hinge_gradients(const std::array<Vec3, 4>& p) noexcept {
  const auto divide = [](const Vec3& v, float d) {
    return d > kBendingWingFloor ? mul(v, 1.0F / d) : Vec3{};
  };
  const Vec3 e = safe_normal(sub(p[1], p[0]), kBendingEdgeSquaredFloor);
  const Vec3 c1 = cross(sub(p[0], p[2]), sub(p[1], p[2]));
  const Vec3 c2 = cross(sub(p[1], p[3]), sub(p[0], p[3]));
  const float l1 = length(c1);
  const float l2 = length(c2);
  const Vec3 n1 = divide(c1, l1);
  const Vec3 n2 = divide(c2, l2);
  const float c = std::clamp(dot(n1, n2), -1.0F, 1.0F);
  const float s = std::clamp(dot(cross(n2, n1), e), -1.0F, 1.0F);
  const Vec3 g1 = divide(sub(mul(cross(e, n2), c), mul(n2, s)), l1);
  const Vec3 g2 = divide(sub(mul(cross(n1, e), c), mul(n1, s)), l2);
  const Vec3 d13 = cross(sub(p[1], p[2]), g1);
  const Vec3 d23 = cross(g1, sub(p[0], p[2]));
  const Vec3 d24 = cross(sub(p[0], p[3]), g2);
  const Vec3 d14 = cross(g2, sub(p[1], p[3]));
  return {add(d13, d14), add(d23, d24), mul(add(d13, d23), -1.0F), mul(add(d14, d24), -1.0F)};
}

// Contract 7c's b for corners (p1, p2, p3).
float foot(const Vec3& p1, const Vec3& p2, const Vec3& p3) noexcept {
  const Vec3 edge = sub(p3, p2);
  const float squared = dot(edge, edge);
  if (!(squared > 0.0F)) {
    return 0.0F;
  }
  return std::clamp(dot(edge, sub(p3, p1)) / squared, 0.0F, 1.0F);
}
Vec3 foot_offset(const Vec3& p1, const Vec3& p2, const Vec3& p3, float b) noexcept {
  return sub(p1, add(p3, mul(sub(p2, p3), b)));
}

// The closest point of triangle ABC to P and its barycentrics over A, B,
// C, by the triangle's Voronoi regions.
struct Closest {
  Vec3 point{};
  std::array<float, 3> barycentrics{};
};
Closest closest_on_triangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c) noexcept {
  const auto at = [&](float u, float v, float w) {
    return Closest{add(add(mul(a, u), mul(b, v)), mul(c, w)), {u, v, w}};
  };
  const Vec3 ab = sub(b, a);
  const Vec3 ac = sub(c, a);
  const Vec3 ap = sub(p, a);
  const float d1 = dot(ab, ap);
  const float d2 = dot(ac, ap);
  if (d1 <= 0.0F && d2 <= 0.0F) {
    return at(1.0F, 0.0F, 0.0F);
  }
  const Vec3 bp = sub(p, b);
  const float d3 = dot(ab, bp);
  const float d4 = dot(ac, bp);
  if (d3 >= 0.0F && d4 <= d3) {
    return at(0.0F, 1.0F, 0.0F);
  }
  const float vc = (d1 * d4) - (d3 * d2);
  if (vc <= 0.0F && d1 >= 0.0F && d3 <= 0.0F) {
    const float v = d1 / (d1 - d3);
    return at(1.0F - v, v, 0.0F);
  }
  const Vec3 cp = sub(p, c);
  const float d5 = dot(ab, cp);
  const float d6 = dot(ac, cp);
  if (d6 >= 0.0F && d5 <= d6) {
    return at(0.0F, 0.0F, 1.0F);
  }
  const float vb = (d5 * d2) - (d1 * d6);
  if (vb <= 0.0F && d2 >= 0.0F && d6 <= 0.0F) {
    const float w = d2 / (d2 - d6);
    return at(1.0F - w, 0.0F, w);
  }
  const float va = (d3 * d6) - (d5 * d4);
  if (va <= 0.0F && (d4 - d3) >= 0.0F && (d5 - d6) >= 0.0F) {
    const float w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
    return at(0.0F, 1.0F - w, w);
  }
  const float sum = va + vb + vc;
  if (!(sum != 0.0F)) {
    return at(1.0F, 0.0F, 0.0F);
  }
  const float v = vb / sum;
  const float w = vc / sum;
  return at(1.0F - v - w, v, w);
}

// The values one step reads, fixed for the step.
struct Frame {
  const ClothAssetView& asset;
  const BodiesAssetView& bodies;
  const ClothStepInput& input;
  const ClothConstantsRecord& constants;
  float dt{};
  // The origin of this step's simulation space.
  Vec3 origin{};
};

// A bone's transform this step in the simulation space.
Transform simulation_transform(const Frame& f, std::uint32_t bone) noexcept {
  Transform t = then(bone_transform(f.input.bone_model, bone), f.input.model_to_world);
  set_translation(t, sub(translation(t), f.origin));
  return t;
}

// Step 1's animated position and normal of particle i, into the state.
void compute_animated(ClothState& state, const Frame& f, std::uint32_t i) noexcept {
  const ClothParticleRecord p = f.asset.particle(i);
  Vec3 position{};
  Vec3 normal{};
  for (std::uint32_t s = 0; s < kMaxParticleInfluences; ++s) {
    if (!(p.weights[s] > 0.0F)) {
      continue;
    }
    const Transform skin = bone_transform(f.input.skinning, p.bones[s]);
    position = add(position, mul(apply_point(skin, p.bind_position), p.weights[s]));
    normal = add(normal, mul(apply_direction(skin, p.bind_normal), p.weights[s]));
  }
  state.animated[i] = sub(apply_point(f.input.model_to_world, position), f.origin);
  normal = apply_direction(f.input.model_to_world, normal);
  const float n = length(normal);
  state.animated_normals[i] =
      n > 0.0F ? mul(normal, 1.0F / n) : apply_direction(f.input.model_to_world, p.bind_normal);
}

// Step 1's position of collider vertex v, into the state.
void compute_collider(ClothState& state, const Frame& f, std::uint32_t v) noexcept {
  const ColliderVertexRecord r = f.bodies.collider_vertex(v);
  Vec3 position{};
  for (std::uint32_t s = 0; s < kMaxColliderInfluences; ++s) {
    if (!(r.weights[s] > 0.0F)) {
      continue;
    }
    const Transform skin = bone_transform(f.input.skinning, r.bones[s]);
    position = add(position, mul(apply_point(skin, r.bind_position), r.weights[s]));
  }
  state.collider_positions[v] = sub(apply_point(f.input.model_to_world, position), f.origin);
}

// The reference bone in step 5: its position r and its whole rotation
// since the last step over dt, w.
struct Spin {
  Vec3 r{};
  Vec3 w{};
};

// Step 2: the move to this step's origin, then the carry. Returns w of
// step 5.
Vec3 carry(ClothState& state, const Frame& f, const Transform& reference) noexcept {
  const Vec3 shift = sub(state.origin, f.origin);
  for (Vec3& x : state.positions) {
    x = add(x, shift);
  }
  for (Vec3& x : state.previous_animated) {
    x = add(x, shift);
  }
  for (Vec3& x : state.previous_collider) {
    x = add(x, shift);
  }
  for (Transform& t : state.previous_bodies) {
    set_translation(t, add(translation(t), shift));
  }
  Transform previous = state.previous_reference;
  set_translation(previous, add(translation(previous), shift));

  Transform previous_rotation = previous;
  set_translation(previous_rotation, {});
  Transform transpose{};
  for (std::size_t r = 0; r < 3U; ++r) {
    for (std::size_t c = 0; c < 3U; ++c) {
      transpose[(r * 4U) + c] = previous_rotation[(c * 4U) + r];
    }
  }
  Transform now_rotation = reference;
  set_translation(now_rotation, {});
  const Vec3 whole = axis_angle(then(transpose, now_rotation));
  const float angle = length(whole);
  const ClothConstantsRecord& c = f.constants;
  Transform carried =
      angle > 0.0F ? rotation(mul(whole, 1.0F / angle), angle * (1.0F - c.angular_velocity_scale))
                   : Transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  const Vec3 pivot = translation(previous);
  const float share =
      (c.linear_velocity_noise_slope * f.input.noise) + c.linear_velocity_noise_offset;
  const Vec3 travel = sub(translation(reference), pivot);
  Vec3 moved{};
  for (std::size_t a = 0; a < 3U; ++a) {
    moved[a] = pivot[a] + (travel[a] * (1.0F - (c.linear_velocity_scale[a] * share)));
  }
  set_translation(carried, sub(moved, apply_direction(carried, pivot)));
  for (Vec3& x : state.positions) {
    x = apply_point(carried, x);
  }
  for (Vec3& v : state.velocities) {
    v = apply_direction(carried, v);
  }
  for (Vec3& x : state.previous_animated) {
    x = apply_point(carried, x);
  }
  for (Vec3& x : state.previous_collider) {
    x = apply_point(carried, x);
  }
  for (Transform& t : state.previous_bodies) {
    t = then(t, carried);
  }
  return mul(whole, 1.0F / f.dt);
}

// Step 4 and step 5: P for every particle in `predicted`.
void predict(ClothState& state, const Frame& f, const Spin& spin) noexcept {
  const ClothConstantsRecord& c = f.constants;
  const std::uint32_t count = f.asset.particle_count();
  for (std::uint32_t j = 0; j < f.bodies.body_count(); ++j) {
    state.bodies[j] = simulation_transform(f, f.bodies.body(j).bone);
  }
  for (std::size_t v = 0; v < state.collider_positions.size(); ++v) {
    state.collider_velocities[v] =
        mul(sub(state.collider_positions[v], state.previous_collider[v]), 1.0F / f.dt);
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    if (state.inverse_mass[i] == 0.0F) {
      state.velocities[i] = mul(sub(state.animated[i], state.previous_animated[i]), 1.0F / f.dt);
      state.predicted[i] = state.animated[i];
    } else {
      const Vec3 r = sub(state.positions[i], spin.r);
      state.acceleration[i] = sub(c.gravity, cross(spin.w, cross(spin.w, r)));
    }
  }
  const Vec3 wind = add(f.input.wind, c.wind);
  for (std::uint32_t t = 0; t < f.asset.triangle_count(); ++t) {
    const auto corners = f.asset.triangle(t).particles;
    if (state.inverse_mass[corners[0]] == 0.0F && state.inverse_mass[corners[1]] == 0.0F &&
        state.inverse_mass[corners[2]] == 0.0F) {
      continue;
    }
    const Vec3& x0 = state.positions[corners[0]];
    const Vec3 big_n =
        cross(sub(state.positions[corners[2]], x0), sub(state.positions[corners[1]], x0));
    const float twice_area = length(big_n);
    if (!(twice_area > 0.0F)) {
      continue;
    }
    const Vec3 n = mul(big_n, 1.0F / twice_area);
    const Vec3 mean = mul(add(add(state.velocities[corners[0]], state.velocities[corners[1]]),
                              state.velocities[corners[2]]),
                          1.0F / 3.0F);
    const Vec3 v = sub(wind, mean);
    const float vn = dot(v, n);
    const float scale = (c.air_density / 4.0F) * twice_area;
    const Vec3 force =
        vn >= 0.0F ? mul(add(mul(v, (c.drag - c.lift) * vn), mul(n, c.lift * dot(v, v))), scale)
                   : mul(sub(mul(v, (c.lift - c.drag) * vn), mul(n, c.lift * dot(v, v))), scale);
    for (const std::uint32_t k : corners) {
      if (state.inverse_mass[k] > 0.0F) {
        state.acceleration[k] = add(state.acceleration[k], mul(force, state.inverse_mass[k]));
      }
    }
  }
  const float log_keep = std::log1p(-c.damping);
  const float keep = std::exp(60.0F * f.dt * log_keep);
  const float integrated = log_keep == 0.0F ? f.dt : (keep - 1.0F) / (60.0F * log_keep);
  for (std::uint32_t i = 0; i < count; ++i) {
    if (state.inverse_mass[i] == 0.0F) {
      continue;
    }
    state.velocities[i] = add(state.velocities[i], mul(state.acceleration[i], f.dt));
    state.predicted[i] = add(state.positions[i], mul(state.velocities[i], integrated));
    state.velocities[i] = mul(state.velocities[i], keep);
  }
}

// Contract 7's k for a rule of stiffness value v.
float pbd_stiffness(float value, float exponent) noexcept {
  const float f = (std::pow(1000.0F, value) - 1.0F) / 999.0F;
  return 1.0F - std::pow(1.0F - f, exponent);
}

// Step 6: the buckled marks from X, then the tethers, once, on P.
void mark_and_tether(ClothState& state, const Frame& f) noexcept {
  const ClothConstantsRecord& c = f.constants;
  for (std::size_t e = 0; e < state.bending.size(); ++e) {
    const ClothBendingElement& b = state.bending[e];
    const float at_x =
        hinge_angle({state.positions[b.particles[0]], state.positions[b.particles[1]],
                     state.positions[b.particles[2]], state.positions[b.particles[3]]});
    const bool buckled = kPi - std::fabs(at_x) < c.buckling_ratio * (kPi - std::fabs(b.rest_angle));
    state.buckled[e] = buckled ? 1U : 0U;
  }
  const float k = pbd_stiffness(c.tether_stiffness, f.dt * 120.0F);
  for (std::uint32_t i = 0; i < f.asset.particle_count(); ++i) {
    if (state.inverse_mass[i] == 0.0F) {
      continue;
    }
    const ClothTetherRecord tether = f.asset.tether(i);
    for (std::uint32_t s = 0; s < kMaxTethers; ++s) {
      if (tether.particles[s] == kNoTether) {
        continue;
      }
      const Vec3 p = state.predicted[i];
      const Vec3 d = sub(p, state.predicted[tether.particles[s]]);
      const float distance = length(d);
      const float limit = tether.lengths[s] * c.tether_scale;
      if (distance > limit) {
        state.predicted[i] = sub(p, mul(d, k * (distance - limit) / distance));
      }
    }
  }
}

struct Stiffness {
  float edge{};
  float bending{};
  float buckling{};
  float area{};
};

void solve_edges(ClothState& state, float k) noexcept {
  std::vector<Vec3>& p = state.predicted;
  for (const ClothEdge& e : state.edges) {
    const float w1 = state.inverse_mass[e.first];
    const float w2 = state.inverse_mass[e.second];
    const Vec3 d = sub(p[e.first], p[e.second]);
    const float distance = length(d);
    if (!(distance > 0.0F)) {
      continue;
    }
    const Vec3 delta = mul(d, k * (distance - e.rest_length) / distance / (w1 + w2));
    p[e.first] = sub(p[e.first], mul(delta, w1));
    p[e.second] = add(p[e.second], mul(delta, w2));
  }
}

void solve_bending(ClothState& state, const Stiffness& k) noexcept {
  for (std::size_t e = 0; e < state.bending.size(); ++e) {
    const ClothBendingElement& b = state.bending[e];
    std::array<Vec3, 4> p{};
    for (std::size_t j = 0; j < 4U; ++j) {
      p[j] = state.predicted[b.particles[j]];
    }
    // 7b's guards: the gradients' wing floor, and a sum at or below
    // kBendingDenominatorFloor gives no scale.
    const std::array<Vec3, 4> gradient = hinge_gradients(p);
    float sum = 0.0F;
    for (std::size_t j = 0; j < 4U; ++j) {
      sum += state.inverse_mass[b.particles[j]] * dot(gradient[j], gradient[j]);
    }
    if (!(sum > kBendingDenominatorFloor)) {
      continue;
    }
    const float stiffness = state.buckled[e] != 0U ? k.buckling : k.bending;
    const float s =
        std::clamp(stiffness * (hinge_angle(p) - b.rest_angle), -kPi / 4.0F, kPi / 4.0F) / sum;
    for (std::size_t j = 0; j < 4U; ++j) {
      state.predicted[b.particles[j]] =
          sub(p[j], mul(gradient[j], s * state.inverse_mass[b.particles[j]]));
    }
  }
}

void solve_area(ClothState& state, float k) noexcept {
  std::vector<Vec3>& p = state.predicted;
  for (const ClothAreaSpring& a : state.area) {
    const auto [i1, i2, i3] = a.particles;
    const float w1 = state.inverse_mass[i1];
    const float w2 = state.inverse_mass[i2];
    const float w3 = state.inverse_mass[i3];
    // Step 7: with corners 2 and 3 at one place, 7c's b is not defined and
    // the spring moves nothing.
    const Vec3 edge = sub(p[i3], p[i2]);
    if (!(dot(edge, edge) > 0.0F)) {
      continue;
    }
    const float b = foot(p[i1], p[i2], p[i3]);
    const Vec3 d = foot_offset(p[i1], p[i2], p[i3], b);
    const float distance = length(d);
    const float weights = (w3 * (1.0F - b)) + (w2 * b) + w1;
    if (!(distance > 0.0F) || !(weights > 0.0F)) {
      continue;
    }
    const Vec3 delta = mul(d, k * (distance - a.rest_length) / distance / weights);
    const float m = 2.0F / (std::max(b, 1.0F - b) + 1.0F);
    p[i1] = sub(p[i1], mul(delta, m * w1));
    p[i2] = add(p[i2], mul(delta, m * w2 * b));
    p[i3] = add(p[i3], mul(delta, m * w3 * (1.0F - b)));
  }
}

// 7d and 7e.
void solve_limits(ClothState& state, const Frame& f) noexcept {
  for (std::uint32_t i = 0; i < f.asset.particle_count(); ++i) {
    if (state.inverse_mass[i] == 0.0F) {
      continue;
    }
    const ClothParticleRecord record = f.asset.particle(i);
    const Vec3& animated = state.animated[i];
    Vec3 p = state.predicted[i];
    const Vec3 away = sub(p, animated);
    const float distance = length(away);
    if (distance > record.max_distance) {
      p = add(animated, mul(away, record.max_distance / distance));
    }
    if (record.backstop_radius > 0.0F) {
      const Vec3& normal = state.animated_normals[i];
      const float r = record.backstop_radius;
      const Vec3 centre = sub(animated, mul(normal, r + record.backstop_distance));
      const Vec3 from = sub(p, centre);
      const float d = length(from);
      if (!(d > 0.0F)) {
        p = sub(animated, mul(normal, record.backstop_distance));
      } else if (d < r) {
        p = add(centre, mul(from, r / d));
      }
    }
    state.predicted[i] = p;
  }
}

// 7f. A particle's corrections read only its own P and X, so taking the
// bodies in the outer loop gives each particle the bodies in table order,
// as the header's particle-major order does, with each body's transforms
// made once.
void solve_collision(ClothState& state, const Frame& f) noexcept {
  const ClothConstantsRecord& c = f.constants;
  for (std::uint32_t j = 0; j < f.bodies.body_count(); ++j) {
    const BodyRecord body = f.bodies.body(j);
    const Transform& now = state.bodies[j];
    // Body space now, then the body's previous transform: a point at P
    // goes where the body's previous place held it.
    const Transform back = then(inverse(now), state.previous_bodies[j]);
    const Vec3 half = mul(body.axis, body.length / 2.0F);
    const Vec3 q0 = apply_point(now, sub(body.centre, half));
    const Vec3 q1 = apply_point(now, add(body.centre, half));
    const Vec3 segment = sub(q1, q0);
    const float squared = dot(segment, segment);
    for (std::uint32_t i = 0; i < f.asset.particle_count(); ++i) {
      if (state.inverse_mass[i] == 0.0F) {
        continue;
      }
      Vec3 p = state.predicted[i];
      const float t =
          squared > 0.0F ? std::clamp(dot(sub(p, q0), segment) / squared, 0.0F, 1.0F) : 0.0F;
      const Vec3 away = sub(p, add(q0, mul(segment, t)));
      const float distance = length(away);
      if (!(distance > 0.0F)) {
        continue;
      }
      const float penetration = c.collision_thickness - (distance - body.radius);
      if (!(penetration > 0.0F)) {
        continue;
      }
      const Vec3 n = mul(away, 1.0F / distance);
      p = add(p, mul(n, penetration));
      const Vec3 before = apply_point(back, p);
      const Vec3 relative = sub(sub(p, state.positions[i]), sub(p, before));
      const Vec3 tangent = sub(relative, mul(n, dot(relative, n)));
      const float tangent_length = length(tangent);
      if (tangent_length > 0.0F) {
        p = sub(p,
                mul(tangent, std::min(penetration * c.friction, tangent_length) / tangent_length));
      }
      state.predicted[i] = p;
    }
  }
}

// The corners of collider triangle t in the state's collider positions.
std::array<Vec3, 3> collider_corners(const ClothState& state, const BodiesAssetView& bodies,
                                     std::uint32_t t) noexcept {
  const ColliderTriangleRecord r = bodies.collider_triangle(t);
  return {state.collider_positions[r.vertices[0]], state.collider_positions[r.vertices[1]],
          state.collider_positions[r.vertices[2]]};
}

// Step 6's body contacts, before the buckled marks. No sort, no
// allocation: the nearest kMaxBodyContacts are kept by insertion as the
// triangles are walked in index order, so of equal distances the lower
// index stays ahead; the memory is merged the same way by age.
void find_contacts(ClothState& state, const Frame& f) noexcept {
  const std::uint32_t triangles = f.bodies.collider_triangle_count();
  // Each triangle's box this step, grown by the largest search radius of a
  // dynamic particle and the padding: a particle outside it lies farther
  // than its own radius from the triangle by more than the distance's
  // rounding, so the test below would not find the triangle for it.
  float grow = 0.0F;
  for (std::uint32_t i = 0; i < f.asset.particle_count(); ++i) {
    if (state.inverse_mass[i] > 0.0F) {
      grow = std::max(grow, 1.5F * f.asset.particle(i).collision_thickness);
    }
  }
  grow += kContactBoundsPadding;
  for (std::uint32_t t = 0; t < triangles; ++t) {
    const auto [a, b, c] = collider_corners(state, f.bodies, t);
    std::array<float, 6>& box = state.collider_bounds[t];
    // A triangle collapsed at this step's positions gets a box no point
    // lies in, so no particle finds it.
    if (!(length(cross(sub(b, a), sub(c, a))) > 0.0F)) {
      box = {kInfinity, kInfinity, kInfinity, -kInfinity, -kInfinity, -kInfinity};
      continue;
    }
    for (std::size_t k = 0; k < 3U; ++k) {
      box[k] = std::min({a[k], b[k], c[k]}) - grow;
      box[k + 3U] = std::max({a[k], b[k], c[k]}) + grow;
    }
  }
  for (std::uint32_t i = 0; i < f.asset.particle_count(); ++i) {
    if (state.inverse_mass[i] == 0.0F) {
      continue;
    }
    ClothBodyContacts& m = state.body_contacts[i];
    // Age the memory and forget what is older than the limit.
    std::uint32_t kept = 0;
    for (std::uint32_t k = 0; k < m.remembered; ++k) {
      const float age = m.ages[k] + f.dt;
      if (age > kBodyContactMaxSeconds) {
        continue;
      }
      m.triangles[kept] = m.triangles[k];
      m.ages[kept] = age;
      ++kept;
    }
    m.remembered = kept;
    m.active = 0;
    if (triangles == 0U) {
      continue;
    }
    const float reach = 1.5F * f.asset.particle(i).collision_thickness;
    const Vec3& x = state.positions[i];
    std::array<std::uint32_t, kMaxBodyContacts> found{};
    std::array<float, kMaxBodyContacts> distance{};
    std::uint32_t count = 0;
    for (std::uint32_t t = 0; t < triangles; ++t) {
      const std::array<float, 6>& box = state.collider_bounds[t];
      if (x[0] < box[0] || x[1] < box[1] || x[2] < box[2] || x[0] > box[3] || x[1] > box[4] ||
          x[2] > box[5]) {
        continue;
      }
      const auto [a, b, c] = collider_corners(state, f.bodies, t);
      const float d = length(sub(x, closest_on_triangle(x, a, b, c).point));
      if (!(d <= reach)) {
        continue;
      }
      std::uint32_t at = count;
      while (at > 0U && distance[at - 1U] > d) {
        --at;
      }
      if (at >= kMaxBodyContacts) {
        continue;
      }
      const std::uint32_t last = std::min(count, kMaxBodyContacts - 1U);
      for (std::uint32_t k = last; k > at; --k) {
        found[k] = found[k - 1U];
        distance[k] = distance[k - 1U];
      }
      found[at] = t;
      distance[at] = d;
      count = std::min(count + 1U, kMaxBodyContacts);
    }
    if (count == 0U) {
      continue;
    }
    // The memory and the found triangles new to it, youngest first, ties to
    // the lower triangle index; the first kMaxBodyContacts are kept.
    std::array<std::uint32_t, std::size_t{2} * kMaxBodyContacts> merged{};
    std::array<float, std::size_t{2} * kMaxBodyContacts> ages{};
    std::uint32_t total = 0;
    const auto insert = [&](std::uint32_t triangle, float age) {
      std::uint32_t at = total;
      while (at > 0U &&
             (ages[at - 1U] > age || (ages[at - 1U] == age && merged[at - 1U] > triangle))) {
        --at;
      }
      for (std::uint32_t k = total; k > at; --k) {
        merged[k] = merged[k - 1U];
        ages[k] = ages[k - 1U];
      }
      merged[at] = triangle;
      ages[at] = age;
      ++total;
    };
    for (std::uint32_t k = 0; k < m.remembered; ++k) {
      insert(m.triangles[k], m.ages[k]);
    }
    for (std::uint32_t k = 0; k < count; ++k) {
      bool held = false;
      for (std::uint32_t r = 0; r < m.remembered; ++r) {
        held = held || m.triangles[r] == found[k];
      }
      if (!held) {
        insert(found[k], 0.0F);
      }
    }
    m.remembered = std::min(total, kMaxBodyContacts);
    for (std::uint32_t k = 0; k < m.remembered; ++k) {
      m.triangles[k] = merged[k];
      m.ages[k] = ages[k];
    }
    m.active = m.remembered;
  }
}

// Step 7g.
void solve_body_surface(ClothState& state, const Frame& f) noexcept {
  const ClothConstantsRecord& c = f.constants;
  for (std::uint32_t i = 0; i < f.asset.particle_count(); ++i) {
    const ClothBodyContacts& m = state.body_contacts[i];
    if (state.inverse_mass[i] == 0.0F || m.active == 0U) {
      continue;
    }
    const float h = f.asset.particle(i).collision_thickness;
    const float falloff = 1.0F / std::max(h, kBodyFalloffFloor);
    Vec3& p = state.predicted[i];
    for (std::uint32_t k = 0; k < m.active; ++k) {
      const ColliderTriangleRecord r = f.bodies.collider_triangle(m.triangles[k]);
      const Vec3& a = state.collider_positions[r.vertices[0]];
      const Vec3& b = state.collider_positions[r.vertices[1]];
      const Vec3& cc = state.collider_positions[r.vertices[2]];
      const Vec3 face = cross(sub(b, a), sub(cc, a));
      const float face_length = length(face);
      // A triangle collapsed at this step's positions has no normal: no
      // response, push or friction.
      if (!(face_length > 0.0F)) {
        continue;
      }
      const Vec3 n = mul(face, 1.0F / face_length);
      const Closest closest = closest_on_triangle(p, a, b, cc);
      const Vec3 d = sub(p, closest.point);
      const float normal = dot(d, n);
      if (normal >= h || normal < -kBodyDepthWindow * h) {
        continue;
      }
      const float across = length(sub(d, mul(n, normal)));
      const float weight = 1.0F - (across * falloff);
      if (!(weight > 0.0F)) {
        continue;
      }
      const float delta = h - normal;
      p = add(p, mul(n, weight * delta));
      if (c.friction > 0.0F) {
        const auto& u = closest.barycentrics;
        const Vec3 velocity = add(add(mul(state.collider_velocities[r.vertices[0]], u[0]),
                                      mul(state.collider_velocities[r.vertices[1]], u[1])),
                                  mul(state.collider_velocities[r.vertices[2]], u[2]));
        const Vec3 moved = sub(sub(p, state.positions[i]), mul(velocity, f.dt));
        const Vec3 tangent = sub(moved, mul(n, dot(moved, n)));
        const float tangent_length = length(tangent);
        if (!(tangent_length < kBodyFrictionFloor)) {
          p = sub(p, mul(tangent, std::min(delta * c.friction, tangent_length) / tangent_length));
        }
      }
    }
  }
}

// Step 9. `acceleration` sums the triangle normals.
void write_output(ClothState& state, const Frame& f, std::span<float> out) noexcept {
  const std::uint32_t count = f.asset.particle_count();
  std::fill(state.acceleration.begin(), state.acceleration.end(), Vec3{});
  for (std::uint32_t t = 0; t < f.asset.triangle_count(); ++t) {
    const auto corners = f.asset.triangle(t).particles;
    const Vec3& x0 = state.positions[corners[0]];
    const Vec3 n =
        cross(sub(state.positions[corners[1]], x0), sub(state.positions[corners[2]], x0));
    const float l = length(n);
    if (!(l > 0.0F)) {
      continue;
    }
    for (const std::uint32_t k : corners) {
      state.acceleration[k] = add(state.acceleration[k], mul(n, 1.0F / l));
    }
  }
  const Transform to_model = inverse(f.input.model_to_world);
  for (std::uint32_t i = 0; i < count; ++i) {
    const Vec3& sum = state.acceleration[i];
    const float l = length(sum);
    const Vec3 normal = l > 0.0F ? mul(sum, 1.0F / l) : state.animated_normals[i];
    const Vec3 position = apply_point(to_model, add(state.positions[i], f.origin));
    const Vec3 model_normal = apply_direction(to_model, normal);
    const std::size_t at = static_cast<std::size_t>(i) * kParticleOutputFloats;
    std::copy_n(position.begin(), 3, out.begin() + static_cast<std::ptrdiff_t>(at));
    std::copy_n(model_normal.begin(), 3, out.begin() + static_cast<std::ptrdiff_t>(at + 3U));
  }
}

std::uint64_t edge_key(std::uint32_t a, std::uint32_t b) noexcept {
  return (static_cast<std::uint64_t>(std::min(a, b)) << 32U) | std::max(a, b);
}

} // namespace

ClothState make_cloth_state(const ClothAssetView& asset, const BodiesAssetView& bodies) {
  const std::uint32_t count = asset.particle_count();
  const ClothConstantsRecord& c = asset.constants();
  ClothState state;
  std::vector<Vec3> bind(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    bind[i] = asset.particle(i).bind_position;
  }
  // 1a.
  std::vector<float> mass(count, 0.0F);
  for (std::uint32_t t = 0; t < asset.triangle_count(); ++t) {
    const auto p = asset.triangle(t).particles;
    const float area =
        0.5F * length(cross(sub(bind[p[1]], bind[p[0]]), sub(bind[p[2]], bind[p[0]])));
    for (const std::uint32_t k : p) {
      mass[k] += area / 3.0F * c.density;
    }
  }
  state.inverse_mass.resize(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    state.inverse_mass[i] = is_kinematic(asset.particle(i).max_distance)
                                ? 0.0F
                                : 1.0F / std::max(mass[i], c.min_particle_mass);
  }
  // 1b and 1c: each edge at its first appearance, in the first triangle's
  // winding, its third corner there and in the second triangle.
  struct Appearance {
    std::uint32_t e0{};
    std::uint32_t e1{};
    std::uint32_t a{};
    std::uint32_t b{};
    bool shared{};
  };
  std::vector<Appearance> appearances;
  std::unordered_map<std::uint64_t, std::size_t> seen;
  for (std::uint32_t t = 0; t < asset.triangle_count(); ++t) {
    const auto p = asset.triangle(t).particles;
    for (std::size_t k = 0; k < 3U; ++k) {
      const std::uint32_t e0 = p[k];
      const std::uint32_t e1 = p[(k + 1U) % 3U];
      const std::uint32_t third = p[(k + 2U) % 3U];
      const auto [it, inserted] = seen.try_emplace(edge_key(e0, e1), appearances.size());
      if (inserted) {
        appearances.push_back({e0, e1, third, 0, false});
      } else if (!appearances[it->second].shared) {
        appearances[it->second].b = third;
        appearances[it->second].shared = true;
      }
    }
  }
  for (const Appearance& e : appearances) {
    if (state.inverse_mass[e.e0] > 0.0F || state.inverse_mass[e.e1] > 0.0F) {
      const std::uint32_t lo = std::min(e.e0, e.e1);
      const std::uint32_t hi = std::max(e.e0, e.e1);
      state.edges.push_back({lo, hi, length(sub(bind[lo], bind[hi]))});
    }
  }
  // 1c: an element whose only dynamic particle is an end of its hinge is
  // dropped.
  for (const Appearance& e : appearances) {
    if (!e.shared) {
      continue;
    }
    const auto dynamic = [&](std::uint32_t i) { return state.inverse_mass[i] > 0.0F; };
    const bool hinge_end_only = !dynamic(e.a) && !dynamic(e.b) && (dynamic(e.e0) != dynamic(e.e1));
    if (hinge_end_only) {
      continue;
    }
    state.bending.push_back(
        {{e.e0, e.e1, e.a, e.b}, hinge_angle({bind[e.e0], bind[e.e1], bind[e.a], bind[e.b]})});
  }
  // 1d.
  for (std::uint32_t t = 0; t < asset.triangle_count(); ++t) {
    const auto p = asset.triangle(t).particles;
    std::size_t best = 0;
    float best_gap = 2.0F;
    for (std::size_t k = 0; k < 3U; ++k) {
      const float gap =
          std::fabs(foot(bind[p[k]], bind[p[(k + 1U) % 3U]], bind[p[(k + 2U) % 3U]]) - 0.5F);
      if (gap < best_gap) {
        best_gap = gap;
        best = k;
      }
    }
    const std::array<std::uint32_t, 3> r{p[best], p[(best + 1U) % 3U], p[(best + 2U) % 3U]};
    const float b = foot(bind[r[0]], bind[r[1]], bind[r[2]]);
    state.area.push_back({r, length(foot_offset(bind[r[0]], bind[r[1]], bind[r[2]], b))});
  }
  state.positions.resize(count);
  state.velocities.resize(count);
  state.previous_animated.resize(count);
  state.previous_bodies.resize(bodies.body_count());
  state.predicted.resize(count);
  state.acceleration.resize(count);
  state.animated.resize(count);
  state.animated_normals.resize(count);
  state.buckled.resize(state.bending.size());
  state.bodies.resize(bodies.body_count());
  state.body_contacts.resize(count);
  state.collider_positions.resize(bodies.collider_vertex_count());
  state.previous_collider.resize(bodies.collider_vertex_count());
  state.collider_velocities.resize(bodies.collider_vertex_count());
  state.collider_bounds.resize(bodies.collider_triangle_count());
  return state;
}

std::uint32_t iterations_for(float dt, const ClothConstantsRecord& constants) noexcept {
  const float wanted = std::round(60.0F * dt * static_cast<float>(constants.iterations));
  const float limit = static_cast<float>(constants.max_iterations);
  return static_cast<std::uint32_t>(std::clamp(wanted, 1.0F, limit));
}

void step(ClothState& state, const ClothAssetView& asset, const BodiesAssetView& bodies,
          const ClothStepInput& input, std::span<float> out) noexcept {
  const ClothConstantsRecord& c = asset.constants();
  const bool reset = !state.started || input.reset;
  // 1.
  state.smoothed_dt =
      reset ? input.dt : state.smoothed_dt + ((input.dt - state.smoothed_dt) * kDtSmoothing);
  const Frame f{asset, bodies, input, c, state.smoothed_dt, translation(input.model_to_world)};
  for (std::uint32_t i = 0; i < asset.particle_count(); ++i) {
    compute_animated(state, f, i);
  }
  for (std::uint32_t v = 0; v < bodies.collider_vertex_count(); ++v) {
    compute_collider(state, f, v);
  }
  const Transform reference = simulation_transform(f, c.reference_bone);
  if (reset) {
    std::copy(state.animated.begin(), state.animated.end(), state.positions.begin());
    std::fill(state.velocities.begin(), state.velocities.end(), Vec3{});
    std::copy(state.animated.begin(), state.animated.end(), state.previous_animated.begin());
    state.previous_reference = reference;
    for (std::uint32_t j = 0; j < bodies.body_count(); ++j) {
      state.previous_bodies[j] = simulation_transform(f, bodies.body(j).bone);
    }
    std::copy(state.collider_positions.begin(), state.collider_positions.end(),
              state.previous_collider.begin());
    std::fill(state.body_contacts.begin(), state.body_contacts.end(), ClothBodyContacts{});
    state.origin = f.origin;
    state.started = true;
    write_output(state, f, out);
    return;
  }
  // 2.
  const Vec3 w = carry(state, f, reference);
  // 3.
  const std::uint32_t n = iterations_for(f.dt, c);
  // 4 and 5.
  predict(state, f, Spin{translation(reference), w});
  // 6.
  find_contacts(state, f);
  mark_and_tether(state, f);
  // 7.
  const float exponent = f.dt * 120.0F / static_cast<float>(c.iterations);
  const Stiffness k{
      pbd_stiffness(c.edge_stiffness, exponent), pbd_stiffness(c.bending_stiffness, exponent),
      pbd_stiffness(c.buckling_stiffness, exponent), pbd_stiffness(c.area_stiffness, exponent)};
  for (std::uint32_t iteration = 0; iteration < n; ++iteration) {
    solve_edges(state, k.edge);
    solve_bending(state, k);
    solve_area(state, k.area);
    solve_limits(state, f);
    solve_collision(state, f);
    solve_body_surface(state, f);
  }
  // 8.
  for (std::uint32_t i = 0; i < asset.particle_count(); ++i) {
    state.velocities[i] = mul(sub(state.predicted[i], state.positions[i]), 1.0F / f.dt);
    state.positions[i] = state.predicted[i];
  }
  std::copy(state.animated.begin(), state.animated.end(), state.previous_animated.begin());
  state.previous_reference = reference;
  std::copy(state.bodies.begin(), state.bodies.end(), state.previous_bodies.begin());
  std::copy(state.collider_positions.begin(), state.collider_positions.end(),
            state.previous_collider.begin());
  state.origin = f.origin;
  // 9.
  write_output(state, f, out);
}

} // namespace bw::cloth

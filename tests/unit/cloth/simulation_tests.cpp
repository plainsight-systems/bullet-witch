// Unit test: public contracts of bw/cloth/simulation.hpp; each scenario
// names the step it asserts. Cloths are a few particles built with the
// shared cloth fixture; every rule is off ("quiet") but the one a scenario
// turns on, and expected values come from the header's formulas worked by
// hand. dt is 1/60 and one iteration is configured unless a scenario says
// otherwise, so 60 dt = 1 and one iteration runs.
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/cloth/simulation.hpp"
#include "bw/testing/cloth_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <string_view>
#include <vector>

namespace {

namespace c = bw::cloth;
namespace f = bw::testing::cloth;
using bw::testing::require;
using Vec3 = std::array<float, 3>;

constexpr float kDt = 1.0F / 60.0F;
constexpr float kDamping = 0.01F;
constexpr std::uint32_t kBones = 2;
// Far from every particle; bone 1, which no scenario but row 11 moves.
constexpr c::BodyRecord kFarBody{1, {100, 100, 100}, {1, 0, 0}, 0.01F, 0, 0};

bool near(float a, float b) { return std::fabs(a - b) <= 1e-5F; }
bool near(const Vec3& a, const Vec3& b) {
  return near(a[0], b[0]) && near(a[1], b[1]) && near(a[2], b[2]);
}

// Gravity, wind, every stiffness, collision and the carry off; damping 0.01.
c::ClothConstantsRecord quiet() {
  c::ClothConstantsRecord k = f::default_constants();
  k.gravity = {};
  k.edge_stiffness = 0;
  k.bending_stiffness = 0;
  k.area_stiffness = 0;
  k.buckling_stiffness = 0;
  k.tether_stiffness = 0;
  k.collision_thickness = 0;
  k.friction = 0;
  k.air_density = 0;
  k.linear_velocity_scale = {1, 1, 1};
  k.angular_velocity_scale = 1;
  k.damping = kDamping;
  return k;
}
// Step 5's D at dt = 1/60: ((1 - d)^1 - 1) / (60 ln(1 - d)).
float integrated() { return -kDamping / (60.0F * std::log(1.0F - kDamping)); }
// Contract 7's k for stiffness value v at e = dt 120 / 1 = 2.
float stiffness(float v) {
  const float fraction = (std::pow(1000.0F, v) - 1.0F) / 999.0F;
  return 1.0F - ((1.0F - fraction) * (1.0F - fraction));
}
// A particle's inverse mass: 1 / (density * the third of its triangles' area).
float inverse_mass(float area) { return 3.0F / (0.35F * area); }

// Particles 0 and 1 kinematic at (0, 0, 0) and (1, 0, 0), particle 2
// dynamic at (0, 1, 0), triangle (0, 1, 2); `more` appends.
std::vector<c::ClothParticleRecord> corner(std::vector<c::ClothParticleRecord> more = {}) {
  std::vector<c::ClothParticleRecord> p{f::particle({0, 0, 0}, 0), f::particle({1, 0, 0}, 0),
                                        f::particle({0, 1, 0}, 10)};
  p.insert(p.end(), more.begin(), more.end());
  return p;
}

// One cloth, decoded, its state made and reset by a first step with the
// bones at identity and the model at the world's origin.
struct Rig {
  f::Bytes cloth_bytes;
  f::Bytes bodies_bytes;
  c::ClothAssetView cloth;
  c::BodiesAssetView bodies;
  c::ClothState state;
  std::vector<float> skinning;
  std::vector<float> bone_model;
  std::vector<float> out;
  c::ClothStepInput input;

  Rig(const c::ClothConstantsRecord& k, const std::vector<c::ClothParticleRecord>& particles,
      const std::vector<c::ClothTriangleRecord>& triangles, c::BodyRecord body = kFarBody,
      std::vector<c::ClothTetherRecord> tethers = {},
      const std::vector<c::ColliderVertexRecord>& collider_vertices = {},
      const std::vector<c::ColliderTriangleRecord>& collider_triangles = {}) {
    tethers.resize(particles.size());
    cloth_bytes = f::cloth_payload(k, particles, triangles, tethers);
    bodies_bytes = f::bodies_payload(std::span(&body, 1), collider_vertices, collider_triangles);
    require(c::decode_cloth_asset(cloth_bytes, cloth).error == c::ClothAssetError::None &&
                c::decode_bodies_asset(bodies_bytes, bodies).error == c::BodiesAssetError::None,
            "the fixture decodes");
    state = c::make_cloth_state(cloth, bodies);
    for (std::uint32_t b = 0; b < kBones; ++b) {
      skinning.insert(skinning.end(), {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});
    }
    bone_model = skinning;
    out.resize(particles.size() * c::kParticleOutputFloats);
    input = {kDt, skinning, bone_model, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0}, {}, 0.0F, false};
    run();
  }
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;
  Rig(Rig&&) = delete;
  Rig& operator=(Rig&&) = delete;
  ~Rig() = default;

  void run(bool reset = false) {
    input.reset = reset;
    c::step(state, cloth, bodies, input, out);
  }
  [[nodiscard]] Vec3 position(std::size_t i) const {
    return {out[i * 6U], out[(i * 6U) + 1U], out[(i * 6U) + 2U]};
  }
  [[nodiscard]] Vec3 normal(std::size_t i) const {
    return {out[(i * 6U) + 3U], out[(i * 6U) + 4U], out[(i * 6U) + 5U]};
  }
};

void translate(std::vector<float>& transforms, std::size_t bone, const Vec3& t) {
  transforms[(bone * 12U) + 3U] = t[0];
  transforms[(bone * 12U) + 7U] = t[1];
  transforms[(bone * 12U) + 11U] = t[2];
}

// (simulation.hpp, step 1): dt is smoothed by kDtSmoothing; a moved cloth
// stepped with reset set takes the step's dt, the animated positions,
// skinned and in model space, and V = 0. Alone catches the state not reset.
void first_step_and_reset() {
  c::ClothConstantsRecord k = quiet();
  k.gravity = {0, -9.80665F, 0};
  Rig rig(k, corner(), {{{0, 1, 2}}});
  rig.run();
  rig.input.dt = 2.0F * kDt;
  rig.run();
  require(near(rig.state.smoothed_dt, kDt * 1.03F), "a step's dt smoothed by 0.03");
  translate(rig.skinning, 0, {0, 0, 0.5F});
  rig.input.model_to_world[3] = 4.0F;
  rig.run(true);
  require(near(rig.state.smoothed_dt, 2.0F * kDt), "a reset takes the step's dt");
  for (std::uint32_t i = 0; i < 3U; ++i) {
    const c::ClothParticleRecord p = rig.cloth.particle(i);
    require(near(rig.position(i), {p.bind_position[0], p.bind_position[1], 0.5F}) &&
                near(rig.state.velocities[i], {}),
            i, "the reset puts the particle at its animated place, at rest");
  }
}

// (simulation.hpp, steps 4, 5 and 8): with gravity alone the dynamic
// particle takes V += g dt, P = X + V D, two steps running; the kinematic
// ones follow the skin. Alone catches the integration or the damping wrong.
void free_fall_and_skin() {
  c::ClothConstantsRecord k = quiet();
  k.gravity = {0, -9.80665F, 0};
  Rig rig(k, corner(), {{{0, 1, 2}}});
  translate(rig.skinning, 0, {0.1F, 0, 0});
  rig.run();
  const float d = integrated();
  const float g = -9.80665F;
  const float y1 = 1.0F + (g * kDt * d);
  require(near(rig.position(2)[1], y1), "one step: y = 1 + g dt D");
  require(near(rig.position(0), {0.1F, 0, 0}) && near(rig.position(1), {1.1F, 0, 0}),
          "the kinematic particles follow the skin");
  rig.run();
  // V = (P - X) / dt = g D after the first step; then V + g dt.
  require(near(rig.position(2)[1], y1 + (((g * d) + (g * kDt)) * d)),
          "two steps: y1 + (g D + g dt) D");
}

// (simulation.hpp, steps 1b, 2 to 3 and 7a): particles 1 and 2 dynamic, 2
// twice 1's mass through a second triangle with kinematic 3; edges (0, 1),
// (1, 2), (0, 2), (2, 3) in that order. At dt = 2/60 two iterations run,
// each at edge stiffness 0.5 with e = dt 120 / 1 = 4: the expected places
// are the header's 7a worked edge by edge, twice. Alone catches the mass
// split, the rest length, the iteration count or the exponent wrong.
void edge_spring() {
  c::ClothConstantsRecord k = quiet();
  k.edge_stiffness = 0.5F;
  std::vector<c::ClothParticleRecord> p{f::particle({0, 0, 0}, 0), f::particle({1, 0, 0}, 10),
                                        f::particle({0, 1, 0}, 10), f::particle({-1, 1, 0}, 0)};
  Rig rig(k, p, {{{0, 1, 2}}, {{0, 2, 3}}});
  rig.input.dt = 2.0F * kDt;
  rig.run(true);
  std::array<Vec3, 4> x{Vec3{0, 0, 0}, Vec3{std::cos(-0.1F), std::sin(-0.1F), 0}, Vec3{0, 1, 0},
                        Vec3{-1, 1, 0}};
  rig.state.positions[1] = x[1];
  const std::array<float, 4> w{0, inverse_mass(0.5F), inverse_mass(1.0F), 0};
  const float fraction = (std::sqrt(1000.0F) - 1.0F) / 999.0F;
  const float kk = 1.0F - std::pow(1.0F - fraction, 4.0F);
  struct Edge {
    std::size_t a;
    std::size_t b;
    float rest;
  };
  const std::array edges{Edge{0, 1, 1}, Edge{1, 2, std::numbers::sqrt2_v<float>}, Edge{0, 2, 1},
                         Edge{2, 3, 1}};
  for (int iteration = 0; iteration < 2; ++iteration) {
    for (const Edge& e : edges) {
      const Vec3 d{x[e.a][0] - x[e.b][0], x[e.a][1] - x[e.b][1], 0};
      const float len = std::hypot(d[0], d[1]);
      const float s = kk * (len - e.rest) / len / (w[e.a] + w[e.b]);
      x[e.a] = {x[e.a][0] - (s * w[e.a] * d[0]), x[e.a][1] - (s * w[e.a] * d[1]), 0};
      x[e.b] = {x[e.b][0] + (s * w[e.b] * d[0]), x[e.b][1] + (s * w[e.b] * d[1]), 0};
    }
  }
  rig.run();
  require(near(rig.position(1), x[1]) && near(rig.position(2), x[2]),
          "two iterations of the edge springs at the configured exponent");
}

// (simulation.hpp, steps 1c and 7b): the hinge (0, 1) between kinematic 2
// and dynamic 3, flat at bind, folded by theta. phi = theta and phi's
// gradient at 3 is n2 = (0, sin, cos) (3 at unit distance from the hinge),
// so 3 moves by -clamp(k theta, pi/4) n2; buckled past pi/2 at
// buckling_stiffness. Alone catches the angle, the gradient or the buckled
// stiffness wrong.
void bending_and_buckling() {
  struct Row {
    std::string_view note;
    float theta;
    float moved;
  };
  const float quarter = std::numbers::pi_v<float> / 4.0F;
  const std::array rows{Row{"folded 0.3", 0.3F, 0.3F}, Row{"folded 1.2, clamped", 1.2F, quarter},
                        Row{"folded 2.0, buckled", 2.0F, stiffness(0.5F) * 2.0F}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    c::ClothConstantsRecord k = quiet();
    k.bending_stiffness = 1;
    k.buckling_stiffness = 0.5F;
    std::vector<c::ClothParticleRecord> p{f::particle({0, 0, 0}, 0), f::particle({1, 0, 0}, 0),
                                          f::particle({0.5F, 1, 0}, 0),
                                          f::particle({0.5F, -1, 0}, 10)};
    Rig rig(k, p, {{{0, 1, 2}}, {{1, 0, 3}}});
    const float co = std::cos(rows[i].theta);
    const float si = std::sin(rows[i].theta);
    rig.state.positions[3] = {0.5F, -co, si};
    rig.run();
    require(near(rig.position(3), {0.5F, -co - (rows[i].moved * si), si - (rows[i].moved * co)}), i,
            rows[i].note);
  }
}

// (simulation.hpp, 1c's dropped element and 7b's guards), one row each.
// The exclusion: the element (0, 1, 2, 3), flat at bind, 0 its one dynamic
// particle and an end of its hinge, moved to (0.5, 0, 0.5) where phi =
// -0.680 and the sum 6.77: the element is dropped, so 0 stays. The sum's
// floor: the folded element of bending_and_buckling (3 its dynamic wing
// tip, phi 0.3) at density 1e5, so 3's inverse mass is 6e-5 and the sum,
// |G4| = 1, is 6e-5, under 1e-4: nothing moves (without the floor it moves
// 0.3). The wing floor: 3 dynamic, folded 0.5 at bind; 2 on bone 1, whose
// skinning puts it at (0, 5e-13, 0), so l1 = 5e-13 m^2: the angle's n1 is
// 0 (|c1|^2 under 1e-16), phi reads 0 against a rest of 0.5, and the
// gradients' n1 and g1 are 0 (l1 under 1e-12), so every gradient is 0 and
// nothing moves; with a unit n1 the gradients of wing 2 would move 3 by
// about 0.5 with a sum of about 17. Alone catches each rule missing.
void bending_guard() {
  const float co = std::cos(0.3F);
  const float si = std::sin(0.3F);
  const Vec3 folded{0.5F, -co, si};
  const Vec3 tip{0.5F, -std::cos(0.5F), std::sin(0.5F)};
  c::ClothParticleRecord on_one = f::particle({0.5F, 1, 0}, 0);
  on_one.bones[0] = 1;
  struct Row {
    std::string_view note;
    std::vector<c::ClothParticleRecord> particles;
    std::size_t moved;
    Vec3 at;
    float density;
    bool sliver;
  };
  const std::array rows{
      Row{"a hinge end alone dynamic: dropped",
          {f::particle({0, 0, 0}, 10), f::particle({1, 0, 0}, 0), f::particle({0.5F, 1, 0}, 0),
           f::particle({0.5F, -1, 0}, 0)},
          0,
          {0.5F, 0, 0.5F},
          0.35F,
          false},
      Row{"a sum under the floor",
          {f::particle({0, 0, 0}, 0), f::particle({1, 0, 0}, 0), f::particle({0.5F, 1, 0}, 0),
           f::particle({0.5F, -1, 0}, 10)},
          3,
          folded,
          1e5F,
          false},
      Row{"a wing under the floor",
          {f::particle({0, 0, 0}, 0), f::particle({1, 0, 0}, 0), on_one, f::particle(tip, 10)},
          3,
          tip,
          0.35F,
          true}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    c::ClothConstantsRecord k = quiet();
    k.bending_stiffness = 1;
    k.buckling_stiffness = 1;
    k.density = rows[i].density;
    Rig rig(k, rows[i].particles, {{{0, 1, 2}}, {{1, 0, 3}}});
    rig.state.positions[rows[i].moved] = rows[i].at;
    if (rows[i].sliver) {
      for (std::size_t m = 0; m < 12U; ++m) {
        rig.skinning[12U + m] = 0.0F;
      }
      rig.skinning[12U + 7U] = 5e-13F;
    }
    rig.run();
    require(near(rig.position(rows[i].moved), rows[i].at), i, rows[i].note);
  }
}

// (simulation.hpp, contract 1e, steps 1, 4, 6, 7g and 8): corner()'s
// particle 2 dynamic at (0, 1, 0) with h = 0.01, over one collider triangle
// on bone 1 at z = -0.005, normal +z. Pushed: P 0.005 above it goes to h
// above, z = 0.005. A fall of 3 m/s puts P 0.045 under it, inside the
// window of 10 h: pushed to the same place. A fall of 12 m/s puts P 0.19
// under it, past the window: left where it fell. Friction 0.8 with bone 1
// moved by (0.1, 0, 0.003) in the step: the triangle at z = -0.002 pushes
// P to 0.008, delta 0.008, and its movement drags P 0.0064 along x. Then
// the memory: with the particle carried 1 m off, the triangle stays
// remembered (and is no contact) at 5 steps, 0.083 s, and is forgotten at
// 7, 0.117 s. A collapse: friction 0.8, the particle 0.012 over a
// triangle on bone 0 (found, d >= h, no response) and 0.014 over one on
// bone 1 (found, remembered); then bone 1's skinning puts all three of its
// corners at (0.004, 1, 0): it stays a contact from memory but has no
// normal, so the particle does not move. Alone catches the push, the
// window, the friction or the collider's skinning or velocity wrong, the
// memory kept or dropped at the wrong age, or a collapsed triangle's
// friction applied.
void body_surface() {
  struct Row {
    std::string_view note;
    float fall;
    Vec3 bone_move;
    float friction;
    Vec3 at;
  };
  const float drop = -12.0F * integrated();
  const std::array rows{Row{"pushed to h above the triangle", 0.0F, {}, 0.0F, {0, 1, 0.005F}},
                        Row{"inside the depth window, pushed out", -3.0F, {}, 0.0F, {0, 1, 0.005F}},
                        Row{"past the depth window, left", -12.0F, {}, 0.0F, {0, 1, drop}},
                        Row{"skinned by its bone, and its movement drags P",
                            0.0F,
                            {0.1F, 0, 0.003F},
                            0.8F,
                            {0.0064F, 1, 0.008F}}};
  std::vector<c::ClothParticleRecord> p = corner();
  p[2].collision_thickness = 0.01F;
  const std::vector<c::ColliderVertexRecord> vertices{f::collider_vertex({-1, 0, -0.005F}, 1),
                                                      f::collider_vertex({2, 0, -0.005F}, 1),
                                                      f::collider_vertex({-1, 3, -0.005F}, 1)};
  const std::vector<c::ColliderTriangleRecord> triangles{{{{0, 1, 2}}}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    c::ClothConstantsRecord k = quiet();
    k.friction = rows[i].friction;
    Rig rig(k, p, {{{0, 1, 2}}}, kFarBody, {}, vertices, triangles);
    rig.state.velocities[2] = {0, 0, rows[i].fall};
    translate(rig.skinning, 1, rows[i].bone_move);
    rig.run();
    require(near(rig.position(2), rows[i].at), i, rows[i].note);
  }
  c::ClothConstantsRecord k = quiet();
  Rig rig(k, p, {{{0, 1, 2}}}, kFarBody, {}, vertices, triangles);
  rig.run();
  rig.state.positions[2] = {0, 1, 1};
  for (int step = 0; step < 5; ++step) {
    rig.run();
  }
  const c::ClothBodyContacts& m = rig.state.body_contacts[2];
  require(m.remembered == 1U && m.active == 0U && m.triangles[0] == 0U,
          "remembered at 0.083 s, no contact while none is found");
  rig.run();
  rig.run();
  require(rig.state.body_contacts[2].remembered == 0U, "forgotten past 0.1 s");
  c::ClothConstantsRecord rough = quiet();
  rough.friction = 0.8F;
  const std::vector<c::ColliderVertexRecord> two{
      f::collider_vertex({-1, 0, -0.012F}, 0), f::collider_vertex({2, 0, -0.012F}, 0),
      f::collider_vertex({-1, 3, -0.012F}, 0), f::collider_vertex({-1, 0, -0.014F}, 1),
      f::collider_vertex({2, 0, -0.014F}, 1),  f::collider_vertex({-1, 3, -0.014F}, 1)};
  const std::vector<c::ColliderTriangleRecord> pair{{{{0, 1, 2}}}, {{{3, 4, 5}}}};
  Rig collapse(rough, p, {{{0, 1, 2}}}, kFarBody, {}, two, pair);
  collapse.run();
  for (std::size_t m = 0; m < 12U; ++m) {
    collapse.skinning[12U + m] = 0.0F;
  }
  translate(collapse.skinning, 1, {0.004F, 1, 0});
  collapse.run();
  require(collapse.state.body_contacts[2].active == 2U && near(collapse.position(2), {0, 1, 0}),
          "a collapsed contact gives no push and no friction");
}

// (simulation.hpp, steps 1d and 7c): kinematic 2 at (0.5, 1) is the corner
// whose foot is at 0.5, so the spring is (2, 0, 1), rest 1. Dynamic 0 and 1
// moved to (0.3, -0.5) and (1, -0.5): b = 0.35 / 0.49, |d| = 1.5, m = 2 /
// (b + 1); 0 rises m b 0.5 and 1 rises m (1 - b) 0.5. Alone catches the foot
// point or the distribution wrong.
void area_spring() {
  c::ClothConstantsRecord k = quiet();
  k.area_stiffness = 1;
  std::vector<c::ClothParticleRecord> p{f::particle({0, 0, 0}, 10), f::particle({1, 0, 0}, 10),
                                        f::particle({0.5F, 1, 0}, 0)};
  Rig rig(k, p, {{{0, 1, 2}}});
  rig.state.positions[0] = {0.3F, -0.5F, 0};
  rig.state.positions[1] = {1, -0.5F, 0};
  rig.run();
  const float b = 0.35F / 0.49F;
  const float m = 2.0F / (b + 1.0F);
  require(near(rig.position(0), {0.3F, -0.5F + (m * b * 0.5F), 0}) &&
              near(rig.position(1), {1, -0.5F + (m * (1.0F - b) * 0.5F), 0}),
          "the opposite corners share the correction by the foot");
}

// (simulation.hpp, step 6): particle 2 tethered to 0 at length 1, at
// stiffness 0.5, is pulled from 1.5 toward 1 by k of the 0.5 excess, k at
// the one-iteration exponent dt 120 = 2, and left at 0.8. Two iterations
// are configured, so step 7's exponent, dt 120 / 2 = 1, differs. Alone
// catches a tether that is not unilateral, moves the wrong end, or takes
// another exponent.
void tether() {
  c::ClothConstantsRecord k = quiet();
  k.tether_stiffness = 0.5F;
  k.iterations = 2;
  std::vector<c::ClothTetherRecord> tethers(3);
  tethers[2].particles[0] = 0;
  tethers[2].lengths[0] = 1;
  for (const float y : {1.5F, 0.8F}) {
    Rig rig(k, corner(), {{{0, 1, 2}}}, kFarBody, tethers);
    rig.state.positions[2] = {0, y, 0};
    rig.run();
    const float expected = y > 1.0F ? y - (stiffness(0.5F) * (y - 1.0F)) : y;
    require(near(rig.position(2), {0, expected, 0}) && near(rig.position(0), {}),
            y > 1.0F ? "pulled back" : "left within");
  }
}

// (simulation.hpp, step 7d): the skin moves everything by (0, 0, 1);
// particle 2, max distance 0.2, set 0.5 off its animated place, lands 0.2
// off it. Alone catches a sphere not about the animated position.
void max_distance() {
  std::vector<c::ClothParticleRecord> p = corner();
  p[2].max_distance = 0.2F;
  Rig rig(quiet(), p, {{{0, 1, 2}}});
  translate(rig.skinning, 0, {0, 0, 1});
  rig.run(true);
  rig.state.positions[2] = {0.5F, 1, 1};
  rig.run();
  require(near(rig.position(2), {0.2F, 1, 1}), "on the sphere about the animated place");
}

// (simulation.hpp, step 7e): particle 2, normal +z, radius 0.5, distance
// 0.1: C = A - 0.6 z. From 0.3 below A it is put 0.1 below; 0.2 above, it
// stays. Alone catches the sphere's centre or side wrong.
void backstop() {
  std::vector<c::ClothParticleRecord> p = corner();
  p[2].backstop_radius = 0.5F;
  p[2].backstop_distance = 0.1F;
  for (const float z : {-0.3F, 0.2F}) {
    Rig rig(quiet(), p, {{{0, 1, 2}}});
    rig.state.positions[2] = {0, 1, z};
    rig.run();
    require(near(rig.position(2), {0, 1, z < 0.0F ? -0.1F : z}),
            z < 0.0F ? "pushed out of the sphere" : "outside, unmoved");
  }
}

// (simulation.hpp, step 7f): a capsule on bone 1 along x, radius 0.2,
// thickness 0.01; particle 2 at height 0.15 above its axis is pushed to
// 0.21. Moving at 1.2 m/s across it, friction takes min(0.06 mu, |t|) off
// the move; when the body moves 0.01 along x, high friction carries the
// particle with it. Alone catches the thickness or the friction form wrong.
void collision_and_friction() {
  struct Row {
    std::string_view note;
    float friction;
    float speed;
    float body_move;
    float x;
  };
  const float slide = 1.2F * integrated();
  const std::array rows{Row{"pushed out, no friction", 0, 1.2F, 0, slide},
                        Row{"sliding, friction 0.2", 0.2F, 1.2F, 0, slide - (0.06F * 0.2F)},
                        Row{"stuck, friction 0.8", 0.8F, 1.2F, 0, 0},
                        Row{"carried by the body", 0.8F, 0, 0.01F, 0.01F}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    c::ClothConstantsRecord k = quiet();
    k.collision_thickness = 0.01F;
    k.friction = rows[i].friction;
    std::vector<c::ClothParticleRecord> p = corner();
    p[2].bind_position = {0, 0.15F, 0.5F};
    Rig rig(k, p, {{{0, 1, 2}}}, {1, {0, 0, 0.5F}, {1, 0, 0}, 0.2F, 1, 0});
    rig.state.velocities[2] = {rows[i].speed, 0, 0};
    translate(rig.bone_model, 1, {rows[i].body_move, 0, 0});
    rig.run();
    require(near(rig.position(2), {rows[i].x, 0.21F, 0.5F}), i, rows[i].note);
  }
}

// (simulation.hpp, steps 2 and 5): the reference bone (0) moves by (1, 1,
// 1) at linear scales (0.75, 0.5, 0.25), noise slope 0.7 and offset 0.5:
// along axis a the dynamic particle is carried 1 - scale[a] (0.7 noise +
// 0.5), (0.625, 0.75, 0.875) at noise 0 and (0.1, 0.4, 0.7) at noise 1.
// Then at the fixture's scale (0.75 not followed) it turns by 0.1 about z
// at angular scale 0.75: the particle is turned 0.025 and takes a = w^2 r
// outward, w = 0.1 / dt. Alone catches the scale applied the wrong way
// round, one axis's scale or the noise left out, or the centrifugal term's
// sign.
void reference_carry() {
  c::ClothConstantsRecord k = quiet();
  k.linear_velocity_scale = {0.75F, 0.75F, 0.75F};
  k.angular_velocity_scale = 0.75F;
  struct Row {
    float noise;
    Vec3 carried;
  };
  const std::array rows{Row{0.0F, {0.625F, 0.75F, 0.875F}}, Row{1.0F, {0.1F, 0.4F, 0.7F}}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    c::ClothConstantsRecord per_axis = k;
    per_axis.linear_velocity_scale = {0.75F, 0.5F, 0.25F};
    per_axis.linear_velocity_noise_slope = 0.7F;
    per_axis.linear_velocity_noise_offset = 0.5F;
    Rig rig(per_axis, corner(), {{{0, 1, 2}}});
    translate(rig.bone_model, 0, {1, 1, 1});
    rig.input.noise = rows[i].noise;
    rig.run();
    const Vec3& d = rows[i].carried;
    require(near(rig.position(2), {d[0], 1.0F + d[1], d[2]}), i,
            "carried, per axis, the share not followed at the step's noise");
  }
  {
    // The character moves by (2, 0, 0) in the world, and its reference bone
    // with it: the particle is carried a quarter, so lags 1.5 in model space.
    Rig rig(k, corner(), {{{0, 1, 2}}});
    rig.input.model_to_world[3] = 2.0F;
    rig.run();
    require(near(rig.position(2), {-1.5F, 1, 0}), "the origin moves and the carry is in world");
  }
  Rig rig(k, corner(), {{{0, 1, 2}}});
  const float co = std::cos(0.1F);
  const float si = std::sin(0.1F);
  const std::array<float, 4> turn{co, -si, si, co};
  rig.bone_model[0] = turn[0];
  rig.bone_model[1] = turn[1];
  rig.bone_model[4] = turn[2];
  rig.bone_model[5] = turn[3];
  rig.run();
  const Vec3 carried{-std::sin(0.025F), std::cos(0.025F), 0};
  const float w = 0.1F / kDt;
  const float out = 1.0F + (w * w * kDt * integrated());
  require(near(rig.position(2), {carried[0] * out, carried[1] * out, 0}),
          "turned the unapplied quarter, then pushed outward");
}

// (simulation.hpp, step 5): particles 0, 1, 2 as corner(), N = (0, 0, -1),
// 2A = 1. The wind is the input's plus the constants'; F to particle 2's
// whole share. drag 0.5, lift 0.1: v = (3, 0, 4) gives v.n = -4 and F =
// rho / 4 (0.4 * 4 v + 2.5 z); the reverse wind the mirror. Alone catches
// the force form, a wind left out or the corner share wrong.
void wind_on_a_triangle() {
  const float rho = 1.225F;
  const float a = inverse_mass(0.5F) * rho / 4.0F * kDt * integrated();
  struct Row {
    Vec3 input;
    Vec3 own;
    Vec3 moved;
  };
  const std::array rows{Row{{2, 0, 1}, {1, 0, 3}, {4.8F * a, 0, 8.9F * a}},
                        Row{{-2, 0, -1}, {-1, 0, -3}, {-4.8F * a, 0, -8.9F * a}}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    c::ClothConstantsRecord k = quiet();
    k.air_density = rho;
    k.drag = 0.5F;
    k.lift = 0.1F;
    k.wind = rows[i].own;
    Rig rig(k, corner(), {{{0, 1, 2}}});
    rig.input.wind = rows[i].input;
    rig.run();
    const Vec3 m = rows[i].moved;
    require(near(rig.position(2), {m[0], 1.0F + m[1], m[2]}), i, "the wind's force on 2");
  }
}

// (simulation.hpp, iterations_for): clamp(round(60 dt iterations), 1, max),
// half away from zero: 60 x 0.0625 x 6 = 22.5 gives 23, where half to even
// gives 22. Alone catches the rule wrong.
void iterations_for_dt() {
  struct Row {
    float dt;
    std::uint32_t iterations;
    std::uint32_t expected;
  };
  const std::array rows{Row{kDt, 1, 1}, Row{0.0625F, 1, 4}, Row{0.0625F, 6, 23}, Row{0.001F, 1, 1},
                        Row{1.0F, 1, 30}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    c::ClothConstantsRecord k = quiet();
    k.iterations = rows[i].iterations;
    k.max_iterations = 30;
    require(c::iterations_for(rows[i].dt, k) == rows[i].expected, i, "iterations for dt");
  }
}

// (simulation.hpp, step 9): the model turned 90 degrees about y and moved;
// every particle kinematic, so at its bind place. Particles 0 and 1 are
// corners of triangles (0, 1, 2) and (0, 1, 4), of unequal areas and
// normals off the axes, so their normal is the normalized sum of the two
// unit normals, in model space; 2 and 4 take their one triangle's.
// Particle 3, in no triangle, takes its animated normal, the bind normal
// (1, 0, 0), off the turn's axis, back in model space. Alone catches a
// normal weighted by area, not unit, or not in model space.
void output_normals() {
  std::vector<c::ClothParticleRecord> p{f::particle({0, 0, 0}, 0), f::particle({1, 0, 0}, 0),
                                        f::particle({0, 1, 1}, 0), f::particle({2, 0, 0}, 0),
                                        f::particle({0, -2, 1}, 0)};
  p[3].bind_normal = {1, 0, 0};
  Rig rig(quiet(), p, {{{0, 1, 2}}, {{0, 1, 4}}});
  rig.input.model_to_world = {0, 0, 1, 3, 0, 1, 0, 0, -1, 0, 0, 2};
  rig.run();
  const auto unit = [](const Vec3& v) {
    const float l = std::sqrt((v[0] * v[0]) + (v[1] * v[1]) + (v[2] * v[2]));
    return Vec3{v[0] / l, v[1] / l, v[2] / l};
  };
  // (1, 0, 0) x (0, 1, 1) and (1, 0, 0) x (0, -2, 1).
  const Vec3 first = unit({0, -1, 1});
  const Vec3 second = unit({0, -1, -2});
  const Vec3 shared = unit({0, first[1] + second[1], first[2] + second[2]});
  const std::array<Vec3, 5> expected{shared, shared, first, Vec3{1, 0, 0}, second};
  for (std::uint32_t i = 0; i < 5U; ++i) {
    require(near(rig.position(i), rig.cloth.particle(i).bind_position) &&
                near(rig.normal(i), expected[i]),
            i, "position and normal in model space");
  }
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"first_step_and_reset", &first_step_and_reset},
    Scenario{"free_fall_and_skin", &free_fall_and_skin},
    Scenario{"edge_spring", &edge_spring},
    Scenario{"bending_and_buckling", &bending_and_buckling},
    Scenario{"bending_guard", &bending_guard},
    Scenario{"body_surface", &body_surface},
    Scenario{"area_spring", &area_spring},
    Scenario{"tether", &tether},
    Scenario{"max_distance", &max_distance},
    Scenario{"backstop", &backstop},
    Scenario{"collision_and_friction", &collision_and_friction},
    Scenario{"reference_carry", &reference_carry},
    Scenario{"wind_on_a_triangle", &wind_on_a_triangle},
    Scenario{"iterations_for_dt", &iterations_for_dt},
    Scenario{"output_normals", &output_normals},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

// Integration test: public contracts of bw/animation/controls.hpp on
// fixture A's skeleton and its controls rig (bw/testing/player_fixture.hpp),
// whose payload the converter's encoder writes. Each scenario names the
// contracts it asserts.
#include "bw/animation/controls.hpp"
#include "bw/animation/pose.hpp"
#include "bw/testing/harness.hpp"
#include "bw/testing/player_fixture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace {

namespace anim = bw::animation;
namespace fx = bw::testing::player;
using bw::testing::require;
using V = std::array<float, 3>;

constexpr std::array<float, anim::kTransformFloats> kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
constexpr float kH = fx::kChainStep;

bool near(float a, float b, float tolerance = 1e-4F) { return std::abs(a - b) < tolerance; }
bool near(const V& a, const V& b, float tolerance = 1e-4F) {
  return near(a[0], b[0], tolerance) && near(a[1], b[1], tolerance) && near(a[2], b[2], tolerance);
}
V add(const V& a, const V& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
V sub(const V& a, const V& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
V mul(const V& a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }
float len(const V& a) { return std::sqrt((a[0] * a[0]) + (a[1] * a[1]) + (a[2] * a[2])); }
V unit(const V& a) { return mul(a, 1.0F / len(a)); }
V cross(const V& a, const V& b) {
  return {(a[1] * b[2]) - (a[2] * b[1]), (a[2] * b[0]) - (a[0] * b[2]),
          (a[0] * b[1]) - (a[1] * b[0])};
}
// The sine of the angle between a and b; 1 when either has no length.
float sine(const V& a, const V& b) {
  return len(a) == 0.0F || len(b) == 0.0F ? 1.0F : len(cross(a, b)) / (len(a) * len(b));
}

// v rotated by the unit quaternion q.
V rotate(const std::array<float, 4>& q, const V& v) {
  const V u{q[0], q[1], q[2]};
  const V t{2 * ((u[1] * v[2]) - (u[2] * v[1])), 2 * ((u[2] * v[0]) - (u[0] * v[2])),
            2 * ((u[0] * v[1]) - (u[1] * v[0]))};
  return add(add(v, mul(t, q[3])), V{(u[1] * t[2]) - (u[2] * t[1]), (u[2] * t[0]) - (u[0] * t[2]),
                                     (u[0] * t[1]) - (u[1] * t[0])});
}

// Bone b's model-space z axis (its rows' third column) and position.
V axis_z(std::span<const float> model, std::size_t b) {
  return {model[(b * 12) + 2], model[(b * 12) + 6], model[(b * 12) + 10]};
}
V position(std::span<const float> model, std::size_t b) {
  return {model[(b * 12) + 3], model[(b * 12) + 7], model[(b * 12) + 11]};
}

// (controls.hpp, 1 to 3): the weight's rate and its ends; the clamp and
// the opposite rule; the shares composing to the whole turn at weight 1
// and to its part at a lower weight; no translation changed.
void aim() {
  struct Row {
    float weight;
    bool has_point;
    float step;
    float blend;
    float expected;
  };
  constexpr std::array<Row, 5> rows{{{0.0F, true, 0.1F, 0.25F, 0.4F},
                                     {0.9F, true, 0.1F, 0.25F, 1.0F},
                                     {0.5F, false, 0.1F, 0.25F, 0.1F},
                                     {0.2F, true, 0.1F, 0.0F, 1.0F},
                                     {0.7F, false, 0.1F, 0.0F, 0.0F}}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const Row& r = rows[i];
    require(near(anim::advance_aim_weight(r.weight, r.has_point, r.step, r.blend), r.expected), i,
            "the weight moves by step over blend toward 1 or 0, within 0 to 1");
  }
  const V z{0, 0, 1};
  const V x{1, 0, 0};
  require(near(rotate(anim::aim_rotation(z, x, 0.0F), z), x), "the rotation carries axis onto d");
  require(near(rotate(anim::aim_rotation(z, x, 0.5F), z), V{std::sin(0.5F), 0, std::cos(0.5F)}),
          "a clamped rotation turns by the clamp about the same axis");
  const std::array<float, 4> opposite = anim::aim_rotation(z, V{0, 0, -1}, 0.0F);
  require(near(std::abs(opposite[1]), 1.0F), "opposite vectors turn by pi about cross(axis, x)");

  const fx::Fixture& f = fx::fixture();
  // The end bone sits at (0, 1, 1); the point is 45 degrees to +x of +z.
  const V point{1, 1, 2};
  const float theta = std::numbers::pi_v<float> / 4.0F;
  std::vector<float> model(std::size_t{f.skeleton.bone_count()} * anim::kTransformFloats);
  for (const float weight : {1.0F, 0.5F}) {
    std::vector<anim::LocalTransform> pose = f.skeleton.rest;
    anim::apply_aim(f.skeleton, f.controls, 0, point, weight, pose);
    anim::local_to_model(f.skeleton, pose, model);
    const float turned = theta * weight;
    require(near(axis_z(model, 2), V{std::sin(turned), 0, std::cos(turned)}),
            "the end bone's axis turns by weight times the whole turn, along d at weight 1");
    require(near(axis_z(model, 0), V{std::sin(0.25F * turned), 0, std::cos(0.25F * turned)}),
            "a listed bone turns by its share");
    for (std::size_t b = 0; b < 3; ++b) {
      require(near(pose[b].translation, f.skeleton.rest[b].translation), "no translation changes");
    }
  }
}

struct Chain {
  std::vector<float> skinning =
      std::vector<float>(std::size_t{fx::fixture().skeleton.bone_count()} * anim::kTransformFloats);
  std::vector<float> model =
      std::vector<float>(std::size_t{fx::fixture().skeleton.bone_count()} * anim::kTransformFloats);
  std::array<anim::ChainFrame, 1> roots{};
  anim::ChainState state{};
  anim::ChainInputs inputs{{}, {}, kIdentity};
};

// The chain's inputs at fixture A's rest pose; the skinning of the bones
// that carry its root is identity there.
void prepare(Chain& c, std::uint32_t chain) {
  const fx::Fixture& f = fx::fixture();
  anim::local_to_model(f.skeleton, f.skeleton.rest, c.model);
  anim::skinning_transforms(f.skeleton, c.model, c.skinning);
  c.roots[0] =
      anim::root_frame(f.controls, f.controls.chain(chain).first_root, c.skinning, kIdentity);
  c.state.nodes.resize(f.controls.chain(chain).node_count);
  c.inputs = anim::ChainInputs{c.roots, c.model, kIdentity};
}

// (controls.hpp, 4 to 8): the root frame's axes and influences; a free
// node on the recurrence and the length over 30 steps; the pull, the
// links, the capsule, the floor and the cone of one step; a restart that
// places and does not step; at most max_steps steps; the output between
// the last two steps; the root's movement and the wind in a step; the
// wind's and the noise's sums.
void chain() {
  const fx::Fixture& f = fx::fixture();
  {
    // Root 0 carried by bone 1 moved 2 along x, into a world moved 5
    // along z.
    std::vector<float> skinning(std::size_t{f.skeleton.bone_count()} * anim::kTransformFloats);
    for (std::size_t b = 0; b < f.skeleton.bone_count(); ++b) {
      std::copy(kIdentity.begin(), kIdentity.end(),
                skinning.begin() + static_cast<std::ptrdiff_t>(b * 12));
    }
    skinning[12 + 3] = 2.0F;
    std::array<float, 12> world = kIdentity;
    world[11] = 5.0F;
    const anim::ChainFrame frame = anim::root_frame(f.controls, 0, skinning, world);
    require(near(frame.position, V{2, 1, 5}) &&
                near(rotate(frame.rotation, V{0, 0, 1}), V{0, 1, 0}) &&
                near(rotate(frame.rotation, V{1, 0, 0}), V{0, 0, 1}),
            "the root frame: P0, Z along P0 - P1, X along cross(P1 - P0, P2 - P0)");
  }
  Chain free;
  prepare(free, 0);
  anim::evaluate_chain(f.controls, 0, free.inputs, 1.0F, free.state);
  require(!free.state.restart && free.state.clock == 0.0F && free.state.accumulated == 0.0F &&
              near(free.state.nodes[1].current, V{0, 0, 0}) &&
              free.state.nodes[1].previous == free.state.nodes[1].current,
          "a restart places every node at rest with no motion and does not step");
  V x{0, 0, 0};
  V previous = x;
  for (int k = 0; k < 30; ++k) {
    anim::chain_step(f.controls, 0, free.inputs, free.state);
    // No wind: the air is the node's own velocity against it, by the sine
    // of its angle to the link from the root at (0, 1, 0).
    const V air = mul(sub(x, previous), -1.0F / kH);
    const float s = sine(air, sub(x, V{0, 1, 0}));
    const V next = add(add(add(x, mul(sub(x, previous), 0.75F)), V{3.0F * kH * kH, 0, 0}),
                       mul(air, 1.3F * len(air) * 0.5F * kH * s));
    previous = x;
    x = add(V{0, 1, 0}, unit(sub(next, V{0, 1, 0})));
  }
  require(near(free.state.nodes[1].current, x, 1e-3F) && near(free.state.clock, 30.0F * kH),
          "a free node follows x' = x + 0.75 (x - x_prev) + g h^2 + its drag, held at its length");
  {
    anim::ChainState ahead = free.state;
    anim::evaluate_chain(f.controls, 0, free.inputs, 1.0F, ahead);
    require(near(ahead.clock, 34.0F * kH) && near(ahead.accumulated, 0.0F),
            "an evaluation takes at most max_steps steps, the excess dropped");
    ahead = free.state;
    anim::evaluate_chain(f.controls, 0, free.inputs, 1.5F * kH, ahead);
    require(near(ahead.clock, 31.0F * kH) && near(ahead.accumulated, 0.5F * kH),
            "one step per whole interval, the remainder kept");
  }
  {
    free.state.accumulated = 0.5F * kH;
    std::vector<anim::LocalTransform> pose = f.skeleton.rest;
    anim::write_chain_pose(f.skeleton, f.controls, 0, free.inputs, free.state, pose);
    std::vector<float> model(std::size_t{f.skeleton.bone_count()} * anim::kTransformFloats);
    anim::local_to_model(f.skeleton, pose, model);
    const anim::ChainNodeState& n = free.state.nodes[1];
    const V out = mul(add(n.previous, n.current), 0.5F);
    require(near(position(model, 2), out) &&
                near(mul(axis_z(model, 2), -1.0F), unit(sub(out, V{0, 1, 0}))),
            "a node's bone takes its output frame, between the chain's last two steps");
  }
  {
    // Step b's root and wind terms: the root moved between two steps, and
    // a gust on a moving node with a wind scale, its link at an angle to
    // the gust that is neither 0 nor 90 degrees.
    anim::ChainState moved = free.state;
    moved.gust = anim::ChainGust{{1, -1, 0}, 3.0F, 2.0F, 1.0F};
    moved.nodes[1].previous = sub(moved.nodes[1].current, V{0.01F, -0.02F, 0.005F});
    std::array<anim::ChainFrame, 1> roots = free.roots;
    const V m{0.5F, 0.2F, -0.3F};
    roots[0].position = add(roots[0].position, m);
    const anim::ChainInputs inputs{roots, free.model, kIdentity};
    const V world_damping{0.5F, 0.25F, 0.75F};
    const float follow = (0.5F * anim::chain_noise(moved.clock)) + 0.5F;
    V shift{};
    for (std::size_t axis = 0; axis < 3; ++axis) {
      shift[axis] = m[axis] * (1.0F - (world_damping[axis] * follow));
    }
    const V current = add(moved.nodes[1].current, shift);
    const V before = add(moved.nodes[1].previous, shift);
    const V root = roots[0].position;
    const V air = sub(anim::chain_wind(f.controls.chain(0), moved.gust, moved.clock),
                      mul(sub(current, before), 1.0F / kH));
    const V link = sub(current, root);
    const float s = sine(air, link);
    require(s > 0.2F && s < 0.98F, "the row's link is at an angle to the air");
    V next = add(add(current, mul(sub(current, before), 0.75F)), V{3.0F * kH * kH, 0, 0});
    next = add(next, mul(air, 1.3F * len(air) * 0.5F * kH * s));
    anim::chain_step(f.controls, 0, inputs, moved);
    require(near(moved.nodes[1].current, add(root, unit(sub(next, root)))),
            "a node follows its root's movement less the world damping, and the wind less its "
            "velocity, times its wind scale and the sine to its link, moves it");
  }

  Chain full;
  prepare(full, 1);
  const std::array<V, 6> start{{{0, 0, 0},
                                {0.6F, 0.8F, 0},
                                {-0.6F, 0.8F, 0},
                                {0.2F, 0.1F, 2},
                                {0.3F, -1.5F, 0},
                                {1, 0, 0.2F}}};
  for (std::size_t n = 0; n < start.size(); ++n) {
    full.state.nodes[n].current = start[n];
    full.state.nodes[n].previous = start[n];
  }
  full.state.restart = false;
  anim::chain_step(f.controls, 1, full.inputs, full.state);
  Chain pulled;
  prepare(pulled, 2);
  pulled.state.nodes[1].current = V{0, 1, 0};
  pulled.state.nodes[1].previous = V{0, 1, 0};
  pulled.state.restart = false;
  anim::chain_step(f.controls, 2, pulled.inputs, pulled.state);
  require(near(pulled.state.nodes[1].current, unit(V{0.5F, 0.5F, 0})),
          "the pull closes stiffness of the distance to rest");
  // Each link solve moves each node by C / 3 (a = compliance / h^2 = 1).
  V a = start[1];
  V b = start[2];
  for (int solve = 0; solve < 2; ++solve) {
    const V d = sub(b, a);
    const V move = mul(unit(d), (len(d) - 0.4F) / 3.0F);
    a = add(a, move);
    b = sub(b, move);
  }
  const float cone = std::numbers::pi_v<float> / 3.0F;
  // The capsule (centre (0, 0, 2), axis x, radius 0.5) puts node 3 on its
  // surface at (0.2, 0.5, 2) and its length of 2 from the root takes it on
  // from there; the floor puts node 4 at y = -1 and its length the same.
  const std::array<V, 5> expected{{unit(a),
                                   unit(b),
                                   mul(unit(V{0.2F, 0.5F, 2}), 2.0F),
                                   mul(unit(V{0.3F, -1.0F, 0}), 2.0F),
                                   {std::sin(cone), 0, std::cos(cone)}}};
  constexpr std::array<const char*, 5> what{
      "a link solve, twice", "a link solve, twice",
      "a capsule puts the node on its surface, then its length from there",
      "a floor puts the node on it, then its length from there", "the cone turns the node onto it"};
  for (std::size_t n = 0; n < expected.size(); ++n) {
    require(near(full.state.nodes[n + 1].current, expected[n]), n, what[n]);
  }

  anim::BoundChainRecord idle = f.controls.chain(0);
  idle.idle_wind_direction = {0, 0, 2};
  idle.idle_wind_strength = 4.0F;
  idle.gust_scale = 2.5F;
  // A quarter of the way through its duration: half its speed, times the
  // chain's gust scale.
  const anim::ChainGust gust{{1, 0, 0}, 6.8F, 2.0F, 1.5F};
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  const auto sum = [](float clock, float frequency, int octaves) {
    float s = 0.0F;
    float total = 0.0F;
    for (int k = 1; k <= octaves; ++k) {
      s += std::pow(1.1F, static_cast<float>(k)) *
           std::sin(clock * frequency * std::pow(1.5F, static_cast<float>(k)));
      total += std::pow(1.1F, static_cast<float>(k));
    }
    return s / total;
  };
  for (const float clock : {0.3F, 2.7F}) {
    const float n = sum(clock, std::numbers::pi_v<float> / 8.0F, 12);
    const float carried = 0.5F * (n + 1.0F);
    const float strength =
        6.8F * 2.5F * 0.5F *
        (1.0F - std::cos(2.0F * std::numbers::pi_v<float> * (2.0F - 1.5F) / 2.0F));
    const float blown = carried * strength;
    require(near(anim::chain_wind(idle, {}, clock), V{0, 0, carried * 4.0F}, 1e-3F) &&
                near(anim::chain_wind(idle, gust, clock), V{blown, 0, 0}, 1e-4F * (blown + 1.0F)) &&
                near(anim::chain_noise(clock),
                     0.5F + (0.5F * sum(clock, 2.0F * std::numbers::pi_v<float>, 4))),
            "the wind's and the noise's sums");
  }
}

using Scenario = bw::testing::Scenario<void>;

constexpr std::array kScenarios{
    Scenario{"aim", &aim},
    Scenario{"chain", &chain},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

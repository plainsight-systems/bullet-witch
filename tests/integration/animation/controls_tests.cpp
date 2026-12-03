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

bool near(float a, float b, float tolerance = 1e-4F) { return std::abs(a - b) < tolerance; }
bool near(const V& a, const V& b, float tolerance = 1e-4F) {
  return near(a[0], b[0], tolerance) && near(a[1], b[1], tolerance) && near(a[2], b[2], tolerance);
}
V add(const V& a, const V& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
V mul(const V& a, float s) { return {a[0] * s, a[1] * s, a[2] * s}; }

// v rotated by the unit quaternion q.
V rotate(const std::array<float, 4>& q, const V& v) {
  const V u{q[0], q[1], q[2]};
  const V t{2 * ((u[1] * v[2]) - (u[2] * v[1])), 2 * ((u[2] * v[0]) - (u[0] * v[2])),
            2 * ((u[0] * v[1]) - (u[1] * v[0]))};
  return add(add(v, mul(t, q[3])), V{(u[1] * t[2]) - (u[2] * t[1]), (u[2] * t[0]) - (u[0] * t[2]),
                                     (u[0] * t[1]) - (u[1] * t[0])});
}

// Bone b's model-space z axis (its rows' third column).
V axis_z(std::span<const float> model, std::size_t b) {
  return {model[(b * 12) + 2], model[(b * 12) + 6], model[(b * 12) + 10]};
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

// (controls.hpp, 4): root 0, carried by bone 1 moved 2 along x, into a
// world moved 5 along z, gives the frame at P0 with Z along P0 - P1 and X
// along cross(P1 - P0, P2 - P0).
void root_frame() {
  const fx::Fixture& f = fx::fixture();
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

using Scenario = bw::testing::Scenario<void>;

constexpr std::array kScenarios{
    Scenario{"aim", &aim},
    Scenario{"root_frame", &root_frame},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

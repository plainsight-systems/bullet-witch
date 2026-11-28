// Integration test: the sweep query a CollisionPush node asks of a physics
// scene (bw/camera/scene_sweep.hpp), on walls made here.
#include "bw/camera/scene_sweep.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/scene.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace {

using bw::math::Vector3f;
using bw::testing::require;

// A wall across x at `x`, facing -x, around z0.
std::array<float, 12> wall(float x, float z0) {
  return {x, -2.0F, z0 - 2.0F, x, 2.0F, z0 - 2.0F, x, -2.0F, z0 + 2.0F, x, 2.0F, z0 + 2.0F};
}
constexpr std::array<std::uint32_t, 6> kWall{0, 2, 1, 1, 2, 3};

// (scene_sweep.hpp, contract 1): simple collision, the channel given, and
// the sphere's centre at the hit. One body's simple wall is at x = 2 and its
// complex wall at x = 1; a wall at z = 10 ignores the camera channel.
void scene_sweep() {
  bw::physics::BackendResult started = bw::physics::Backend::start(bw::memory::general_allocator());
  require(started.ok(), "the backend starts");
  const std::unique_ptr<bw::physics::Scene> scene =
      bw::physics::Scene::create(*started.backend, {});
  const std::array<float, 12> simple = wall(2.0F, 0.0F);
  const std::array<float, 12> complex = wall(1.0F, 0.0F);
  const std::array<float, 12> passed = wall(2.0F, 10.0F);
  bw::physics::BodyDescription body{};
  body.description =
      scene->add_description({{simple, kWall, {}}, {complex, kWall, {}}, {}, false}).id;
  require(scene->add_body(body).ok(), "the walls");
  body.description = scene->add_description({{passed, kWall, {}}, {}, {}, false}).id;
  body.responses.set(bw::physics::kChannelCamera, bw::physics::Response::Ignore);
  require(scene->add_body(body).ok(), "the wall the camera passes");
  struct Row {
    float z{};
    bw::physics::Channel channel{};
    bool blocked{};
  };
  constexpr std::array rows{Row{0.0F, bw::physics::kChannelCamera, true},
                            Row{10.0F, bw::physics::kChannelCamera, false},
                            Row{10.0F, bw::physics::kChannelCharacter, true}};
  bw::camera::SceneSweep sweep(*scene);
  for (std::size_t index = 0; index < rows.size(); ++index) {
    const bw::camera::SweepHit hit = sweep.sweep_sphere(
        Vector3f{0, 0, rows[index].z}, Vector3f{4, 0, rows[index].z}, 0.5F, rows[index].channel);
    require(hit.blocked == rows[index].blocked, index, "blocked by the channel's answer");
    require(!hit.blocked || (hit.location - Vector3f{1.5F, 0, rows[index].z}).length() < 1.0e-4F,
            index, "the centre a radius short of the simple wall");
  }
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{Scenario{"scene_sweep", &scene_sweep}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

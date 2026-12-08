// Integration test: a character's movement through the real solver library
// on meshes made in the test (bw/characters/character_movement.hpp).
#include "bw/characters/character_movement.hpp"

#include "bw/camera/pose.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"
#include "bw/testing/harness.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

using bw::math::Vector3f;
using bw::testing::require;

// A level square of 2 half x 2 half at height z, two triangles, its front up.
struct Quad {
  std::vector<float> positions{};
  std::vector<std::uint32_t> indices{0, 2, 1, 0, 3, 2};
};
Quad level(float x0, float x1, float half_y, float z) {
  return {{x0, -half_y, z, x1, -half_y, z, x1, half_y, z, x0, half_y, z}};
}
Quad wall(float x, float half, float height) {
  return {{x, -half, 0.0F, x, half, 0.0F, x, half, height, x, -half, height}};
}

// A source of a constant root move along the model's +x a tick; in input
// velocity mode the root move is there and must not be read.
struct Walk final : bw::characters::MovementIntentSource {
  float metres{};
  bw::characters::MovementMode mode{};
  Vector3f input{bw::math::zero_init};
  bw::characters::MovementIntent intent(const bw::world::TickContext& /*context*/,
                                        const bw::world::Transform& /*current*/) override {
    bw::characters::MovementIntent intent{};
    intent.root_translation = Vector3f{metres, 0.0F, 0.0F};
    intent.mode = mode;
    intent.input = input;
    return intent;
  }
};

constexpr bw::characters::CharacterMovementSettings kSettings{.radius = 0.4F,
                                                              .half_height = 0.85F,
                                                              .walkable_floor_z = 0.69F,
                                                              .gravity = 9.8F,
                                                              .max_step_height = 0.45F,
                                                              .turn_rate_degrees = 360.0F};

struct Row {
  const char* name;
  std::vector<Quad> meshes;
  float start_x;
  float metres;
  std::uint32_t ticks;
};

// (character_movement.hpp, contracts 2 and 3): standing with no move keeps
// the place across the floor and puts it at the middle of the floor band
// above the floor once; walking into a wall stops the capsule at the wall's
// face; walking off a ledge falls and lands on the floor below, walking.
void movement_table() {
  bw::physics::BackendResult backend = bw::physics::Backend::start(bw::memory::general_allocator());
  require(backend.ok(), "the backend starts");
  const std::array rows{
      Row{"standing", {level(-5.0F, 5.0F, 5.0F, 0.0F)}, 0.0F, 0.0F, 30},
      Row{"wall", {level(-5.0F, 5.0F, 5.0F, 0.0F), wall(2.0F, 5.0F, 3.0F)}, 0.0F, 0.05F, 90},
      Row{"ledge",
          {level(-5.0F, 5.0F, 5.0F, 0.0F), level(-9.0F, 9.0F, 9.0F, -1.0F)},
          4.0F,
          0.05F,
          90},
  };
  for (std::size_t r = 0; r < rows.size(); ++r) {
    const Row& row = rows[r];
    const std::unique_ptr<bw::physics::Scene> scene =
        bw::physics::Scene::create(*backend.backend, bw::physics::SceneDescription{});
    for (const Quad& quad : row.meshes) {
      const bw::physics::DescriptionResult description =
          scene->add_description({{quad.positions, quad.indices, {}},
                                  {},
                                  bw::physics::CollisionUse::SimpleAndComplex,
                                  true});
      require(description.ok(), r, "a description of the row's mesh");
      bw::physics::BodyDescription body{};
      body.description = description.id;
      require(scene->add_body(body).ok(), r, "a body of the row's mesh");
    }
    Walk walk;
    walk.metres = row.metres;
    bw::characters::CharacterMovement movement(
        *scene, kSettings, walk, bw::physics::by_channel(bw::physics::kChannelCharacter));
    bw::world::Transform place{};
    place.location = Vector3f{row.start_x, 0.0F, kSettings.radius};
    const bw::world::Transform start = place;
    bw::world::TickContext context{};
    context.clocks.step = 1.0 / 60.0;
    for (std::uint32_t t = 0; t < row.ticks; ++t) {
      place = movement.move(context, place);
    }
    const Vector3f at = place.location;
    const std::string where = std::string(row.name) + " at " + std::to_string(at.x) + "," +
                              std::to_string(at.y) + "," + std::to_string(at.z);
    if (r == 0U) {
      const float middle =
          (bw::characters::kMinFloorDistance + bw::characters::kMaxFloorDistance) * 0.5F;
      require(at.x == start.location.x && at.y == start.location.y &&
                  std::abs(at.z - (start.location.z + middle)) < 1.0e-3F,
              r, where);
    } else if (r == 1U) {
      require(!movement.falling() && at.x <= 2.0F - kSettings.radius + 1.0e-3F &&
                  at.x > 2.0F - kSettings.radius - 0.05F,
              r, where);
    } else {
      require(!movement.falling() && at.x > 5.0F && at.z > -1.0F + kSettings.radius &&
                  at.z < -1.0F + kSettings.radius + 0.05F,
              r, where);
    }
  }
}

// (character_movement.hpp, contracts 7 to 10), h = 1/60, f = 16, d = 20:
// from rest full input gains a*h, the root move unread; it reaches the cap;
// half input brakes by f and d, then holds the analog cap; release brakes;
// a turn bends the velocity by h * friction while the facing lags at the
// turn rate; release stops without reversing; at a wall it reports the
// speed it moved, not the speed asked.
void input_velocity_table() {
  bw::physics::BackendResult backend = bw::physics::Backend::start(bw::memory::general_allocator());
  require(backend.ok(), "the backend starts");
  const std::unique_ptr<bw::physics::Scene> scene =
      bw::physics::Scene::create(*backend.backend, bw::physics::SceneDescription{});
  for (const Quad& quad : {level(-25.0F, 25.0F, 25.0F, 0.0F), wall(20.0F, 25.0F, 3.0F)}) {
    const auto description = scene->add_description({{quad.positions, quad.indices, {}},
                                                     {},
                                                     bw::physics::CollisionUse::SimpleAndComplex,
                                                     true});
    bw::physics::BodyDescription body{};
    body.description = description.id;
    require(description.ok() && scene->add_body(body).ok(), "a body of the mesh");
  }
  bw::characters::CharacterMovementSettings settings = kSettings;
  settings.max_walk_speed = 5.0F;
  settings.max_acceleration = 20.0F;
  settings.braking_deceleration = 20.0F;
  settings.ground_friction = 8.0F;
  settings.braking_friction_factor = 2.0F;
  settings.braking_substep_seconds = 1.0F / 33.0F;
  settings.orient_to_movement = true;
  struct Step {
    const char* name;
    Vector3f input;
    std::uint32_t ticks;
    Vector3f velocity;
    float yaw;
    float tolerance;
  };
  const std::array steps{
      Step{"start", {1.0F, 0.0F, 0.0F}, 1, {1.0F / 3.0F, 0.0F, 0.0F}, 0.0F, 1.0e-3F},
      Step{"cap", {1.0F, 0.0F, 0.0F}, 59, {5.0F, 0.0F, 0.0F}, 0.0F, 1.0e-3F},
      Step{"analog brake", {0.5F, 0.0F, 0.0F}, 1, {10.0F / 3.0F, 0.0F, 0.0F}, 0.0F, 1.0e-3F},
      Step{"analog cap", {0.5F, 0.0F, 0.0F}, 1, {2.5F, 0.0F, 0.0F}, 0.0F, 1.0e-3F},
      Step{"release", {}, 1, {1.5F, 0.0F, 0.0F}, 0.0F, 1.0e-3F},
      Step{"turn", {0.0F, 1.0F, 0.0F}, 1, {1.3F, 8.0F / 15.0F, 0.0F}, 6.0F, 1.0e-3F},
      Step{"stopped without reversing", {}, 3, {}, 6.0F, 1.0e-3F},
      Step{"blocked", {1.0F, 0.0F, 0.0F}, 300, {}, 0.0F, 1.0e-3F},
  };
  Walk walk;
  walk.metres = 0.05F;
  walk.mode = bw::characters::MovementMode::InputVelocity;
  bw::characters::CharacterMovement movement(
      *scene, settings, walk, bw::physics::by_channel(bw::physics::kChannelCharacter));
  bw::world::Transform place{};
  place.location = Vector3f{0.0F, 0.0F, settings.radius};
  bw::world::TickContext context{};
  context.clocks.step = 1.0 / 60.0;
  for (const Step& step : steps) {
    walk.input = step.input;
    for (std::uint32_t t = 0; t < step.ticks; ++t) {
      place = movement.move(context, place);
    }
    const Vector3f v = movement.velocity();
    require((v - step.velocity).length() < step.tolerance &&
                std::abs(bw::camera::facing_yaw_degrees(place.rotation) - step.yaw) < 1.0e-2F,
            std::string(step.name) + ": " + std::to_string(v.x) + "," + std::to_string(v.y));
  }
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"movement_table", &movement_table},
    Scenario{"input_velocity_table", &input_velocity_table},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

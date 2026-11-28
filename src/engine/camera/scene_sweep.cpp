// The sweep query a camera's CollisionPush nodes ask of a physics scene
// (bw/camera/scene_sweep.hpp).
#include "bw/camera/scene_sweep.hpp"

#include "bw/camera/evaluator.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/hit.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"

#include <array>

namespace bw::camera {

SceneSweep::SceneSweep(const physics::Scene& scene) noexcept : scene_(&scene) {}

// Contract 1: one sweep for the first blocking hit, by the channel with
// every response Block, simple collision, initial overlaps found, no body
// ignored and no mask; the sphere at no rotation.
SweepHit SceneSweep::sweep_sphere(const math::Vector3f& from, const math::Vector3f& to,
                                  float radius, physics::Channel channel) {
  physics::QueryOptions options{};
  options.complexity = physics::Complexity::Simple;
  options.find_initial_overlaps = true;
  std::array<physics::Hit, 1> out{};
  const physics::QueryResult result = scene_->sweep(
      physics::sphere_shape(radius), from, to, math::Quaternion4f{math::identity_init},
      physics::by_channel(channel), options, physics::QueryMode::Single, out);
  SweepHit hit{};
  hit.blocked = result.count == 1U;
  if (hit.blocked) {
    hit.location = out[0].location;
  }
  return hit;
}

} // namespace bw::camera

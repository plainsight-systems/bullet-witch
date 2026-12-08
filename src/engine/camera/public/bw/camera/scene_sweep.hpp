#ifndef BW_CAMERA_SCENE_SWEEP_HPP
#define BW_CAMERA_SCENE_SWEEP_HPP

#include "bw/camera/evaluator.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/scene.hpp"

// Responsibility: the sweep query a camera's CollisionPush nodes ask of a
// physics scene (docs/architecture/camera.md, "Collision queries |
// src/engine/physics | collision nodes"; bw/camera/evaluator.hpp,
// contract 9b).
//
// Contract.
//   1. sweep_sphere(from, to, radius, channel) asks the scene one sweep of
//      a sphere of that radius from `from` to `to`, for the first
//      blocking hit, by `channel` with every response Block, reading
//      simple collision, finding initial overlaps, ignoring no body and
//      with no mask (bw/physics/scene.hpp, contract 5, Single). It is
//      blocked when the scene gives a hit, and its location is that
//      hit's: the sweep's start for a blocking start in penetration.
//   2. The scene is observed and outlives this object.
//
// Core guidelines read: C.121 and R.3. Performance guidelines read: MEM.9
// (a sweep allocates nothing).
namespace bw::camera {

// The sweep asks the scene for the first blocking hit alone, which gives
// that hit without gathering the others. It ignores no body: the owner has
// no body in the scene until characters have collision.
class SceneSweep final : public SweepQuery {
public:
  explicit SceneSweep(const physics::Scene& scene) noexcept;

  [[nodiscard]] SweepHit sweep_sphere(const math::Vector3f& from, const math::Vector3f& to,
                                      float radius, physics::Channel channel) override;

private:
  const physics::Scene* scene_;
};

} // namespace bw::camera
#endif

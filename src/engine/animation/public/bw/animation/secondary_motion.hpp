#ifndef BW_ANIMATION_SECONDARY_MOTION_HPP
#define BW_ANIMATION_SECONDARY_MOTION_HPP

#include "bw/animation/pose.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Responsibility: the secondary-motion bridge of one character instance
// (docs/architecture/animation.md, "Secondary motion"; physics.md,
// "Secondary motion"): it takes the pose the player evaluated, states the
// places, pushes and floor its rig in the physics scene is driven by
// (bw/physics/scene.hpp, contract 10), and after the scene's step turns the
// rig's bodies back into the model transforms of the output bones, which
// the player writes into its one palette (bw/animation/player.hpp,
// contract 10). It holds the instance's simulation space and its history,
// its wind adaption and its time; the scene holds the bodies, and the
// scene's wind sources (bw/physics/wind.hpp) the wind. Nothing here steps a
// body.
//
// Contract.
//   1. bind(skeleton, asset, out) binds a secondary asset to a skeleton:
//      SkeletonMismatch when the asset's skeleton_names_hash is not the
//      skeleton's; BoneUnknown (index the body, or body_count plus the
//      collider, or body_count plus collider_count for the base bone) when
//      a render-bone body's, a collider's or the base bone is not the
//      skeleton's; ControlPointInvalid (index the body) when a root's
//      control point is absent or its three points at bind make no frame.
//      At bind it fixes each body's relation to what drives it: a root's
//      to its control point's frame, a dynamic body's to its parent body,
//      a collider's to its bone, each the inverse of the driver's bind
//      frame times the body's.
//   2. A control point's frame: its three points, each the weighted sum of
//      its influences' skinning transforms applied to it; origin the first,
//      x toward the second, z along x cross (third minus first), y = z
//      cross x.
//   3. drive(model, skinning, character_to_world, seconds, wind) states the
//      step's drive in world space: each root at its control point's frame
//      times its relation; each dynamic body at its parent's place times
//      its relation (bodies in order, parents first), the rest frame its
//      joint holds whatever the clip does with its bone; each collider at
//      its bone times its relation; the floor at the character's height
//      (character_to_world's z translation) plus the asset's floor offset.
//      The rig's simulation space (secondary_asset.hpp, SecondarySpace) is
//      the character's place (character_to_world, its scale left out), the
//      world's (identity) or the base bone's (character_to_world times the
//      bone's transform in `model`); the drive's space_from is its place at
//      the last drive or reset and space_to its place now, so the scene
//      carries the rig with it (bw/physics/scene.hpp, contract 10).
//      Each dynamic body's acceleration is the sum of three pushes, pushes()
//      per body. The space push, for a space other than World when the
//      velocity or the acceleration scale is not nearly 0 (every component
//      within 1e-4 of 0): with v the character's velocity (the move of
//      character_to_world's translation over `seconds`) and a its change
//      from the last v so made over `seconds`, R the space's rotation, it
//      is R (-R^-1 v * linear_velocity_scale + -R^-1 a *
//      linear_acceleration_scale), each product per axis, the sum clamped
//      per axis to the applied acceleration clamp when that is not nearly
//      0; v is kept for the next drive only then. The external push, the
//      asset's external force over the body's mass when the force is not
//      nearly 0. The wind push: `wind` is the scene's wind
//      (bw/physics/wind.hpp, contract 3) at each body's position, one a
//      body, or empty for none. A dynamic body with kSecondaryWindEnabled
//      takes the force F = v * adaption, v = direction * speed *
//      kWindUnitScale * wind_scale, as the push F / mass; none when v's
//      squared length is not above 1e-12. Its adaption is 2u, u in [0, 1)
//      a fixed hash of the asset's wind_seed, the body's index and the
//      drives since the bind or the last reset: the same three give the
//      same value. The drive has no motor targets: each joint's motor holds
//      the animated rest frame (the body's place). Then the time advances
//      by `seconds`; time() is the instance's time, 0 at the bind and
//      again after restart_time(). Preconditions: model
//      and skinning hold the skeleton's kTransformFloats floats a bone;
//      seconds above 0; `wind` empty or one a body.
//   4. reset(model, skinning, character_to_world) states the places of 3
//      for a reset (bw/physics/scene.hpp, contract 10); the space's place
//      and the character's translation become the ones the next drive
//      starts from, the kept velocity 0 and the adaption's drive count 0; a
//      spawn, a teleport and a costume replacement each call it.
//   5. output(states, model, character_to_world) turns each output body's
//      read world place into its bone's model transform: the bone's
//      transform in `model` (the evaluated pose) moved by the body's motion
//      from the place the last drive or reset stated for it to its read
//      place, brought into model space. A rig at rest at its stated places
//      leaves every output bone as `model` has it. output_bones() and
//      output_model() are those bones and transforms, in body order, for
//      Player::apply_secondary. Precondition: model holds the skeleton's
//      kTransformFloats floats a bone.
//   6. Development trace only (BW_CAPTURE_TRACE; a build without it has
//      none of this): drive_trace() is what the last drive or reset read
//      and derived (SecondaryDriveTrace). It records and changes nothing
//      the drive computes.
//   7. set_component_acceleration_enabled(enabled), an ordinary option of
//      this instance, true from bind and kept across reset: false takes
//      only the space push of 3 out of each drive's accelerations (its
//      `space` in pushes() is zero). The carry of the rig by the space's
//      move (space_from and space_to), the external push, the wind push,
//      the animated places of roots, bodies and colliders, the asset's
//      applied acceleration and its gravity are unchanged. While false the
//      character's velocity is still taken and kept each drive as 3 takes
//      it, so the drive that follows a change back to true pushes by the
//      velocity's change over that drive alone and no stale velocity makes
//      an impulse. component_acceleration_enabled() is the option.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:69,73
// (p.RigidBodyNode.EnableComponentAcceleration, default true), 733-760 (only the
// component-space velocity and acceleration transfer is gated by it).
// Departure: the source skips the velocity history too when the option is false
// (PreviousComponentLinearVelocity is written inside the gated block, 749), so turning it
// back on pushes by a velocity change measured from a stale drive; here the history is kept
// while false (7). The option is per instance, given by its owner, not a process-wide
// variable.
//
// Core guidelines read: I.1 (every input of the step is a parameter), C.41
// (bind makes a usable instance or a named failure), R.3.
// Performance guidelines read: MEM.9 (bind sizes every array; drive and
// output allocate nothing).
namespace bw::animation {

enum class SecondaryBindError : std::uint8_t {
  None,
  SkeletonMismatch,
  BoneUnknown,
  ControlPointInvalid,
};

struct SecondaryBindFailure {
  SecondaryBindError error{SecondaryBindError::None};
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == SecondaryBindError::None; }
};

// Contract 3: a dynamic body's three pushes, m s^-2, world axes.
struct SecondaryPush {
  math::Vector3f space{math::zero_init};
  math::Vector3f external{math::zero_init};
  math::Vector3f wind{math::zero_init};
};

#if BW_CAPTURE_TRACE
// Contract 6: the last drive's (or reset's) inputs and derived values.
struct SecondaryDriveTrace {
  // Whether it was the first drive since the bind or the last reset
  // (false after a reset, which is not a drive).
  bool first{};
  bool reset{};
  physics::SecondarySpace space{physics::SecondarySpace::Component};
  // The character's transform (three rows of four) at the drive or reset
  // before and at this one; equal for a reset.
  std::array<float, kTransformFloats> component_previous{};
  std::array<float, kTransformFloats> component_current{};
  // The space's place at the last drive or reset and now; its rotation is
  // the basis the push is scaled in.
  physics::SecondaryPlace space_from{};
  physics::SecondaryPlace space_to{};
  // Whether contract 3's space push was computed; then v and a (world
  // axes), the push in the space's axes before and after the clamp, and in
  // world axes before and after it (m s^-2; a body's force is its mass
  // times these).
  bool space_push{};
  math::Vector3f velocity{math::zero_init};
  math::Vector3f acceleration{math::zero_init};
  math::Vector3f local_unclamped{math::zero_init};
  math::Vector3f local_clamped{math::zero_init};
  math::Vector3f push_unclamped{math::zero_init};
  math::Vector3f push_clamped{math::zero_init};
  // A body: a root's control point frame in the world (three rows of
  // four), zeros for any other body; at the drive or reset before and now
  // (equal for a reset).
  std::vector<std::array<float, kTransformFloats>> control_points_previous{};
  std::vector<std::array<float, kTransformFloats>> control_points{};
  // A body: its stated place (a root's head) at the drive or reset before.
  std::vector<physics::SecondaryPlace> places_previous{};
};
#endif

class SecondaryMotion {
public:
  [[nodiscard]] static SecondaryBindFailure
  bind(const Skeleton& skeleton, const physics::SecondaryAssetView& asset, SecondaryMotion& out);

  [[nodiscard]] physics::SecondaryDrive drive(std::span<const float> model,
                                              std::span<const float> skinning,
                                              std::span<const float, kTransformFloats> world,
                                              float seconds,
                                              std::span<const physics::WindParameters> wind);
  [[nodiscard]] physics::SecondaryDrive reset(std::span<const float> model,
                                              std::span<const float> skinning,
                                              std::span<const float, kTransformFloats> world);
  void output(std::span<const physics::SecondaryBodyState> states, std::span<const float> model,
              std::span<const float, kTransformFloats> world);

  [[nodiscard]] std::uint32_t body_count() const noexcept {
    return static_cast<std::uint32_t>(bodies_.size());
  }
  [[nodiscard]] std::span<const physics::SecondaryPlace> places() const noexcept { return places_; }
  [[nodiscard]] std::span<const std::uint32_t> output_bones() const noexcept {
    return output_bones_;
  }
  [[nodiscard]] std::span<const float> output_model() const noexcept { return output_model_; }
  [[nodiscard]] std::span<const SecondaryPush> pushes() const noexcept { return pushes_; }
  [[nodiscard]] double time() const noexcept { return time_; }
  // Contract 3.
  void restart_time() noexcept { time_ = 0.0; }
  // Contract 7.
  void set_component_acceleration_enabled(bool enabled) noexcept;
  [[nodiscard]] bool component_acceleration_enabled() const noexcept;
#if BW_CAPTURE_TRACE
  [[nodiscard]] const SecondaryDriveTrace& drive_trace() const noexcept { return trace_; }
#endif

private:
  using Rows = std::array<float, kTransformFloats>;
  struct Body {
    std::uint32_t kind{};
    std::int32_t parent{};
    // The bone a render-bone body follows, or the root's control point.
    std::uint32_t driver{};
    bool render_bone{};
    bool output{};
    Rows relation{};
    float mass{};
    float wind_scale{};
    bool wind{};
  };
  struct Collider {
    std::uint32_t bone{};
    Rows relation{};
  };
  void place_all(std::span<const float> model, std::span<const float> skinning,
                 std::span<const float, kTransformFloats> world);

  const Skeleton* skeleton_{};
  physics::SecondaryPayloadHeader parameters_{};
  std::vector<Body> bodies_{};
  std::vector<Collider> colliders_{};
  std::vector<Rows> body_rows_{};
  std::vector<physics::SecondaryPlace> places_{};
  std::vector<physics::SecondaryPlace> collider_places_{};
  std::vector<math::Vector3f> accelerations_{};
  std::vector<SecondaryPush> pushes_{};
  std::vector<std::uint32_t> output_bones_{};
  std::vector<float> output_model_{};
  // Contract 3's space, its base bone and its place at the last places
  // made; the character's translation at the last drive or reset and the
  // velocity kept.
  physics::SecondarySpace space_{physics::SecondarySpace::Component};
  std::uint32_t base_bone_{};
  physics::SecondaryPlace space_place_{};
  math::Vector3f previous_component_{math::zero_init};
  math::Vector3f previous_velocity_{math::zero_init};
  float floor_{};
  double time_{};
  // The drives since the bind or the last reset, the adaption's count.
  std::uint64_t drives_{};
  // Contract 7.
  bool component_acceleration_{true};
#if BW_CAPTURE_TRACE
  SecondaryDriveTrace trace_{};
#endif
};

} // namespace bw::animation

#endif

#ifndef BW_PHYSICS_BACKENDS_JOLT_CONDITIONED_JOINT_HPP
#define BW_PHYSICS_BACKENDS_JOLT_CONDITIONED_JOINT_HPP

// Responsibility: a secondary rig's main joint as a constraint of the solver
// library (backend.hpp, contract 7): a swing-twist joint with its point
// locked, its twist locked, its two swings each held within its own limit
// (a pyramid, contract 5) and driven toward a target by a spring motor,
// solved with the joint's own inverse
// masses and principal inverse inertias (bw/physics/secondary_asset.hpp,
// contract 10) in place of the bodies'. The impulses and corrections it
// makes move the real bodies; the bodies' own mass properties, which
// contacts, forces and every other constraint use, are not changed.
// Private to the backend: the library's headers come first.
//
// Contract.
//   1. Settings describe the joint in each body's centre-of-mass frame: the
//      joint's position in body 1 and body 2, the rotation from the joint's
//      frame (x the twist axis) to each body, the swing limits about the
//      joint's y and z (contract 5), the swing motor's settings, and each
//      end's JointEnd. Create refuses nothing: limits_reached(y, z) says
//      whether a joint of those limits is one this class solves (both at or
//      above the library's locked angle and at or below its free angle).
//   2. A JointEnd of inverse mass 0 is a kinematic or static end and gets
//      no impulse. Otherwise its world inverse inertia, at body rotation R,
//      is R Q diag(inverse_inertia) Q^T R^T, Q the principal frame in the
//      body; each part of the joint uses it, and the end's inverse mass, in
//      its effective mass, its warm start, its velocity impulse and its
//      position correction, rebuilt from the bodies' current rotations at
//      each position iteration.
//   3. The motor's target is set in body 1's frame (SetTargetOrientationBS)
//      and clamped to the limits (contract 5: its twist removed, each swing
//      angle clamped to its limit); its state is Position, the twist motor
//      off, with no friction torque. ResetWarmStart clears every part's
//      accumulated impulse.
//   4. project_endpoint(settings, child_end, parent, child, parent_delta,
//      child_delta) is the joint's endpoint projection after a completed
//      solve, on the centre-of-mass poses the solve left (every joint of
//      the rig read from those poses before any is projected) and the
//      moves its projection has given each body so far (a position delta
//      and a rotation vector): with x0 = P0 + Q0 position1, x1 = P1 + Q1
//      position2, the axes a_i the columns of Q0 constraint_to_body1, the
//      arms r0 = x0 - P0 and r1 = x1 - P1, and c_i = (x1 - x0) . a_i:
//      first, for each axis whose |c_i| is above kProjectionTeleportDistance,
//      dP1 -= c_i a_i; then for each axis in order, d = c_i + (dP1 - dP0 +
//      dQ1 x r1 - dQ0 x r0) . a_i, l = alpha d / (m + w |r1 x a_i|^2), dP1
//      -= m a_i l and dQ1 -= w (r1 x a_i) l, alpha kProjectionLinearAlpha,
//      m the child's own inverse mass and w the smallest of its principal
//      inverse inertias (child_end). The parent's delta is read, not
//      changed. Last, from the moved poses (moved below), dP1 -= alpha
//      (x1' - x0'). A child of inverse mass 0 is not projected. ok is false, the
//      child's delta unchanged, when a result is not finite. gap_before is
//      |x1 - x0|. moved(pose, delta) is the pose moved by its delta: P + dP,
//      Q turned by the rotation vector dQ (none at a length of 1e-6 or
//      under; normalized after).
//   5. The swing limit. The rotation of body 2's joint frame in body 1's,
//      q = (body1 constraint_to_body1)^-1 (body2 constraint_to_body2), is
//      decomposed as q = S T, T a twist about x and S a swing with S.x = 0
//      and S.w >= 0; swing_angles(S) are the angles 4 atan2(S.y, 1 + S.w)
//      about y and 4 atan2(S.z, 1 + S.w) about z, and each is held within
//      its own limit, swing_limit_y and swing_limit_z: one at or past its
//      limit is a one-sided angular part about the frame's axis turned by
//      the swing (body1 constraint_to_body1 S times y or z, negated for a
//      negative angle), in the velocity solve its impulse never pushing the
//      angle out, in the position solve its excess over the limit corrected
//      along that axis. The twist is held at 0: with r0 and r1 the two
//      joint frames' world rotations, the x component of r0^-1 r1 is kept
//      at 0 along its gradient for a turn of body 2 (locked_twist_axis), by
//      a two-sided angular part in the velocity solve and as the error
//      corrected in the position solve. The position solve corrects the
//      twist, the swing about y, the swing about z and then the point, each
//      from the bodies' rotations as the parts before it left them, each by
//      the library's Baumgarte factor of its error through the joint's
//      inverse masses and inertias (contract 2).
//      clamp_swing(S, y, z) is the swing of each angle clamped to its
//      limit: with a = tan(z'/4), b = tan(y'/4) and k = a^2 + b^2,
//      (0, 2b, 2a, 1 - k) / (1 + k).

#include <Jolt/Jolt.h>

#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Constraints/ConstraintPart/SpringPart.h>
#include <Jolt/Physics/Constraints/MotorSettings.h>
#include <Jolt/Physics/Constraints/TwoBodyConstraint.h>

#include <array>

namespace bw::physics::solver {

struct JointEnd {
  float inverse_mass{};
  JPH::Vec3 inverse_inertia{JPH::Vec3::sZero()};
  JPH::Quat principal{JPH::Quat::sIdentity()};
};

class ConditionedJointSettings final : public JPH::TwoBodyConstraintSettings {
public:
  [[nodiscard]] JPH::TwoBodyConstraint* Create(JPH::Body& body1, JPH::Body& body2) const override;

  JPH::Vec3 position1{JPH::Vec3::sZero()};
  JPH::Vec3 position2{JPH::Vec3::sZero()};
  JPH::Quat constraint_to_body1{JPH::Quat::sIdentity()};
  JPH::Quat constraint_to_body2{JPH::Quat::sIdentity()};
  float swing_limit_y{};
  float swing_limit_z{};
  JPH::MotorSettings swing_motor{};
  JointEnd end1{};
  JointEnd end2{};
};

// Contract 1.
[[nodiscard]] bool limits_reached(float swing_limit_y, float swing_limit_z) noexcept;

// Contract 5: a swing's two angles, about y and about z, and the swing of
// angles clamped to limits.
struct SwingAngles {
  float y{};
  float z{};
};
[[nodiscard]] SwingAngles swing_angles(JPH::QuatArg swing) noexcept;
[[nodiscard]] JPH::Quat clamp_swing(JPH::QuatArg swing, float limit_y, float limit_z) noexcept;

// Contract 2: an end's world inverse inertia at a body rotation.
[[nodiscard]] JPH::Mat44 world_inverse_inertia(const JointEnd& end, const JPH::Mat44& rotation);

// Contract 4's settings: the point corrects the whole error; an axis error
// above 5 cm is first translated away; the angular stage, the velocity
// correction and shock propagation are off, and only those values are
// implemented.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/PhysicsEngine/ConstraintInstance.cpp:180-195
// Omitted: the velocity correction of a tenth of the child's net move over the step
// (Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/JointConstraintsCVars.cpp:13,
// PBDJointCachedSolverGaussSeidel.cpp:1914-1926). On this backend's velocity solve, which leaves
// joint gaps of 5 to 40 mm before the projection, it fed back: the PW0 dash in place reached a
// 96 to 113 degree swing and a 608 mm gap (p4 carry probes proj1 and proj2); with it off, no run
// diverged.
inline constexpr float kProjectionLinearAlpha = 1.0F;
inline constexpr float kProjectionAngularAlpha = 0.0F;
inline constexpr float kProjectionVelocityAlpha = 0.0F;
inline constexpr float kProjectionTeleportDistance = 0.05F;
inline constexpr bool kProjectionShockPropagation = false;
static_assert(kProjectionAngularAlpha == 0.0F && kProjectionVelocityAlpha == 0.0F &&
                  !kProjectionShockPropagation,
              "the endpoint projection implements only its linear stages");

// A body's centre of mass and rotation in the world.
struct JointPose {
  JPH::Vec3 centre{JPH::Vec3::sZero()};
  JPH::Quat rotation{JPH::Quat::sIdentity()};
};

// Contract 4: the child's own inverse mass and smallest principal inverse
// inertia; a body's projection move.
struct ProjectionEnd {
  float inverse_mass{};
  float inverse_inertia{};
};
struct ProjectionDelta {
  JPH::Vec3 position{JPH::Vec3::sZero()};
  JPH::Vec3 rotation{JPH::Vec3::sZero()};
};

struct EndpointProjection {
  bool ok{true};
  float gap_before{};
};

// Contract 4.
[[nodiscard]] EndpointProjection project_endpoint(const ConditionedJointSettings& settings,
                                                  const ProjectionEnd& child_end,
                                                  const JointPose& parent, const JointPose& child,
                                                  const ProjectionDelta& parent_delta,
                                                  ProjectionDelta& child_delta);
[[nodiscard]] JointPose moved(const JointPose& pose, const ProjectionDelta& delta);

// One angular part of the joint about a world axis (the library's angle
// part) with the joint's world inverse inertias.
class JointAngle {
public:
  void calculate(const JPH::Body& body1, const JointEnd& end1, const JPH::Body& body2,
                 const JointEnd& end2, JPH::Vec3Arg axis);
  void calculate_motor(float seconds, const JPH::Body& body1, const JointEnd& end1,
                       const JPH::Body& body2, const JointEnd& end2, JPH::Vec3Arg axis, float error,
                       const JPH::SpringSettings& spring);
  void deactivate() noexcept;
  [[nodiscard]] bool active() const noexcept { return effective_mass_ != 0.0F; }
  void warm_start(JPH::Body& body1, JPH::Body& body2, float ratio);
  bool solve_velocity(JPH::Body& body1, JPH::Body& body2, JPH::Vec3Arg axis, float minimum,
                      float maximum);
  [[nodiscard]] float total() const noexcept { return total_; }
  void set_total(float total) noexcept { total_ = total; }

private:
  [[nodiscard]] float inverse_effective_mass(const JPH::Body& body1, const JointEnd& end1,
                                             const JPH::Body& body2, const JointEnd& end2,
                                             JPH::Vec3Arg axis);
  bool apply(JPH::Body& body1, JPH::Body& body2, float lambda) const;

  JPH::Vec3 inverse1_axis_{JPH::Vec3::sZero()};
  JPH::Vec3 inverse2_axis_{JPH::Vec3::sZero()};
  float effective_mass_{};
  JPH::SpringPart spring_{};
  float total_{};
};

class ConditionedJoint final : public JPH::TwoBodyConstraint {
public:
  ConditionedJoint(JPH::Body& body1, JPH::Body& body2, const ConditionedJointSettings& settings);

  [[nodiscard]] JPH::EConstraintSubType GetSubType() const override {
    return JPH::EConstraintSubType::User1;
  }
  void NotifyShapeChanged(const JPH::BodyID& body, JPH::Vec3Arg delta_com) override;
  void SetupVelocityConstraint(float seconds) override;
  void ResetWarmStart() override;
  void WarmStartVelocityConstraint(float ratio) override;
  bool SolveVelocityConstraint(float seconds) override;
  bool SolvePositionConstraint(float seconds, float baumgarte) override;
  void SaveState(JPH::StateRecorder& stream) const override;
  void RestoreState(JPH::StateRecorder& stream) override;
  [[nodiscard]] JPH::Ref<JPH::ConstraintSettings> GetConstraintSettings() const override;
  [[nodiscard]] JPH::Mat44 GetConstraintToBody1Matrix() const override {
    return JPH::Mat44::sRotationTranslation(settings_.constraint_to_body1, settings_.position1);
  }
  [[nodiscard]] JPH::Mat44 GetConstraintToBody2Matrix() const override {
    return JPH::Mat44::sRotationTranslation(settings_.constraint_to_body2, settings_.position2);
  }

  // Contract 3: the target, body 2's rotation in body 1's frame.
  void SetTargetOrientationBS(JPH::QuatArg orientation);
  // The joint's frames and ends as they stand (contract 4 reads them).
  [[nodiscard]] const ConditionedJointSettings& settings() const noexcept { return settings_; }

private:
  [[nodiscard]] JPH::Quat rotation_in_constraint_space() const;
  void point_properties(const JPH::Mat44& rotation1, const JPH::Mat44& rotation2);
  bool point_apply_velocity(JPH::Vec3Arg lambda);
  // Contract 5's position correction of one angle along a world axis.
  bool correct_angle(JPH::Vec3Arg axis, float error, float baumgarte);

  ConditionedJointSettings settings_;
  JPH::Quat target_{JPH::Quat::sIdentity()};

  // The point part.
  JPH::Vec3 r1_{JPH::Vec3::sZero()};
  JPH::Vec3 r2_{JPH::Vec3::sZero()};
  JPH::Mat44 inverse1_r1x_{JPH::Mat44::sZero()};
  JPH::Mat44 inverse2_r2x_{JPH::Mat44::sZero()};
  JPH::Mat44 point_effective_mass_{JPH::Mat44::sZero()};
  JPH::Vec3 point_total_{JPH::Vec3::sZero()};

  // The two swing limits (about y, then z), the twist lock and the two
  // swing motors.
  std::array<JPH::Vec3, 2> swing_axes_{JPH::Vec3::sZero(), JPH::Vec3::sZero()};
  std::array<JointAngle, 2> swings_{};
  JPH::Vec3 twist_axis_{JPH::Vec3::sZero()};
  JointAngle twist_{};
  std::array<JPH::Vec3, 2> motor_axes_{JPH::Vec3::sZero(), JPH::Vec3::sZero()};
  std::array<JointAngle, 2> motors_{};
};

} // namespace bw::physics::solver
#endif

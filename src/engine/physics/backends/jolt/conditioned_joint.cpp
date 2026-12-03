// A secondary rig's main joint (conditioned_joint.hpp). The library's
// headers come first, as it requires.
#include <Jolt/Jolt.h>

#include <Jolt/Math/Mat44.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/StateRecorder.h>

#include "conditioned_joint.hpp"

#include <cfloat>
#include <cmath>
#include <cstddef>

namespace bw::physics::solver {
namespace {

// The library's angles under which a limit is locked and over which it is
// free.
// Source: Jolt Physics, cf16769bb0ed,
// Jolt/Physics/Constraints/ConstraintPart/SwingTwistConstraintPart.h:50-51
constexpr float kLockedAngle = JPH::DegreesToRadians(0.5F);
constexpr float kFreeAngle = JPH::DegreesToRadians(179.5F);

// The library's smallest rotation step it applies.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/Body.inl:81-95
constexpr float kSmallestRotationStep = 1.0e-6F;

bool finite(JPH::Vec3Arg v) {
  return std::isfinite(v.GetX()) && std::isfinite(v.GetY()) && std::isfinite(v.GetZ());
}

// The same inverse inertia times a vector, as the library forms it for a
// body.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/MotionProperties.inl:83-96
JPH::Vec3 times_inverse_inertia(const JointEnd& end, JPH::QuatArg rotation, JPH::Vec3Arg v) {
  const JPH::Mat44 turned = JPH::Mat44::sRotation(rotation * end.principal);
  return turned.Multiply3x3(end.inverse_inertia * turned.Multiply3x3Transposed(v));
}

// Contract 5: the locked twist's axis, the gradient of the x component of
// the joint frames' relative rotation r0^-1 r1 with respect to a turn of
// body 2 (the bisector of the two frames' x axes, scaled, while the twist
// is small).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/PBDJointConstraintUtilities.cpp:346-361
// Omitted: its nudge of the axes at a swing of 180 degrees (:362-369); the rig's swing limits
// stop below that (limits_reached).
JPH::Vec3 locked_twist_axis(JPH::QuatArg r0, JPH::QuatArg r1) {
  const float w0 = r0.GetW();
  const float w1 = r1.GetW();
  const JPH::Vec3 v0 = r0.GetXYZ();
  const JPH::Vec3 v1 = r1.GetXYZ();
  const JPH::Vec3 c = (v1 * w0) + (v0 * w1);
  const float d = (w0 * w1) - v0.Dot(v1);
  return 0.5F * ((v0 * v1.GetX()) + (v1 * v0.GetX()) + JPH::Vec3(d, c.GetZ(), -c.GetY()));
}

} // namespace

// Contract 2: an end's world inverse inertia at a body rotation, as the
// library forms a body's own; every degree of freedom of a rig body is
// free, so the library's mask of locked axes changes nothing and is left
// out.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/MotionProperties.inl:66-81
JPH::Mat44 world_inverse_inertia(const JointEnd& end, const JPH::Mat44& rotation) {
  if (end.inverse_mass == 0.0F) {
    return JPH::Mat44::sZero();
  }
  const JPH::Mat44 turned = rotation.Multiply3x3(JPH::Mat44::sRotation(end.principal));
  const JPH::Vec3 v = end.inverse_inertia;
  const JPH::Mat44 scaled(v.SplatX() * turned.GetColumn4(0), v.SplatY() * turned.GetColumn4(1),
                          v.SplatZ() * turned.GetColumn4(2), JPH::Vec4(0, 0, 0, 1));
  return turned.Multiply3x3RightTransposed(scaled);
}

// Contract 4: the linear joint solver's projection of a locked point on the
// child alone, the parent held as of infinite mass and the child's inertia a
// sphere of its smallest inverse inertia: a translation of any axis error
// past the teleport distance, then one pass over the parent frame's three
// axes, each error measured from the poses the solve left plus the moves
// made so far.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointCachedSolverGaussSeidel.cpp:241-278
// (the projection's set-up: the parent's inverse mass and inertia 0, the child's own inverse mass
// and the sphere of its smallest inverse inertia)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointCachedSolverGaussSeidel.cpp:537-574
// (a locked point's axes, its errors along them and its arms)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointCachedSolverGaussSeidel.cpp:2125-2166
// (each axis's projection)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointCachedSolverGaussSeidel.cpp:2272-2305
// (each axis's teleport)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointContainerSolver.cpp:450-527
// (every joint set up before any is projected; the teleport before the first projection)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointSolverGaussSeidel.cpp:404-415,
// 2258-2277 (the other joint solver's last-iteration translation of a locked point by its remaining
// error, kept here: the linear solver's one pass leaves several millimetres where a chain turns)
// Omitted: the angular projection (its alpha is 0, PBDJointCachedSolverGaussSeidel.cpp:1937) and
// the angular teleport, which that solver does not implement (2332-2344); the vectorised
// variants, the same arithmetic. The way a rotation delta becomes a rotation is the backend's own
// rotation step.
EndpointProjection project_endpoint(const ConditionedJointSettings& settings,
                                    const ProjectionEnd& child_end, const JointPose& parent,
                                    const JointPose& child, const ProjectionDelta& parent_delta,
                                    ProjectionDelta& child_delta) {
  EndpointProjection result;
  const JPH::Vec3 x0 = parent.centre + parent.rotation * settings.position1;
  const JPH::Vec3 x1 = child.centre + child.rotation * settings.position2;
  const JPH::Vec3 error = x1 - x0;
  result.gap_before = error.Length();
  if (child_end.inverse_mass == 0.0F) {
    return result;
  }
  const JPH::Mat44 axes = JPH::Mat44::sRotation(parent.rotation * settings.constraint_to_body1);
  const JPH::Vec3 arm0 = x0 - parent.centre;
  const JPH::Vec3 arm1 = x1 - child.centre;
  ProjectionDelta next = child_delta;
  for (JPH::uint i = 0; i < 3U; ++i) {
    const JPH::Vec3 axis = axes.GetColumn3(i);
    const float along = error.Dot(axis);
    if (std::abs(along) > kProjectionTeleportDistance) {
      next.position -= along * axis;
    }
  }
  for (JPH::uint i = 0; i < 3U; ++i) {
    const JPH::Vec3 axis = axes.GetColumn3(i);
    const JPH::Vec3 moved_apart = next.position - parent_delta.position +
                                  next.rotation.Cross(arm1) - parent_delta.rotation.Cross(arm0);
    const float d = error.Dot(axis) + moved_apart.Dot(axis);
    const JPH::Vec3 angular = arm1.Cross(axis);
    const float mass = child_end.inverse_mass + (child_end.inverse_inertia * angular.LengthSq());
    const float lambda = kProjectionLinearAlpha * d / mass;
    next.position -= child_end.inverse_mass * lambda * axis;
    next.rotation -= child_end.inverse_inertia * lambda * angular;
  }
  // The last iteration's translation of a fully locked point by its whole
  // remaining error, from the moved poses.
  const JointPose parent_now = moved(parent, parent_delta);
  const JointPose child_now = moved(child, next);
  next.position -=
      kProjectionLinearAlpha * ((child_now.centre + child_now.rotation * settings.position2) -
                                (parent_now.centre + parent_now.rotation * settings.position1));
  if (!finite(next.position) || !finite(next.rotation)) {
    result.ok = false;
    return result;
  }
  child_delta = next;
  return result;
}

// Contract 4: the backend's rotation step.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Body/Body.inl:81-95
JointPose moved(const JointPose& pose, const ProjectionDelta& delta) {
  JointPose out{pose.centre + delta.position, pose.rotation};
  const float angle = delta.rotation.Length();
  if (angle > kSmallestRotationStep) {
    out.rotation =
        (JPH::Quat::sRotation(delta.rotation / angle, angle) * pose.rotation).Normalized();
  }
  return out;
}

// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:81-84
JPH::TwoBodyConstraint* ConditionedJointSettings::Create(JPH::Body& body1, JPH::Body& body2) const {
  return new ConditionedJoint(body1, body2, *this);
}

bool limits_reached(float swing_limit_y, float swing_limit_z) noexcept {
  const auto between = [](float limit) { return limit >= kLockedAngle && limit <= kFreeAngle; };
  return between(swing_limit_y) && between(swing_limit_z);
}

// Contract 5: the linear joint solver's swing angles, four times the arc
// tangent of a swing component over one plus the swing's scalar part, each
// about its own axis.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointCachedSolverGaussSeidel.cpp:1371-1395
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/PBDJointConstraintUtilities.cpp:163-167
// (the swing and twist of the relative rotation, twist about x)
SwingAngles swing_angles(JPH::QuatArg swing) noexcept {
  return {4.0F * std::atan2(swing.GetY(), 1.0F + swing.GetW()),
          4.0F * std::atan2(swing.GetZ(), 1.0F + swing.GetW())};
}

// Contract 5: the angles' inverse. tan(angle / 4) is the swing's
// component over one plus its scalar part, so a swing of those quarter
// tangents a (about z) and b (about y), k = a^2 + b^2, is
// (0, 2b, 2a, 1 - k) / (1 + k).
JPH::Quat clamp_swing(JPH::QuatArg swing, float limit_y, float limit_z) noexcept {
  const SwingAngles angles = swing_angles(swing);
  const float y = JPH::Clamp(angles.y, -limit_y, limit_y);
  const float z = JPH::Clamp(angles.z, -limit_z, limit_z);
  if (y == angles.y && z == angles.z) {
    return swing;
  }
  const float b = std::tan(0.25F * y);
  const float a = std::tan(0.25F * z);
  const float k = (a * a) + (b * b);
  return JPH::Quat(0.0F, 2.0F * b, 2.0F * a, 1.0F - k) / (1.0F + k);
}

// The library's angle part, its body inverse inertias replaced by the
// joint's world ones (contract 2).
// Source: Jolt Physics, cf16769bb0ed,
// Jolt/Physics/Constraints/ConstraintPart/AngleConstraintPart.h:39-72, 81-96, 166-177, 191-238
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
float JointAngle::inverse_effective_mass(const JPH::Body& body1, const JointEnd& end1,
                                         const JPH::Body& body2, const JointEnd& end2,
                                         JPH::Vec3Arg axis) {
  inverse1_axis_ = body1.IsDynamic() ? times_inverse_inertia(end1, body1.GetRotation(), axis)
                                     : JPH::Vec3::sZero();
  inverse2_axis_ = body2.IsDynamic() ? times_inverse_inertia(end2, body2.GetRotation(), axis)
                                     : JPH::Vec3::sZero();
  return axis.Dot(inverse1_axis_ + inverse2_axis_);
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void JointAngle::calculate(const JPH::Body& body1, const JointEnd& end1, const JPH::Body& body2,
                           const JointEnd& end2, JPH::Vec3Arg axis) {
  const float inverse = inverse_effective_mass(body1, end1, body2, end2, axis);
  if (inverse < FLT_MIN) {
    deactivate();
    return;
  }
  effective_mass_ = 1.0F / inverse;
  spring_.CalculateSpringPropertiesWithBias(0.0F);
}

// The motor's spring is normalised by this effective inertia, the joint's.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void JointAngle::calculate_motor(float seconds, const JPH::Body& body1, const JointEnd& end1,
                                 const JPH::Body& body2, const JointEnd& end2, JPH::Vec3Arg axis,
                                 float error, const JPH::SpringSettings& spring) {
  const float inverse = inverse_effective_mass(body1, end1, body2, end2, axis);
  if (inverse < FLT_MIN) {
    deactivate();
    return;
  }
  spring_.CalculateSpringPropertiesWithSettings(seconds, inverse, 0.0F, error, spring,
                                                effective_mass_);
}

void JointAngle::deactivate() noexcept {
  effective_mass_ = 0.0F;
  total_ = 0.0F;
}

bool JointAngle::apply(JPH::Body& body1, JPH::Body& body2, float lambda) const {
  if (lambda == 0.0F) {
    return false;
  }
  if (body1.IsDynamic()) {
    body1.GetMotionProperties()->SubAngularVelocityStep(lambda * inverse1_axis_);
  }
  if (body2.IsDynamic()) {
    body2.GetMotionProperties()->AddAngularVelocityStep(lambda * inverse2_axis_);
  }
  return true;
}

void JointAngle::warm_start(JPH::Body& body1, JPH::Body& body2, float ratio) {
  total_ *= ratio;
  static_cast<void>(apply(body1, body2, total_));
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool JointAngle::solve_velocity(JPH::Body& body1, JPH::Body& body2, JPH::Vec3Arg axis,
                                float minimum, float maximum) {
  float lambda =
      effective_mass_ *
      (axis.Dot(body1.GetAngularVelocity() - body2.GetAngularVelocity()) - spring_.GetBias(total_));
  const float next = JPH::Clamp(total_ + lambda, minimum, maximum);
  lambda = next - total_;
  total_ = next;
  return apply(body1, body2, lambda);
}

// The constraint frames as the library keeps them, the limits passed on as
// its swing-twist joint passes them, the twist locked.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:86-131
// Omitted: world-space settings; the rig gives every frame in the bodies'
// centre-of-mass frames.
// Omitted: the settings' stream save and restore and their attribute table
// (SwingTwistConstraint.cpp:18-79); the build has no object stream and the
// rig never serialises a joint.
// Omitted: the motor-state and target angular velocity setters
// (SwingTwistConstraint.cpp:159-184); the rig's swing motor is a position
// motor from creation and its twist motor stays off.
// Omitted: the debug drawing of the joint and its limits
// (SwingTwistConstraint.cpp:446-492); the build has no debug renderer.
// Omitted: the library's own swing limit shapes (SwingTwistConstraintPart.h:282-312): its cone is
// an ellipse in the swing's components and its pyramid holds 2 atan2(S.y, S.w) and 2 atan2(S.z,
// S.w), which equal contract 5's angles only on an axis (at S.y = S.z = 0.3 they give 36.7 and 35.8
// degrees), and it corrects a clamped swing by one rotation toward the clamped orientation rather
// than along each angle's axis.
ConditionedJoint::ConditionedJoint(JPH::Body& body1, JPH::Body& body2,
                                   const ConditionedJointSettings& settings)
    : JPH::TwoBodyConstraint(body1, body2, settings), settings_(settings) {}

// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:133-139
void ConditionedJoint::NotifyShapeChanged(const JPH::BodyID& body, JPH::Vec3Arg delta_com) {
  if (mBody1->GetID() == body) {
    settings_.position1 -= delta_com;
  } else if (mBody2->GetID() == body) {
    settings_.position2 -= delta_com;
  }
}

// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:141-157
JPH::Quat ConditionedJoint::rotation_in_constraint_space() const {
  const JPH::Quat one = mBody1->GetRotation() * settings_.constraint_to_body1;
  const JPH::Quat two = mBody2->GetRotation() * settings_.constraint_to_body2;
  return one.Conjugated() * two;
}

// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.h:145
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:186-198
// Contract 3: the target is the clamped swing with the locked twist removed,
// as the library clamps a target to its limits.
void ConditionedJoint::SetTargetOrientationBS(JPH::QuatArg orientation) {
  const JPH::Quat in_constraint =
      settings_.constraint_to_body1.Conjugated() * orientation * settings_.constraint_to_body2;
  JPH::Quat swing = JPH::Quat::sIdentity();
  JPH::Quat twist = JPH::Quat::sIdentity();
  in_constraint.GetSwingTwist(swing, twist);
  target_ = clamp_swing(swing, settings_.swing_limit_y, settings_.swing_limit_z);
}

// The library's point part, each end's inverse mass and inertia the
// joint's (contract 2).
// Source: Jolt Physics, cf16769bb0ed,
// Jolt/Physics/Constraints/ConstraintPart/PointConstraintPart.h:42-126
void ConditionedJoint::point_properties(const JPH::Mat44& rotation1, const JPH::Mat44& rotation2) {
  r1_ = rotation1.Multiply3x3(settings_.position1);
  r2_ = rotation2.Multiply3x3(settings_.position2);
  float summed = 0.0F;
  JPH::Mat44 inverse_effective = JPH::Mat44::sZero();
  if (mBody1->IsDynamic()) {
    const JPH::Mat44 inverse = world_inverse_inertia(settings_.end1, rotation1);
    summed = settings_.end1.inverse_mass;
    const JPH::Mat44 r1x = JPH::Mat44::sCrossProduct(r1_);
    inverse1_r1x_ = inverse.Multiply3x3(r1x);
    inverse_effective = r1x.Multiply3x3(inverse).Multiply3x3RightTransposed(r1x);
  }
  if (mBody2->IsDynamic()) {
    const JPH::Mat44 inverse = world_inverse_inertia(settings_.end2, rotation2);
    summed += settings_.end2.inverse_mass;
    const JPH::Mat44 r2x = JPH::Mat44::sCrossProduct(r2_);
    inverse2_r2x_ = inverse.Multiply3x3(r2x);
    inverse_effective += r2x.Multiply3x3(inverse).Multiply3x3RightTransposed(r2x);
  }
  inverse_effective += JPH::Mat44::sScale(summed);
  if (!point_effective_mass_.SetInversed3x3(inverse_effective)) {
    point_effective_mass_ = JPH::Mat44::sZero();
    point_total_ = JPH::Vec3::sZero();
  }
}

bool ConditionedJoint::point_apply_velocity(JPH::Vec3Arg lambda) {
  if (lambda == JPH::Vec3::sZero()) {
    return false;
  }
  if (mBody1->IsDynamic()) {
    JPH::MotionProperties* one = mBody1->GetMotionProperties();
    one->SubLinearVelocityStep(settings_.end1.inverse_mass * lambda);
    one->SubAngularVelocityStep(inverse1_r1x_ * lambda);
  }
  if (mBody2->IsDynamic()) {
    JPH::MotionProperties* two = mBody2->GetMotionProperties();
    two->AddLinearVelocityStep(settings_.end2.inverse_mass * lambda);
    two->AddAngularVelocityStep(inverse2_r2x_ * lambda);
  }
  return true;
}

// The point, the swing limits and twist lock (contract 5) and the swing
// motor, in the library's order.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:200-352
// Source: Jolt Physics, cf16769bb0ed,
// Jolt/Physics/Constraints/ConstraintPart/SwingTwistConstraintPart.h:337-444 (the swing turned
// onto body 1's frame; a limit part set up only when its limit is reached)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointCachedSolverGaussSeidel.cpp:1173-1181,
// 1316-1333, 1371-1395 (the two swings limited together as a pyramid: each angle about body 1's
// frame turned by the swing, the axis negated for a negative angle; Swing2 about y, then Swing1
// about z)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointCachedSolverGaussSeidel.cpp:1213-1221,
// 1459-1474 (a locked twist held along the gradient of the relative rotation's x component)
// Omitted: the velocity motors and the twist motor and friction (the rig's twist motor is off, its
// friction torque 0); the other swing shapes the linear joint solver picks for a locked or free
// swing (PBDJointCachedSolverGaussSeidel.cpp:1182-1210), which limits_reached refuses, and the
// restitution of a limit (the rig's joints have none).
void ConditionedJoint::SetupVelocityConstraint(float seconds) {
  const JPH::Mat44 rotation1 = JPH::Mat44::sRotation(mBody1->GetRotation());
  const JPH::Mat44 rotation2 = JPH::Mat44::sRotation(mBody2->GetRotation());
  point_properties(rotation1, rotation2);
  const JointEnd& end1 = settings_.end1;
  const JointEnd& end2 = settings_.end2;

  const JPH::Quat one_to_world = mBody1->GetRotation() * settings_.constraint_to_body1;
  const JPH::Quat two_to_world = mBody2->GetRotation() * settings_.constraint_to_body2;
  const JPH::Quat q = one_to_world.Conjugated() * two_to_world;
  JPH::Quat swing = JPH::Quat::sIdentity();
  JPH::Quat twist = JPH::Quat::sIdentity();
  q.GetSwingTwist(swing, twist);
  const JPH::Quat swing_to_world = one_to_world * swing;
  const SwingAngles angles = swing_angles(swing);
  const std::array<float, 2> angle{angles.y, angles.z};
  const std::array<float, 2> limit{settings_.swing_limit_y, settings_.swing_limit_z};
  const std::array<JPH::Vec3, 2> axis{swing_to_world.RotateAxisY(), swing_to_world.RotateAxisZ()};
  for (std::size_t i = 0; i < 2U; ++i) {
    if (std::abs(angle.at(i)) >= limit.at(i)) {
      swing_axes_.at(i) = angle.at(i) < 0.0F ? -axis.at(i) : axis.at(i);
      swings_.at(i).calculate(*mBody1, end1, *mBody2, end2, swing_axes_.at(i));
    } else {
      swings_.at(i).deactivate();
    }
  }
  twist_axis_ = locked_twist_axis(one_to_world, two_to_world);
  twist_.calculate(*mBody1, end1, *mBody2, end2, twist_axis_);

  if (!settings_.swing_motor.mSpringSettings.HasStiffness()) {
    for (JointAngle& motor : motors_) {
      motor.deactivate();
    }
    return;
  }
  const JPH::Mat44 axes = JPH::Mat44::sRotation(two_to_world);
  const JPH::Quat target = q.Dot(target_) > 0.0F ? target_ : -target_;
  const JPH::Vec3 error = -2.0F * (q.Conjugated() * target).GetXYZ();
  for (JPH::uint i = 0; i < 2U; ++i) {
    const std::size_t k = i;
    motor_axes_.at(k) = axes.GetColumn3(i + 1U);
    motors_.at(k).calculate_motor(seconds, *mBody1, end1, *mBody2, end2, motor_axes_.at(k),
                                  error[i + 1U], settings_.swing_motor.mSpringSettings);
  }
}

// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:354-360
void ConditionedJoint::ResetWarmStart() {
  for (JointAngle& motor : motors_) {
    motor.deactivate();
  }
  for (JointAngle& swing : swings_) {
    swing.deactivate();
  }
  twist_.deactivate();
  point_effective_mass_ = JPH::Mat44::sZero();
  point_total_ = JPH::Vec3::sZero();
}

// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:362-369
void ConditionedJoint::WarmStartVelocityConstraint(float ratio) {
  for (JointAngle& motor : motors_) {
    motor.warm_start(*mBody1, *mBody2, ratio);
  }
  for (JointAngle& swing : swings_) {
    swing.warm_start(*mBody1, *mBody2, ratio);
  }
  twist_.warm_start(*mBody1, *mBody2, ratio);
  point_total_ *= ratio;
  static_cast<void>(point_apply_velocity(point_total_));
}

// The motor's impulse is bounded by its torque limits; each swing limit's is
// one sided, never turning its angle outward; the locked twist's free.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:371-429
// Source: Jolt Physics, cf16769bb0ed,
// Jolt/Physics/Constraints/ConstraintPart/SwingTwistConstraintPart.h:469-485
// Source: Jolt Physics, cf16769bb0ed,
// Jolt/Physics/Constraints/ConstraintPart/PointConstraintPart.h:166-176
bool ConditionedJoint::SolveVelocityConstraint(float seconds) {
  bool impulse = false;
  if (motors_[0].active()) {
    const float minimum = seconds * settings_.swing_motor.mMinTorqueLimit;
    const float maximum = seconds * settings_.swing_motor.mMaxTorqueLimit;
    for (std::size_t k = 0; k < 2U; ++k) {
      impulse |=
          motors_.at(k).solve_velocity(*mBody1, *mBody2, motor_axes_.at(k), minimum, maximum);
    }
  }
  for (std::size_t i = 0; i < 2U; ++i) {
    if (swings_.at(i).active()) {
      impulse |= swings_.at(i).solve_velocity(*mBody1, *mBody2, swing_axes_.at(i), -FLT_MAX, 0.0F);
    }
  }
  if (twist_.active()) {
    impulse |= twist_.solve_velocity(*mBody1, *mBody2, twist_axis_, -FLT_MAX, FLT_MAX);
  }
  const JPH::Vec3 lambda = point_effective_mass_ *
                           (mBody1->GetLinearVelocity() - r1_.Cross(mBody1->GetAngularVelocity()) -
                            mBody2->GetLinearVelocity() + r2_.Cross(mBody2->GetAngularVelocity()));
  point_total_ += lambda;
  impulse |= point_apply_velocity(lambda);
  return impulse;
}

// Contract 5's correction of one angle's error along a world axis with the
// joint's world inverse inertias, as the library's angle part corrects a
// position.
// Source: Jolt Physics, cf16769bb0ed,
// Jolt/Physics/Constraints/ConstraintPart/AngleConstraintPart.h:39-72, 240-256
bool ConditionedJoint::correct_angle(JPH::Vec3Arg axis, float error, float baumgarte) {
  if (error == 0.0F) {
    return false;
  }
  const JPH::Vec3 inverse1 =
      mBody1->IsDynamic() ? times_inverse_inertia(settings_.end1, mBody1->GetRotation(), axis)
                          : JPH::Vec3::sZero();
  const JPH::Vec3 inverse2 =
      mBody2->IsDynamic() ? times_inverse_inertia(settings_.end2, mBody2->GetRotation(), axis)
                          : JPH::Vec3::sZero();
  const float inverse = axis.Dot(inverse1 + inverse2);
  if (inverse < FLT_MIN) {
    return false;
  }
  const float lambda = -baumgarte * error / inverse;
  if (mBody1->IsDynamic()) {
    mBody1->SubRotationStep(lambda * inverse1);
  }
  if (mBody2->IsDynamic()) {
    mBody2->AddRotationStep(lambda * inverse2);
  }
  return true;
}

// The twist back to 0 and each swing back inside its limit (contract 5),
// then the point, each from the bodies' rotations as the parts before it
// left them and the joint's mass properties.
// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:431-444
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/Joint/PBDJointCachedSolverGaussSeidel.cpp:1489-1506,
// 1564-1598 (each rotation constraint in turn, twist, Swing2, Swing1, correcting only an angle past
// its limit by its excess)
// Source: Jolt Physics, cf16769bb0ed,
// Jolt/Physics/Constraints/ConstraintPart/PointConstraintPart.h:181-205
// Omitted: the soft limits and the angle tolerance under which that solver skips a correction
// (PBDJointCachedSolverGaussSeidel.cpp:1586-1596); the rig's limits are hard and its position
// iterations are the library's.
// Omitted: that solver's whole correction at each application (its solver and joint stiffness
// both 1, PBDJointCachedSolverGaussSeidel.cpp:204, 753-762, 1530-1539; PBDJointConstraints.cpp:350,
// 527-529); every part here corrects by the library's Baumgarte factor, as the library's own
// parts do. On this backend's velocity solve the whole correction, of the point and the angles,
// left the PW0 rig still moving at 0.55 m/s with a 7.4 mm joint gap after five seconds in a held
// pose, against 0.28 m/s and 1.2 mm with the factor, and opened a 24 mm gap with a 34 degree
// twist in the PW0 gust run (solve v22 step 3 controls s-all and x-stiff-all).
bool ConditionedJoint::SolvePositionConstraint(float /*seconds*/, float baumgarte) {
  bool impulse = false;
  const auto relative = [this](JPH::Quat& swing, JPH::Quat& twist) {
    rotation_in_constraint_space().GetSwingTwist(swing, twist);
    return mBody1->GetRotation() * settings_.constraint_to_body1 * swing;
  };
  JPH::Quat swing = JPH::Quat::sIdentity();
  JPH::Quat twist = JPH::Quat::sIdentity();
  {
    const JPH::Quat one = mBody1->GetRotation() * settings_.constraint_to_body1;
    const JPH::Quat two = mBody2->GetRotation() * settings_.constraint_to_body2;
    impulse |=
        correct_angle(locked_twist_axis(one, two), (one.Conjugated() * two).GetX(), baumgarte);
  }
  const std::array<float, 2> limit{settings_.swing_limit_y, settings_.swing_limit_z};
  for (std::size_t i = 0; i < 2U; ++i) {
    const JPH::Quat swing_to_world = relative(swing, twist);
    const SwingAngles angles = swing_angles(swing);
    const float angle = i == 0U ? angles.y : angles.z;
    const float excess = std::abs(angle) - limit.at(i);
    if (excess > 0.0F) {
      const JPH::Vec3 axis = i == 0U ? swing_to_world.RotateAxisY() : swing_to_world.RotateAxisZ();
      impulse |= correct_angle(angle < 0.0F ? -axis : axis, excess, baumgarte);
    }
  }
  point_properties(JPH::Mat44::sRotation(mBody1->GetRotation()),
                   JPH::Mat44::sRotation(mBody2->GetRotation()));
  const JPH::Vec3 separation =
      JPH::Vec3(mBody2->GetCenterOfMassPosition() - mBody1->GetCenterOfMassPosition()) + r2_ - r1_;
  if (separation != JPH::Vec3::sZero()) {
    const JPH::Vec3 lambda = point_effective_mass_ * -baumgarte * separation;
    if (mBody1->IsDynamic()) {
      mBody1->SubPositionStep(settings_.end1.inverse_mass * lambda);
      mBody1->SubRotationStep(inverse1_r1x_ * lambda);
    }
    if (mBody2->IsDynamic()) {
      mBody2->AddPositionStep(settings_.end2.inverse_mass * lambda);
      mBody2->AddRotationStep(inverse2_r2x_ * lambda);
    }
    impulse = true;
  }
  return impulse;
}

// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:494-522
void ConditionedJoint::SaveState(JPH::StateRecorder& stream) const {
  JPH::TwoBodyConstraint::SaveState(stream);
  stream.Write(point_total_);
  for (const JointAngle& swing : swings_) {
    stream.Write(swing.total());
  }
  stream.Write(twist_.total());
  for (const JointAngle& motor : motors_) {
    stream.Write(motor.total());
  }
  stream.Write(target_);
}

void ConditionedJoint::RestoreState(JPH::StateRecorder& stream) {
  JPH::TwoBodyConstraint::RestoreState(stream);
  stream.Read(point_total_);
  float total = 0.0F;
  for (JointAngle& swing : swings_) {
    stream.Read(total);
    swing.set_total(total);
  }
  stream.Read(total);
  twist_.set_total(total);
  for (JointAngle& motor : motors_) {
    stream.Read(total);
    motor.set_total(total);
  }
  stream.Read(target_);
}

// Source: Jolt Physics, cf16769bb0ed, Jolt/Physics/Constraints/SwingTwistConstraint.cpp:524-544
JPH::Ref<JPH::ConstraintSettings> ConditionedJoint::GetConstraintSettings() const {
  auto* settings = new ConditionedJointSettings(settings_);
  ToConstraintSettings(*settings);
  return settings;
}

} // namespace bw::physics::solver

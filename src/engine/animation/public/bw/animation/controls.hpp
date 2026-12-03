#ifndef BW_ANIMATION_CONTROLS_HPP
#define BW_ANIMATION_CONTROLS_HPP

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/pose.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Responsibility: the controls, the steps after the layers that move bones
// in model space (docs/architecture/animation.md, invariant 16 and
// "Controls"): the aim's rotation, its shares and its weight, and the frame
// a root's control points give, each a pure function of the inputs it is
// given. The player owns the aim's state and calls them (player.hpp).
//
// Vectors are three floats; a rotation is a unit quaternion x y z w; a
// frame is a rotation and a position. The character's space is model
// space; a root frame is in world space.
//
// Contract, the aim.
//   1. advance_aim_weight(weight, has_point, step, blend_seconds) moves
//      the weight by step / blend_seconds toward 1 while the aim is given
//      a point and toward 0 while it is not, held within 0 to 1; a blend
//      time of 0 gives 1 or 0 at once.
//   2. aim_rotation(axis, direction, clamp_radians) is the shortest
//      rotation that carries the unit vector `axis` onto the unit vector
//      `direction`; when clamp_radians is above 0 and the angle between
//      them exceeds it, the rotation about the same axis by the clamp.
//      Opposite vectors turn by pi about cross(axis, e), e the coordinate
//      axis on which `axis` has its smallest absolute component, the
//      first among equals.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_LookAt.cpp:94-145
//      Omitted: the look-up axis and the target's interpolation over a time
//      (AnimNode_LookAt.cpp:116-130). No binding of the game holds a time:
//      its aim direction is limited and slewed by the character controller
//      before it is stated as a fact.
//   3. apply_aim(skeleton, rig, aim, point, weight, pose) changes `pose`
//      in place. With the model-space transforms of `pose` as given, a is
//      the end bone's aim axis in model space, d the unit direction from
//      the end bone's model position to `point`, q = aim_rotation(a, d,
//      clamp), and for each bone i the binding lists, q_i the rotation
//      from identity toward q by share_i * weight along the arc: bone i's
//      local rotation is changed so that its model-space rotation, the
//      bones above it left as given, is turned by q_i; no translation
//      changes. The listed bones are the end bone's ancestors in root to
//      end order (the player refuses a binding that is not, player.hpp),
//      so at weight 1 the turns compose to q and the end bone's axis lies
//      along d. A weight at or under kWeightThreshold, or a point at the
//      end bone's own position, changes nothing.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/
//      AnimNode_SkeletalControlBase.cpp:143-201 (a control's result blended with its input in
//      local space by its weight). Sharing one rotation over a list of bones follows no source
//      read: it is the form of the game's own binding.
//
// Contract, the root.
//   4. root_frame(rig, root, skinning, character_to_world) is the frame a
//      root's three points give under the pose. Each point is carried by
//      the root's influences: the sum of weight times the bone's skinning
//      transform applied to the point. With P0, P1 and P2 the carried
//      points, the frame's position is P0, its Z axis normalize(P0 - P1),
//      its X axis normalize(cross(P1 - P0, P2 - P0)) and its Y axis
//      cross(Z, X); the frame is then taken into world space by the
//      character's transform. The points are the converter's, in the
//      engine's frame (bw/math/frame/basis.hpp). As numbers X x Y = Z, the
//      frame is a rotation, and it is the frame a bone at the control point
//      is bound with, so at the bind pose it is that bone's bind transform.
//
// Core guidelines read: I.1 (every input is an argument), Con.5, F.20,
// R.14. Performance guidelines read: CDSA.26, MEM.9 (nothing here
// allocates).
namespace bw::animation {

// A frame: a rotation and a position.
struct ChainFrame {
  std::array<float, 4> rotation{0.0F, 0.0F, 0.0F, 1.0F};
  std::array<float, 3> position{};
};

[[nodiscard]] float advance_aim_weight(float weight, bool has_point, float step,
                                       float blend_seconds) noexcept;

[[nodiscard]] std::array<float, 4> aim_rotation(std::span<const float, 3> axis,
                                                std::span<const float, 3> direction,
                                                float clamp_radians) noexcept;

// Preconditions: `aim` is below rig.aim_count(); the binding passed the
// player's check; pose holds the skeleton's bone count.
void apply_aim(const Skeleton& skeleton, const BoundRigView& rig, std::uint32_t aim,
               std::span<const float, 3> point, float weight,
               std::span<LocalTransform> pose) noexcept;

// Precondition: skinning holds kTransformFloats floats per bone of the
// rig's bone count.
[[nodiscard]] ChainFrame
root_frame(const BoundRigView& rig, std::uint32_t root, std::span<const float> skinning,
           std::span<const float, kTransformFloats> character_to_world) noexcept;

} // namespace bw::animation

#endif

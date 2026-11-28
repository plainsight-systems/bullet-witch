#ifndef BW_ANIMATION_CONTROLS_HPP
#define BW_ANIMATION_CONTROLS_HPP

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/pose.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

// Responsibility: the controls, the steps after the layers that move bones
// in model space (docs/architecture/animation.md, invariants 16 and 17 and
// "Controls"): the aim's rotation, its shares and its weight, and the
// chain's wind, step, restart and output, each a pure function of the
// state and inputs it is given. The player owns the state and calls them
// (player.hpp).
//
// Vectors are three floats; a rotation is a unit quaternion x y z w; a
// frame is a rotation and a position. The character's space is model
// space; a chain's nodes live in world space.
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
// Contract, the chain.
//   4. root_frame(rig, root, skinning, character_to_world) is the frame a
//      root's three points give under the pose. Each point is carried by
//      the root's influences: the sum of weight times the bone's skinning
//      transform applied to the point. With P0, P1 and P2 the carried
//      points, the frame's position is P0, its Z axis normalize(P0 - P1),
//      its X axis normalize(cross(P1 - P0, P2 - P0)) and its Y axis
//      cross(Z, X); the frame is then taken into world space by the
//      character's transform. The points are the converter's, in the
//      engine's space. The frame is right-handed, and it is the frame a
//      bone at the control point is bound with: a root node that names a
//      bone writes it this frame (contract 8), so at the bind pose the
//      bone takes its bind transform and the mesh on it does not move.
//   5. chain_wind(chain, gust, clock) is the wind's velocity at the
//      chain's clock, in the chain's units a second: g times a unit
//      direction, with
//        n = sum over k = 1 to kGustOctaves of kOctaveWeight^k *
//            sin(clock * kGustFrequency * kOctaveFrequency^k), over the
//            sum of kOctaveWeight^k;
//        strength and direction the chain's idle ones, or, while the
//        gust has time left, gust.strength * chain.gust_scale *
//        0.5 * (1 - cos(2 pi * (duration - left) / duration)) along the
//        gust's direction: the gust rises from nothing to its strength at
//        half its duration and falls back to nothing. gust.strength is
//        the wind's speed in metres a second, the scene's wind that the
//        cloth reads too; the chain's gust_scale puts it on the idle
//        wind's scale;
//        g = max(0, 0.5 * (n + 1) * strength).
//      chain_noise(clock) is 0.5 + 0.5 * the same sum with kNoiseOctaves
//      and kNoiseFrequency, from 0 to 1.
//   6. chain_step(rig, chain, inputs, state) advances a chain's nodes by
//      one interval h = step_seconds, in this order (animation.md,
//      invariant 17):
//      a. Roots. Each node with no parent takes its root frame's position
//         and rotation; its movement is that position less its position
//         before.
//      b. Motion, each other node, parents first. With m the movement of
//         the root it descends from, f = chain_noise(clock) and s =
//         world_damping_noise_slope * f + world_damping_noise_offset, the
//         node's current and previous positions are both moved by m with
//         each axis times (1 - world_damping[axis] * s), so following a
//         root adds no motion. Then
//           next = current + (current - previous) * (1 - damping)
//                  + gravity * h * h
//                  + kWindGain * |air| * air * wind_scale * h * s,
//         where air = wind - (current - previous) / h is the wind as the
//         moving node meets it, a velocity like the node's own, and s is
//         the sine of the angle between air and the node's link, the line
//         from its parent's place this step to current (1 when air or
//         the link has no length). The push grows with the square of the
//         air's speed: a still node takes kWindGain * g * g along the
//         wind, a link across the wind takes all of it, a link along it
//         none, and a node moving with the wind at its speed takes none.
//         gravity is
//         turned into world space by the character's transform,
//         and next moves toward its rest place by `stiffness` of the
//         distance: the parent's position plus the parent's frame applied
//         to the node's rest offset. previous becomes the old current.
//      c. Links, in table order, once: with C the two nodes' distance
//         less the link's rest length, w 1 for a node and 0 for a node
//         with no parent, and a = compliance / (h * h), each node moves
//         along the line between them by w * C / (w_first + w_second + a),
//         toward the other when C is positive. A link whose two weights
//         are both 0 moves nothing.
//      d. Colliders, each node with a parent, each collider its mask
//         enables, in table order, every one of them: a capsule whose
//         segment's nearest point is closer than its radius puts the node
//         on its surface along the line from that point; a floor puts a
//         node below it on it.
//      e. Links again, as c, with the same compliance.
//      f. Cone, parents first: a node whose direction from its parent is
//         more than cone_radians from its rest direction, as its parent's
//         frame carries it, is turned onto the cone about that direction
//         by the shortest way.
//      g. Length, in the same pass: the node is put at rest_length from
//         its parent along its direction from it (along the rest
//         direction when it sits on its parent), and its frame is its
//         parent's frame turned by the shortest rotation that carries the
//         rest offset's direction onto that direction, then its
//         rest_rotation.
//      The clock advances by h and a gust's time left falls by h, not
//      below 0. Every step of one evaluation takes that evaluation's root
//      frames and bone transforms.
//      Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
//      Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/
//      AnimNode_KawaiiPhysicsSimulation.cpp:878-1190, 1263-1277, 1317-1525
//      Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
//      Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/
//      AnimNode_KawaiiPhysicsCollision.cpp:1201-1227, 1379-1409, 1454-1486, 1546-1594
//      Source: vrm-c/vrm-specification, 94e82dd346fa6cf0337c4421728640e5252dd38e,
//      specification/VRMC_springBone-1.0/README.md:478-526, 547-588
//      Source: vrm-c/vrm-specification, 94e82dd346fa6cf0337c4421728640e5252dd38e,
//      specification/VRMC_springBone_limit-1.0/README.md:150-157, 295-302, 405-480
//      Omitted: the pose interpolated per sub-step and the root's movement
//      divided across sub-steps (KawaiiPhysicsSimulation.cpp: 813, 840-849).
//      At the tick the game and the viewer run, an evaluation takes at most
//      one step.
//      Omitted: the stiffness exponent that rescales the pull to a target
//      frame rate (KawaiiPhysicsSimulation.cpp:926-928, 1522-1524); on the
//      fixed path it is 1.
//      Omitted: sphere, box and tapered colliders, the world sweep, the
//      bridge and collision dummies, the external force objects and the
//      warm-up (KawaiiPhysicsSimulation.cpp:723-752, 951-1023, 1086-1145);
//      the game's chain has capsules and a floor and takes a wind.
//      Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/AnimGraphRuntime/Private/
//      BoneControllers/AnimNode_AnimDynamics.cpp:1231, 1316-1362, 1406-1431
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimPhysicsSolver.cpp:879-893
//      (the wind is a direction times a speed times a scale per body; every
//      limit of a node applies to every body of it).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/VelocityField.h:228-257
//      (cloth's drag is taken from the wind less the surface's own velocity and
//      falls with the surface's angle to it).
//      Source: NVIDIAGameWorks/NvCloth, fetched 2026-11-14, docs/documentation/Solver,
//      "Wind simulation" (d = c_t - p_t + wind; drag scaled by |cos| of the angle
//      between d and the surface normal).
//      Omitted: the lift term and the triangle's area of both; a chain has no
//      surface, so a link stands for the strip of cloth along it and takes the
//      drag by the sine of its angle to the wind.
//      Omitted: more than one link iteration before or after the colliders
//      (KawaiiPhysicsSimulation.cpp:1069-1083, 1148-1162); measured with the
//      player character's clips playing, more passes kept the skirt out of the
//      legs no better.
//      Source: 14 CFR 25.341, fetched 2026-11-14, paragraph (a)(2) (the shape of a
//      discrete gust: U = (U_ds / 2) * (1 - cos(pi * s / H)) for s from 0 to 2 H)
//      Omitted: a collider pass after the length. Measured on the player
//      character: it took every node out of the colliders and changed nothing
//      that shows (what shows through is the skin between bones), while it
//      stretched links up to 15 percent and opened the hem.
//      Omitted: the per-body random wind factor of AnimNode_AnimDynamics.cpp:
//      1427-1428; the game's wind varies by its own two sums (contract 5).
//   7. evaluate_chain(rig, chain, inputs, seconds, state) is one
//      evaluation. When state.restart is set (it is for a new state, and
//      a teleport sets it), every node takes its rest place under the
//      root frames, with previous equal to current, the accumulated time
//      becomes 0, the flag clears and no step runs. Otherwise the
//      accumulated time grows by `seconds`, is cut to max_steps intervals
//      with the excess dropped, and one chain_step runs for each whole
//      interval it holds, leaving the remainder.
//      Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
//      Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/
//      AnimNode_KawaiiPhysicsSimulation.cpp:791-868
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/
//      AnimNode_AnimDynamics.cpp:255-260, 459-463, 996-1000 (a reset to the posed positions with
//      no motion on the first evaluation and on a teleport request).
//      Omitted: the reset when a node is farther from its target than a
//      threshold (AnimNode_SpringBone.cpp); the cone and the rest length
//      hold every node within reach of its parent.
//   8. write_chain_pose(skeleton, rig, chain, inputs, state, pose) gives
//      each node's bone its transform, in `pose`, in place.
//      Preconditions: the character's transform is rigid (a rotation and
//      a translation, so it has an inverse) and no bone of `pose` has a
//      scale of 0. A node's
//      output position is its previous position moved toward its current
//      one by accumulated time over the interval, so the result lies
//      between the chain's last two steps; its output frame is made from
//      the output positions as step g makes one. A node that names a bone
//      sets that bone's model-space rotation and position to its frame's,
//      brought into the character's space, and the bone's scale is kept;
//      bones are written parents first, so a child bone's local transform
//      is taken against its parent's written one.
//      Source: pafuhana1213/KawaiiPhysics, 92c9237b7837874378418d376716813a13bb3bea,
//      Plugins/KawaiiPhysics/Source/KawaiiPhysics/Private/
//      AnimNode_KawaiiPhysicsSimulation.cpp:1667-1803
//
// Core guidelines read: I.1 (the step's every input is an argument: no
// clock, no global wind), Con.5, F.20, R.14, CP.3 (a character's chain
// state is its own). Performance guidelines read: CDSA.26, GDSA.2 (one
// fixed order of operations a step), MEM.9 (a step allocates nothing).
namespace bw::animation {
// The wind's and the noise's sums, as the game holds them.
inline constexpr std::uint32_t kGustOctaves = 12;
inline constexpr std::uint32_t kNoiseOctaves = 4;
inline constexpr float kOctaveWeight = 1.1F;
inline constexpr float kOctaveFrequency = 1.5F;
// pi / 8 and 2 pi.
inline constexpr float kGustFrequency = 0.39269908F;
inline constexpr float kNoiseFrequency = 6.2831855F;
inline constexpr float kWindGain = 1.3F;

struct ChainFrame {
  std::array<float, 4> rotation{0.0F, 0.0F, 0.0F, 1.0F};
  std::array<float, 3> position{};
};

struct ChainNodeState {
  std::array<float, 3> current{};
  std::array<float, 3> previous{};
  // The node's frame after the last step or restart.
  std::array<float, 4> rotation{0.0F, 0.0F, 0.0F, 1.0F};
};

struct ChainGust {
  std::array<float, 3> direction{};
  float strength{};
  float duration{};
  // Seconds left; 0 when no gust blows.
  float left{};
};

// One chain's state for one character.
struct ChainState {
  std::vector<ChainNodeState> nodes{};
  float accumulated{};
  float clock{};
  ChainGust gust{};
  bool restart{true};
};

// What a step reads of the pose. Observers for the call.
struct ChainInputs {
  // One frame per root of the chain, in world space (root_frame).
  std::span<const ChainFrame> roots{};
  // Model-space bone transforms, kTransformFloats a bone, for the
  // colliders.
  std::span<const float> bone_model{};
  // The character's world transform, kTransformFloats floats.
  std::span<const float, kTransformFloats> character_to_world;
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

[[nodiscard]] std::array<float, 3> chain_wind(const BoundChainRecord& chain, const ChainGust& gust,
                                              float clock) noexcept;
[[nodiscard]] float chain_noise(float clock) noexcept;

// Preconditions of the three: `chain` is below rig.chain_count();
// state.nodes holds the chain's node count; inputs.roots holds its root
// count.
void chain_step(const BoundRigView& rig, std::uint32_t chain, const ChainInputs& inputs,
                ChainState& state) noexcept;
void evaluate_chain(const BoundRigView& rig, std::uint32_t chain, const ChainInputs& inputs,
                    float seconds, ChainState& state) noexcept;
void write_chain_pose(const Skeleton& skeleton, const BoundRigView& rig, std::uint32_t chain,
                      const ChainInputs& inputs, const ChainState& state,
                      std::span<LocalTransform> pose) noexcept;

} // namespace bw::animation

#endif

#ifndef BW_PHYSICS_SECONDARY_ASSET_HPP
#define BW_PHYSICS_SECONDARY_ASSET_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the secondary payload of a cooked asset and its reader
// (docs/architecture/physics.md, "Secondary motion"): a costume's rig of
// rigid bodies and constraints that its animated skeleton drives. It holds
// solver-neutral data only: the bodies in node order, each a kinematic root
// standing on a control point of the model or a dynamic body jointed to a
// body before it, its fitted capsule giving its mass, centre of mass and
// inertia and a small sphere its contact; the kinematic character colliders
// on animated bones; the distance attachments between bodies; the full
// table of body and collider pairs that do not collide; and the rig's
// physical parameters. Every position is in
// the engine's model space at bind, metres; every rotation a unit
// quaternion x y z w in that space; every angle radians; every response a
// mass- or inertia-normalised coefficient; each dynamic body's applied
// acceleration, m s^-2, in the frame its record states. No solver object,
// pointer or library layout is stored.
//
// Layout, little-endian, read by copy: SecondaryPayloadHeader at 0; body
// records at bodies_offset; collider records; attachment records; disabled
// pair records; the string table at strings_offset; every offset a
// multiple of 16 from the payload start.
//
// Contract (decode refuses a payload that breaks a rule below and names a
// broken rule and the record; with several broken, which is named is not
// promised):
//   1. The header fits; sections are 16-aligned and within the payload
//      (HeaderTruncated, SectionMisaligned, SectionOutOfBounds).
//   2. body_count is 1 to kMaxSecondaryBodies, collider_count at most
//      kMaxSecondaryColliders (CountInvalid).
//   3. Every name, a body's bone and a collider's bone, is a non-empty
//      slice of the string table of at most kMaxSecondaryNameBytes bytes
//      (NameInvalid, index the body, or body_count plus the collider).
//   4. A body (BodyInvalid, index the body): kind is Root or Dynamic; a
//      root has parent kNoSecondaryParent, a control point, no collider
//      bits, and no shape, contact, mass or joint (all zero); a dynamic
//      body has a parent body below its own index, kNoControlPoint, a
//      capsule of radius above 0 and half height at or above 0 with a unit
//      axis, a contact sphere of finite centre and radius above 0, a mass
//      above 0, three
//      inertias above 0, swing limits above 0 and at most pi, rest
//      stiffnesses at or above 0, a segment length above 0, a wind scale at
//      or above 0, reserved 0 and an applied acceleration frame that is a
//      SecondaryForceFrame; a root has a zero applied acceleration in frame
//      Body (no kinematic body is pushed). Every float is finite and
//      every rotation unit within kSecondaryUnitTolerance. collider_bits
//      names only colliders below collider_count; flags holds no bit but
//      kSecondaryRenderBone, kSecondaryOutputBone and kSecondaryWindEnabled,
//      an output bone is a render bone, and only a dynamic body is moved by
//      the wind.
//   5. A collider (ColliderInvalid, index the collider): finite, a unit
//      rotation and axis, a half length at or above 0, a source radius
//      above 0 and a radius above 0 and at most the source radius.
//   6. An attachment joins two different bodies below body_count, at a
//      rest length above 0 and a stiffness at or above 0, finite
//      (AttachmentInvalid, index the attachment).
//   7. A disabled pair names two different places in the joint index
//      space, a body by its index, a collider by body_count plus its
//      index, a below b, each pair after the one before it by (a, b); and
//      the table is full: it holds every pair of places but a dynamic body
//      with a collider its collider_bits names, which alone collide
//      (PairInvalid, index the first pair out of place, or
//      disabled_pair_count when one is missing).
//   8. The parameters (ParameterInvalid): a step above 0, velocity and
//      position iterations of 1 or more, a decay rate, friction,
//      restitution and floor offset at or above 0, a finite gravity, a
//      unit idle wind direction, wind strengths, frequencies and
//      multipliers at or above 0, octave counts of 1 to kMaxWindOctaves; a
//      simulation space that is a SecondarySpace, a base bone that is a
//      name of the string table (as rule 3) for BaseBone and offset and
//      length 0 otherwise; a finite external force; linear acceleration
//      and velocity scales and an applied acceleration clamp at or above
//      0. wind_seed is any value.
//   skeleton_names_hash is the bone_names_hash of the skeleton the rig was
//   cooked against (bw/animation/skeleton_asset.hpp): a consumer binds the
//   rig only to a skeleton of that hash.
//   9. secondary_solver_inertia(asset, k), for dynamic body k of a decoded
//      asset, is the inertia the solver is given for it; the body's own
//      inertia stays the record's, the shape's. In its principal frame
//      (inertia_rotation turns it into the body's): E, per axis the larger
//      of the capsule's body-space box (centre capsule_centre, half widths
//      |axis| half_height + radius) turned into that frame, and the
//      magnitude of every connector of the body measured from capsule_centre
//      in that frame (its incoming joint's frame_in_child position, each
//      child's frame_in_parent position, the body origin for each
//      attachment it is an end of), rounded to float. In float, with
//      u = 1 / mass, v = 1 / inertia: when u > kConditioningInverseMass,
//      min(v) > kConditioningInverseInertia and min(E) >
//      kConditioningExtent, rho_i = (v_i / u) max(E_j^2, E_k^2) over the
//      other two axes j and k, R = kConditioningRotationRatio
//      min(max(E) / kConditioningDistance, 1), and the inverse scale is
//      min(R / rho_i, 1) per axis; otherwise 1. The solver's inertia is
//      1 / (scale v). Positions and rotations are read in double, the
//      rotations made unit first.
//   10. secondary_joint_conditioning(parent, child) is a main joint's own
//      inverse mass and principal inverse inertias for each end, which the
//      joint alone uses; the bodies keep theirs. An end of inverse mass 0
//      (a kinematic root) stays all zeros. In double, per dynamic end with
//      principal inertias I = 1 / v, a = min(I) and b = max(I): when b / a
//      is above kJointMaxInertiaRatio, each I_i becomes
//      b / ratio + (b - b / ratio) (I_i - a) / (b - a). When both ends are
//      dynamic, the parent's mass becomes max(m_parent, kJointMinParentMass
//      Ratio m_child) and its inertias are multiplied by max(1, ratio
//      max(I_child) / max(I_parent)), after the remap; the child's mass is
//      kept. The results are inverted and rounded to float.
//
// Core guidelines read: SL.con.3, C.183, Con.5, E.27, I.1 (every value the
// solver needs is explicit data, nothing defaulted at load).
// Performance guidelines read: CACHE.5 (one record a body, in node order,
// as the rig is built), CDSA.32.
namespace bw::physics {

static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint32_t kMaxSecondaryBodies = 256;
inline constexpr std::uint32_t kMaxSecondaryColliders = 8;
inline constexpr std::uint32_t kMaxSecondaryNameBytes = 31;
inline constexpr std::uint32_t kMaxWindOctaves = 32;
inline constexpr std::int32_t kNoSecondaryParent = -1;
inline constexpr std::uint32_t kNoControlPoint = 0xFFFFFFFFU;
inline constexpr float kSecondaryUnitTolerance = 1.0e-4F;
// Body flags: the body's bone is a bone of the render skeleton, that bone
// takes its pose from the body (an output bone), and the scene's wind moves
// the body.
inline constexpr std::uint32_t kSecondaryRenderBone = 1U;
inline constexpr std::uint32_t kSecondaryOutputBone = 2U;
inline constexpr std::uint32_t kSecondaryWindEnabled = 4U;
// The force, newtons, of a wind of unit speed on a body of unit wind scale
// (bw/animation/secondary_motion.hpp, contract 3).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimPhysicsSolver.cpp:880-885 (250 in
// centimetre units, 2.5 in metres)
inline constexpr float kWindUnitScale = 2.5F;

enum class SecondaryBodyKind : std::uint8_t { Root = 0, Dynamic = 1 };

// The frame a dynamic body's applied acceleration is stated in: Body, the
// body's own frame, which turns with the body (bw/physics/scene.hpp,
// contract 10).
enum class SecondaryForceFrame : std::uint8_t { Body = 0 };

// The space a rig simulates in (bw/animation/secondary_motion.hpp,
// contract 3): its character's (the character-to-world transform), the
// world's, or a base bone's (the character-to-world transform times the
// bone's model transform).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Public/BoneControllers/AnimNode_RigidBody.h:22-32
enum class SecondarySpace : std::uint8_t { Component = 0, World = 1, BaseBone = 2 };

struct SecondaryFrameRecord {
  std::array<float, 3> position{};
  std::array<float, 4> rotation{0.0F, 0.0F, 0.0F, 1.0F};
};
static_assert(sizeof(SecondaryFrameRecord) == 28);

// The original's wind values as the export states them. The game's wind
// driver reads the idle direction and strength, the gust duration, scale
// and ramp, the magnitude octaves and the octave multipliers; the runtime
// reads neither the noise octaves and frequency, nor gain, nor
// velocity_to_acceleration (the import folds the latter into each body's
// wind scale).
struct SecondaryWindRecord {
  std::array<float, 3> idle_direction{};
  float idle_strength{};
  std::array<float, 2> gust_strengths{};
  float gust_duration_seconds{};
  float gust_strength_scale{};
  float gust_ramp_slope{};
  float gust_ramp_offset{};
  float gain{};
  float velocity_to_acceleration{};
  std::uint32_t magnitude_octaves{};
  float magnitude_frequency{};
  std::uint32_t noise_octaves{};
  float noise_frequency{};
  float octave_frequency_multiplier{};
  float octave_weight_multiplier{};
};
static_assert(sizeof(SecondaryWindRecord) == 72);

struct SecondaryPayloadHeader {
  std::uint32_t body_count{};
  std::uint32_t collider_count{};
  std::uint32_t attachment_count{};
  std::uint32_t disabled_pair_count{};
  std::uint32_t bodies_offset{};
  std::uint32_t colliders_offset{};
  std::uint32_t attachments_offset{};
  std::uint32_t disabled_pairs_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t string_bytes{};
  std::uint32_t velocity_iterations{};
  std::uint32_t position_iterations{};
  std::uint64_t skeleton_names_hash{};
  float step_seconds{};
  // The continuous velocity decay rate d, s^-1, of every dynamic body's
  // linear and angular velocity.
  float decay_rate{};
  float friction{};
  float restitution{};
  float floor_offset{};
  std::array<float, 3> gravity{};
  SecondaryWindRecord wind{};
  // The simulation space, a SecondarySpace, and the base bone's name in the
  // string table (offset and length 0 unless the space is BaseBone).
  std::uint32_t simulation_space{};
  std::uint32_t base_bone_offset{};
  std::uint32_t base_bone_length{};
  // The seed of every body's wind adaption (bw/animation/secondary_motion.hpp,
  // contract 3).
  std::uint32_t wind_seed{};
  // The space's motion felt by the dynamic bodies (secondary_motion.hpp,
  // contract 3): a uniform world force, newtons; the scale of the
  // character's acceleration and of its velocity, s^-1, per axis of the
  // simulation space; and the clamp of the acceleration they make, m s^-2,
  // per axis (none when all three are nearly 0).
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Public/BoneControllers/AnimNode_RigidBody.h:227-241
  std::array<float, 3> external_force{};
  std::array<float, 3> linear_acceleration_scale{};
  std::array<float, 3> linear_velocity_scale{};
  std::array<float, 3> applied_acceleration_clamp{};
};
static_assert(sizeof(SecondaryPayloadHeader) == 224);
static_assert(std::is_trivially_copyable_v<SecondaryPayloadHeader>);

struct SecondaryBodyRecord {
  std::uint32_t node{};
  std::uint32_t kind{};
  std::uint32_t name_offset{};
  std::uint32_t name_length{};
  std::uint32_t flags{};
  std::int32_t parent{kNoSecondaryParent};
  std::uint32_t control_point{kNoControlPoint};
  std::uint32_t collision_mask{};
  std::uint32_t collider_bits{};
  // The body's frame at bind.
  SecondaryFrameRecord bind{};
  // A root: its node's frame in the body. A dynamic body: identity.
  SecondaryFrameRecord node_offset{};
  // A dynamic body's capsule in its frame: centre, unit axis, the
  // cylinder's half height and the radius.
  std::array<float, 3> capsule_centre{};
  std::array<float, 3> capsule_axis{};
  float half_height{};
  float radius{};
  float mass{};
  // The inertia about the centre of mass, diagonal in the frame
  // inertia_rotation turns into the body's.
  std::array<float, 3> inertia{};
  std::array<float, 4> inertia_rotation{0.0F, 0.0F, 0.0F, 1.0F};
  // The joint to the parent: its frame in the parent body and in this one
  // (x the twist axis, the rest segment direction; y and z the swing
  // axes), each swing's limit, and the motor's inertia-normalised rest
  // stiffness about y and z, s^-2. Twist and linear motion are locked.
  SecondaryFrameRecord frame_in_parent{};
  SecondaryFrameRecord frame_in_child{};
  std::array<float, 2> swing_limits{};
  std::array<float, 2> rest_stiffness{};
  // Always 0. The segment's length, metres, and the wind scale: the wind's
  // force on the body per kWindUnitScale newtons a unit of wind speed.
  std::uint32_t reserved{};
  float segment_length{};
  float wind_scale{};
  // A dynamic body's contact sphere in its frame: its centre and radius.
  // The capsule above gives the body's mass, centre of mass and inertia
  // and never collides.
  std::array<float, 3> contact_centre{};
  float contact_radius{};
  // A dynamic body's applied acceleration, m s^-2, and the frame it is
  // stated in, a SecondaryForceFrame: a force of the body's mass times it
  // acts at its centre of mass every step (bw/physics/scene.hpp, contract
  // 10). A root's is zero.
  std::array<float, 3> applied_acceleration{};
  std::uint32_t applied_acceleration_frame{};
};
static_assert(sizeof(SecondaryBodyRecord) == 272);
static_assert(std::is_trivially_copyable_v<SecondaryBodyRecord>);

struct SecondaryColliderRecord {
  std::uint32_t name_offset{};
  std::uint32_t name_length{};
  // The collider body's frame at bind, which is its bone's.
  SecondaryFrameRecord bind{};
  std::array<float, 3> centre{};
  std::array<float, 3> axis{};
  float half_length{};
  // The radius the capsule collides with, and the source's, which it is
  // never above.
  float radius{};
  float source_radius{};
};
static_assert(sizeof(SecondaryColliderRecord) == 72);
static_assert(std::is_trivially_copyable_v<SecondaryColliderRecord>);

struct SecondaryAttachmentRecord {
  std::uint32_t a{};
  std::uint32_t b{};
  float rest_length{};
  // The mass-normalised distance stiffness, s^-2.
  float stiffness{};
};
static_assert(sizeof(SecondaryAttachmentRecord) == 16);

struct SecondaryPairRecord {
  std::uint32_t a{};
  std::uint32_t b{};
};
static_assert(sizeof(SecondaryPairRecord) == 8);

enum class SecondaryAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  CountInvalid,
  NameInvalid,
  BodyInvalid,
  ColliderInvalid,
  AttachmentInvalid,
  PairInvalid,
  ParameterInvalid,
};

struct SecondaryAssetFailure {
  SecondaryAssetError error{SecondaryAssetError::None};
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == SecondaryAssetError::None; }
};

class SecondaryAssetView {
public:
  SecondaryAssetView() = default;
  [[nodiscard]] const SecondaryPayloadHeader& header() const noexcept { return header_; }
  [[nodiscard]] std::uint32_t body_count() const noexcept { return header_.body_count; }
  [[nodiscard]] std::uint32_t collider_count() const noexcept { return header_.collider_count; }
  [[nodiscard]] std::uint32_t attachment_count() const noexcept { return header_.attachment_count; }
  [[nodiscard]] std::uint32_t disabled_pair_count() const noexcept {
    return header_.disabled_pair_count;
  }
  // Preconditions: each index is below its table's count.
  [[nodiscard]] SecondaryBodyRecord body(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view body_name(std::uint32_t index) const noexcept;
  [[nodiscard]] SecondaryColliderRecord collider(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view collider_name(std::uint32_t index) const noexcept;
  // The base bone's name; empty unless the space is BaseBone.
  [[nodiscard]] std::string_view base_bone_name() const noexcept;
  [[nodiscard]] SecondaryAttachmentRecord attachment(std::uint32_t index) const noexcept;
  [[nodiscard]] SecondaryPairRecord disabled_pair(std::uint32_t index) const noexcept;

private:
  friend SecondaryAssetFailure decode_secondary_asset(std::span<const std::byte>,
                                                      SecondaryAssetView&) noexcept;
  std::span<const std::byte> payload_{};
  SecondaryPayloadHeader header_{};
};

[[nodiscard]] SecondaryAssetFailure decode_secondary_asset(std::span<const std::byte> payload,
                                                           SecondaryAssetView& view) noexcept;

// Contract 9's settings, metres and kilograms: the correction distance,
// the largest rotation to translation ratio and the tolerances below which
// a body keeps its own inertia.
inline constexpr float kConditioningDistance = 0.2F;
inline constexpr float kConditioningRotationRatio = 2.5F;
inline constexpr float kConditioningInverseMass = 1.0e-20F;
inline constexpr float kConditioningInverseInertia = 1.0F;
inline constexpr float kConditioningExtent = 1.0e-10F;

struct SecondarySolverInertia {
  // In the body's principal frame: E, metres; the inverse scale; the
  // inertia the solver is given, kg m^2.
  std::array<float, 3> extents{};
  std::array<float, 3> inverse_scale{1.0F, 1.0F, 1.0F};
  std::array<float, 3> inertia{};
};

// Contract 9. Precondition: `body` names a dynamic body of a decoded asset.
[[nodiscard]] SecondarySolverInertia secondary_solver_inertia(const SecondaryAssetView& asset,
                                                              std::uint32_t body);

// Contract 10's ratios: the lightest a parent may be against its child, and
// the largest ratio of one body's principal inertias.
inline constexpr double kJointMinParentMassRatio = 0.2;
inline constexpr double kJointMaxInertiaRatio = 5.0;

// One end of a joint: inverse mass, kg^-1, and principal inverse inertias,
// (kg m^2)^-1, in the body's principal frame.
struct SecondaryJointMass {
  float inverse_mass{};
  std::array<float, 3> inverse_inertia{};
};

struct SecondaryJointConditioning {
  SecondaryJointMass parent{};
  SecondaryJointMass child{};
};

// Contract 10.
[[nodiscard]] SecondaryJointConditioning
secondary_joint_conditioning(const SecondaryJointMass& parent,
                             const SecondaryJointMass& child) noexcept;

} // namespace bw::physics
#endif

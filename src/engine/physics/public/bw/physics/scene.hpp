#ifndef BW_PHYSICS_SCENE_HPP
#define BW_PHYSICS_SCENE_HPP

#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/hit.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/secondary_asset.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#if BW_CAPTURE_TRACE
#include <vector>
#endif

// Responsibility: the one scene of bodies a world has and the queries asked
// of it (docs/architecture/physics.md, invariants 1, 2, 4 to 12, 35 and
// 36, and "Secondary motion"). The scene holds profiles, descriptions and
// static bodies, and answers line traces, sweeps and overlaps; it also
// holds the characters' secondary rigs and steps them. A solver library
// sits behind it; none of its types is named here. The scene holds no
// rule about what a hit means.
//
// Contract.
//   1. The backend. Backend::start(allocator) registers the solver
//      library once for the process, with `allocator` as the only source
//      of the memory the library allocates, and gives the object that keeps it
//      registered; destroying it ends the registration. The allocator is
//      observed and outlives the backend. BackendAlreadyStarted, and
//      nothing registered, when a backend is alive. Every scene is
//      created from a backend and is destroyed before it.
//   2. Profiles. add_profile(profile) copies it and gives its id;
//      DuplicateProfile for a name already added, ProfilesFull at
//      capacity. find_profile(name) is its id, or kNoProfile when no
//      profile has that name. Precondition: the profile's channel is
//      below kMaxChannels.
//   3. Descriptions. add_description(source) checks the source
//      (bw/physics/description.hpp, contract 4), copies the meshes its use
//      reads and builds them in the solver, and gives the description's
//      id. A triangle the solver cannot hold (one whose area is under the
//      solver's threshold, or one two of whose corners fall together in
//      the solver's own precision) is
//      left out: DescriptionResult::faces_removed counts them, and a
//      hit's face still names a triangle by its place in the source's
//      list. A mesh left with no triangle is MeshBuildFailed.
//      DescriptionInvalid carries the check's failure; MeshBuildFailed
//      carries the mesh and the solver's text when the solver refuses a
//      mesh that passed the check; DescriptionsFull at capacity. On a
//      failure nothing is added. The source's storage is not kept.
//   4. Bodies. add_body(description) makes a static body at a location
//      and a rotation and gives its id. Ids are given in order of
//      creation, from 0. A body that names a profile takes the profile's
//      enabled mode, channel and responses; otherwise its own.
//      UnknownDescription for a description id the scene did not give;
//      UnknownProfile for a profile id that is neither kNoProfile nor one
//      the scene gave; BodiesFull at capacity. On a failure nothing is
//      added. A body whose enabled mode is None answers no query. A body
//      is met by queries from the call that added it. Precondition: the
//      rotation is a unit quaternion and the channel is below
//      kMaxChannels.
//   5. Queries. trace(from, to, ...) asks a line; sweep(shape, from, to,
//      rotation, ...) moves a shape from `from` to `to` at a fixed
//      rotation; overlap(shape, at, rotation, ...) rests a shape. Each
//      meets a body's shape when all of these hold: the body's enabled
//      mode is Queries; the shape is the mesh the query's complexity
//      reads under the description's use (description.hpp, contract 2);
//      the body is not one the options ignore; the two masks share no
//      bit; and the answer of the two sides is not Ignore
//      (bw/physics/channels.hpp). A hit is filled as bw/physics/hit.hpp
//      states. By mode:
//        Test    writes no hit; `blocking` says whether a blocking hit
//                exists; count is 0.
//        Single  writes the blocking hit of least fraction, a blocking
//                start in penetration included whatever the options say,
//                into out[0]; count is 1 and `blocking` true when there
//                is one, else 0 and false.
//                Precondition: `out` holds at least one hit.
//        Multi   writes the hits in the order of hit.hpp contract 10, as
//                many as `out` holds; count is how many were written;
//                `blocking` says whether a blocking hit is among all the
//                hits; `truncated` says there were more than `out` holds,
//                the ones written being the first in order.
//      An overlap's hits come in no promised order, with none dropped.
//      Precondition: an overlap is asked as Test or Multi.
//   6. A trace whose ends are equal meets nothing. A sweep whose ends are
//      equal reports only what its shape overlaps there, as starts in
//      penetration (hit.hpp, contract 5).
//   7. A trace or a moving sweep meets a triangle when it moves against
//      the triangle's front (description.hpp, contract 1), and from
//      behind only when its description is double-sided; that holds for
//      a triangle the sweep starts overlapping too. A shape at rest, an
//      overlap or a sweep of no length, meets a triangle from either
//      side.
//   8. Queries change nothing a later query reads: the same query of the
//      same scene gives the same result. They are asked from one thread
//      at a time. Hits are written into the caller's span; the solver's
//      walk of the scene allocates, through the backend's allocator, only
//      when it outgrows its fixed local buffer.
//   9. Failures are PhysicsError by name; no call falls back. A backend
//      and a scene are created into unique_ptrs and are neither copied
//      nor moved.
//  10. Secondary rigs, one a character instance; two instances of one
//      asset share nothing but the asset. add_secondary_rig(asset, bodies,
//      colliders, floor) makes the rig the asset states
//      (bw/physics/secondary_asset.hpp) with each body and collider at its
//      world place and the rig's floor top at height `floor`, level and
//      under the rig wherever it stands: roots,
//      colliders and the floor kinematic, the rest dynamic bodies jointed
//      to their parents (swings limited to a pyramid: the rotation of the
//      body's joint frame in its parent's, its twist about x taken off,
//      leaves a swing S with S.x = 0 and S.w >= 0, and 4 atan2(S.y, 1 +
//      S.w) is held within the body's swing limit about y and 4 atan2(S.z,
//      1 + S.w) within its limit about z; twist and position
//      locked, a swing motor of the body's inertia-normalised rest
//      stiffness and no damping, each joint solved with its own mass
//      properties, secondary_asset.hpp contract 10), each colliding through
//      its contact sphere with its mass, centre of mass and inertia its
//      capsule's, the attachments mass-normalised distance springs between
//      body origins, the asset's disabled pairs not colliding, its friction
//      and restitution, its gravity (along the scene's); at rest. Every rig
//      constraint is solved with 64 velocity and 64 position iterations of
//      its own, the scene keeping its own; the joints nearer the root solve
//      after those below them, every joint after the attachments.
//      A rig simulates in a space that moves (bw/physics/secondary_asset.hpp,
//      SecondarySpace): before what it sets, drive_secondary_rig carries
//      every root, dynamic body and collider of the rig rigidly by the
//      space's move from drive.space_from to drive.space_to (a point p goes
//      to to.position + to.rotation from.rotation^-1 (p - from.position),
//      each rotation turned by to.rotation from.rotation^-1) and turns each
//      dynamic body's velocities by the same rotation, so moving the space
//      adds no velocity; the floor, which stands in the character's frame,
//      is not carried. Equal places carry nothing.
//      SecondaryRigInvalid when a span's length is not the asset's
//      count, a place is not finite or its rotation not unit, the asset's
//      gravity is not along the scene's or its iterations are not the
//      scene's, its swing stiffnesses differ, or a dynamic body's
//      solver inertia (bw/physics/secondary_asset.hpp, contract 9, which
//      each dynamic body is given in place of its shape's) is not finite
//      and positive or is one the solver would replace with its own
//      default, or the solver installs principal inertias other than those
//      given (no body is simulated with an inertia it does not have);
//      SecondaryRigsFull when
//      the scene has no room for the rig's bodies (max_secondary_bodies,
//      each rig taking its bodies, its colliders and one floor). Rig bodies
//      are never met by a query (5). drive_secondary_rig(id, drive, h) sets
//      what the next step of h seconds takes: each root and collider, and
//      the floor at drive.floor, moves to its place over the step, a root
//      with the velocities that take it there in h (read after the step:
//      linear, its origin's move over h; angular, the rotation vector of
//      its new rotation times its old one's inverse over h), and no root or
//      collider is pushed; the floor stays under the rig without sliding
//      (it moves only to its height); each dynamic body's motor drives its
//      rotation relative to its parent's place toward drive.targets'
//      rotation (the limits clamp it), or with no targets toward its place in
//      drive.bodies, its animated rest frame; each dynamic body is pushed
//      at its centre of mass, once a step, by its mass times the sum of its
//      acceleration and its asset's applied acceleration
//      (bw/physics/secondary_asset.hpp) turned from the body's frame by the
//      body's rotation as the drive finds it, after the carry; its linear
//      and angular velocity decay by the factor exp(-d h) over the step, d
//      the asset's decay rate. step(h) advances
//      every rig by one update of h seconds; a rig not driven since the
//      last step keeps its kinematic bodies still and adds no push. After
//      the update, every step, each rig's joints are projected parent
//      before child (by joint depth from the root, then body index), every
//      joint measured from the poses the update left: each dynamic body
//      alone is moved, first by any error along an axis of its parent's
//      joint frame above 5 cm, then along those three axes in turn through
//      its own inverse mass and the sphere of its smallest inverse inertia,
//      then translated by what remains, its parent and its velocities
//      unchanged; a joint's
//      connector gap after the step is the arithmetic's rounding, not the
//      solver's residual. SecondaryProjectionFailed when a projection has
//      no finite result: that rig's bodies keep the update's places, the
//      rigs before it are projected, those after it are not.
//      read_secondary_rig(id, out) writes each body's world place, its
//      linear and angular velocity and its last projection: its joint's
//      connector gap before and after it, and the body's translation and
//      rotation by it (zeros for a root and after a reset).
//      reset_secondary_rig(id, drive) puts
//      every body at its place in drive.bodies and drive.colliders and the
//      floor at drive.floor, at rest, its pushes, contacts and its
//      constraints' accumulated impulses cleared. remove_secondary_rig(id)
//      takes the rig out; its id is not given again. UnknownSecondaryRig
//      for an id the scene did not give or has removed; SecondaryRigInvalid
//      for a drive whose spans do not match the rig's counts (targets empty
//      or one a body) or hold a value that is not finite or a target or a
//      space rotation that is not unit, or a step that is not finite and
//      above 0. A reset reads neither space place.
//  11. Development trace only (BW_CAPTURE_TRACE; a build without it has
//      none of this): read_secondary_carry(id, out) writes the rig's last
//      carry (10) as drive_secondary_rig made it: its two space places,
//      whether the places differed and the rig was moved, and each body's
//      and collider's place and velocities just before and just after it
//      (equal when nothing was carried; empty before the first drive), and
//      each body's force that drive added at its centre of mass as the
//      solver holds it, newtons, world axes (zero for a root). Reading
//      changes nothing. UnknownSecondaryRig as in 10.
//  12. Rig options. set_secondary_rig_options(id, options) sets one rig's
//      runtime options, taken by its next step; no other rig and no body
//      of the scene changes, and nothing is rebuilt. A rig is made with
//      the default options, under which its step is 10's unchanged.
//      gravity_scale multiplies the gravity 10 gives the rig's dynamic
//      bodies (the asset's, along the scene's), nothing else: not the
//      bodies' masses, not the asset, not the scene's gravity, not a
//      character's movement. With simulation_enabled false the rig's step
//      neither integrates nor projects it: its bodies keep their places
//      and velocities, it adds no push, its constraints accumulate
//      nothing, and read_secondary_rig reads them as they stand; drives and
//      resets are taken as 10 states, a reset placing the bodies at once.
//      UnknownSecondaryRig as in 10; SecondaryRigInvalid, and the options
//      unchanged, for a gravity scale that is not finite or is below 0.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:104-105,
// 807-809 (p.RigidBodyNode.GravityScale, default 1, multiplies the simulation space's gravity),
// 64, 524-526 (p.RigidBodyNode.EnableSimulation: a disabled node keeps its bodies and
// constraints and is not simulated).
// Departure: both are per rig here, given by the rig's owner (bw/world/secondary_rig.hpp), not
// process-wide variables read inside the step.
//
// Core guidelines read: I.27 and C.122 (the solver sits behind an
// implementation pointer and names none of its types here), I.11 and R.20
// (owners are unique_ptrs), R.3 (the allocator is observed), E.27, F.21.
// Performance guidelines read: MEM.6 (the library allocates through the
// allocator it is handed, never the global heap), MEM.9 (every table is
// sized at creation; a query writes into the caller's span).
namespace bw::physics {

enum class PhysicsError : std::uint8_t {
  None,
  BackendAlreadyStarted,
  ProfilesFull,
  DuplicateProfile,
  UnknownProfile,
  DescriptionsFull,
  DescriptionInvalid,
  MeshBuildFailed,
  UnknownDescription,
  BodiesFull,
  SecondaryRigInvalid,
  SecondaryRigsFull,
  UnknownSecondaryRig,
  SecondaryProjectionFailed,
};

struct PhysicsFailure {
  PhysicsError error{PhysicsError::None};
  // DescriptionInvalid: the check's failure. MeshBuildFailed: its `mesh`
  // names the mesh.
  DescriptionFailure description{};
  // DuplicateProfile: the name. MeshBuildFailed: the solver's text, whose
  // wording is not part of the contract.
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == PhysicsError::None; }
};

class Backend;
struct BackendResult {
  std::unique_ptr<Backend> backend{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};

// Contract 1: the library's allocation functions set before any other
// call; its factory and types registered once, and torn down. No engine
// tasks are handed to the library (physics.md 35): a step runs it on the
// calling thread alone (contract 10).
class Backend {
public:
  [[nodiscard]] static BackendResult start(memory::Allocator& allocator);
  Backend(const Backend&) = delete;
  Backend& operator=(const Backend&) = delete;
  ~Backend();

private:
  Backend();
};

struct DescriptionId {
  std::uint32_t value{0xFFFFFFFFU};
  [[nodiscard]] friend constexpr bool operator==(DescriptionId, DescriptionId) noexcept = default;
};

// A body as it is made (physics.md 1): a description, a place, a channel,
// a response to every channel, a mask and an enabled mode; and the
// surface type of the faces whose mesh holds none. A profile's enabled
// mode, channel and responses are copied into the body.
//
// A body has no kind and nothing a simulated or kinematic body holds
// (physics.md 13 to 15: mass, damping, gravity, locked axes, continuous
// detection, the start state): every body made here is static; the
// simulated and kinematic bodies are a secondary rig's (contract 10), made
// from its asset. There are no per-shape enabled modes or
// responses (physics.md 3): a stage piece's meshes have no switches of
// their own. A body is not removed or moved: no caller does either before
// simulation.
struct BodyDescription {
  DescriptionId description{};
  math::Vector3f location{math::zero_init};
  math::Quaternion4f rotation{math::identity_init};
  // kNoProfile, or the profile the next three fields are taken from.
  ProfileId profile{};
  Enabled enabled{Enabled::Queries};
  Channel channel{kChannelWorldStatic};
  Responses responses{};
  Mask mask{};
  SurfaceType surface{};
};

struct ProfileResult {
  ProfileId id{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};
struct DescriptionResult {
  DescriptionId id{};
  // Contract 3: triangles the solver left out of the description's meshes.
  std::uint32_t faces_removed{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};
struct BodyResult {
  BodyId id{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};

struct SceneDescription {
  std::uint32_t max_profiles{16};
  std::uint32_t max_descriptions{64};
  std::uint32_t max_bodies{256};
  // Contract 10: the solver bodies every secondary rig may take together.
  std::uint32_t max_secondary_bodies{};
};

// Contract 10.
struct SecondaryRigId {
  std::uint32_t value{0xFFFFFFFFU};
  [[nodiscard]] friend constexpr bool operator==(SecondaryRigId, SecondaryRigId) noexcept = default;
};
struct SecondaryPlace {
  math::Vector3f position{math::zero_init};
  math::Quaternion4f rotation{math::identity_init};
};
// A dynamic body's last endpoint projection (contract 10): its joint's
// connector gap before and after, metres; its translation, metres, and the
// rotation vector it was turned by, radians, world axes.
struct SecondaryProjection {
  float gap_before{};
  float gap_after{};
  math::Vector3f translation{math::zero_init};
  math::Vector3f rotation{math::zero_init};
};
struct SecondaryBodyState {
  SecondaryPlace place{};
  math::Vector3f linear{math::zero_init};
  math::Vector3f angular{math::zero_init};
  SecondaryProjection projection{};
};
// A rig's places for a step or a reset: one a body, in the asset's order
// (a root's kinematic place, a dynamic body's animated rest frame), one a
// collider, an acceleration a body (read for dynamic bodies), the floor.
struct SecondaryDrive {
  std::span<const SecondaryPlace> bodies{};
  std::span<const SecondaryPlace> colliders{};
  std::span<const math::Vector3f> accelerations{};
  float floor{};
  // Each dynamic body's motor target, a world rotation taken relative to its
  // parent's place; empty: its place's rotation (contract 10).
  std::span<const math::Quaternion4f> targets{};
  // The simulation space's world place at the last drive or reset and now
  // (contract 10); equal: no carry.
  SecondaryPlace space_from{};
  SecondaryPlace space_to{};
};
#if BW_CAPTURE_TRACE
// Contract 11.
struct SecondaryCarryState {
  SecondaryPlace before{};
  SecondaryPlace after{};
  math::Vector3f linear_before{math::zero_init};
  math::Vector3f linear_after{math::zero_init};
  math::Vector3f angular_before{math::zero_init};
  math::Vector3f angular_after{math::zero_init};
};
struct SecondaryCarryTrace {
  SecondaryPlace from{};
  SecondaryPlace to{};
  bool carried{};
  std::vector<SecondaryCarryState> bodies{};
  std::vector<SecondaryCarryState> colliders{};
  std::vector<math::Vector3f> forces{};
};
#endif
// Contract 12.
struct SecondaryRigOptions {
  bool simulation_enabled{true};
  // Finite and not below 0.
  float gravity_scale{1.0F};
};
struct SecondaryRigResult {
  SecondaryRigId id{};
  PhysicsFailure failure{};
  [[nodiscard]] bool ok() const noexcept { return failure.ok(); }
};

// What a query gives back beside the hits it wrote (contract 5).
struct QueryResult {
  std::uint32_t count{};
  bool blocking{};
  bool truncated{};
};

class Scene {
public:
  // Contract 1: `backend` is observed and outlives the scene.
  [[nodiscard]] static std::unique_ptr<Scene> create(Backend& backend,
                                                     const SceneDescription& description);
  Scene(const Scene&) = delete;
  Scene& operator=(const Scene&) = delete;
  ~Scene();

  [[nodiscard]] ProfileResult add_profile(const Profile& profile);
  [[nodiscard]] ProfileId find_profile(std::string_view name) const noexcept;
  // Contract 3: only the geometry the use reads is made; triangles
  // discarded at the build are counted.
  [[nodiscard]] DescriptionResult add_description(const DescriptionSource& source);
  [[nodiscard]] BodyResult add_body(const BodyDescription& description);

  // Contract 5. Precondition, each query: the ends are finite; an ask by
  // profile names a profile of this scene; a shape meets query.hpp
  // contract 1; a rotation is a unit quaternion.
  QueryResult trace(const math::Vector3f& from, const math::Vector3f& to, const Ask& ask,
                    const QueryOptions& options, QueryMode mode, std::span<Hit> out) const;
  // No side test for a sweep of no length, and none for an overlap.
  QueryResult sweep(const QueryShape& shape, const math::Vector3f& from, const math::Vector3f& to,
                    const math::Quaternion4f& rotation, const Ask& ask, const QueryOptions& options,
                    QueryMode mode, std::span<Hit> out) const;
  // One result a body, a blocking one replacing an overlap. There is no
  // test that answers yes to an overlap that does not block: no caller asks
  // it.
  QueryResult overlap(const QueryShape& shape, const math::Vector3f& at,
                      const math::Quaternion4f& rotation, const Ask& ask,
                      const QueryOptions& options, QueryMode mode, std::span<Hit> out) const;

  // Contract 10.
  [[nodiscard]] SecondaryRigResult add_secondary_rig(const SecondaryAssetView& asset,
                                                     std::span<const SecondaryPlace> bodies,
                                                     std::span<const SecondaryPlace> colliders,
                                                     float floor);
  [[nodiscard]] PhysicsError drive_secondary_rig(SecondaryRigId id, const SecondaryDrive& drive,
                                                 float seconds);
  [[nodiscard]] PhysicsError step(float seconds);
  [[nodiscard]] PhysicsError read_secondary_rig(SecondaryRigId id,
                                                std::span<SecondaryBodyState> out) const;
  [[nodiscard]] PhysicsError reset_secondary_rig(SecondaryRigId id, const SecondaryDrive& drive);
  [[nodiscard]] PhysicsError remove_secondary_rig(SecondaryRigId id);
  // Contract 12.
  [[nodiscard]] PhysicsError set_secondary_rig_options(SecondaryRigId id,
                                                       const SecondaryRigOptions& options);
#if BW_CAPTURE_TRACE
  // Contract 11.
  [[nodiscard]] PhysicsError read_secondary_carry(SecondaryRigId id,
                                                  SecondaryCarryTrace& out) const;
#endif

private:
  Scene();
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace bw::physics
#endif

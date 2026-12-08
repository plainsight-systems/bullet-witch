#ifndef BW_PHYSICS_BACKEND_HPP
#define BW_PHYSICS_BACKEND_HPP

#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

// Responsibility: what the scene (scene.cpp) asks of the solver library
// behind it, in the engine's terms; the one implementation is under
// backends/jolt, the only place that names the library. Private to
// src/engine/physics: no public header includes it.
//
// Contract.
//   1. start(allocator) registers the library for the process with
//      `allocator` as its only memory source and returns true; false, and
//      nothing registered, when it is registered already. stop() ends the
//      registration; every World is destroyed before it.
//   2. World::create(max_bodies, max_rig_bodies) is the library's scene of
//      at most `max_bodies` static bodies and `max_rig_bodies` bodies of
//      secondary rigs (7).
//   3. build_mesh(positions, indices) builds a triangle mesh from three
//      floats a vertex and three indices a triangle, each triangle keeping
//      its position in `indices` as its face. A triangle the library cannot
//      hold, one of no area or one two of whose corners fall together in
//      its own precision, is left out and counted in faces_removed
//      (bw/physics/scene.hpp, contract 3). The result's error is the
//      library's text when it refuses the mesh, or ours when no triangle is
//      left, and empty otherwise. Precondition: every index names a vertex
//      and every coordinate is finite.
//      release_mesh(mesh) lets a mesh no body uses go; its handle is not
//      given again.
//   4. add_body(mesh, location, rotation, key) adds a static body of a mesh
//      built before, met by queries from this call on, and gives its
//      handle; no value when the library has no room. remove_body(handle)
//      takes it out again.
//   5. A query reports to a Visitor. It asks the library for the
//      triangles it meets, from both sides, over the bodies visitor.accept
//      admits. For each admitted body it calls begin_body with the limit
//      then, then hit for each triangle met whose key is under the current
//      limit, then end_body. A hit's key is its fraction, or minus its depth
//      for one that overlaps where the query starts, so a deeper overlap
//      comes first. The limit starts above every key; hit returns the limit
//      for the rest of that body's triangles and end_body the limit for the
//      bodies after it, at most the one begin_body was given; kStop ends the
//      query. The order of bodies and of triangles is the library's. A
//      query's walk of the scene allocates, through the registration's
//      allocator, only when it outgrows the library's fixed local buffer.
//      cast_ray(from, to, visitor) meets with a segment. Precondition: from
//      and to differ.
//      cast_shape(shape, from, to, rotation, visitor) moves a shape at a
//      fixed rotation. A triangle the shape overlaps at `from` is a hit at
//      fraction 0 with the separating axis and depth. Precondition: from
//      and to differ; the shape meets query.hpp contract 1.
//      collide_shape(shape, at, rotation, visitor) rests a shape: every hit
//      overlaps, at fraction 0, with its axis and depth.
//   6. A SolverHit is in world axes: `normal` is the unit direction from
//      the contact toward the query's shape, or zero when the library gives
//      no usable one; `point` the contact on the triangle; `depth` how far
//      the shapes overlap, 0 for a hit that does not.
//   7. Secondary rigs (bw/physics/scene.hpp, contract 10). add_rig(asset,
//      bodies, colliders, floor) makes one rig's library bodies, in node
//      order, at the given world places: a root a kinematic body of no
//      shape; a dynamic body its contact sphere in its frame, its centre
//      of mass its mass capsule's centre, its mass and inertia as stated,
//      cast along its motion each step (the library's linear cast), the
//      rig's friction and restitution, no sleep and the gravity factor that
//      makes the world's gravity the rig's; each collider a kinematic
//      capsule of its (shrunk) radius; one kinematic floor box whose top is
//      at `floor`, 100 m wide, centred on the point of a 25 m grid nearest
//      the rig's first root; each dynamic body's joint
//      (conditioned_joint.hpp), a swing-twist constraint of the joint
//      frames, its swings limited to a pyramid (conditioned_joint.hpp,
//      contract 5), its twist and position locked, its swing motor on with the
//      inertia-normalised rest stiffness and no damping, solved with the
//      joint's own mass properties (bw/physics/secondary_asset.hpp,
//      contract 10, from the installed inverse mass and principal inverse
//      inertias in the installed principal frame); each attachment a
//      distance constraint between the two body
//      origins held at its rest length by a mass-normalised spring of its
//      stiffness and no damping. Pairs the asset disables, and every pair
//      but a dynamic body with a collider, another dynamic body or the
//      floor, do not collide. Rig bodies are never met by a query (5).
//      No value when the library has no room, the asset's gravity is not
//      along the world's, its iterations differ from the world's, or a
//      dynamic body's solver inertia is one the library would replace with
//      its own (a principal inertia of squared length at or under its
//      near-zero bound), a joint's swing limits are not between the
//      library's locked and free angles, or a body's installed centre of mass is more than
//      a micrometre from its capsule's centre. Every rig constraint takes
//      kRigConstraintIterations velocity and position iterations; a main
//      joint's priority is 1 plus the joint edges below its child, an
//      attachment's 0.
//      carry_rig(rig, from, to) moves every root, dynamic body and collider
//      of the rig rigidly by the move from place `from` to place `to` (a
//      point p to to.position + R (p - from.position), R = to.rotation
//      from.rotation^-1, each rotation turned by R) through the body
//      interface, and turns each dynamic body's velocities by R; the floor
//      stays; nothing when the two places are equal. With BW_CAPTURE_TRACE
//      alone, it records the carry (bw/physics/scene.hpp, contract 11),
//      drive_rig records each body's force as the library holds it, and
//      read_carry(rig, out) copies that record.
//      drive_rig(rig, bodies, targets, colliders, accelerations, floor, h)
//      sets, for the next step of h seconds: each root and collider moving
//      to its place over h; the floor put at its grid point for the first
//      root with no velocity, then moving to its height over h; each
//      dynamic body's motor
//      target, its rotation in `targets` (its place's when empty) relative
//      to its parent's place; each dynamic body's one force, at its centre
//      of mass, its mass times its added acceleration plus its asset's
//      applied acceleration turned by the body's rotation at the call;
//      and every dynamic body's damping (1 - exp(-d h)) / h for the rig's
//      decay rate d. step(h) is one library update of h seconds, one
//      collision step, the rigs' iterations, on one thread; then, per rig,
//      every main joint's endpoint projection (conditioned_joint.hpp,
//      contract 4; every joint read from the poses the update left before
//      any is projected) in the order of
//      the joint's depth from its kinematic root and then the child's
//      index, each child's resulting place set on the body without a
//      velocity change and its remaining connector gap read back from the
//      bodies; false when a projection fails, that rig's bodies left at
//      the update's places and the rigs after it not projected. add_rig refuses a dynamic body
//      whose parents do not reach a root without a cycle. read_rig(rig, out) writes each body's
//      world place and velocities and its last projection (all zeros for a root, and after a
//      reset). reset_rig(rig, bodies, colliders, floor) puts every body, and the floor at its grid
//      point and height, at its place at rest, its
//      forces, contact cache and its constraints' warm start cleared. remove_rig(rig) takes the
//      rig's bodies and constraints out.
//   8. Rig options (bw/physics/scene.hpp, contract 12). set_rig_options(rig,
//      simulating, gravity_scale) takes effect at the next step: each
//      dynamic body's gravity factor is the one add_rig gave it times
//      gravity_scale; with simulating false, step leaves the rig out of the
//      library's update and out of the projection: its bodies are
//      deactivated for the update alone, so neither they nor the
//      constraints between them are solved, the forces its drives added are
//      dropped, and afterwards every body is active again with the place
//      and velocities it had before the step. A rig is made simulating at
//      scale 1, which changes nothing add_rig set. Precondition: the scale
//      is finite and not below 0.
namespace bw::physics::solver {

[[nodiscard]] bool start(memory::Allocator& allocator);
void stop() noexcept;

// The limit that ends a query (contract 5).
inline constexpr float kStop = -3.402823466e+38F;

struct SolverHit {
  std::uint32_t face{};
  float fraction{};
  float depth{};
  bool overlapping{};
  math::Vector3f normal{math::zero_init};
  math::Vector3f point{math::zero_init};
};

class Visitor {
public:
  [[nodiscard]] virtual bool accept(std::uint64_t key) const = 0;
  virtual void begin_body(std::uint64_t key, float limit) = 0;
  [[nodiscard]] virtual float hit(const SolverHit& hit, float limit) = 0;
  [[nodiscard]] virtual float end_body(float limit) = 0;

protected:
  Visitor() = default;
  Visitor(const Visitor&) = default;
  Visitor& operator=(const Visitor&) = default;
  ~Visitor() = default;
};

// A place in the world, and a rig body's place and velocities after a step
// (bw/physics/scene.hpp, contract 10).
using Place = SecondaryPlace;
using BodyState = SecondaryBodyState;

struct MeshResult {
  std::uint32_t mesh{};
  std::uint32_t faces_removed{};
  std::string error{};
  [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

class World {
public:
  [[nodiscard]] static std::unique_ptr<World> create(std::uint32_t max_bodies,
                                                     std::uint32_t max_rig_bodies);
  World(const World&) = delete;
  World& operator=(const World&) = delete;
  ~World();

  [[nodiscard]] MeshResult build_mesh(std::span<const float> positions,
                                      std::span<const std::uint32_t> indices);
  void release_mesh(std::uint32_t mesh) noexcept;
  [[nodiscard]] std::optional<std::uint32_t> add_body(std::uint32_t mesh,
                                                      const math::Vector3f& location,
                                                      const math::Quaternion4f& rotation,
                                                      std::uint64_t key);
  void remove_body(std::uint32_t body) noexcept;
  void cast_ray(const math::Vector3f& from, const math::Vector3f& to, Visitor& visitor) const;
  void cast_shape(const QueryShape& shape, const math::Vector3f& from, const math::Vector3f& to,
                  const math::Quaternion4f& rotation, Visitor& visitor) const;
  void collide_shape(const QueryShape& shape, const math::Vector3f& at,
                     const math::Quaternion4f& rotation, Visitor& visitor) const;
  [[nodiscard]] std::optional<std::uint32_t> add_rig(const SecondaryAssetView& asset,
                                                     std::span<const Place> bodies,
                                                     std::span<const Place> colliders, float floor);
  void carry_rig(std::uint32_t rig, const Place& from, const Place& to);
  void drive_rig(std::uint32_t rig, std::span<const Place> bodies,
                 std::span<const math::Quaternion4f> targets, std::span<const Place> colliders,
                 std::span<const math::Vector3f> accelerations, float floor, float seconds);
  [[nodiscard]] bool step(float seconds);
  void read_rig(std::uint32_t rig, std::span<BodyState> out) const;
  void reset_rig(std::uint32_t rig, std::span<const Place> bodies, std::span<const Place> colliders,
                 float floor);
  void remove_rig(std::uint32_t rig) noexcept;
  void set_rig_options(std::uint32_t rig, bool simulating, float gravity_scale);
#if BW_CAPTURE_TRACE
  void read_carry(std::uint32_t rig, SecondaryCarryTrace& out) const;
#endif

private:
  World();
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace bw::physics::solver
#endif

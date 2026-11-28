#ifndef BW_PHYSICS_BACKEND_HPP
#define BW_PHYSICS_BACKEND_HPP

#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/query.hpp"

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
//   2. World::create(max_bodies) is the library's scene of at most
//      `max_bodies` bodies, all static, none stepped.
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

struct MeshResult {
  std::uint32_t mesh{};
  std::uint32_t faces_removed{};
  std::string error{};
  [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

class World {
public:
  [[nodiscard]] static std::unique_ptr<World> create(std::uint32_t max_bodies);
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

private:
  World();
  struct State;
  std::unique_ptr<State> state_;
};

} // namespace bw::physics::solver
#endif

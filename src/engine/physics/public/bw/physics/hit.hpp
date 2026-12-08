#ifndef BW_PHYSICS_HIT_HPP
#define BW_PHYSICS_HIT_HPP

#include "bw/math/vector/vector3.hpp"

#include <cstddef>
#include <cstdint>
#include <span>

// Responsibility: what a query returns for one body it met, and the order
// several of them are returned in (docs/architecture/physics.md, Hit;
// invariants 8 to 11). The scene (bw/physics/scene.hpp) fills hits;
// order_hits is the pure function it orders them with.
//
// Contract.
//   1. A query returns at most one hit for one shape of one body. Where
//      the query meets several faces of the shape, the hit is the one of
//      least distance; for a sweep, among faces within kCoLocatedDistance
//      of that distance, the one whose normal most opposes the sweep's
//      direction. For a start in penetration it is the face deepest in
//      penetration.
//   2. fraction is how far along the query the hit happened, 0 at its
//      start and 1 at its end; distance is fraction times the query's
//      length, in metres; location is where the query's shape was then:
//      from + fraction * (to - from).
//   3. For a line trace, point equals location, and normal and
//      surface_normal are both the unit normal of the face met, on the
//      side the trace came from.
//   4. For a sweep that does not start in penetration, point is the place
//      of contact on the surface; normal is the unit direction from the
//      contact toward the swept shape; surface_normal is the unit normal
//      of the face met, on the side the sweep came from.
//   5. A sweep that starts overlapping a shape, asked with
//      find_initial_overlaps (bw/physics/query.hpp), returns for that
//      shape a hit with fraction 0, distance 0, start_penetrating true,
//      location the sweep's start, normal the unit direction that
//      separates the swept shape from the body, penetration_depth how far
//      along it in metres, surface_normal equal to normal, and point the
//      deepest place of contact. Where the solver gives no direction the
//      depth is 0 and the normal is (0, 0, 1), up, for a start that blocks;
//      for one that does not block it is the reverse of the sweep's
//      direction, or (0, 0, 1) for a sweep of no length. Asked without
//      find_initial_overlaps, a test and a query for every hit return no
//      hit for a shape the sweep starts overlapping; a query for the
//      first blocking hit returns it all the same.
//   6. blocking says the two sides' answer was Block
//      (bw/physics/channels.hpp); a hit that does not block is an
//      overlap.
//   7. face is the index of the triangle met in its mesh's own triangle
//      list (bw/physics/description.hpp), when the query asked for the
//      face; kNoFace otherwise. surface is the surface type of the face
//      met, or the body's where its mesh holds none per face, when the
//      query asked for the surface; kSurfaceDefault otherwise.
//   8. body is the body met and shape the index of its shape: 0 its
//      simple collision, 1 its complex mesh.
//   9. An overlap query's hit holds body, shape and blocking, with
//      fraction 0, start_penetrating true and every other field as a new
//      Hit has it.
//  10. order_hits(hits) puts hits in the order a query for every hit
//      returns them and gives the count kept: ascending fraction; at the
//      same fraction a hit that does not block before one that does; the
//      order of hits equal in both is not promised. Every hit after the first
//      blocking hit that does not start in penetration is dropped, so
//      that hit, when there is one, is last. A blocking hit that starts
//      in penetration drops nothing.
//
// Core guidelines read: F.21 (a hit is one struct), I.1 (order_hits reads
// its span and nothing else), Con.5. Performance guidelines read: MEM.9
// (hits are written into the caller's span; ordering allocates nothing).
namespace bw::physics {

struct BodyId {
  std::uint32_t value{0xFFFFFFFFU};
  [[nodiscard]] friend constexpr bool operator==(BodyId, BodyId) noexcept = default;
};
inline constexpr BodyId kNoBody{};

// A surface type: the part of a physical material a hit carries
// (physics.md, Physical material, invariant 11). What an id means is the
// game's. The rest of a physical material (friction, restitution, density
// and the like) acts in simulation, which nothing runs until the step
// exists. The hit carries the surface type itself, not the material.
struct SurfaceType {
  std::uint8_t value{};
  [[nodiscard]] friend constexpr bool operator==(SurfaceType, SurfaceType) noexcept = default;
};
inline constexpr SurfaceType kSurfaceDefault{};

inline constexpr std::uint32_t kNoFace = 0xFFFFFFFFU;

// Contract 1: a sweep's hits of one shape this close in distance, in
// metres, are at one place. The choice is among one shape's faces, each
// shape giving one hit (contract 1) before the hits are ordered.
inline constexpr float kCoLocatedDistance = 1.0e-8F;

// A hit names no bone and no piece of a breaking object: nothing in the
// scene has either until its slice. It holds no start or end: the caller
// holds them. A body id names the body. Every swept shape, a box included,
// gets the face's normal as surface_normal, as physics.md 8 states.
struct Hit {
  float fraction{1.0F};
  float distance{};
  math::Vector3f location{math::zero_init};
  math::Vector3f point{math::zero_init};
  math::Vector3f normal{math::zero_init};
  math::Vector3f surface_normal{math::zero_init};
  float penetration_depth{};
  // The index into the triangle list the mesh was made from.
  std::uint32_t face{kNoFace};
  BodyId body{};
  std::uint32_t shape{};
  SurfaceType surface{};
  bool blocking{};
  // With no direction from the solver: up and depth 0; for a start that
  // does not block, the reverse of the sweep, up when it has no length
  // (contract 5, which also says which modes drop a shape the sweep starts
  // overlapping). For a blocking start the solver's own normal stands; no
  // second normal is sought from the overlapping triangles.
  bool start_penetrating{};
};

// Contract 10. Reorders `hits` in place and returns how many, from the
// front, are kept. A blocking overlap at the start is kept and the sweep
// goes on to a blocking hit that does not overlap.
[[nodiscard]] std::size_t order_hits(std::span<Hit> hits) noexcept;

} // namespace bw::physics
#endif

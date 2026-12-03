#ifndef BW_PHYSICS_DESCRIPTION_HPP
#define BW_PHYSICS_DESCRIPTION_HPP

#include "bw/physics/hit.hpp"

#include <cstdint>
#include <span>

// Responsibility: a body's collision as it is handed to the scene
// (docs/architecture/physics.md, Description, Simple collision; invariants
// 2, 11 and 36): for a piece of a stage, a coarser triangle mesh as its
// simple collision, a complex triangle mesh, a surface type per face, and
// the flag saying which mesh answers simple queries and which complex
// ones. The scene (bw/physics/scene.hpp) copies what a source views;
// check_description is the pure part of loading one.
//
// Contract.
//   1. A mesh is vertices, three floats each (x, y, z, metres, in the
//      body's own axes, the engine's frame), and triangles, three vertex
//      indices each. A triangle's front is the side its (v1 - v0) x
//      (v2 - v0) points to (vector3.hpp's cross). A face's index is its
//      triangle's
//      position in `indices`. `surfaces` is empty, or holds one surface
//      type per triangle in the same order.
//   2. `use` says which mesh a query reads (bw/physics/query.hpp,
//      Complexity):
//        SimpleAndComplex  a simple query reads the simple mesh, a
//                          complex query the complex mesh;
//        SimpleAsComplex   both read the simple mesh;
//        ComplexAsSimple   both read the complex mesh.
//      SimpleAsComplex with no simple mesh and ComplexAsSimple with no
//      complex mesh read, for both, the mesh the description does hold.
//      Otherwise a query that reads a mesh the description does not hold
//      meets nothing of the body.
//   3. `double_sided` says whether a trace or a sweep meets a triangle
//      from behind as well as from its front. A face met from behind
//      gives its normal turned toward the query's start.
//   4. check_description names a rule a source breaks; with several
//      broken, which one is named is not promised. Each failure carries
//      the mesh (0 simple, 1 complex) and, where it has one, the index of
//      the vertex or triangle:
//        NoMesh               both meshes are empty;
//        PositionCountInvalid a positions length that is not a multiple
//                             of three;
//        IndexCountInvalid    an indices length that is not a multiple of
//                             three, or indices with no positions;
//        VertexNotFinite      a coordinate that is not finite (index the
//                             vertex);
//        IndexOutOfRange      an index at or past the vertex count (index
//                             the triangle);
//        SurfaceCountInvalid  surfaces that are not empty and not one per
//                             triangle.
//      A source that passes can still be refused by the solver when the
//      scene builds it (scene.hpp, MeshBuildFailed).
//
// Core guidelines read: I.1 and Con.5 (the check reads its argument and
// nothing else), E.27 (one name per rule), F.24 (spans view the caller's
// storage). Performance guidelines read: CDSA.32 (the source views the
// payload's arrays as they are stored; nothing is copied to check).
namespace bw::physics {

// There is no default use read from a project setting: a description names
// its use.
enum class CollisionUse : std::uint8_t {
  SimpleAndComplex = 0,
  SimpleAsComplex = 1,
  ComplexAsSimple = 2,
};

// Vertices, three indices a triangle, one surface entry a triangle. The
// per-face entry is the surface type itself, not an index into material
// slots: there are no slots here until physical materials are whole.
struct TriangleMeshSource {
  std::span<const float> positions{};
  std::span<const std::uint32_t> indices{};
  std::span<const SurfaceType> surfaces{};
  [[nodiscard]] bool empty() const noexcept { return indices.empty(); }
};

// One description shared by bodies: double-sided or not, a simple and a
// complex triangle mesh. It holds no simple shapes (spheres, boxes,
// capsules, hulls): a stage piece holds triangle meshes only; shapes belong
// to objects and characters. It holds no scale: no body is placed scaled.
// The simple collision of a stage piece as a second triangle mesh is
// physics.md 2.
struct DescriptionSource {
  TriangleMeshSource simple{};
  TriangleMeshSource complex{};
  CollisionUse use{CollisionUse::SimpleAndComplex};
  bool double_sided{};
};

enum class DescriptionError : std::uint8_t {
  None,
  NoMesh,
  PositionCountInvalid,
  IndexCountInvalid,
  VertexNotFinite,
  IndexOutOfRange,
  SurfaceCountInvalid,
};

struct DescriptionFailure {
  DescriptionError error{DescriptionError::None};
  // 0 the simple mesh, 1 the complex mesh.
  std::uint32_t mesh{};
  // The vertex or triangle, where the error has one.
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == DescriptionError::None; }
};

// Contract 4.
[[nodiscard]] DescriptionFailure check_description(const DescriptionSource& source) noexcept;

} // namespace bw::physics
#endif

// The check of a description's source (bw/physics/description.hpp,
// contract 4).
#include "bw/physics/description.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace bw::physics {
namespace {

DescriptionFailure failure(DescriptionError error, std::uint32_t mesh, std::uint32_t index) {
  return DescriptionFailure{error, mesh, index};
}

// The rules that hold for one mesh by itself: three indices a triangle, one
// surface entry a triangle. Triangles are not welded or removed here: a
// source is handed to the solver as it is, which leaves out the triangles it
// cannot hold and the scene counts them (scene.hpp, contract 3:
// faces_removed; MeshBuildFailed for a mesh left with none).
DescriptionFailure check_mesh(const TriangleMeshSource& mesh, std::uint32_t which) {
  if (mesh.positions.size() % 3U != 0U) {
    return failure(DescriptionError::PositionCountInvalid, which, 0);
  }
  if (mesh.indices.size() % 3U != 0U || (!mesh.indices.empty() && mesh.positions.empty())) {
    return failure(DescriptionError::IndexCountInvalid, which, 0);
  }
  const std::size_t vertices = mesh.positions.size() / 3U;
  for (std::size_t vertex = 0; vertex < vertices; ++vertex) {
    for (std::size_t axis = 0; axis < 3U; ++axis) {
      if (!std::isfinite(mesh.positions[vertex * 3U + axis])) {
        return failure(DescriptionError::VertexNotFinite, which,
                       static_cast<std::uint32_t>(vertex));
      }
    }
  }
  const std::size_t triangles = mesh.indices.size() / 3U;
  for (std::size_t index = 0; index < mesh.indices.size(); ++index) {
    if (mesh.indices[index] >= vertices) {
      return failure(DescriptionError::IndexOutOfRange, which,
                     static_cast<std::uint32_t>(index / 3U));
    }
  }
  if (!mesh.surfaces.empty() && mesh.surfaces.size() != triangles) {
    return failure(DescriptionError::SurfaceCountInvalid, which, 0);
  }
  return DescriptionFailure{};
}

} // namespace

// The simple shapes are made unless complex answers both, the mesh made
// unless simple answers both; each is made all the same when it is the only
// one held, so a use that names an absent mesh is no error (description.hpp,
// contract 2).
DescriptionFailure check_description(const DescriptionSource& source) noexcept {
  if (source.simple.empty() && source.complex.empty()) {
    return failure(DescriptionError::NoMesh, 0, 0);
  }
  const std::array<const TriangleMeshSource*, 2> meshes{&source.simple, &source.complex};
  for (std::uint32_t which = 0; which < meshes.size(); ++which) {
    const DescriptionFailure checked = check_mesh(*meshes[which], which);
    if (!checked.ok()) {
      return checked;
    }
  }
  return DescriptionFailure{};
}

} // namespace bw::physics

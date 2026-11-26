// The reader of the collision payload (bw/physics/collision_asset.hpp).
#include "bw/physics/collision_asset.hpp"

#include "bw/content/collision_payload.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/hit.hpp"

#include <cstdint>
#include <span>
#include <type_traits>

namespace bw::physics {
namespace {

// A surface type is its one byte, so the payload's surface bytes are viewed
// as surface types where they are stored (contract 1: nothing is copied).
static_assert(sizeof(SurfaceType) == 1U && alignof(SurfaceType) == 1U);
static_assert(std::is_trivially_copyable_v<SurfaceType> && std::is_standard_layout_v<SurfaceType>);

TriangleMeshSource mesh_source(const content::CollisionPayloadView& view,
                               const content::CollisionMeshRange& range) noexcept {
  TriangleMeshSource mesh{};
  mesh.positions = view.positions(range);
  mesh.indices = view.indices(range);
  const std::span<const std::uint8_t> surfaces = view.surfaces(range);
  mesh.surfaces = std::span<const SurfaceType>(
      reinterpret_cast<const SurfaceType*>(surfaces.data()), surfaces.size());
  return mesh;
}

} // namespace

DescriptionSource description_source(const content::CollisionPayloadView& view,
                                     std::uint32_t part) noexcept {
  const content::CollisionPartRecord record = view.part(part);
  DescriptionSource source{};
  source.simple = mesh_source(view, record.simple);
  source.complex = mesh_source(view, record.complex);
  source.use = static_cast<CollisionUse>(record.use);
  source.double_sided = record.double_sided != 0U;
  return source;
}

} // namespace bw::physics

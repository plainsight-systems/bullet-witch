#ifndef BW_PHYSICS_COLLISION_ASSET_HPP
#define BW_PHYSICS_COLLISION_ASSET_HPP

#include "bw/content/collision_payload.hpp"
#include "bw/physics/description.hpp"

#include <cstdint>

// Responsibility: the reader of the collision payload
// (docs/architecture/physics.md, "Readers of those payloads |
// src/engine/physics"): one part of a decoded payload
// (bw/content/collision_payload.hpp) as the description source the scene
// takes (bw/physics/description.hpp).
//
// Contract.
//   1. description_source(view, part) views the part's simple and complex
//      meshes in the payload: its positions and indices as they are
//      stored, each surface byte as a surface type, the part's use and
//      whether it is double-sided. Nothing is copied; the payload
//      outlives the source. Precondition: `view` decoded and `part` is
//      below its part count.
//   2. The part's category is the view's (CollisionPartRecord::category);
//      what a category means is the game's.
//
// Core guidelines read: F.24 (the source's spans view the payload), I.1.
// Performance guidelines read: CDSA.32 (the payload's arrays are handed
// on as they are stored).
namespace bw::physics {

[[nodiscard]] DescriptionSource description_source(const content::CollisionPayloadView& view,
                                                   std::uint32_t part) noexcept;

} // namespace bw::physics
#endif

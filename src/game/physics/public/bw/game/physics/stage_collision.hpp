#ifndef BW_GAME_PHYSICS_STAGE_COLLISION_HPP
#define BW_GAME_PHYSICS_STAGE_COLLISION_HPP

#include "bw/content/collision_payload.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/scene.hpp"

#include <cstdint>
#include <span>
#include <string_view>

// Responsibility: what a stage piece's collision is to the game
// (docs/architecture/physics.md, "The game's channels, profiles, surface
// types, and its tables by body and shape | src/game"): the profiles a
// piece's bodies take, which profile a part's category gives, and the
// making of a piece's bodies in a scene.
//
// Contract.
//   1. stage_profiles() is the game's two stage profiles. kProfileStage:
//      the static world channel, answering queries, Block to every
//      channel. kProfileStageCameraPasses: the same, with Ignore to the
//      camera channel.
//   2. stage_profile_name(category) is kProfileStageCameraPasses when the
//      category holds kCategoryCameraPasses and kProfileStage otherwise.
//   3. add_stage_profiles(scene) adds stage_profiles() to the scene and
//      returns the first failure. Called once for a scene.
//   4. add_stage_piece(scene, view) adds, for each part of a decoded
//      collision payload in part order, a description from the part
//      (bw/physics/collision_asset.hpp) and one body of it at the origin
//      with no rotation, with the profile its category gives, no mask and
//      the default surface. It stops at the first failure, which carries
//      the part; the parts before it stay added, and so does the failing
//      part's description when it was its body that failed. Precondition:
//      add_stage_profiles was called on the scene.
//
// The values, each read from the shipped game: the game sorts a stage's
// collision shapes by the first three characters of their names into
// words of bits, and each of its queries skips the shapes that hold a bit
// of the query's own word. The camera's word is 0x2000, which the shapes
// named `pc_`, `ne_`, `nc_` and `cc_` hold. The bits 0x1000, 0x200 and
// 0x100 sort shapes for the player's and other characters' queries and
// are read when those queries exist.
namespace bw::game {

inline constexpr std::string_view kProfileStage = "stage";
inline constexpr std::string_view kProfileStageCameraPasses = "stage.camera_passes";

// The bit of a part's category that says the camera's sweeps pass it.
inline constexpr std::uint32_t kCategoryCameraPasses = 0x2000U;

[[nodiscard]] std::span<const physics::Profile> stage_profiles() noexcept;

[[nodiscard]] constexpr std::string_view stage_profile_name(std::uint32_t category) noexcept {
  return (category & kCategoryCameraPasses) != 0U ? kProfileStageCameraPasses : kProfileStage;
}

[[nodiscard]] physics::PhysicsFailure add_stage_profiles(physics::Scene& scene);

struct StagePieceFailure {
  physics::PhysicsFailure physics{};
  // The part whose description or body failed.
  std::uint32_t part{};
  [[nodiscard]] bool ok() const noexcept { return physics.ok(); }
};

[[nodiscard]] StagePieceFailure add_stage_piece(physics::Scene& scene,
                                                const content::CollisionPayloadView& view);

} // namespace bw::game
#endif

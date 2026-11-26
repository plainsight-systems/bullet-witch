// What a stage piece's collision is to the game
// (bw/game/physics/stage_collision.hpp).
#include "bw/game/physics/stage_collision.hpp"

#include "bw/content/collision_payload.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/collision_asset.hpp"
#include "bw/physics/scene.hpp"

#include <array>
#include <cstdint>
#include <span>

namespace bw::game {
namespace {

// Contract 1: the static world, answering queries, blocking every channel;
// the camera's sweeps pass the second.
constexpr physics::Profile stage_profile() noexcept {
  physics::Profile profile{};
  profile.name = kProfileStage;
  profile.enabled = physics::Enabled::Queries;
  profile.channel = physics::kChannelWorldStatic;
  profile.responses = physics::Responses{};
  return profile;
}

constexpr physics::Profile camera_passes_profile() noexcept {
  physics::Profile profile = stage_profile();
  profile.name = kProfileStageCameraPasses;
  profile.responses.set(physics::kChannelCamera, physics::Response::Ignore);
  return profile;
}

constexpr std::array kProfiles{stage_profile(), camera_passes_profile()};

} // namespace

std::span<const physics::Profile> stage_profiles() noexcept { return kProfiles; }

physics::PhysicsFailure add_stage_profiles(physics::Scene& scene) {
  for (const physics::Profile& profile : kProfiles) {
    physics::ProfileResult added = scene.add_profile(profile);
    if (!added.ok()) {
      return added.failure;
    }
  }
  return physics::PhysicsFailure{};
}

StagePieceFailure add_stage_piece(physics::Scene& scene,
                                  const content::CollisionPayloadView& view) {
  for (std::uint32_t part = 0; part < view.part_count(); ++part) {
    physics::DescriptionResult description =
        scene.add_description(physics::description_source(view, part));
    if (!description.ok()) {
      return StagePieceFailure{description.failure, part};
    }
    physics::BodyDescription body{};
    body.description = description.id;
    body.profile = scene.find_profile(stage_profile_name(view.part(part).category));
    physics::BodyResult added = scene.add_body(body);
    if (!added.ok()) {
      return StagePieceFailure{added.failure, part};
    }
  }
  return StagePieceFailure{};
}

} // namespace bw::game

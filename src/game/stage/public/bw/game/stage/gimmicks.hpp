#ifndef BW_GAME_STAGE_GIMMICKS_HPP
#define BW_GAME_STAGE_GIMMICKS_HPP

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/pose.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/loader.hpp"
#include "bw/game/stage/stage_package.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/physics/scene.hpp"

#include <cstdint>
#include <span>
#include <string>
#include <vector>

// Responsibility: a stage's gimmicks at run time (docs/architecture/scene.md,
// "A stage", its gimmicks; bw/content/stage_asset.hpp, rule 10): each
// gimmick's definitions resident from the stage's load, no instance of it
// until the game starts its slot, and from then its collision met by
// queries and its parts drawn where its motion puts them. The game's
// gimmick start (the stage script's _StartGimmick) is start().
//
// Contract.
//   1. create(loader, package, out) loads, for each gimmick of the package
//      in order, its skeleton (made with make_skeleton) and its first clip,
//      when it names a skeleton and clips, and each of its resident
//      collisions, decoded. LoadFailed names the id and the loader's text,
//      DecodeFailed the id and the decoder's error. Every gimmick starts
//      inactive. On a failure `out` is empty.
//   2. start(slot) queues the start of every gimmick whose slot is
//      `slot` (a slot may hold several of the stage's gimmick models):
//      NotRegistered when no gimmick of the package has that slot,
//      AlreadyActive when one of them is active or queued, and then none
//      is queued. Nothing changes until the next update.
//   3. update(scene, step) first makes each queued gimmick active: each of
//      its resident collisions is added to `scene` as a stage piece
//      (bw/game/physics/stage_collision.hpp, add_stage_piece: static, at
//      its rest place), and its clip time is 0. PieceFailed names the
//      collision; the gimmicks after it stay queued. Then every active
//      gimmick's clip time, in frames, advances by step times the clip's
//      rate: a looping clip wraps at its end, any other holds there.
//      Precondition: the scene holds the stage profiles
//      (add_stage_profiles).
//   4. parts() is, after an update, one entry per part of every active
//      gimmick, gimmick by gimmick in package order and part by part in
//      the gimmick's order: the part's preload and the transform that
//      takes its vertices, which the export stores at the gimmick's rest
//      place, to where they stand: for a part on a joint, the joint's
//      skinning transform (bw/animation/pose.hpp, skinning_transforms) at
//      the clip's time, so the part moves rigidly with its joint; for a
//      blend part, or a gimmick with no clip, the identity: the cooked part
//      carries no vertex weights to follow the joints by, and stays at
//      rest.
//   5. active(slot) says whether the first gimmick of `slot` is active,
//      and collision_count(slot) how many resident collisions its
//      gimmicks add when they start (0 for a slot no gimmick has).
//
// Core guidelines read: I.1, E.27, C.41, F.20.
namespace bw::game {

enum class GimmickError : std::uint8_t {
  None,
  LoadFailed,
  DecodeFailed,
  NotRegistered,
  AlreadyActive,
  PieceFailed,
};

struct GimmickFailure {
  GimmickError error{GimmickError::None};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == GimmickError::None; }
};

struct GimmickPart {
  std::uint32_t preload{};
  math::Matrix4f transform{};
};

class StageGimmicks {
public:
  [[nodiscard]] static GimmickFailure create(const content::Loader& loader,
                                             const StagePackage& package, StageGimmicks& out);
  [[nodiscard]] GimmickError start(std::uint32_t slot);
  [[nodiscard]] GimmickFailure update(physics::Scene& scene, double step);
  [[nodiscard]] std::span<const GimmickPart> parts() const noexcept { return parts_; }
  [[nodiscard]] bool active(std::uint32_t slot) const noexcept;
  [[nodiscard]] std::uint32_t collision_count(std::uint32_t slot) const noexcept;

private:
  struct Part {
    std::uint32_t preload{};
    std::uint32_t joint{};
  };
  struct Gimmick {
    std::uint32_t slot{};
    bool queued{};
    bool active{};
    double frames{};
    bool has_motion{};
    animation::Skeleton skeleton{};
    content::AssetHandle clip_asset{};
    animation::ClipAssetView clip{};
    std::vector<std::string> collision_ids{};
    std::vector<content::AssetHandle> collision_assets{};
    std::vector<content::CollisionPayloadView> collisions{};
    std::vector<Part> parts{};
  };
  void pose_parts();

  std::vector<Gimmick> gimmicks_{};
  std::vector<GimmickPart> parts_{};
};

} // namespace bw::game

#endif

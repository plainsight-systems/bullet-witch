// A stage's gimmicks at run time (bw/game/stage/gimmicks.hpp).
#include "bw/game/stage/gimmicks.hpp"

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/sampling.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/loader.hpp"
#include "bw/content/stage_asset.hpp"
#include "bw/game/physics/stage_collision.hpp"
#include "bw/math/matrix/matrix4.hpp"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bw::game {
namespace {

GimmickFailure failed(GimmickError error, std::string detail) { return {error, std::move(detail)}; }

// The asset `text` names, of `kind`, loaded: its handle, or a failure.
GimmickFailure load(const content::Loader& loader, std::string_view text, content::AssetKind kind,
                    content::AssetHandle& out) {
  const content::AssetIdResult id = content::make_asset_id(text);
  if (!id.ok()) {
    return failed(GimmickError::LoadFailed, std::string(text) + ": the id does not validate");
  }
  content::LoadResult loaded = loader.load(id.id, kind);
  if (!loaded.ok()) {
    return failed(GimmickError::LoadFailed,
                  std::string(text) + ": " + content::load_failure_text(loaded.failure));
  }
  out = std::move(loaded.handle);
  return {};
}

math::Matrix4f identity() {
  return math::Matrix4f(math::Matrix4f::Rows{{{1.0F, 0.0F, 0.0F, 0.0F},
                                              {0.0F, 1.0F, 0.0F, 0.0F},
                                              {0.0F, 0.0F, 1.0F, 0.0F},
                                              {0.0F, 0.0F, 0.0F, 1.0F}}});
}

// A three-row column-vector transform (bw/animation/pose.hpp) as the
// engine's row-vector matrix.
math::Matrix4f row_vector(std::span<const float> t) {
  math::Matrix4f::Rows rows{};
  for (std::size_t r = 0; r < 3U; ++r) {
    for (std::size_t i = 0; i < 3U; ++i) {
      rows.at(i).at(r) = t[(4U * r) + i];
    }
    rows.at(3).at(r) = t[(4U * r) + 3U];
  }
  rows.at(3).at(3) = 1.0F;
  return math::Matrix4f(rows);
}

} // namespace

GimmickFailure StageGimmicks::create(const content::Loader& loader, const StagePackage& package,
                                     StageGimmicks& out) {
  out = StageGimmicks{};
  StageGimmicks built;
  const content::StagePayloadView& view = package.view;
  for (std::uint32_t g = 0; g < view.header().gimmick_count; ++g) {
    const content::StageGimmickRecord record = view.gimmick(g);
    Gimmick gimmick;
    gimmick.slot = record.slot;
    if (record.skeleton.length != 0U && record.clip_count != 0U) {
      const std::string skeleton_id(view.text(record.skeleton));
      content::AssetHandle skeleton_asset;
      if (GimmickFailure f =
              load(loader, skeleton_id, content::AssetKind::Skeleton, skeleton_asset);
          !f.ok()) {
        return f;
      }
      animation::SkeletonAssetView skeleton_view;
      const animation::SkeletonAssetFailure decoded =
          animation::decode_skeleton_asset(skeleton_asset.payload(), skeleton_view);
      if (decoded.error != animation::SkeletonAssetError::None ||
          !animation::make_skeleton(skeleton_view, gimmick.skeleton).ok()) {
        return failed(GimmickError::DecodeFailed,
                      skeleton_id + ": error " +
                          std::to_string(static_cast<unsigned>(decoded.error)));
      }
      const std::string clip_id(view.gimmick_clip(record.first_clip));
      if (GimmickFailure f =
              load(loader, clip_id, content::AssetKind::AnimationClip, gimmick.clip_asset);
          !f.ok()) {
        return f;
      }
      const animation::ClipAssetFailure clip =
          animation::decode_clip_asset(gimmick.clip_asset.payload(), gimmick.clip);
      if (clip.error != animation::ClipAssetError::None ||
          gimmick.clip.header().bone_count != gimmick.skeleton.bone_count()) {
        return failed(GimmickError::DecodeFailed,
                      clip_id + ": error " + std::to_string(static_cast<unsigned>(clip.error)));
      }
      gimmick.has_motion = true;
    }
    for (std::uint32_t c = 0; c < record.collision_count; ++c) {
      const std::string id(view.resident_collision(record.first_collision + c));
      content::AssetHandle asset;
      if (GimmickFailure f = load(loader, id, content::AssetKind::Collision, asset); !f.ok()) {
        return f;
      }
      content::CollisionPayloadView piece;
      const content::CollisionPayloadFailure decoded =
          content::decode_collision_payload(asset.payload(), piece);
      if (!decoded.ok()) {
        return failed(GimmickError::DecodeFailed,
                      id + ": error " + std::to_string(static_cast<unsigned>(decoded.error)));
      }
      gimmick.collision_ids.push_back(id);
      gimmick.collision_assets.push_back(std::move(asset));
      gimmick.collisions.push_back(piece);
    }
    for (std::uint32_t p = 0; p < record.part_count; ++p) {
      const content::StageGimmickPartRecord part = view.gimmick_part(record.first_part + p);
      gimmick.parts.push_back({part.preload, part.joint});
    }
    built.gimmicks_.push_back(std::move(gimmick));
  }
  out = std::move(built);
  return {};
}

GimmickError StageGimmicks::start(std::uint32_t slot) {
  bool registered = false;
  for (const Gimmick& gimmick : gimmicks_) {
    if (gimmick.slot != slot) {
      continue;
    }
    if (gimmick.active || gimmick.queued) {
      return GimmickError::AlreadyActive;
    }
    registered = true;
  }
  if (!registered) {
    return GimmickError::NotRegistered;
  }
  for (Gimmick& gimmick : gimmicks_) {
    gimmick.queued = gimmick.queued || gimmick.slot == slot;
  }
  return GimmickError::None;
}

bool StageGimmicks::active(std::uint32_t slot) const noexcept {
  for (const Gimmick& gimmick : gimmicks_) {
    if (gimmick.slot == slot) {
      return gimmick.active;
    }
  }
  return false;
}

std::uint32_t StageGimmicks::collision_count(std::uint32_t slot) const noexcept {
  std::uint32_t count = 0;
  for (const Gimmick& gimmick : gimmicks_) {
    if (gimmick.slot == slot) {
      count += static_cast<std::uint32_t>(gimmick.collisions.size());
    }
  }
  return count;
}

GimmickFailure StageGimmicks::update(physics::Scene& scene, double step) {
  for (Gimmick& gimmick : gimmicks_) {
    if (!gimmick.queued) {
      continue;
    }
    for (std::size_t c = 0; c < gimmick.collisions.size(); ++c) {
      const StagePieceFailure added = add_stage_piece(scene, gimmick.collisions[c]);
      if (!added.ok()) {
        return failed(GimmickError::PieceFailed,
                      gimmick.collision_ids[c] + " part " + std::to_string(added.part));
      }
    }
    gimmick.queued = false;
    gimmick.active = true;
    gimmick.frames = 0.0;
  }
  for (Gimmick& gimmick : gimmicks_) {
    if (!gimmick.active || !gimmick.has_motion) {
      continue;
    }
    const auto end = static_cast<double>(gimmick.clip.header().end);
    gimmick.frames += step * static_cast<double>(gimmick.clip.header().rate);
    if (gimmick.clip.has_loop() && gimmick.clip.loops() && end > 0.0) {
      gimmick.frames = std::fmod(gimmick.frames, end);
    } else if (gimmick.frames > end) {
      gimmick.frames = end;
    }
  }
  pose_parts();
  return {};
}

void StageGimmicks::pose_parts() {
  parts_.clear();
  std::vector<animation::LocalTransform> pose;
  std::vector<float> model;
  std::vector<float> skinning;
  for (const Gimmick& gimmick : gimmicks_) {
    if (!gimmick.active) {
      continue;
    }
    const std::uint32_t bones = gimmick.skeleton.bone_count();
    if (gimmick.has_motion) {
      pose.resize(bones);
      model.resize(static_cast<std::size_t>(bones) * animation::kTransformFloats);
      skinning.resize(model.size());
      animation::sample_clip(gimmick.clip, static_cast<float>(gimmick.frames),
                             gimmick.skeleton.rest, pose);
      animation::local_to_model(gimmick.skeleton, pose, model);
      animation::skinning_transforms(gimmick.skeleton, model, skinning);
    }
    for (const Part& part : gimmick.parts) {
      const bool jointed =
          gimmick.has_motion && part.joint != content::kStageGimmickBlendPart && part.joint < bones;
      parts_.push_back({part.preload, jointed ? row_vector(std::span<const float>(skinning).subspan(
                                                    static_cast<std::size_t>(part.joint) *
                                                        animation::kTransformFloats,
                                                    animation::kTransformFloats))
                                              : identity()});
    }
  }
}

} // namespace bw::game

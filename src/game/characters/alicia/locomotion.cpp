// Alicia's locomotion (bw/game/characters/alicia/locomotion.hpp).
#include "bw/game/characters/alicia/locomotion.hpp"

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/animation/sampling.hpp"
#include "bw/animation/weighted_set.hpp"
#include "bw/characters/character_movement.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>

namespace bw::game::alicia {
namespace {

constexpr std::array<std::string_view, 3> kClipIds{kStandClip, kWalkClip, kDashClip};
constexpr std::array<float, 3> kSpeeds{0.0F, kWalkSpeed, kRunSpeed};

LocomotionFailure failure(LocomotionError error, std::string_view id) {
  LocomotionFailure out;
  out.error = error;
  out.id = std::string(id);
  return out;
}

LocomotionFailure refused(animation::RequestError error) {
  LocomotionFailure out = failure(LocomotionError::RequestRefused, kLocomotionSet);
  out.request = error;
  return out;
}

// Contract 4: the sample k is clip k at its named speed.
bool set_matches(const animation::ClipSetAssetView& set) {
  if (set.sample_count() != kClipIds.size()) {
    return false;
  }
  for (std::uint32_t k = 0; k < kClipIds.size(); ++k) {
    if (set.clip_id(k) != kClipIds.at(k) || set.sample(k).coordinate != kSpeeds.at(k)) {
      return false;
    }
  }
  return true;
}

// The root bone's track, bone 0 by the skeleton contract.
std::optional<animation::ClipTrackRecord> root_track(const animation::ClipAssetView& clip) {
  for (std::uint32_t t = 0; t < clip.track_count(); ++t) {
    if (clip.track(t).bone == 0U) {
      return clip.track(t);
    }
  }
  return std::nullopt;
}

// The play setup and set_manual(false) make (contract 3).
animation::PlayRequest stand_play(std::uint32_t layer, animation::SourceId set) {
  animation::PlayRequest play{};
  play.layer = layer;
  play.source = set;
  play.start = animation::Start{animation::StartKind::Time, 0.0F};
  play.looping = true;
  play.blend_seconds = 0.0F;
  play.rate = 1.0F;
  return play;
}

LocomotionState stand_state(bool manual) {
  LocomotionState state;
  state.coordinate = 0.0F;
  state.rate = 1.0F;
  state.weights = {1.0F, 0.0F, 0.0F};
  state.manual = manual;
  return state;
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/Pawn.cpp:820-831,
// 859-865 (the movement input added toward a world direction, here the camera's yaw turned
// into the world's plane).
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
math::Vector3f camera_relative_input(float right, float forward, float yaw_degrees) noexcept {
  const double length = std::hypot(static_cast<double>(right), static_cast<double>(forward));
  const double scale = length > 1.0 ? 1.0 / length : 1.0;
  const double r = static_cast<double>(right) * scale;
  const double f = static_cast<double>(forward) * scale;
  const double yaw = static_cast<double>(yaw_degrees) * std::numbers::pi / 180.0;
  const double c = std::cos(yaw);
  const double s = std::sin(yaw);
  // forward(yaw) * f + right(yaw) * r, forward (c, s, 0), right (-s, c, 0).
  return math::Vector3f{static_cast<float>((c * f) - (s * r)),
                        static_cast<float>((s * f) + (c * r)), 0.0F};
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void LocomotionIntent::set_move(float right, float forward) noexcept {
  right_ = right;
  forward_ = forward;
}

void LocomotionIntent::set_yaw(float yaw_degrees) noexcept { yaw_degrees_ = yaw_degrees; }

characters::MovementIntent LocomotionIntent::intent(const world::TickContext& /*context*/,
                                                    const world::Transform& /*current*/) {
  characters::MovementIntent intent{};
  intent.mode = characters::MovementMode::InputVelocity;
  intent.input = camera_relative_input(right_, forward_, yaw_degrees_);
  return intent;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/Animation/AnimationLocomotionLibrary/Source/Runtime/Private/AnimDistanceMatchingLibrary.cpp:240-263
// (a sequence's speed: its root's planar distance from its start to its end over its length).
LocomotionFailure LocomotionAnimation::setup(animation::Player& player, std::uint32_t layer,
                                             animation::SourceId set_source,
                                             const LocomotionClips& clips) {
  player_ = nullptr;
  const std::array<const animation::ClipAssetView*, 3> views{&clips.stand, &clips.walk,
                                                             &clips.dash};
  for (std::size_t k = 0; k < views.size(); ++k) {
    if (views.at(k)->track_count() == 0U) {
      return failure(LocomotionError::ClipMissing, kClipIds.at(k));
    }
  }
  if (!set_matches(clips.set)) {
    return failure(LocomotionError::SetMismatch, kLocomotionSet);
  }
  std::array<double, 3> seconds{};
  std::array<double, 3> distances{};
  for (std::size_t k = 0; k < views.size(); ++k) {
    const animation::ClipAssetView& clip = *views.at(k);
    const std::optional<animation::ClipTrackRecord> root = root_track(clip);
    if (!clip.has_loop() || !clip.loops() || !root.has_value()) {
      return failure(LocomotionError::ClipIncompatible, kClipIds.at(k));
    }
    const float end = clip.header().end;
    const animation::LocalTransform first = animation::sample_track(clip, *root, 0.0F);
    const animation::LocalTransform last = animation::sample_track(clip, *root, end);
    const double dx = static_cast<double>(last.translation[0]) - first.translation[0];
    const double dy = static_cast<double>(last.translation[1]) - first.translation[1];
    seconds.at(k) = static_cast<double>(end) / static_cast<double>(clip.header().rate);
    distances.at(k) = std::hypot(dx, dy);
    const double speed = distances.at(k) / seconds.at(k);
    // Written so that a speed that is not a number fails.
    if (!(std::abs(speed - static_cast<double>(kSpeeds.at(k))) <= kClipSpeedTolerance)) {
      LocomotionFailure out = failure(LocomotionError::ClipSpeedMismatch, kClipIds.at(k));
      out.speed = speed;
      return out;
    }
  }
  const animation::PlayResult played = player.request(stand_play(layer, set_source));
  if (!played.ok()) {
    return refused(played.error);
  }
  player_ = &player;
  layer_ = layer;
  set_ = set_source;
  clips_ = clips;
  seconds_ = seconds;
  distances_ = distances;
  state_ = stand_state(false);
  return {};
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/BlendSpace.cpp:2063-2093 (the samples'
// weighted harmonic length), 539-542, 753-755, 860-861 (one normalized time for every sample)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/Animation/AnimationLocomotionLibrary/Source/Runtime/Private/AnimDistanceMatchingLibrary.cpp:251-261
// (the play rate is the speed to match over the animation's own speed).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/AnimNodes/AnimNode_BlendSpacePlayer.cpp:79-100
// (the player ticks the one record it holds at its position and rate; it is not restarted).
// Omitted: the speed matching's rate clamp (AnimDistanceMatchingLibrary.cpp:254-258): no clamp
// is asked for this speed range.
LocomotionFailure LocomotionAnimation::request(float speed) {
  if (player_ == nullptr) {
    return refused(animation::RequestError::SourceUnknown);
  }
  if (state_.manual) {
    return {};
  }
  // The lookup takes a finite coordinate; the player would refuse it too.
  if (!std::isfinite(speed)) {
    return refused(animation::RequestError::ValueInvalid);
  }
  const float coordinate = std::clamp(speed, 0.0F, kRunSpeed);
  // The weights the player takes for this coordinate, after its pruning.
  const animation::SetWeights looked = animation::lookup_set(clips_.set, coordinate);
  std::array<float, 3> weights{};
  double inverse_length = 0.0;
  double distance = 0.0;
  for (std::uint32_t i = 0; i < looked.count; ++i) {
    const std::uint32_t k = looked.samples.at(i);
    const double w = looked.weights.at(i);
    weights.at(k) += looked.weights.at(i);
    inverse_length += w / seconds_.at(k);
    distance += w * distances_.at(k);
  }
  // v_set = sum(w_i D_i) / T with T = 1 / sum(w_i / T_i).
  const double set_speed = distance * inverse_length;
  const float rate =
      set_speed > 0.0 ? static_cast<float>(static_cast<double>(speed) / set_speed) : 1.0F;
  const animation::RequestError placed =
      player_->request(animation::CoordinateRequest{layer_, coordinate});
  if (placed != animation::RequestError::None) {
    return refused(placed);
  }
  const animation::RequestError rated = player_->request(animation::RateRequest{layer_, rate});
  if (rated != animation::RequestError::None) {
    return refused(rated);
  }
  state_.coordinate = coordinate;
  state_.rate = rate;
  state_.weights = weights;
  return {};
}

LocomotionFailure LocomotionAnimation::set_manual(bool manual) {
  if (manual) {
    state_.manual = true;
    return {};
  }
  if (!state_.manual) {
    return {};
  }
  if (player_ == nullptr) {
    return refused(animation::RequestError::SourceUnknown);
  }
  const animation::PlayResult played = player_->request(stand_play(layer_, set_));
  if (!played.ok()) {
    return refused(played.error);
  }
  state_ = stand_state(false);
  return {};
}

bool LocomotionAnimation::manual() const noexcept { return state_.manual; }

LocomotionState LocomotionAnimation::state() const noexcept { return state_; }

} // namespace bw::game::alicia

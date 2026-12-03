// Alicia's raised aim (bw/game/characters/alicia/aim.hpp).
#include "bw/game/characters/alicia/aim.hpp"

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/math/vector/vector3.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>

namespace bw::game::alicia {

// Source: recovered aim target,
// research/recovered-b8ec8c2/src/game/actors/animation/aim_posture.cpp:33-57
AimTarget aim_target(const math::Vector3f& look, bool crouched,
                     const std::optional<animation::PitchLimits>& limits) {
  AimTarget target;
  target.direction = look;
  target.limit_index = (look.z < 0.0F ? 1U : 0U) + (crouched ? 2U : 0U);
  if (!limits) {
    return target;
  }
  const float limit = limits->degrees.at(target.limit_index);
  if (limit > limits->no_clamp_degrees) {
    return target;
  }
  target.limit_degrees = limit;
  const float sine = std::sin(limit * std::numbers::pi_v<float> / 180.0F);
  const float horizontal = std::sqrt((look.x * look.x) + (look.y * look.y));
  if (std::abs(sine) < std::abs(look.z) && horizontal > 0.0F) {
    const float scale = std::sqrt(1.0F - (sine * sine)) / horizontal;
    target.direction = math::Vector3f{look.x * scale, look.y * scale, sine};
    target.clamped = true;
  }
  return target;
}

// Source: recovered raised lifetime,
// research/recovered-b8ec8c2/src/game/actors/alicia/actions/raised_weapon_state.cpp:36-50
bool RaisedLifetime::advance(float seconds, bool upper_present, bool accepted,
                             std::uint32_t weapon_class) noexcept {
  if (seconds_ > 0.0F && !upper_present) {
    seconds_ = std::max(0.0F, seconds_ - seconds);
  }
  if (accepted) {
    seconds_ = weapon_class == kHeavyWeaponClass ? kHeavyRaisedSeconds : kRaisedSeconds;
  }
  return active();
}

bool PlayerAim::bind(const animation::BoundRigView& rig,
                     const std::array<animation::SourceId, 4>& sources) noexcept {
  aim_ = rig.find_aim(kAimName);
  limits_ = rig.pitch_limits();
  std::optional<std::uint32_t> base;
  std::optional<std::uint32_t> upper;
  for (std::uint32_t layer = 0; layer < rig.layer_count(); ++layer) {
    if (!base && rig.layer(layer).kind == static_cast<std::uint32_t>(animation::LayerKind::Base)) {
      base = layer;
    }
    if (rig.layer_name(layer) == kUpperLayer) {
      upper = layer;
    }
  }
  const bool valid = std::all_of(sources.begin(), sources.end(),
                                 [](animation::SourceId source) { return source.valid(); });
  if (!aim_ || !base || !upper || !valid) {
    aim_ = std::nullopt;
    return false;
  }
  base_ = *base;
  upper_ = *upper;
  sources_ = sources;
  return true;
}

// Contract 3: the raise or the lower on the upper layer, and the other
// idle on a base layer playing one of the two. The raise clears the upper
// layer first, so it is the layer's first contributor at full weight; the
// lower takes the request's blend only over an upper action still playing.
// Source: recovered posture change,
// research/recovered-b8ec8c2/src/game/actors/alicia/player_controller.cpp:326-336
// Source: recovered raise and lower requests,
// research/recovered-b8ec8c2/src/game/actors/animation/weapon_motion_policy.cpp:70-89 and
// research/recovered-b8ec8c2/src/game/actors/animation/action_motion_plan.hpp:21-27 (0.3 s)
// Source: recovered body selection,
// research/recovered-b8ec8c2/src/game/actors/alicia/actions/alicia_action_policy.cpp:69-76,
// 153-177 (0.3 s)
// Source: recovered first contributor,
// research/recovered-b8ec8c2/research/engine/subsystems/alicia-animation-layers.md:10, 121-126
// Difference: at stationary idle the source mirrors the upper action onto
// the body (alicia_action_policy.cpp:169-177, the upper slot with the idle
// nibble, from the upper's sampled frame) and returns the body to the idle
// once the upper is empty; here the body takes the other idle at the
// change, under the upper action, as contract 3 states.
animation::RequestError PlayerAim::change_posture(animation::Player& player, bool raised,
                                                  bool upper_action) {
  const auto source = [this](PostureClip clip) {
    return sources_.at(static_cast<std::size_t>(clip));
  };
  animation::PlayRequest upper{};
  upper.layer = upper_;
  upper.source = source(raised ? PostureClip::Raise : PostureClip::Lower);
  upper.blend_seconds = (!raised && upper_action) ? kPostureBlendSeconds : 0.0F;
  upper.curve = animation::FadeCurve::Linear;
  upper.hold = true;
  const animation::PlayResult played = player.request(upper);
  if (!played.ok()) {
    return played.error;
  }
  action_ = played.id;
  released_ = false;
  const std::uint32_t count = player.live_source_count(base_);
  if (count == 0U) {
    return animation::RequestError::None;
  }
  const animation::SourceId current = player.live_source(base_, count - 1U).source;
  if (current != source(PostureClip::Stand) && current != source(PostureClip::RaisedStand)) {
    return animation::RequestError::None;
  }
  animation::PlayRequest body{};
  body.layer = base_;
  body.source = source(raised ? PostureClip::RaisedStand : PostureClip::Stand);
  body.looping = true;
  body.blend_seconds = kPostureBlendSeconds;
  body.curve = animation::FadeCurve::Linear;
  return player.request(body).error;
}

// Contract 3: the upper action ends at its last key; its held pose is then
// released toward the body over kReleaseSeconds, linearly, and from that
// tick the upper layer holds no action.
// Source: recovered saved-pose release,
// research/recovered-b8ec8c2/research/engine/subsystems/alicia-animation-layers.md:180-196
// (saved weight falls by 3 * dt) and
// research/recovered-b8ec8c2/research/engine/subsystems/alicia-action-policy.md:66-73 (a
// finished upper action's ownership is cleared before the pose is taken)
animation::RequestError PlayerAim::release_finished(animation::Player& player,
                                                    const animation::LayerReport& upper) {
  if (released_ || !action_.valid() || upper.source_count == 0U || upper.play != action_ ||
      upper.seconds_left > 0.0F) {
    return animation::RequestError::None;
  }
  released_ = true;
  return player.request(
      animation::StopRequest{upper_, kReleaseSeconds, animation::FadeCurve::Linear});
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
animation::RequestError PlayerAim::tick(animation::Player& player, float seconds, bool accepted,
                                        const math::Vector3f& eye, const math::Vector3f& look,
                                        bool crouched) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  if (!aim_) {
    return animation::RequestError::None;
  }
  const std::uint32_t aim = aim_.value_or(0U);
  const bool was = lifetime_.active();
  const animation::LayerReport upper = player.layer_report(upper_);
  if (const animation::RequestError released = release_finished(player, upper);
      released != animation::RequestError::None) {
    return released;
  }
  // An action whose release has begun no longer holds the upper layer.
  const bool upper_action = upper.source_count != 0U && !(released_ && upper.play == action_);
  const bool raised = lifetime_.advance(seconds, upper_action, accepted, 0U);
  if (raised != was) {
    if (const animation::RequestError changed = change_posture(player, raised, upper_action);
        changed != animation::RequestError::None) {
      return changed;
    }
  }
  if (!raised) {
    return player.set_aim(aim, std::nullopt);
  }
  last_ = aim_target(look, crouched, limits_);
  const math::Vector3f point = eye + (last_.direction * kAimDistance);
  return player.set_aim(
      aim, animation::AimPoint{{point.x, point.y, point.z}, animation::AimSpace::World});
}

} // namespace bw::game::alicia

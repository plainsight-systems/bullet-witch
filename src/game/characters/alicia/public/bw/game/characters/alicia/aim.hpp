#ifndef BW_GAME_CHARACTERS_ALICIA_AIM_HPP
#define BW_GAME_CHARACTERS_ALICIA_AIM_HPP

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/math/vector/vector3.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

// Responsibility: Alicia's raised weapon (docs/architecture/animation.md,
// invariant 16; characters.md, "A kind of character's values and
// controller | src/game/characters"): the raised state an accepted shoot
// input starts and keeps, the posture it selects on her body and upper
// layers, and her rig's aim, given the point her view looks at with its
// pitch held by the aim pitch limits her rig carries
// (bw/animation/bound_rig.hpp, rule 5). When the raised state ends the aim
// keeps its last point and fades out over its binding's blend time
// (bw/animation/player.hpp, contract 8).
//
// Contract.
//   1. aim_target(look, crouched, limits): `look` is the view's unit
//      forward in the world (z up). The limit index is (look.z < 0 ? 1 :
//      0) + (crouched ? 2 : 0). With limits whose indexed limit is at most
//      no_clamp_degrees, the limit applies: when |look.z| exceeds
//      |sin(limit)| the direction's horizontal part is scaled to
//      sqrt(1 - sin(limit)^2) and its z set to sin(limit); otherwise, and
//      with no limits or a limit above the bound, the direction is `look`.
//      A look with no horizontal part is not clamped. The result names the
//      index, the limit applied (none above the bound or without limits)
//      and whether the direction was moved.
//   2. RaisedLifetime::advance(seconds, upper_present, accepted,
//      weapon_class): the seconds left first fall by `seconds`, not below
//      0, only while above 0 and while her upper layer holds no action
//      (upper_present false); then an accepted shoot input sets them to
//      kRaisedSeconds, or kHeavyRaisedSeconds for weapon class
//      kHeavyWeaponClass. It returns active(): seconds left above 0.
//      Precondition: seconds is finite and not below 0, weapon_class at
//      most kHeavyWeaponClass.
//   3. The posture. PostureClip names her four posture clips, by
//      kPostureClips: her standing idle and her raised standing idle on
//      the base layer, the raise and the lower on the upper layer. The four
//      clips state no blend of their own; the times are the standing
//      controller's. When the raised state starts, the raise plays on the
//      upper layer from its start, once, holding its last key: it clears
//      the layer first, so it is the layer's first contributor and has full
//      weight at once (blend 0). When the raised state ends, the lower
//      plays the same way, at full weight at once on an upper layer with no
//      action, over kPostureBlendSeconds over one still playing. In either
//      change, a base layer playing one of the two idles is given the
//      other, looping, over kPostureBlendSeconds, linearly; another base
//      source is left as it plays. An upper action holds the upper layer
//      until the tick its report states it at its end: then the layer is
//      stopped over kReleaseSeconds, linearly, its held last key blending
//      toward the body, and from that tick the layer holds no action.
//   4. PlayerAim::bind(rig, sources) finds the rig's aim kAimName, its
//      pitch limits, its first Base layer and its layer kUpperLayer;
//      `sources` are the player's sources of the posture clips, by
//      PostureClip. False when the rig lacks the aim or either layer, or a
//      source is not valid. tick(player, seconds, accepted, eye, look,
//      crouched): an upper action at its end is released (3); the lifetime
//      advances (2, weapon class 0, the upper layer's last report giving
//      its action); a change of the raised state makes the posture's
//      requests (3); then, raised, the aim is given the world point eye +
//      kAimDistance * aim_target(...).direction and, lowered, none. It
//      returns the first refusal of those requests (layers.hpp,
//      RequestError), None when all are accepted. last() is the target of
//      the last raised tick. An unbound PlayerAim's tick does nothing and
//      returns None.
//   The aim's 0.25 s fade is the rig aim's blend time, apart from the
//   posture's times, and the reset of Waist_direction is the clips' (the
//   converter keeps that bone at its rest rotation,
//   bw/content_converter/character_import.hpp, rule 12).
// Source: recovered aim target,
// research/recovered-b8ec8c2/src/game/actors/animation/aim_posture.cpp:33-57 Source: recovered body
// settings, research/recovered-b8ec8c2/src/game/actors/alicia/player_controller.cpp:102-120
// Source: recovered raised lifetime,
// research/recovered-b8ec8c2/src/game/actors/alicia/actions/raised_weapon_state.cpp:16-50 and
// player_controller.cpp:316-358 (refreshed by accepted input, held while an upper action
// plays; the posture changes when the raised state does).
// Source: recovered posture clips,
// research/recovered-b8ec8c2/src/game/actors/animation/weapon_motion_policy.cpp:70-90 (raise
// family 0x250, lower 0x270, by the body slot's direction),
// research/recovered-b8ec8c2/src/game/actors/animation/source_motion_bindings.cpp:12, 19, 284-303
// (slot 1 stand_l, 12 shoot_stand_l, 593 shoot_start_gunrod, 625 shoot_end) and
// research/recovered-b8ec8c2/research/engine/subsystems/raised-aim-posture.md, "Integrated
// aiming correction" (raised idle on body slot 12).
// Difference: the target is the view's forward through the pitch limits;
// the recovered target carries a retained aim direction through the
// clamped camera anchor and the inverse model basis (aim_posture.cpp:67;
// player_controller.cpp:344). The two agree for the unturned forward
// direction the remaster's player holds, apart from the finite distance.
// Omitted: the crouch state and its crouched raise and lower families;
// Alicia has none yet, and the caller passes false until she does.
// Omitted: weapon classes; Alicia holds the gunrod alone, class 0, until
// weapons are integrated.
// Omitted: the raised walking and turning postures; the remaster's player
// has no locomotion selection, so a base clip other than the two idles
// plays on.
namespace bw::game::alicia {

inline constexpr std::string_view kAimName = "shoot";
inline constexpr std::string_view kUpperLayer = "upper";
// Metres along the look: far enough that the end bone's offset from the
// eye turns the aimed direction by under 0.01 degree.
inline constexpr float kAimDistance = 10000.0F;
// Contract 2: the raised state's lifetime after an accepted input.
inline constexpr float kRaisedSeconds = 6.0F;
inline constexpr float kHeavyRaisedSeconds = 0.75F;
inline constexpr std::uint32_t kHeavyWeaponClass = 3;
// Contract 3: the standing controller's request time for the body
// selections and the raise and lower, and the held upper pose's release.
// Source: recovered standing controller,
// research/recovered-b8ec8c2/src/game/actors/animation/action_motion_plan.hpp:21-27 (0.3 s)
// Source: recovered saved-pose release,
// research/recovered-b8ec8c2/research/engine/subsystems/alicia-animation-layers.md:180-196
// (3 per second)
inline constexpr float kPostureBlendSeconds = 0.3F;
inline constexpr float kReleaseSeconds = 1.0F / 3.0F;

enum class PostureClip : std::uint8_t { Stand, RaisedStand, Raise, Lower };
inline constexpr std::array<std::string_view, 4> kPostureClips{
    "model.pw0.motion.compress.pw0_stand_l", "model.pw0.motion.compress.pw0_shoot_stand_l",
    "model.pw0.motion.compress.pw0_shoot_start_gunrod", "model.pw0.motion.compress.pw0_shoot_end"};

struct AimTarget {
  math::Vector3f direction{};
  std::uint32_t limit_index{};
  std::optional<float> limit_degrees{};
  bool clamped{};
};

[[nodiscard]] AimTarget aim_target(const math::Vector3f& look, bool crouched,
                                   const std::optional<animation::PitchLimits>& limits);

class RaisedLifetime {
public:
  bool advance(float seconds, bool upper_present, bool accepted,
               std::uint32_t weapon_class) noexcept;
  [[nodiscard]] bool active() const noexcept { return seconds_ > 0.0F; }
  [[nodiscard]] float seconds_left() const noexcept { return seconds_; }

private:
  float seconds_{};
};

class PlayerAim {
public:
  [[nodiscard]] bool bind(const animation::BoundRigView& rig,
                          const std::array<animation::SourceId, 4>& sources) noexcept;
  [[nodiscard]] animation::RequestError tick(animation::Player& player, float seconds,
                                             bool accepted, const math::Vector3f& eye,
                                             const math::Vector3f& look, bool crouched);
  [[nodiscard]] std::optional<std::uint32_t> aim() const noexcept { return aim_; }
  [[nodiscard]] const AimTarget& last() const noexcept { return last_; }
  [[nodiscard]] const RaisedLifetime& lifetime() const noexcept { return lifetime_; }

private:
  [[nodiscard]] animation::RequestError change_posture(animation::Player& player, bool raised,
                                                       bool upper_action);
  [[nodiscard]] animation::RequestError release_finished(animation::Player& player,
                                                         const animation::LayerReport& upper);

  std::optional<std::uint32_t> aim_{};
  // The upper action's play (contract 3) and whether its release began.
  animation::PlayId action_{};
  bool released_{};
  std::optional<animation::PitchLimits> limits_{};
  std::uint32_t base_{};
  std::uint32_t upper_{};
  std::array<animation::SourceId, 4> sources_{};
  RaisedLifetime lifetime_{};
  AimTarget last_{};
};

} // namespace bw::game::alicia

#endif

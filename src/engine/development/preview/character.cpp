// The preview's character (bw/development/preview/character.hpp).
#include "bw/development/preview/character.hpp"

#include "bw/animation/pose.hpp"
#include "bw/camera/pose.hpp"
#include "bw/characters/character_movement.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/world/object.hpp"
#include "bw/world/secondary_rig.hpp"
#include "bw/world/tick_function.hpp"
#include "character_state.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <memory>
#include <numbers>
#include <string>

namespace bw::development::preview {

math::Matrix4f mesh_to_world(const world::Transform& object, const math::Vector3f& mesh_offset) {
  return math::Matrix4f::rotation_translation(
      object.rotation, object.location + object.rotation.rotate(mesh_offset));
}

std::array<float, animation::kTransformFloats> rows_of(const math::Matrix4f& m) {
  std::array<float, animation::kTransformFloats> rows{};
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < 4; ++c) {
      rows.at((r * 4) + c) = m.m.at(c).at(r);
    }
  }
  return rows;
}

// Contract 2. Steered: the description's source, taken once, with no root
// translation, so the animation's root motion moves nothing (contract 3).
// Manual: the kinematic motion in root translation mode, the turn's share
// of this tick added to the facing and the advance along it; the clip's
// root motion is never read.
characters::MovementIntent CharacterRuntime::Intent::intent(const world::TickContext& context,
                                                            const world::Transform& current) {
  CharacterRuntime& owner = *owner_;
  if (owner.mode == PreviewMotionMode::Steered) {
    characters::MovementIntent steered = owner.description.intent->intent(context, current);
    steered.root_translation = math::Vector3f{math::zero_init};
    return steered;
  }
  const auto step = static_cast<float>(context.clocks.step);
  characters::MovementIntent manual{};
  manual.mode = characters::MovementMode::RootTranslation;
  if (step > 0.0F && owner.turn_left_seconds > 0.0F) {
    const float part = std::min(step, owner.turn_left_seconds) / owner.turn_left_seconds;
    const float turned = owner.turn_left_degrees * part;
    owner.turn_left_degrees -= turned;
    owner.turn_left_seconds = std::max(0.0F, owner.turn_left_seconds - step);
    manual.yaw_degrees = camera::facing_yaw_degrees(current.rotation) + turned;
  }
  // The model faces +x in its own axes (bw/world/object.hpp, contract 1).
  manual.root_translation = math::Vector3f{owner.speed * step, 0.0F, 0.0F};
  return manual;
}

// Contract 4: the scene puts a teleported object at its place at the frame
// boundary (bw/world/world.hpp, contract 1); the next admitted tick
// publishes that place, its movement not integrated.
world::Transform CharacterRuntime::Mover::move(const world::TickContext& context,
                                               const world::Transform& current) {
  CharacterRuntime& owner = *owner_;
  if (owner.hold_move) {
    owner.hold_move = false;
    return current;
  }
  return owner.movement->move(context, current);
}

// Contract 3: the completed movement's facts to the policy while Steered,
// then the player's one advance and one evaluate at the moved transform.
void CharacterRuntime::Animation::tick(const world::TickContext& context) {
  CharacterRuntime& owner = *owner_;
  if (!owner.failure->ok()) {
    return;
  }
  const world::Transform& moved = owner.world->transform(owner.object);
  if (owner.mode == PreviewMotionMode::Steered && owner.description.animation != nullptr) {
    const PreviewMovementFacts facts{moved, owner.movement->velocity(), owner.movement->falling(),
                                     context.clocks.step};
    if (const PreviewPolicyFailure asked = owner.description.animation->before_advance(facts);
        !asked.ok()) {
      *owner.failure =
          PreviewFailure{PreviewError::PolicyFailed, "the animation policy", asked.text};
      return;
    }
  }
  rendering::advance_model_scene(*owner.model, static_cast<float>(context.clocks.step));
  rendering::evaluate_model_scene(*owner.model,
                                  mesh_to_world(moved, owner.description.mesh_offset));
}

PreviewCharacter::PreviewCharacter() = default;
PreviewCharacter::~PreviewCharacter() = default;

PreviewCharacterFailure PreviewCharacter::set_mode(PreviewMotionMode mode) {
  State& state = *state_;
  if (mode == state.mode) {
    return {};
  }
  state.mode = mode;
  state.turn_left_degrees = 0.0F;
  state.turn_left_seconds = 0.0F;
  state.speed = 0.0F;
  if (state.description.animation != nullptr) {
    if (const PreviewPolicyFailure set =
            state.description.animation->set_manual(mode == PreviewMotionMode::Manual);
        !set.ok()) {
      return {PreviewCharacterError::PolicyFailed, set.text};
    }
  }
  return {};
}

PreviewMotionMode PreviewCharacter::mode() const noexcept { return state_->mode; }

// The header's signature: a turn's angle, then its time.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
PreviewCharacterFailure PreviewCharacter::turn(float degrees, float seconds) {
  State& state = *state_;
  if (state.mode != PreviewMotionMode::Manual) {
    return {PreviewCharacterError::ModeInvalid, {}};
  }
  if (!(seconds > 0.0F)) {
    return {PreviewCharacterError::TurnTimeInvalid, {}};
  }
  state.turn_left_degrees = degrees;
  state.turn_left_seconds = seconds;
  return {};
}

PreviewCharacterFailure PreviewCharacter::advance(float speed) {
  State& state = *state_;
  if (state.mode != PreviewMotionMode::Manual) {
    return {PreviewCharacterError::ModeInvalid, {}};
  }
  state.speed = speed;
  return {};
}

rendering::ModelScene* PreviewCharacter::manual_model() noexcept {
  return state_->mode == PreviewMotionMode::Manual ? state_->model.get() : nullptr;
}

// Positive yaw turns +x toward +y about +z (bw/math/rotation/quaternion.hpp,
// from_axis_angle).
void PreviewCharacter::teleport(const math::Vector3f& location, float yaw_degrees) noexcept {
  State& state = *state_;
  world::Transform place{};
  place.location = location;
  place.rotation = math::Quaternion4f::from_axis_angle(
      math::Vector3f{0.0F, 0.0F, 1.0F}, yaw_degrees * std::numbers::pi_v<float> / 180.0F);
  state.teleport = place;
  state.turn_left_degrees = 0.0F;
  state.turn_left_seconds = 0.0F;
  state.rig_reset_due = true;
}

void PreviewCharacter::reset_rig() noexcept { state_->rig_reset_due = true; }

const PreviewCharacterState& PreviewCharacter::state() const noexcept { return state_->state; }

const world::SecondaryRig& PreviewCharacter::rig() const noexcept { return state_->rig; }

const rendering::ModelScene& PreviewCharacter::model() const noexcept { return *state_->model; }

} // namespace bw::development::preview

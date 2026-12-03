// The game's parts in the preview scene (preview_adapters.hpp).
#include "preview_adapters.hpp"

#include "bw/animation/player.hpp"
#include "bw/camera/evaluator.hpp"
#include "bw/camera/scene_sweep.hpp"
#include "bw/characters/character_movement.hpp"
#include "bw/characters/player_controller.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/development/preview/scene.hpp"
#include "bw/game/characters/alicia/locomotion.hpp"
#include "bw/game/characters/alicia/view.hpp"
#include "bw/game/input/actions.hpp"
#include "bw/game/wind/wind_driver.hpp"
#include "bw/input/player_input.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"
#include "bw/world/world.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace bw::dev_viewer {
namespace {

using development::preview::PreviewPolicyFailure;

constexpr std::uint32_t kBaseLayer = 0;

std::string number(unsigned value) { return std::to_string(value); }

const char* locomotion_error_name(game::alicia::LocomotionError error) {
  using game::alicia::LocomotionError;
  switch (error) {
  case LocomotionError::None:
    return "None";
  case LocomotionError::ClipMissing:
    return "ClipMissing";
  case LocomotionError::SetMismatch:
    return "SetMismatch";
  case LocomotionError::ClipIncompatible:
    return "ClipIncompatible";
  case LocomotionError::ClipSpeedMismatch:
    return "ClipSpeedMismatch";
  case LocomotionError::RequestRefused:
    return "RequestRefused";
  }
  return "unknown";
}

std::string locomotion_text(const game::alicia::LocomotionFailure& failure) {
  std::string text = std::string(locomotion_error_name(failure.error)) + " " + failure.id;
  if (failure.error == game::alicia::LocomotionError::ClipSpeedMismatch) {
    text += " measured " + std::to_string(failure.speed) + " m/s";
  }
  if (failure.error == game::alicia::LocomotionError::RequestRefused) {
    text += " request error " + number(static_cast<unsigned>(failure.request));
  }
  return text;
}

} // namespace

PreviewPolicyFailure LocomotionPolicy::attach(rendering::ModelScene& model) {
  on_ = false;
  refused_.clear();
  model_ = &model;
  if (model.has_player && !face_prefix_.empty()) {
    if (const rendering::ModelSceneFailure faces =
            rendering::model_scene_face_sources(model, *loader_, face_prefix_);
        !faces.ok()) {
      return {rendering::model_scene_failure_text(faces, face_prefix_)};
    }
  }
  if (wanted_) {
    start(model);
  }
  return {};
}

std::string LocomotionPolicy::turn_on() {
  wanted_ = true;
  if (!on_ && model_ != nullptr) {
    refused_.clear();
    start(*model_);
  }
  if (model_ == nullptr) {
    return "no model is attached";
  }
  return on_ ? std::string{} : refused_;
}

void LocomotionPolicy::start(rendering::ModelScene& model) {
  if (!model.has_player) {
    refused_ = "the model has no player";
    return;
  }
  const content::AssetIdResult set_id = content::make_asset_id(game::alicia::kLocomotionSet);
  if (!set_id.ok()) {
    refused_ = "the locomotion set's id does not validate";
    return;
  }
  animation::SourceId set_source{};
  if (const rendering::ModelSceneFailure given =
          rendering::model_scene_source(model, *loader_, set_id.id, set_source);
      !given.ok()) {
    refused_ = rendering::model_scene_failure_text(given, game::alicia::kLocomotionSet);
    return;
  }
  // The set's source gave the player each of its clips (model_scene.hpp,
  // contract 1b); the views setup checks are the scene's held ones.
  game::alicia::LocomotionClips clips{};
  for (const std::unique_ptr<rendering::ModelScene::Source>& held : model.sources) {
    const std::string_view id = held->id.view();
    if (id == game::alicia::kStandClip) {
      clips.stand = held->clip;
    } else if (id == game::alicia::kWalkClip) {
      clips.walk = held->clip;
    } else if (id == game::alicia::kDashClip) {
      clips.dash = held->clip;
    } else if (id == game::alicia::kLocomotionSet) {
      clips.set = held->set;
    }
  }
  if (const game::alicia::LocomotionFailure set =
          animation_.setup(model.player, kBaseLayer, set_source, clips);
      !set.ok()) {
    refused_ = locomotion_text(set);
    return;
  }
  on_ = true;
}

// Addendum item 2: the completed movement's planar speed, never the
// intent's or the stick's.
PreviewPolicyFailure
LocomotionPolicy::before_advance(const development::preview::PreviewMovementFacts& facts) {
  if (!on_ || animation_.manual()) {
    return {};
  }
  const float speed = std::hypot(facts.velocity.x, facts.velocity.y);
  if (const game::alicia::LocomotionFailure requested = animation_.request(speed);
      !requested.ok()) {
    return {locomotion_text(requested)};
  }
  return {};
}

PreviewPolicyFailure LocomotionPolicy::set_manual(bool manual) {
  if (!on_) {
    return {};
  }
  if (const game::alicia::LocomotionFailure set = animation_.set_manual(manual); !set.ok()) {
    return {locomotion_text(set)};
  }
  return {};
}

// Made again at each build: the controller observes the world, and the
// view binds the controller and loads its rigs into the evaluator once.
PreviewPolicyFailure
GameViewParticipant::attach(const development::preview::PreviewAttachment& attachment) {
  view_.reset();
  controller_.reset();
  evaluator_.reset();
  sweep_.reset();
  input_.reset();
  input_ = input::PlayerInput::create(input::PlayerInputDescription{});
  if (input_ == nullptr) {
    return {"the player's input was not made"};
  }
  if (const game::GameInput loaded = game::load_game_input(*input_); !loaded.ok()) {
    return {"loading the game's input failed: error " +
            number(static_cast<unsigned>(loaded.failure.error)) + " " +
            std::string(loaded.failure.name)};
  }
  evaluator_ = camera::Evaluator::create(camera::EvaluatorDescription{});
  if (evaluator_ == nullptr) {
    return {"the camera evaluator was not made"};
  }
  // The game camera's collision pushes ask the preview's scene.
  sweep_ = std::make_unique<camera::SceneSweep>(*attachment.physics);
  evaluator_->set_sweep_query(sweep_.get());
  controller_ = std::make_unique<characters::PlayerController>(*attachment.world, *input_, *keys_);
  // Before the simulation, so the move it evaluates is the one the
  // character's movement reads in this tick.
  const world::TickFunctionResult registered = attachment.world->register_tick_function(
      "player controller", world::Stage::BeforeSimulation, *controller_);
  if (!registered.ok()) {
    return {"registering the player's controller failed: " +
            std::string(world::world_error_name(registered.error))};
  }
  controller_->possess(attachment.character);
  view_ = std::make_unique<game::alicia::PlayerView>();
  if (const game::alicia::ViewSetupFailure set = view_->setup(*input_, *controller_, *evaluator_);
      !set.ok()) {
    return {"the game's view setup failed: error " + number(static_cast<unsigned>(set.error))};
  }
  if (const world::WorldError camera =
          attachment.world->set_camera(*evaluator_, attachment.character);
      camera != world::WorldError::None) {
    return {"setting the world's camera failed: " + std::string(world::world_error_name(camera))};
  }
  return {};
}

PreviewPolicyFailure GameViewParticipant::before_secondary(const world::TickContext& /*context*/,
                                                           physics::WindSources& /*sources*/) {
  return {};
}

PreviewPolicyFailure GameViewParticipant::reset(physics::WindSources& /*sources*/) { return {}; }

// A paused frame ticks the player's input alone, so the camera stays live.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/PlayerController.cpp:5504-5518 Omitted: the paused actor
// tick of the controller's subclass (5515-5517); this controller has nothing to tick but its input.
void GameViewParticipant::evaluate_paused() {
  if (input_ != nullptr) {
    input_->evaluate(*keys_);
  }
}

input::ActionValue GameViewParticipant::move() const noexcept {
  if (input_ == nullptr) {
    return {};
  }
  return input_->state(input_->find_action(game::kActionMove)).value;
}

characters::MovementIntent SteeredIntent::intent(const world::TickContext& context,
                                                 const world::Transform& current) {
  if (drive_.has_value()) {
    last_move_ = *drive_;
  } else {
    const input::ActionValue move = view_->move();
    last_move_ = {move.x * scale_, move.y * scale_};
  }
  intent_.set_move(last_move_[0], last_move_[1]);
  return intent_.intent(context, current);
}

void SteeredIntent::set_drive(std::optional<std::array<float, 2>> drive) noexcept {
  if (drive.has_value()) {
    const float length = std::hypot((*drive)[0], (*drive)[1]);
    if (length > 1.0F) {
      (*drive)[0] /= length;
      (*drive)[1] /= length;
    }
  }
  drive_ = drive;
}

void WindParticipant::give_values(const physics::SecondaryWindRecord& values) {
  if (!values_) {
    values_ = values;
  }
}

void WindParticipant::gust(const math::Vector3f& direction, float strength) noexcept {
  gust_ = std::pair{direction, strength};
}

void WindParticipant::cancel_gust() noexcept {
  gust_.reset();
  if (driver_) {
    driver_->cancel_gust();
  }
}

math::Vector3f WindParticipant::idle_direction() const noexcept {
  if (!values_) {
    return math::Vector3f{math::zero_init};
  }
  return math::Vector3f{values_->idle_direction[0], values_->idle_direction[1],
                        values_->idle_direction[2]};
}

PreviewPolicyFailure
WindParticipant::attach(const development::preview::PreviewAttachment& /*attachment*/) {
  return {};
}

PreviewPolicyFailure WindParticipant::before_secondary(const world::TickContext& context,
                                                       physics::WindSources& sources) {
  if (!values_) {
    return {};
  }
  if (!driver_) {
    driver_ = game::wind::WindDriver::create(*values_, sources);
    if (!driver_) {
      return {"the game's wind found no room for its source"};
    }
  }
  if (gust_) {
    driver_->start_gust(gust_->first, gust_->second);
    gust_.reset();
  }
  last_ = driver_->drive(sources, static_cast<float>(context.clocks.step));
  if (!last_.ok) {
    return {"the game's wind lost its source"};
  }
  return {};
}

PreviewPolicyFailure WindParticipant::reset(physics::WindSources& sources) {
  gust_.reset();
  last_ = {};
  if (driver_ && !driver_->reset(sources)) {
    return {"the game's wind lost its source"};
  }
  return {};
}

} // namespace bw::dev_viewer

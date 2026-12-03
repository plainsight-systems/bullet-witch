#ifndef BW_TOOLS_DEV_VIEWER_PREVIEW_ADAPTERS_HPP
#define BW_TOOLS_DEV_VIEWER_PREVIEW_ADAPTERS_HPP

#include "bw/camera/evaluator.hpp"
#include "bw/camera/scene_sweep.hpp"
#include "bw/characters/character_movement.hpp"
#include "bw/characters/player_controller.hpp"
#include "bw/content/loader.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/development/preview/scene.hpp"
#include "bw/game/characters/alicia/locomotion.hpp"
#include "bw/game/characters/alicia/view.hpp"
#include "bw/game/wind/wind_driver.hpp"
#include "bw/input/key_state.hpp"
#include "bw/input/player_input.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

// The game's parts the viewer composes into the preview scene
// (bw/development/preview/scene.hpp and character.hpp), through the
// preview's generic hooks: the preview names no game, so these adapters
// live in the tool, private to the executable.
namespace bw::dev_viewer {

// The game's locomotion (bw/game/characters/alicia/locomotion.hpp) as the
// preview character's animation policy. At each attach it gives the model
// its face sources when the mesh id names them, then, when on, the
// locomotion set's source and the setup's check and first request. Off
// (a scripted run's start, viewer_options.hpp, --script; or an asset the
// setup check refuses, with its reason) it makes no request, so the base
// layer is the manual requests' alone. While on and not manual, each
// before_advance requests the coordinate and rate for the planar length of
// the completed movement's velocity, never the intent's.
class LocomotionPolicy final : public development::preview::PreviewAnimationPolicy {
public:
  // `wanted` asks for the locomotion; the loader outlives the policy.
  LocomotionPolicy(const content::Loader& loader, bool wanted) noexcept
      : loader_(&loader), wanted_(wanted) {}

  // The model's shape clips' id prefix for its face sources, empty for
  // none (model_scene.hpp, contract 1d); read at the next attach.
  void set_face_prefix(std::string prefix) { face_prefix_ = std::move(prefix); }

  [[nodiscard]] development::preview::PreviewPolicyFailure
  attach(rendering::ModelScene& model) override;
  [[nodiscard]] development::preview::PreviewPolicyFailure
  before_advance(const development::preview::PreviewMovementFacts& facts) override;
  [[nodiscard]] development::preview::PreviewPolicyFailure set_manual(bool manual) override;

  // `locomotion on|off` (script.hpp, contract 9). on: wanted from now on,
  // and, when not yet on, the set's source, the setup's check and its first
  // request made on the model of the last attach; the refusal's text, empty
  // when it is on. off: not wanted at the next attach (the composition
  // suspends it with set_manual(true) through the character's mode).
  [[nodiscard]] std::string turn_on();
  void turn_off() noexcept { wanted_ = false; }

  [[nodiscard]] bool on() const noexcept { return on_; }
  // Why the last attach turned it off; empty when it did not.
  [[nodiscard]] const std::string& refused() const noexcept { return refused_; }
  [[nodiscard]] game::alicia::LocomotionState state() const noexcept { return animation_.state(); }

private:
  // The set's source, the setup's check and its first request on `model`.
  void start(rendering::ModelScene& model);

  const content::Loader* loader_;
  bool wanted_;
  bool on_{};
  // The model of the last attach, valid until the next (character.hpp,
  // contract 6).
  rendering::ModelScene* model_{};
  std::string face_prefix_{};
  std::string refused_{};
  game::alicia::LocomotionAnimation animation_{};
};

// The player's controller and the game's camera
// (bw/characters/player_controller.hpp; bw/game/characters/alicia/view.hpp),
// made again at every build of the preview's world, as game_host composes
// them: the controller ticks before the simulation and before the
// character's movement, possesses the character, and the game's camera is
// the world's camera (World::set_camera). The key state is the tool's,
// observed.
class GameViewParticipant final : public development::preview::PreviewParticipant {
public:
  explicit GameViewParticipant(const input::KeyState& keys) noexcept : keys_(&keys) {}

  [[nodiscard]] development::preview::PreviewPolicyFailure
  attach(const development::preview::PreviewAttachment& attachment) override;
  [[nodiscard]] development::preview::PreviewPolicyFailure
  before_secondary(const world::TickContext& context, physics::WindSources& sources) override;
  [[nodiscard]] development::preview::PreviewPolicyFailure
  reset(physics::WindSources& sources) override;

  // The game's Move action as the controller last evaluated it (x to the
  // right, y forward); zero before the first attach.
  [[nodiscard]] input::ActionValue move() const noexcept;
  // A frame that admits no tick: the player's input evaluated once, as
  // the controller does each tick, so the game camera's look and view
  // read this frame's keys and mouse (a look not fired this frame turns
  // nothing). Nothing before the first attach.
  void evaluate_paused();

private:
  const input::KeyState* keys_;
  // In destruction order: what observes the others goes first.
  std::unique_ptr<input::PlayerInput> input_{};
  std::unique_ptr<camera::Evaluator> evaluator_{};
  std::unique_ptr<camera::SceneSweep> sweep_{};
  std::unique_ptr<characters::PlayerController> controller_{};
  std::unique_ptr<game::alicia::PlayerView> view_{};
};

// The character's intent while steered: the game's locomotion intent
// (input velocity mode), its move the controller's Move action read at the
// tick times the scale the tool sets (its walk modifier), turned through
// the yaw the tool sets before the frame (the displayed camera's, sampled
// before this tick's movement).
class SteeredIntent final : public characters::MovementIntentSource {
public:
  explicit SteeredIntent(const GameViewParticipant& view) noexcept : view_(&view) {}
  void set_yaw(float yaw_degrees) noexcept {
    yaw_ = yaw_degrees;
    intent_.set_yaw(yaw_degrees);
  }
  void set_move_scale(float scale) noexcept { scale_ = scale; }
  // `drive RIGHT FORWARD` (script.hpp, contract 9): the processed move
  // action from now on, made unit when longer than 1, in place of the
  // controller's Move and its walk scale; none returns to them.
  void set_drive(std::optional<std::array<float, 2>> drive) noexcept;
  // The move action and the yaw the last intent was turned through.
  [[nodiscard]] std::array<float, 2> last_move() const noexcept { return last_move_; }
  [[nodiscard]] float yaw() const noexcept { return yaw_; }
  [[nodiscard]] characters::MovementIntent intent(const world::TickContext& context,
                                                  const world::Transform& current) override;

private:
  const GameViewParticipant* view_;
  game::alicia::LocomotionIntent intent_{};
  float scale_{1.0F};
  float yaw_{};
  std::optional<std::array<float, 2>> drive_{};
  std::array<float, 2> last_move_{};
};

// The game's wind (bw/game/wind/wind_driver.hpp) in the preview's wind
// sources: made at the first admitted tick after values are given (the
// first secondary rig the run meets, as the game takes one wind per
// character), driven once each admitted tick before the rig, its gusts
// started there, and put back at a preview reset.
class WindParticipant final : public development::preview::PreviewParticipant {
public:
  // The rig's wind values; the first given stands for the run.
  void give_values(const physics::SecondaryWindRecord& values);
  [[nodiscard]] bool has_values() const noexcept { return values_.has_value(); }
  // A gust started at the next admitted tick (wind_driver.hpp, contract 2).
  void gust(const math::Vector3f& direction, float strength) noexcept;
  // The gust that lasts ended at the next drive, and one not yet started
  // dropped (wind_driver.hpp, contract 4).
  void cancel_gust() noexcept;
  // The given values' idle direction; zero before values are given.
  [[nodiscard]] math::Vector3f idle_direction() const noexcept;

  [[nodiscard]] development::preview::PreviewPolicyFailure
  attach(const development::preview::PreviewAttachment& attachment) override;
  [[nodiscard]] development::preview::PreviewPolicyFailure
  before_secondary(const world::TickContext& context, physics::WindSources& sources) override;
  [[nodiscard]] development::preview::PreviewPolicyFailure
  reset(physics::WindSources& sources) override;

  // The last drive's report (contract 3); ok false before the first.
  [[nodiscard]] const game::wind::WindDriverStep& last() const noexcept { return last_; }

private:
  std::optional<physics::SecondaryWindRecord> values_{};
  std::optional<game::wind::WindDriver> driver_{};
  std::optional<std::pair<math::Vector3f, float>> gust_{};
  game::wind::WindDriverStep last_{};
};

} // namespace bw::dev_viewer

#endif

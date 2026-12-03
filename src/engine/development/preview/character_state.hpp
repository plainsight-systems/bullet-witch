#ifndef BW_DEVELOPMENT_PREVIEW_CHARACTER_STATE_HPP
#define BW_DEVELOPMENT_PREVIEW_CHARACTER_STATE_HPP

#include "bw/animation/pose.hpp"
#include "bw/characters/character_movement.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/development/preview/scene.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/world/object.hpp"
#include "bw/world/secondary_rig.hpp"
#include "bw/world/tick_function.hpp"
#include "bw/world/world.hpp"

#include <array>
#include <memory>
#include <optional>

// The character's runtime, private to the preview library: what the
// preview scene (scene.cpp) builds, registers and reads, and what the
// public PreviewCharacter (character.cpp) changes between frames.
namespace bw::development::preview {

// The mesh's world transform: the object's, with the mesh offset in the
// object's axes (character.hpp, PreviewCharacterDescription::mesh_offset).
[[nodiscard]] math::Matrix4f mesh_to_world(const world::Transform& object,
                                           const math::Vector3f& mesh_offset);

// A transform as three rows of four (bw/animation/pose.hpp): row r is
// column r of the row-vector matrix.
[[nodiscard]] std::array<float, animation::kTransformFloats> rows_of(const math::Matrix4f& m);

// The runtime is a type of its own, outside PreviewCharacter, so the
// scene's helpers can name it; PreviewCharacter::State is it.
struct CharacterRuntime {
  // Contract 2: the movement's intent, the description's source while
  // Steered, the kinematic motion while Manual.
  class Intent final : public characters::MovementIntentSource {
  public:
    explicit Intent(CharacterRuntime& owner) noexcept : owner_(&owner) {}
    [[nodiscard]] characters::MovementIntent intent(const world::TickContext& context,
                                                    const world::Transform& current) override;

  private:
    CharacterRuntime* owner_;
  };
  // The movement as the world's movement part. The tick after a teleport
  // (contract 4) leaves the object at the place it was put: that tick's
  // movement is not integrated.
  class Mover final : public world::MovementFunction {
  public:
    explicit Mover(CharacterRuntime& owner) noexcept : owner_(&owner) {}
    [[nodiscard]] world::Transform move(const world::TickContext& context,
                                        const world::Transform& current) override;

  private:
    CharacterRuntime* owner_;
  };
  // Contract 3: the policy's request, one advance, one evaluate.
  class Animation final : public world::TickFunction {
  public:
    explicit Animation(CharacterRuntime& owner) noexcept : owner_(&owner) {}
    void tick(const world::TickContext& context) override;

  private:
    CharacterRuntime* owner_;
  };

  explicit CharacterRuntime(const PreviewCharacterDescription& in) : description(in) {}

  PreviewCharacterDescription description;
  std::unique_ptr<rendering::ModelScene> model{};
  world::SecondaryRig rig{};
  Intent intent{*this};
  Mover mover{*this};
  Animation animation{*this};
  std::unique_ptr<characters::CharacterMovement> movement{};
  // Contract 2: the mode, and the kinematic motion of Manual: the turn
  // still to make and the seconds it has left, the advance's speed.
  PreviewMotionMode mode{PreviewMotionMode::Steered};
  float turn_left_degrees{};
  float turn_left_seconds{};
  float speed{};
  // Contract 4: the teleport and the rig reset taken at the next frame
  // boundary; the rig reset again at the next admitted tick's pose, and
  // that tick's move held after a teleport.
  std::optional<world::Transform> teleport{};
  bool rig_reset_due{};
  bool rig_reset_tick{};
  bool hold_move{};
  // Set by the scene at each build of the world: the world the object
  // lives in, the object, and the scene's failure latch, which the tick
  // functions set and read so that a failure ends the tick's work.
  world::World* world{};
  world::ObjectId object{};
  world::TickFunctionId movement_id{};
  PreviewFailure* failure{};
  // Contract 5.
  PreviewCharacterState state{};
};

struct PreviewCharacter::State : CharacterRuntime {
  using CharacterRuntime::CharacterRuntime;
};

} // namespace bw::development::preview

#endif

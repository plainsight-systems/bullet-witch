// The preview scene (bw/development/preview/scene.hpp).
#include "bw/development/preview/scene.hpp"

#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/characters/character_movement.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/loader.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"
#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/skinned_instances.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/model_draw.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/grade.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/world/clocks.hpp"
#include "bw/world/object.hpp"
#include "bw/world/secondary_rig.hpp"
#include "bw/world/tick_function.hpp"
#include "bw/world/world.hpp"
#include "character_state.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bw::development::preview {
namespace {

constexpr float kRadiansPerDegree = std::numbers::pi_v<float> / 180.0F;

// The world's room: the character, the participants' objects, and their
// tick functions and prerequisites, with space to spare.
constexpr world::WorldDescription kWorldRoom{16, 32, 64};

std::string number(unsigned value) { return std::to_string(value); }

PreviewFailure failed(PreviewError error, std::string owner, std::string detail) {
  return PreviewFailure{error, std::move(owner), std::move(detail)};
}

std::string world_error_text(world::WorldError error) {
  return std::string(world::world_error_name(error));
}

// Contract 2: the floor as a triangle mesh, a box kFloorExtent square and
// kFloorThickness thick with its top at z = 0, each face's front outward
// (description.hpp, contract 1).
struct FloorMesh {
  std::array<float, 24> positions{};
  std::array<std::uint32_t, 36> indices{};
};

FloorMesh floor_mesh() {
  FloorMesh mesh{};
  const float half = kFloorExtent * 0.5F;
  // Corner i: +x when bit 0 is set, +y when bit 1 is, the top when bit 2 is.
  for (std::size_t i = 0; i < 8; ++i) {
    mesh.positions.at((i * 3) + 0) = (i & 1U) != 0U ? half : -half;
    mesh.positions.at((i * 3) + 1) = (i & 2U) != 0U ? half : -half;
    mesh.positions.at((i * 3) + 2) = (i & 4U) != 0U ? 0.0F : -kFloorThickness;
  }
  // Each face's corners a, b, c, d with (b - a) x (c - a) outward: top,
  // bottom, +x, -x, +y, -y.
  constexpr std::array<std::array<std::uint32_t, 4>, 6> kFaces{
      {{4, 5, 7, 6}, {0, 2, 3, 1}, {1, 3, 7, 5}, {0, 4, 6, 2}, {2, 6, 7, 3}, {0, 1, 5, 4}}};
  for (std::size_t f = 0; f < kFaces.size(); ++f) {
    const std::array<std::uint32_t, 4>& q = kFaces.at(f);
    const std::array<std::uint32_t, 6> triangles{q[0], q[1], q[2], q[0], q[2], q[3]};
    for (std::size_t k = 0; k < triangles.size(); ++k) {
      mesh.indices.at((f * 6) + k) = triangles.at(k);
    }
  }
  return mesh;
}

// A row-vector point transform (bw/math/matrix/matrix4.hpp): p * M.
math::Vector3f transformed(const math::Matrix4f& m, float x, float y, float z) noexcept {
  return math::Vector3f{(x * m.m[0][0]) + (y * m.m[1][0]) + (z * m.m[2][0]) + m.m[3][0],
                        (x * m.m[0][1]) + (y * m.m[1][1]) + (z * m.m[2][1]) + m.m[3][1],
                        (x * m.m[0][2]) + (y * m.m[1][2]) + (z * m.m[2][2]) + m.m[3][2]};
}

void unite(PreviewEnvelope& into, bool& any, const math::Vector3f& low,
           const math::Vector3f& high) noexcept {
  if (!any) {
    into = PreviewEnvelope{low, high};
    any = true;
    return;
  }
  into.min = math::Vector3f{std::min(into.min.x, low.x), std::min(into.min.y, low.y),
                            std::min(into.min.z, low.z)};
  into.max = math::Vector3f{std::max(into.max.x, high.x), std::max(into.max.y, high.y),
                            std::max(into.max.z, high.z)};
}

void unite_box(geometry::Bounds& into, const geometry::Bounds& box) {
  for (std::size_t a = 0; a < 3; ++a) {
    into.min.at(a) = std::min(into.min.at(a), box.min.at(a));
    into.max.at(a) = std::max(into.max.at(a), box.max.at(a));
  }
}

// Contract 6: the preview envelope. The mesh's cooked local box united with
// each draw bound whole to one bone, its clusters' cooked boxes under the
// bone's completed skinning transform (geometry::bone_bound_box), taken to
// the world by the mesh's transform; then each dynamic secondary body's
// capsule at its read place. A weighted draw adds nothing beyond the
// cooked box: its posed box is the GPU's, and no readback is made.
PreviewEnvelope envelope(const CharacterRuntime& character, const world::Transform& object) {
  const rendering::ModelScene& model = *character.model;
  const geometry::MeshAssetView& mesh = model.model.mesh_view;
  geometry::Bounds local{mesh.header().bounds_min, mesh.header().bounds_max};
  if (model.has_player) {
    const std::span<const float> skinning = model.player.publication().skinning;
    for (std::uint32_t k = 0; k < mesh.cluster_count(); ++k) {
      const geometry::MeshClusterRecord cluster = mesh.cluster(k);
      const std::size_t first = std::size_t{cluster.bone} * geometry::kBoneTransformFloats;
      if (cluster.bone == geometry::kNoClusterBone ||
          first + geometry::kBoneTransformFloats > skinning.size()) {
        continue;
      }
      const geometry::Bounds placed =
          geometry::bone_bound_box(geometry::Bounds{cluster.box_min, cluster.box_max},
                                   skinning.subspan(first).first<geometry::kBoneTransformFloats>());
      if (placed.min[0] <= placed.max[0] && placed.min[1] <= placed.max[1] &&
          placed.min[2] <= placed.max[2]) {
        unite_box(local, placed);
      }
    }
  }
  const math::Matrix4f to_world = mesh_to_world(object, character.description.mesh_offset);
  PreviewEnvelope bounds{};
  bool any = false;
  for (std::uint32_t c = 0; c < 8; ++c) {
    const math::Vector3f corner = transformed(
        to_world, (c & 1U) != 0U ? local.max[0] : local.min[0],
        (c & 2U) != 0U ? local.max[1] : local.min[1], (c & 4U) != 0U ? local.max[2] : local.min[2]);
    unite(bounds, any, corner, corner);
  }
  const world::SecondaryRig& rig = character.rig;
  if (rig.attached()) {
    const std::span<const physics::SecondaryBodyState> states = rig.states();
    for (std::uint32_t k = 0; k < states.size() && k < rig.asset().body_count(); ++k) {
      const physics::SecondaryBodyRecord body = rig.asset().body(k);
      if (!(body.radius > 0.0F)) {
        continue; // A root: no capsule.
      }
      const physics::SecondaryPlace& place = states[k].place;
      const math::Vector3f centre =
          place.position +
          place.rotation.rotate(math::Vector3f{body.capsule_centre[0], body.capsule_centre[1],
                                               body.capsule_centre[2]});
      const math::Vector3f axis = place.rotation.rotate(
          math::Vector3f{body.capsule_axis[0], body.capsule_axis[1], body.capsule_axis[2]});
      const math::Vector3f reach{(std::fabs(axis.x) * body.half_height) + body.radius,
                                 (std::fabs(axis.y) * body.half_height) + body.radius,
                                 (std::fabs(axis.z) * body.half_height) + body.radius};
      unite(bounds, any, centre - reach, centre + reach);
    }
  }
  return bounds;
}

} // namespace

namespace {

struct SceneData;

// The scene's own tick function after the character's animation
// (contract 4b): the participants' before_secondary, the rig attached,
// reset or driven, the one physics step, the finish and the envelope.
class SecondaryTick final : public world::TickFunction {
public:
  explicit SecondaryTick(SceneData& owner) noexcept : owner_(&owner) {}
  void tick(const world::TickContext& context) override;

private:
  SceneData* owner_;
};

// The scene's state, a type of its own so the helpers below can name it;
// PreviewScene::State is it.
struct SceneData {
  explicit SceneData(physics::Backend& in_backend, rhi::Device& in_device,
                     const content::Loader& in_loader, const PreviewSceneDescription& in)
      : description(in), backend(&in_backend), device(&in_device), loader(&in_loader),
        wind_sources(in.max_wind_sources) {}
  SceneData(const SceneData&) = delete;
  SceneData& operator=(const SceneData&) = delete;
  SceneData(SceneData&&) = delete;
  SceneData& operator=(SceneData&&) = delete;
  // The world first: it observes the tick functions (the character's and
  // `secondary`); the character before the physics scene its movement
  // observes.
  ~SceneData() {
    world.reset();
    runtime = nullptr;
    character.reset();
  }

  std::optional<PreviewCharacterDescription> replacement{};
  PreviewSnapshot snapshot{};
  PreviewSceneDescription description;
  scene::FixtureLight light{preview_light()};
  physics::Backend* backend;
  rhi::Device* device;
  const content::Loader* loader;
  std::unique_ptr<physics::Scene> physics{};
  std::unique_ptr<rendering::ModelScene> floor{};
  // The character, and its runtime (character_state.hpp).
  std::unique_ptr<PreviewCharacter> character{};
  CharacterRuntime* runtime{};
  std::unique_ptr<world::World> world{};
  // The ticks admitted since the last build of the world (contract 5).
  std::uint64_t ticks{};
  SecondaryTick secondary{*this};
  std::vector<PreviewParticipant*> participants{};
  physics::WindSources wind_sources;
  // The wind a rig samples while options.wind is false: no source.
  physics::WindSources no_wind{1};
  // The tick's failure, latched by the tick functions (contract 4).
  PreviewFailure failure{};
  PreviewOptions options{};
  bool options_due{};
  // Whether the last admitted tick attached or reset the rig; whether a
  // frame ran yet; whether the next snapshot is a fresh start (contract 5).
  bool rig_reset{};
  // Whether this frame's options turned the rig's simulation on again, so
  // set_options reset it at the boundary (contract 4a) and the tick it
  // admits reports that reset.
  bool rig_options_reset{};
  bool framed{};
  bool fresh{true};
};

} // namespace

struct PreviewScene::State : SceneData {
  using SceneData::SceneData;
};

namespace {

// Contract 6's rig place for the character's mesh transform as the world
// holds it.
std::array<float, animation::kTransformFloats> rig_rows(const CharacterRuntime& character) {
  return rows_of(mesh_to_world(character.world->transform(character.object),
                               character.description.mesh_offset));
}

// Contract 2: the floor body and the floor's model scene.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/AdvancedPreviewScene/Private/AdvancedPreviewScene.cpp:88-104
PreviewFailure build_floor(SceneData& state) {
  physics::Profile profile{};
  profile.name = "preview floor";
  profile.enabled = physics::Enabled::Queries;
  profile.channel = physics::kChannelWorldStatic;
  // Every channel blocks, the character's and the camera's among them.
  profile.responses = physics::Responses{};
  const physics::ProfileResult added = state.physics->add_profile(profile);
  if (!added.ok()) {
    return failed(PreviewError::FloorFailed, "the floor's profile",
                  "error " + number(static_cast<unsigned>(added.failure.error)));
  }
  const FloorMesh mesh = floor_mesh();
  physics::DescriptionSource source{};
  source.simple.positions = mesh.positions;
  source.simple.indices = mesh.indices;
  source.use = physics::CollisionUse::SimpleAsComplex;
  const physics::DescriptionResult described = state.physics->add_description(source);
  if (!described.ok()) {
    return failed(PreviewError::FloorFailed, "the floor's description",
                  "error " + number(static_cast<unsigned>(described.failure.error)) + " " +
                      described.failure.detail);
  }
  physics::BodyDescription body{};
  body.description = described.id;
  body.profile = added.id;
  if (const physics::BodyResult made = state.physics->add_body(body); !made.ok()) {
    return failed(PreviewError::FloorFailed, "the floor's body",
                  "error " + number(static_cast<unsigned>(made.failure.error)));
  }
  state.floor = std::make_unique<rendering::ModelScene>();
  const rendering::ModelSceneFailure built = rendering::build_model_scene(
      *state.device, *state.loader, state.description.floor_mesh, state.description.color_format,
      state.description.shader_directory, 1, *state.floor);
  if (!built.ok()) {
    state.floor.reset();
    return failed(PreviewError::FloorFailed, "the floor's model",
                  rendering::model_scene_failure_text(built, state.description.floor_mesh.view()));
  }
  return {};
}

// Contract 7: a character's model, rig and movement from its
// description. `character` is the new character, made by the scene (its
// constructor is the scene's), and `made` its runtime.
PreviewFailure make_character(SceneData& state, std::unique_ptr<PreviewCharacter> character,
                              CharacterRuntime& made, PreviewMotionMode mode) {
  const PreviewCharacterDescription& description = made.description;
  if (description.intent == nullptr) {
    return failed(PreviewError::CharacterFailed, "the character's movement",
                  "the description names no intent source");
  }
  made.mode = mode;
  made.model = std::make_unique<rendering::ModelScene>();
  const rendering::ModelSceneFailure built = rendering::build_model_scene(
      *state.device, *state.loader, description.mesh, state.description.color_format,
      state.description.shader_directory, 1, *made.model);
  if (!built.ok()) {
    return failed(PreviewError::CharacterFailed, "the character's model",
                  rendering::model_scene_failure_text(built, description.mesh.view()));
  }
  if (made.model->has_player) {
    const world::SecondaryRigFailure loaded = world::SecondaryRig::load(
        *state.loader, made.model->model.skeleton, made.model->skeleton, made.rig);
    if (!loaded.ok()) {
      return failed(PreviewError::RigFailed, "the character's rig", loaded.text);
    }
  }
  made.movement = std::make_unique<characters::CharacterMovement>(
      *state.physics, made.description.movement, made.intent,
      physics::by_channel(physics::kChannelCharacter));
  state.character = std::move(character);
  state.runtime = &made;
  return {};
}

// Contract 8: the animation starts again on the kept renderer resources:
// a new player with no source, the draws in their built state (model
// scene's contract 1g), so the policy's attach gives the sources again
// (character.hpp, contract 6).
PreviewFailure restart_animation(CharacterRuntime& character) {
  rendering::ModelScene& model = *character.model;
  if (!model.has_player) {
    return {};
  }
  if (const rendering::ModelSceneFailure restarted = rendering::restart_model_animation(model);
      !restarted.ok()) {
    return failed(
        PreviewError::CharacterFailed, "the character's model",
        rendering::model_scene_failure_text(restarted, character.description.mesh.view()));
  }
  return {};
}

PreviewAttachment attachment_of(const SceneData& state) {
  const CharacterRuntime& character = *state.runtime;
  return PreviewAttachment{state.world.get(), character.object, character.movement_id,
                           state.physics.get()};
}

// Contracts 2, 7 and 8: the world built at the character's spawn, the
// character's three functions registered in contract 4's order, the
// policy attached (and suspended again when Manual: the mode survives the
// build), the pose evaluated at the spawn with no positive step, the rig
// attached at rest at it, then the participants attached (reset first on
// a reset). The rig is attached here, outside any tick, so the first
// admitted tick drives it (bw/world/secondary_rig.hpp, contract 2).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Private/AnimationEditorPreviewScene.cpp:1320-1332
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/Character.cpp:152-156
PreviewFailure build_world(SceneData& state, bool reset) {
  state.world.reset();
  CharacterRuntime& character = *state.runtime;
  state.world = world::World::create(kWorldRoom);
  const world::ObjectResult object = state.world->create_object(character.description.spawn);
  if (!object.ok()) {
    return failed(PreviewError::WorldFailed, "the character's object",
                  world_error_text(object.error));
  }
  character.world = state.world.get();
  character.object = object.id;
  character.failure = &state.failure;
  character.teleport.reset();
  character.rig_reset_due = false;
  character.rig_reset_tick = false;
  character.hold_move = false;
  const world::TickFunctionResult moving = state.world->register_movement(
      "preview movement", world::Stage::DuringSimulation, object.id, character.mover);
  const world::TickFunctionResult animating = state.world->register_tick_function(
      "preview animation", world::Stage::DuringSimulation, character.animation);
  const world::TickFunctionResult secondary = state.world->register_tick_function(
      "preview secondary", world::Stage::DuringSimulation, state.secondary);
  for (const world::TickFunctionResult& registered : {moving, animating, secondary}) {
    if (!registered.ok()) {
      return failed(PreviewError::WorldFailed, "the preview's tick functions",
                    world_error_text(registered.error));
    }
  }
  for (const std::pair<world::TickFunctionId, world::TickFunctionId> order :
       {std::pair{animating.id, moving.id}, std::pair{secondary.id, animating.id}}) {
    if (const world::WorldError ordered = state.world->add_prerequisite(order.first, order.second);
        ordered != world::WorldError::None) {
      return failed(PreviewError::WorldFailed, "the preview's tick order",
                    world_error_text(ordered));
    }
  }
  character.movement_id = moving.id;
  if (character.description.animation != nullptr) {
    if (const PreviewPolicyFailure attached =
            character.description.animation->attach(*character.model);
        !attached.ok()) {
      return failed(PreviewError::PolicyFailed, "the animation policy", attached.text);
    }
    if (character.mode == PreviewMotionMode::Manual) {
      if (const PreviewPolicyFailure manual = character.description.animation->set_manual(true);
          !manual.ok()) {
        return failed(PreviewError::PolicyFailed, "the animation policy", manual.text);
      }
    }
  }
  const world::Transform& spawn = state.world->transform(object.id);
  rendering::tick_model_scene(*character.model, 0.0F,
                              mesh_to_world(spawn, character.description.mesh_offset));
  // The rig is made at rest at a published pose; a player that has
  // published none leaves it to the first admitted tick.
  if (character.rig.present() && !character.model->player.publication().model.empty()) {
    const std::array<float, animation::kTransformFloats> rows = rig_rows(character);
    if (const world::SecondaryRigFailure options = character.rig.set_options(
            *state.physics, character.model->player, rows, state.options.rig);
        !options.ok()) {
      return failed(PreviewError::RigFailed, "the character's rig", options.text);
    }
    if (const world::SecondaryRigFailure attached =
            character.rig.attach(*state.physics, character.model->player, rows);
        !attached.ok()) {
      return failed(PreviewError::RigFailed, "the character's rig", attached.text);
    }
  }
  state.options_due = false;
  character.state.transform = spawn;
  character.state.velocity = math::Vector3f{math::zero_init};
  character.state.falling = false;
  character.state.mode = character.mode;
  character.state.bounds = envelope(character, spawn);
  character.state.rig_present = character.rig.present();
  character.state.rig_simulated = character.rig.present() && state.options.rig.simulation_enabled;
  character.state.rig_reset = character.rig.attached();
  state.rig_reset = character.rig.attached();
  state.ticks = 0;
  state.fresh = true;
  for (PreviewParticipant* participant : state.participants) {
    if (reset) {
      if (const PreviewPolicyFailure was = participant->reset(state.wind_sources); !was.ok()) {
        return failed(PreviewError::ParticipantFailed, "a participant's reset", was.text);
      }
    }
    if (const PreviewPolicyFailure attached = participant->attach(attachment_of(state));
        !attached.ok()) {
      return failed(PreviewError::ParticipantFailed, "a participant's attach", attached.text);
    }
  }
  return {};
}

// Contract 8 on the character as it stands.
PreviewFailure reset_character(SceneData& state) {
  CharacterRuntime& character = *state.runtime;
  if (character.rig.attached()) {
    if (const world::SecondaryRigFailure removed = character.rig.remove(*state.physics);
        !removed.ok()) {
      return failed(PreviewError::RigFailed, "the character's rig", removed.text);
    }
  }
  character.movement->reset();
  character.turn_left_degrees = 0.0F;
  character.turn_left_seconds = 0.0F;
  character.speed = 0.0F;
  if (PreviewFailure restarted = restart_animation(character); !restarted.ok()) {
    return restarted;
  }
  return build_world(state, true);
}

// Contract 7: the old rig leaves the physics scene, then the new character
// (made by the scene, as make_character's) is built and its world; the
// mode and the options are kept.
PreviewFailure replace(SceneData& state, std::unique_ptr<PreviewCharacter> character,
                       CharacterRuntime& made) {
  const PreviewMotionMode mode = state.runtime->mode;
  state.world.reset();
  if (state.runtime->rig.attached()) {
    if (const world::SecondaryRigFailure removed = state.runtime->rig.remove(*state.physics);
        !removed.ok()) {
      return failed(PreviewError::RigFailed, "the character's rig", removed.text);
    }
  }
  state.runtime = nullptr;
  state.character.reset();
  if (PreviewFailure built = make_character(state, std::move(character), made, mode); !built.ok()) {
    return built;
  }
  return build_world(state, false);
}

// Contract 4a and character.hpp contract 4: a pending teleport puts the
// object at its place at once (bw/world/world.hpp, contract 1), the
// movement's velocity and floor reset. A teleport or a rig reset then
// evaluates the pose where the object stands with no positive step, so
// the palette is the animation's alone and no secondary output from the
// last publication is carried, and puts the rig at rest at that pose.
// Both show in this frame, a paused one included; the next admitted tick
// holds the move after a teleport and resets the rig again at its own
// evaluated pose.
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/Actor.cpp:5057
PreviewFailure place_character(SceneData& state) {
  CharacterRuntime& character = *state.runtime;
  if (!character.teleport && !character.rig_reset_due) {
    return {};
  }
  if (character.teleport) {
    if (const world::WorldError put = state.world->teleport(character.object, *character.teleport);
        put != world::WorldError::None) {
      return failed(PreviewError::WorldFailed, "the character's teleport", world_error_text(put));
    }
    character.teleport.reset();
    character.movement->reset();
    character.hold_move = true;
  }
  const world::Transform& at = state.world->transform(character.object);
  rendering::tick_model_scene(*character.model, 0.0F,
                              mesh_to_world(at, character.description.mesh_offset));
  character.state.transform = at;
  character.state.velocity = character.movement->velocity();
  character.state.falling = character.movement->falling();
  character.rig_reset_due = false;
  if (character.rig.attached()) {
    if (const world::SecondaryRigFailure reset =
            character.rig.reset(*state.physics, character.model->player, rig_rows(character));
        !reset.ok()) {
      return failed(PreviewError::RigFailed, "the character's rig", reset.text);
    }
    character.rig_reset_tick = true;
    character.state.rig_reset = true;
  }
  character.state.bounds = envelope(character, state.world->transform(character.object));
  return {};
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:524-529
void SecondaryTick::tick(const world::TickContext& context) {
  SceneData& state = *owner_;
  if (!state.failure.ok()) {
    return;
  }
  for (PreviewParticipant* participant : state.participants) {
    if (const PreviewPolicyFailure blown =
            participant->before_secondary(context, state.wind_sources);
        !blown.ok()) {
      state.failure = failed(PreviewError::ParticipantFailed, "a participant", blown.text);
      return;
    }
  }
  CharacterRuntime& character = *state.runtime;
  rendering::ModelScene& model = *character.model;
  const auto step = static_cast<float>(context.clocks.step);
  const std::array<float, animation::kTransformFloats> rows = rig_rows(character);
  // A rig turned on again at this frame's boundary was reset there and
  // sits out this tick (secondary_rig.hpp, contract 6).
  state.rig_reset = state.rig_options_reset;
  state.rig_options_reset = false;
  bool driven = false;
  world::SecondaryRigFailure rigged{};
  if (character.rig.present() && !character.rig.attached() &&
      !model.player.publication().model.empty()) {
    // Made at rest at this tick's pose and left out of this tick's step
    // (secondary_rig.hpp, contract 2).
    rigged = character.rig.attach(*state.physics, model.player, rows);
    state.rig_reset = true;
  } else if (character.rig.attached() && character.rig_reset_tick) {
    // A teleport or a rig reset (character.hpp, contract 4), taken at the
    // frame boundary, is taken again at this tick's evaluated pose: at
    // rest, out of this tick's step.
    rigged = character.rig.reset(*state.physics, model.player, rows);
    state.rig_reset = true;
  } else {
    rigged = character.rig.drive(*state.physics, model.player, step, rows,
                                 state.options.wind ? state.wind_sources : state.no_wind);
    driven = true;
  }
  character.rig_reset_tick = false;
  if (!rigged.ok()) {
    state.failure = failed(PreviewError::RigFailed, "the character's rig", rigged.text);
    return;
  }
  // The scene's one step of the tick (contract 4b). A rig attached or reset
  // in this tick sits it out by its own options (secondary_rig.hpp,
  // contract 2); everything else in the scene is stepped.
  if (const physics::PhysicsError physics_stepped = state.physics->step(step);
      physics_stepped != physics::PhysicsError::None) {
    state.failure = failed(PreviewError::PhysicsFailed, "the physics step",
                           "error " + number(static_cast<unsigned>(physics_stepped)));
    return;
  }
  if (driven) {
    if (const world::SecondaryRigFailure finished =
            character.rig.finish(*state.physics, model.player, rows);
        !finished.ok()) {
      state.failure = failed(PreviewError::RigFailed, "the character's rig", finished.text);
      return;
    }
  }
  character.state.bounds = envelope(character, state.world->transform(character.object));
}

std::string_view preview_error_name(PreviewError error) noexcept {
  switch (error) {
  case PreviewError::None:
    return "None";
  case PreviewError::PhysicsFailed:
    return "PhysicsFailed";
  case PreviewError::FloorFailed:
    return "FloorFailed";
  case PreviewError::CharacterFailed:
    return "CharacterFailed";
  case PreviewError::RigFailed:
    return "RigFailed";
  case PreviewError::WorldFailed:
    return "WorldFailed";
  case PreviewError::ParticipantFailed:
    return "ParticipantFailed";
  case PreviewError::PolicyFailed:
    return "PolicyFailed";
  case PreviewError::ControlsInvalid:
    return "ControlsInvalid";
  case PreviewError::StepRequiresPause:
    return "StepRequiresPause";
  case PreviewError::RenderFailed:
    return "RenderFailed";
  }
  return "unnamed";
}

PreviewScene::PreviewScene() = default;
PreviewScene::~PreviewScene() = default;

PreviewSceneResult PreviewScene::build(physics::Backend& backend, rhi::Device& device,
                                       const content::Loader& loader,
                                       const PreviewSceneDescription& description) {
  std::unique_ptr<PreviewScene> built{new PreviewScene()};
  built->state_ = std::make_unique<State>(backend, device, loader, description);
  State& state = *built->state_;
  physics::SceneDescription limits{};
  limits.max_secondary_bodies = description.max_secondary_bodies;
  state.physics = physics::Scene::create(backend, limits);
  if (state.physics == nullptr) {
    return {nullptr, failed(PreviewError::PhysicsFailed, "the physics scene", "not created")};
  }
  if (PreviewFailure floor = build_floor(state); !floor.ok()) {
    return {nullptr, std::move(floor)};
  }
  std::unique_ptr<PreviewCharacter> character{new PreviewCharacter()};
  character->state_ = std::make_unique<PreviewCharacter::State>(description.character);
  CharacterRuntime& runtime = *character->state_;
  if (PreviewFailure made =
          make_character(state, std::move(character), runtime, PreviewMotionMode::Steered);
      !made.ok()) {
    return {nullptr, std::move(made)};
  }
  if (PreviewFailure world = build_world(state, false); !world.ok()) {
    return {nullptr, std::move(world)};
  }
  return {std::move(built), {}};
}

PreviewFailure PreviewScene::add_participant(PreviewParticipant& participant) {
  State& state = *state_;
  if (state.framed) {
    return failed(PreviewError::ParticipantFailed, "add_participant",
                  "registered after the first frame");
  }
  state.participants.push_back(&participant);
  if (const PreviewPolicyFailure attached = participant.attach(attachment_of(state));
      !attached.ok()) {
    return failed(PreviewError::ParticipantFailed, "a participant's attach", attached.text);
  }
  return {};
}

void PreviewScene::set_options(const PreviewOptions& options) noexcept {
  state_->options = options;
  state_->options_due = true;
}

PreviewFailure PreviewScene::frame(double real_delta, const PreviewControls& controls) {
  State& state = *state_;
  const world::PlaybackControls& playback = controls.playback;
  // The world's contract 9 checks, made before anything pending is applied,
  // so a refused frame changes nothing.
  if (!std::isfinite(real_delta) || real_delta < 0.0 || !std::isfinite(playback.dilation) ||
      !(playback.dilation > 0.0) || playback.dilation > 1.0 || !std::isfinite(playback.step) ||
      playback.step < 0.0) {
    return failed(PreviewError::ControlsInvalid, "the world", "the frame's controls are invalid");
  }
  if (playback.step > 0.0 && !playback.paused) {
    return failed(PreviewError::StepRequiresPause, "the world", "a step while not paused");
  }
  state.framed = true;
  state.failure = {};
  // Contract 4a: the options, a replacement, then a reset.
  if (state.options_due) {
    state.options_due = false;
    CharacterRuntime& character = *state.runtime;
    const bool was_simulated = character.state.rig_simulated;
    if (const world::SecondaryRigFailure options = character.rig.set_options(
            *state.physics, character.model->player, rig_rows(character), state.options.rig);
        !options.ok()) {
      return failed(PreviewError::RigFailed, "the character's rig", options.text);
    }
    character.state.rig_simulated = character.rig.present() && state.options.rig.simulation_enabled;
    state.rig_options_reset =
        !was_simulated && character.state.rig_simulated && character.rig.attached();
    // A switch of the simulation shows in this frame's facts, paused or
    // not: the palette it left and whether it reset the rig (contract 5).
    if (was_simulated != character.state.rig_simulated) {
      character.state.rig_reset = state.rig_options_reset;
      character.state.bounds = envelope(character, state.world->transform(character.object));
    }
  }
  if (PreviewFailure placed = place_character(state); !placed.ok()) {
    return placed;
  }
  if (state.replacement) {
    std::unique_ptr<PreviewCharacter> character{new PreviewCharacter()};
    character->state_ = std::make_unique<PreviewCharacter::State>(*state.replacement);
    CharacterRuntime& runtime = *character->state_;
    state.replacement.reset();
    if (PreviewFailure replaced = replace(state, std::move(character), runtime); !replaced.ok()) {
      return replaced;
    }
  }
  if (controls.reset) {
    if (PreviewFailure reset = reset_character(state); !reset.ok()) {
      return reset;
    }
  }
  // Contract 4b.
  const world::FrameReport report = state.world->frame(real_delta, playback);
  if (!report.ok()) {
    return failed(report.error == world::WorldError::StepRequiresPause
                      ? PreviewError::StepRequiresPause
                      : PreviewError::ControlsInvalid,
                  "the world", world_error_text(report.error));
  }
  if (!state.failure.ok()) {
    return state.failure;
  }
  if (!report.tick.cycles.empty()) {
    const world::PrerequisiteCycle& cycle = report.tick.cycles.front();
    return failed(PreviewError::WorldFailed, "the world's tick order",
                  "a prerequisite cycle: " + std::string(cycle.function) + " waits on " +
                      std::string(cycle.prerequisite));
  }
  // Contract 4c and 5.
  CharacterRuntime& character = *state.runtime;
  if (report.simulated) {
    ++state.ticks;
    character.state.transform = state.world->transform(character.object);
    character.state.velocity = character.movement->velocity();
    character.state.falling = character.movement->falling();
    character.state.rig_reset = state.rig_reset;
  }
  character.state.mode = character.mode;
  character.state.rig_present = character.rig.present();
  character.state.rig_simulated = character.rig.present() && state.options.rig.simulation_enabled;
  PreviewSnapshot& snapshot = state.snapshot;
  snapshot.clocks = state.world->clocks();
  snapshot.simulated = report.simulated;
  snapshot.simulation_step = report.simulation_step;
  snapshot.ticks = state.ticks;
  snapshot.options = state.options;
  snapshot.playback = playback;
  snapshot.character = character.state;
  snapshot.camera_error = report.tick.camera_error;
  snapshot.camera_reset = state.fresh;
  snapshot.exposure_reset = state.fresh;
  state.fresh = false;
  return {};
}

const PreviewSnapshot& PreviewScene::snapshot() const noexcept { return state_->snapshot; }

world::Publication PreviewScene::publication() const noexcept {
  return state_->world->publication();
}

void PreviewScene::clear_camera_cut() noexcept { state_->world->clear_camera_cut(); }

PreviewCharacter& PreviewScene::character() noexcept { return *state_->character; }

const PreviewCharacter& PreviewScene::character() const noexcept { return *state_->character; }

void PreviewScene::replace_character(const PreviewCharacterDescription& description) {
  state_->replacement = description;
}

// Contract 9: the floor clears the colour and one depth texture, the
// character loads both, under the preview light.
PreviewFailure PreviewScene::declare(rhi::Device& device, graph::FrameGraph& graph,
                                     graph::TextureHandle color, rhi::Extent2 size,
                                     const scene::PerspectiveView& view, bool camera_cut,
                                     double seconds,
                                     const postprocess::FramePreExposure& pre_exposure) {
  State& state = *state_;
  CharacterRuntime& character = *state.runtime;
  // Cleared to the far plane (the default clear depth, 1).
  const graph::TextureHandle depth = graph.create_texture(
      graph::FrameTextureDescription{size, rendering::kModelDepthFormat, {}, "preview depth"});
  const rendering::ModelSceneFailure floor = rendering::declare_model_scene_onto(
      *state.floor, device, graph,
      rendering::ModelSceneTargets{color, depth, true, true, &state.light}, size, view,
      math::Matrix4f::translation(math::Vector3f{math::zero_init}), camera_cut, seconds,
      pre_exposure);
  if (!floor.ok()) {
    state.floor->hierarchy.invalidate();
    return failed(PreviewError::RenderFailed, "the floor's model",
                  rendering::model_scene_failure_text(floor, state.description.floor_mesh.view()));
  }
  const rendering::ModelSceneFailure drawn = rendering::declare_model_scene_onto(
      *character.model, device, graph,
      rendering::ModelSceneTargets{color, depth, false, false, &state.light}, size, view,
      mesh_to_world(state.world->transform(character.object), character.description.mesh_offset),
      camera_cut, seconds, pre_exposure);
  if (!drawn.ok()) {
    // The caller does not execute this graph: neither scene's hierarchy
    // holds this frame (model_scene.hpp, contract 2).
    state.floor->hierarchy.invalidate();
    character.model->hierarchy.invalidate();
    return failed(PreviewError::RenderFailed, "the character's model",
                  rendering::model_scene_failure_text(drawn, character.description.mesh.view()));
  }
  return {};
}

void PreviewScene::frame_dropped() noexcept {
  state_->floor->hierarchy.invalidate();
  state_->runtime->model->hierarchy.invalidate();
}

// Contract 10: the surface-to-light direction is the negated local +x of
// the rotation yaw about +z after pitch about +y. A positive angle about +y
// turns +z toward +x (bw/math/rotation/quaternion.hpp), so a pitch of p,
// positive raising the nose, is the angle -p about +y.
// Source: Unreal Engine, f45729c0b6f0, Engine/Source/Runtime/Engine/Private/PreviewScene.cpp:82-95
scene::FixtureLight preview_light() noexcept {
  const math::Quaternion4f yaw = math::Quaternion4f::from_axis_angle(
      math::Vector3f{0.0F, 0.0F, 1.0F}, kLightYawDegrees * kRadiansPerDegree);
  const math::Quaternion4f pitch = math::Quaternion4f::from_axis_angle(
      math::Vector3f{0.0F, 1.0F, 0.0F}, -kLightPitchDegrees * kRadiansPerDegree);
  const math::Vector3f ray = (yaw * pitch).rotate(math::Vector3f{1.0F, 0.0F, 0.0F});
  scene::FixtureLight light{};
  light.direction = shaders::Float3{-ray.x, -ray.y, -ray.z};
  light.color = shaders::Float3{kLightIlluminance, kLightIlluminance, kLightIlluminance};
  light.ambient = shaders::Float3{kSkyLuminance, kSkyLuminance, kSkyLuminance};
  light.environment_mode = scene::kEnvironmentAmbient;
  light.content_luminance =
      shaders::Float3{kContentLuminance, kContentLuminance, kContentLuminance};
  // No fog (a density of 0, nothing held back) and no captures; every
  // component scale stays at its default of 1.
  light.fog_density = 0.0F;
  light.fog_min_transmittance = 1.0F;
  light.capture_count = 0;
  return light;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/AdvancedPreviewScene/Public/AssetViewerSettings.h:66-69
// Departure: that profile bounds an auto exposure; here the bounds are equal, a fixed exposure.
postprocess::Grade preview_grade() noexcept {
  postprocess::Grade grade = postprocess::default_grade();
  grade.exposure_min_ev100 = kPreviewEv100;
  grade.exposure_max_ev100 = kPreviewEv100;
  return grade;
}

} // namespace bw::development::preview

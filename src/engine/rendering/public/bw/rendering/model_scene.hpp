#ifndef BW_RENDERING_MODEL_SCENE_HPP
#define BW_RENDERING_MODEL_SCENE_HPP

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/loader.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/rendering/geometry/skinned_instances.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/materials/material_buffer.hpp"
#include "bw/rendering/model_draw.hpp"
#include "bw/rendering/model_resources.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/grade.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/scene/culling.hpp"
#include "bw/rendering/scene/depth_hierarchy.hpp"
#include "bw/rendering/scene/depth_pass.hpp"
#include "bw/rendering/scene/draw_records.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/frame_views.hpp"
#include "bw/rendering/scene/instance_set.hpp"
#include "bw/rendering/scene/scene_geometry.hpp"
#include "bw/rendering/scene/view.hpp"

#include <array>
#include <bitset>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: one model as a scene on the frame graph: loaded by
// bw/rendering/model_resources.hpp, its materials and pipelines made by
// bw/rendering/model_draw.hpp, its draws entered as instances of the scene
// (docs/architecture/scene.md), and drawn through the culling dispatch,
// the depth pass with the depth hierarchy built after each of its two
// draws, and the forward lit pass over the main view's draw records, which
// writes pre-exposed light into scene colour
// (bw/rendering/postprocess/exposure.hpp), all
// declared into a FrameGraph (bw/rendering/graph/builder.hpp) under the
// fixture light
// (bw/rendering/scene/fixture_light.hpp), from a view the caller gives
// (bw/rendering/scene/view.hpp). game_host composes it under its turning
// framing and character_viewer under its orbit camera; the image is the
// same draw from a different view (docs/architecture/source-layout.md,
// "Several compositions, one runtime"). Nothing here reads options, prints,
// or names an executable: every failure is returned by name and the caller
// prints its own line with model_scene_failure_text.
//
// Contract.
//   1. build_model_scene(device, loader, mesh_id, target_format,
//      shader_directory, grid, out), in this order, each failure ending it:
//      a. load_model(device, loader, mesh_id, model_texture_parameters(),
//         out.model) (ModelLoadFailed, `load` set);
//      b. the mesh's bounding sphere frames at aspect 1, the aspect that
//         puts the eye nearest the centre, so it frames at every aspect
//         (frame_sphere; SphereUnframeable, detail names the centre and
//         radius);
//      c. one material buffer with room for every material's block at
//         kMaxMaterialBlockBytes, at least one, named "model scene
//         material buffer" (MaterialBufferFailed, `material_buffer` set);
//      d. create_model_draw(device, out.model, shader_directory,
//         out.material_buffer, out.pipelines, target_format, grid * grid,
//         out.draw) (ModelDrawFailed, `draw` set); the material buffer of
//         c has room for every copy's bound instances as well;
//      e. the scene: the mesh registered in out.geometry (SceneFailed,
//         detail names the table that is full); grid * grid copies of the
//         model, copy (i, j) at the offset (j * s, i * s, 0) on the ground, s =
//         kModelGridSpacing times the mesh's radius, so copy (0, 0) is the
//         model's own place and a grid of 1 is the model alone; for each
//         copy one instance per shown draw of the mesh (1g; at build every
//         draw is shown), in draw order, with the
//         draw's geometry, its material's slot and blend mode, its
//         pipeline's table index (kNone for a blended material, which
//         the CPU order then draws), kind Mesh, casting a shadow, at the
//         copy's offset (SceneFailed); the culling dispatch, the depth
//         hierarchy and the depth pass created from `shader_directory`
//         with a pipeline per table key (SceneFailed, detail the step's
//         text). The capacities are exactly what the grid needs; a grid
//         whose clusters under one pipeline index exceed the device's
//         Capabilities::max_multi_draw_count is SceneFailed here, the
//         detail naming the pipeline index and the two numbers.
//         Precondition: grid is 1 to kMaxModelGrid.
//      f. for a model with a skeleton: the skeleton (animation/pose.hpp,
//         make_skeleton; AnimationFailed, detail the SkeletonError); the
//         geometry feed, created from `shader_directory` with room for
//         every copy, and each copy registered as a placed mesh with the
//         model's morph sets and the mesh's first cluster (FeedFailed,
//         `feed` set); and the rig: the asset the model's skeleton
//         names (animation/skeleton_asset.hpp, rig_id), loaded, decoded,
//         bound to this model's skeleton (animation/bound_rig.hpp,
//         bind_rig) and given to create_player (AnimationFailed, detail
//         the step and its error, a bone the skeleton lacks by its name).
//         The rig asset is not this model's: every model whose skeleton
//         names it is bound to it from its own bind pose and control
//         points. A model whose skeleton names no rig has no player: it
//         takes no request, its bones stay at the identity and it is
//         drawn as its mesh stores it. Every copy takes the one player's
//         pose and tracks. A model with no skeleton has neither feed nor
//         player.
//      `target_format` is the format of the texture the forward pass draws
//      into: postprocess::kSceneColorFormat for a scene on the post chain.
//      On a failure `out` is partly built and is only destroyed.
//   1g. Shown and hidden draws. A scene shows or hides the draws of one
//      visibility number together (geometry/mesh_asset.hpp, rule 6), for
//      every copy. A model with no player shows every number when its
//      scene is built. A model with a player is a character: its scene is
//      built with the numbers kPlacedHiddenFirst to kPlacedHiddenLast
//      hidden, the state the game puts every character's model in when it
//      places one, and a clip's Vis events show and hide numbers from
//      there (1c). No script, and nothing that names one model, takes
//      part: the rule is the same for every character.
//      show_model_draws(scene, number, shown) sets one number's state:
//      hiding removes the instance of each draw of that number from the
//      scene, so no culling phase, depth draw or forward draw receives
//      it; showing enters it again as
//      1e states, at its copy's offset after the placed transform, with
//      the frame's deformation and, for a draw bound whole to one bone,
//      its local box from the current pose, before the frame is declared.
//      A number already in the state asked for changes nothing.
//      NumberInvalid for a number at or above
//      geometry::kVisibilityNumbers; SceneFailed when an instance cannot
//      be entered. model_draws_shown(scene, number) is the state.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Components/SkinnedMeshComponent.cpp:4035-4083
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/SkeletalMeshSceneProxy.cpp:608-612, 700-704
//      Omitted: the render-state dirtying of that function; a hidden
//      draw here leaves the scene at once, on the caller's thread.
//   1b. model_scene_source(scene, loader, id, source) gives the player a
//      source by asset id and its SourceId, the same for an id given
//      before: a clip is loaded, decoded and added; a clip set is loaded
//      and decoded, each of its samples' clips given the same way, and
//      added. NoPlayer when the scene has none; SourceFailed with the id
//      concerned and the loader's, the decoder's or the player's error as
//      text. The scene owns what it loaded for its life.
//   1d. model_scene_face_sources(scene, loader, prefix) gives the player
//      a source for each face slot of the scene's rig (animation/
//      bound_rig.hpp, rule 5) whose clip the layers hold, the clip
//      `<prefix>.<clip name>` given as in 1b; a slot whose clip no layer
//      holds (the loader's Missing) has none, as the game's models lack
//      some expressions' clips; then the player's set_face_sources
//      (animation/player.hpp, contract 9). NoPlayer; SourceFailed with the
//      id and the loader's other error, the decoder's or the player's.
//   1h. restart_model_animation(scene) starts the model's animation again
//      on the resources its build made, for a caller that puts a character
//      back where it began: the player is made again from the scene's
//      skeleton and bound rig, as the build made it, with no source, no
//      request, no aim point and no published pose; then every source the
//      scene was given (1b, 1d, the face slots' included) is released, so
//      the caller gives again those it wants and an id given again is
//      loaded again; then the draws return to the shown and hidden state
//      the build left (1g). The mesh, its materials and pipelines, the
//      rig, the geometry feed, the copies and their offsets are kept, and
//      nothing is loaded. NoPlayer when the scene has none, with nothing
//      changed; AnimationFailed with the player's error when it cannot be
//      made again, after which the scene is only destroyed.
//   1c. One tick of the model's animation is two halves, in this order,
//      before the frame is declared (docs/architecture/animation.md,
//      invariant 20): the root motion is taken in the first and read by
//      movement between them; the pose is evaluated in the second.
//      advance_model_scene(scene, step) is the player's advance by `step`
//      seconds. The root motion of
//      that advance is then scene.player.root_motion()
//      (animation/player.hpp, contract 4), for the caller that moves the
//      character by it before the evaluate half.
//      evaluate_model_scene(scene, object_to_world) is the player's
//      evaluate with `object_to_world` as the character's world
//      transform, the one movement left it; then each event of kind Vis
//      the advance half's advance published, in the publication's order,
//      sets a number's state (1g): with v the event's second word as a
//      signed number, v from 1 to geometry::kVisibilityNumbers - 1 shows
//      number v, -v in that range hides number -v, and any other value
//      does nothing (the clips also carry entries of 1000 and -1000, which
//      name no number). Precondition: each evaluate half follows one
//      advance half, and no second evaluate half follows that one.
//      tick_model_scene(scene, step, object_to_world) is
//      advance_model_scene(scene, step) and then
//      evaluate_model_scene(scene, object_to_world), for a caller that
//      does not move its character by root motion.
//      Requests and aim points are made on scene.player by the caller
//      before the advance half; one made between the halves takes effect
//      in the next tick's advance half (animation/player.hpp, contract 3).
//      On a scene with no player both halves do nothing.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:12027-12066
//      (movement advances the animation and takes its root motion inside its own tick).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Character.cpp:151-155 (the mesh ticks after movement).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Components/SkinnedMeshComponent.cpp:1873-1890 (the
//      mesh tick then evaluates the pose).
//   2. declare_model_scene(scene, device, graph, target, size, view,
//      object_to_world, camera_cut, seconds, pre_exposure) declares one
//      frame:
//      (for a model with a feed, see 2c)
//      update_scene_blocks
//      with make_view(world_to_clip(view, aspect), view.eye, size), aspect
//      the target's width over its height as a float, and fixture_light()
//      (SceneBlocksFailed, `resource` and detail set, nothing declared);
//      the frame start of the instance set; every instance moved to its
//      copy's offset after `object_to_world` on the first frame and on a
//      frame whose `object_to_world` differs from the frame before's, and
//      none moved otherwise; the main view registered with `camera_cut`
//      as the publisher's cut flag (true on the frame after the caller
//      replaced its camera) and `seconds` as the clock; the geometry
//      uploaded; the hierarchy's begin_frame at
//      `size`; the CPU order of the main view's blended instances and,
//      when it has an entry, a buffer of one DrawRecord per entry, new
//      each frame and held through its Ref so frames in flight keep
//      theirs (SceneFailed, nothing declared); the changed instance
//      records' upload declared (scene/instance_set.hpp, contract 7;
//      SceneFailed, nothing declared);
//      then a frame-only depth texture of
//      `size`, kModelDepthFormat, the default clear (far plane), and in
//      this order: culling phase one; the depth pass's first draw, Clear;
//      the hierarchy's first build; culling phase two; the depth pass's
//      second draw, Keep; the hierarchy's second build; and one Raster
//      pass with `target` as the color attachment at slot 0, Clear, the
//      depth texture DepthTest and the instance records and
//      `pre_exposure.factor` Sampled, whose record function binds the
//      scene blocks and the pre-exposure block (bind_pre_exposure) and
//      records the model's draws (model_draw.hpp, contract 3).
//      `target` is the frame's scene colour, a texture of `size` and the
//      format the scene was built for, which the caller creates and reads
//      afterwards (bw/rendering/postprocess/post_chain.hpp, contract 2);
//      the pass is this function's only use of it. `pre_exposure` is the
//      frame's, from begin_post_frame or begin_exposure_frame, declared
//      before this call. A failure of culling
//      phase one is SceneFailed with the instance upload and the
//      hierarchy's two imports already declared, and the caller does not
//      execute that graph. A frame
//      whose graph the caller does not execute, for this or any reason,
//      is followed by scene.hierarchy.invalidate().
//   2d. declare_model_scene_onto(scene, ..., targets, ...) is
//      declare_model_scene drawing into the caller's textures: the colour
//      target `targets.color`, cleared only when `clear_color`; the depth
//      texture `targets.depth` when it is valid (kModelDepthFormat, the
//      target's size), cleared by the first depth draw only when
//      `clear_depth`, else a frame-only one of its own, cleared. Two scenes
//      drawn onto one colour and one depth this way, the first clearing
//      both, give each pixel the nearest surface of either (a stage and the
//      character on it). declare_model_scene is this form with its own
//      depth, both cleared. The scene blocks take `targets.light` when it is
//      set (a character drawn on a stage takes the stage's light) and
//      fixture_light() otherwise.
//   2a. The image. With a grid of 1 and a model whose every material is
//      Opaque or Masked, each pixel of `target` holds the light of the
//      model's surface nearest the camera there, pre-exposed
//      (scene/forward_pass.hpp, contract 3): the depth pass leaves each
//      pixel's nearest depth, and a forward draw passes only where its
//      depth equals it. A blended draw is drawn after every opaque and
//      masked one, far to near. A pixel no draw covers holds the target's
//      clear value. On one device the same model, size, camera and
//      pre-exposure factor give the same bytes of `target` on every run;
//      taken through the post chain with the same inputs
//      (postprocess/post_chain.hpp, contract 4), the same display colour
//      on every run, and on every build until one changes the shading or
//      the chain.
//   2c. The geometry feed's frame, for a model with a feed, declared
//      after the instance set's frame start and before the instance
//      upload and culling phase one (geometry/skinned_instances.hpp,
//      contract 3): begin_feed_frame; when the player's publication
//      states its pose changed, set_pose for every copy and, for each
//      draw bound whole to one bone, the instance's local box as the
//      union of bone_bound_box over the draw's clusters
//      (InstanceSet::set_local_bounds); set_tracks for every copy with
//      the published tracks; apply_model_tracks and the material upload
//      (materials/material_buffer.hpp, contract 5a) when the model has a
//      binding; declare_feed_frame; and draw_deformation of every draw
//      written into its instance (InstanceSet::set_deformation). The
//      culling phases, both depth draws and the forward pass are given
//      the feed's frame: the culling phases declare its bone and box
//      buffers Sampled, the depth draws and the forward pass its bone and
//      copy buffers and, when declared, the material buffer. A refusal is
//      SceneFailed with the step's text, nothing further declared; a
//      refusal after the feed's frame was declared (the instance upload,
//      or the buffer of the CPU order's records) leaves the feed's passes
//      in the graph, and the caller does not execute that graph.
//      The CPU order of blended draws (contract 2) is made after the
//      frame's set_local_bounds, so a blended draw bound whole to a bone
//      is tested and sorted by its box under this frame's pose; a blended
//      weighted draw of a model with a feed is never dropped by the CPU
//      order's frustum test, since its cooked box says nothing of the
//      pose and its posed box is the GPU's, and is sorted by its
//      instance's place.
//      The image of 2a is then of the model as posed: a pixel holds the
//      light of the surface the feed's copy and the bones place nearest
//      the camera.
//   2b. The grade. model_scene_grade() is the grade a model scene is shown
//      under on the post chain: default_grade() with its exposure range
//      pinned at scene::kFixtureEv100 (scene/fixture_light.hpp). The scene
//      is one subject on an empty background, which gives a meter nothing
//      but the subject's albedo to average, so the camera is set for the
//      light. It leaves with the fixture light.
//   3. The pass's record function is the scene's `record` member, borrowed
//      by the graph until the frame is executed (graph/declaration.hpp,
//      contract 5), and it points at the scene, so a ModelScene is neither
//      copied nor moved: a caller that holds several keeps each behind a
//      unique_ptr, and the scene outlives the graph's execute and the
//      command list's execution of that frame.
//   4. model_scene_failure_text(failure, asset) is one line for a person
//      naming the asset id, the failure and its detail; its wording is not
//      part of the contract. No failure falls back: a model whose draws
//      cannot all be drawn with their materials fails by name.
//
// The view and the turn are arguments because the two callers differ in
// exactly those; the clock is an argument because nothing here reads one.
//
// Core guidelines read: I.1 (loader, device, view and turn are arguments),
// E.27 (a named error per step, with the step's own failure beside it),
// C.21 (the five special members declared together, all deleted but the
// constructor and destructor), R.3 and C.32 (`record` holds an observer of
// its scene; the loader and device are observers for the call), F.7.
// Performance guidelines read: MEM.9 (everything is made at build; a frame
// makes the scene blocks' compare and, when a blended draw is in view, its
// record buffer, and keeps its vectors' storage), GPU.7 (a replaced block
// or record buffer goes through its Ref, so frames in flight keep theirs).
namespace bw::rendering {

struct ModelScene {
  // Binds the scene blocks and records the model's draws inside the pass
  // the graph opened.
  struct Record {
    ModelScene* scene;
    void operator()(graph::RecordContext& context) const;
  };

  // The turn the instances were last moved to; none before the first frame.
  math::Matrix4f placed_object_to_world{};
  // The members aligned for the GPU's blocks stand together, first.
  SceneBlocks blocks{};
  scene::FrameViews views{};
  // Contract 1f: the player and the geometry feed.
  animation::Player player{};
  geometry::SkinnedInstances feed{};
  scene::Culling culling{};
  scene::DepthHierarchy hierarchy{};
  scene::DepthPass depth_pass{};
  ModelResources model{};
  // Contract 1f. The rig and the sources the player was given; each
  // copy's entry in the feed; the frame the feed declared last and the
  // material upload of that frame.
  animation::Skeleton skeleton{};
  std::optional<content::AssetHandle> rig_asset{};
  // The rig asset as decoded, and the rig bound to this model's skeleton,
  // which the player observes.
  animation::RigAssetView rig{};
  animation::BoundRig bound_rig{};
  struct Source {
    content::AssetId id{};
    content::AssetHandle asset{};
    animation::ClipAssetView clip{};
    animation::ClipSetAssetView set{};
    animation::SourceId source{};
  };
  // Held behind pointers: the player observes each view for its life.
  std::vector<std::unique_ptr<Source>> sources{};
  std::vector<geometry::SkinnedInstanceId> feed_ids{};
  geometry::FeedFrame feed_frame{};
  materials::MaterialUpload material_upload{};
  materials::MaterialBuffer material_buffer{};
  ModelDraw draw{};
  // The scene the model's draws are instances of.
  scene::PipelineTable pipelines{};
  scene::SceneGeometry geometry{scene::SceneGeometryCapacity{}};
  scene::GeometryBuffers geometry_buffers{};
  scene::SceneMesh mesh{};
  scene::InstanceSet instances{0};
  scene::InstanceBuffer instance_buffer{};
  // One id per copy per draw, copy-major, and each copy's offset. A
  // hidden draw's id is the default, which names no instance.
  std::vector<scene::InstanceId> instance_ids{};
  // Contract 1g: bit n set while the draws of number n are hidden.
  std::bitset<geometry::kVisibilityNumbers> hidden{};
  std::vector<math::Matrix4f> copy_offsets{};
  // The frame declare_model_scene declared last; read by record.
  scene::CullingFrame culling_frame{};
  postprocess::FramePreExposure pre_exposure{};
  scene::CpuOrder order{};
  // The blended draws' records of the frame declared last; the storage is
  // kept across frames.
  std::vector<scene::DrawRecord> cpu_record_data{};
  rhi::Ref<rhi::Buffer> cpu_records{};
  rhi::Ref<rhi::ShaderResourceView> cpu_records_view{};
  Record record{this};
  // Whether the instances were placed yet, and whether the scene has a
  // player and a feed (contract 1f).
  bool placed{};
  bool has_player{};
  bool has_feed{};

  ModelScene() = default;
  ModelScene(const ModelScene&) = delete;
  ModelScene& operator=(const ModelScene&) = delete;
  ModelScene(ModelScene&&) = delete;
  ModelScene& operator=(ModelScene&&) = delete;
  ~ModelScene() = default;
};

enum class ModelSceneError : std::uint8_t {
  None,
  ModelLoadFailed,
  SphereUnframeable,
  MaterialBufferFailed,
  ModelDrawFailed,
  SceneBlocksFailed,
  SceneFailed,
  AnimationFailed,
  FeedFailed,
  NoPlayer,
  SourceFailed,
  NumberInvalid,
};

struct ModelSceneFailure {
  ModelSceneError error{ModelSceneError::None};
  // The step's own failure: load for ModelLoadFailed, material_buffer for
  // MaterialBufferFailed, draw for ModelDrawFailed, resource for
  // SceneBlocksFailed; the others are at their None.
  ModelLoadFailure load{};
  materials::MaterialBufferFailure material_buffer{};
  ModelDrawFailure draw{};
  geometry::FeedFailure feed{};
  rhi::ResourceError resource{rhi::ResourceError::None};
  // SphereUnframeable's centre and radius; SceneBlocksFailed's device
  // detail; SceneFailed's step and its own detail text.
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == ModelSceneError::None; }
};

// Contract 1g: the numbers a character's scene is built with hidden.
inline constexpr std::uint32_t kPlacedHiddenFirst = 1;
inline constexpr std::uint32_t kPlacedHiddenLast = 21;

// Copies stand kModelGridSpacing mesh radii apart; a grid is at most
// kMaxModelGrid copies a side.
inline constexpr float kModelGridSpacing = 2.5F;
inline constexpr std::uint32_t kMaxModelGrid = 64;

[[nodiscard]] constexpr postprocess::Grade model_scene_grade() noexcept {
  postprocess::Grade grade = postprocess::default_grade();
  grade.exposure_min_ev100 = scene::kFixtureEv100;
  grade.exposure_max_ev100 = scene::kFixtureEv100;
  return grade;
}

[[nodiscard]] ModelSceneFailure build_model_scene(rhi::Device& device,
                                                  const content::Loader& loader,
                                                  const content::AssetId& mesh_id,
                                                  rhi::Format target_format,
                                                  const std::filesystem::path& shader_directory,
                                                  std::uint32_t grid, ModelScene& out);

[[nodiscard]] ModelSceneFailure declare_model_scene(
    ModelScene& scene, rhi::Device& device, graph::FrameGraph& graph, graph::TextureHandle target,
    rhi::Extent2 size, const scene::PerspectiveView& view, const math::Matrix4f& object_to_world,
    bool camera_cut, double seconds, const postprocess::FramePreExposure& pre_exposure);

struct ModelSceneTargets {
  graph::TextureHandle color{};
  graph::TextureHandle depth{};
  bool clear_color{true};
  bool clear_depth{true};
  // Contract 2d: the light the model is drawn under; fixture_light() when
  // null.
  const scene::FixtureLight* light{};
};

[[nodiscard]] ModelSceneFailure
declare_model_scene_onto(ModelScene& scene, rhi::Device& device, graph::FrameGraph& graph,
                         const ModelSceneTargets& targets, rhi::Extent2 size,
                         const scene::PerspectiveView& view, const math::Matrix4f& object_to_world,
                         bool camera_cut, double seconds,
                         const postprocess::FramePreExposure& pre_exposure);

[[nodiscard]] ModelSceneFailure model_scene_source(ModelScene& scene, const content::Loader& loader,
                                                   const content::AssetId& id,
                                                   animation::SourceId& source);

[[nodiscard]] ModelSceneFailure
model_scene_face_sources(ModelScene& scene, const content::Loader& loader, std::string_view prefix);

// Contract 1h.
[[nodiscard]] ModelSceneFailure restart_model_animation(ModelScene& scene);

void advance_model_scene(ModelScene& scene, float step);
void evaluate_model_scene(ModelScene& scene, const math::Matrix4f& object_to_world);
void tick_model_scene(ModelScene& scene, float step, const math::Matrix4f& object_to_world);

[[nodiscard]] ModelSceneFailure show_model_draws(ModelScene& scene, std::uint32_t number,
                                                 bool shown);
// Precondition: number is below geometry::kVisibilityNumbers.
[[nodiscard]] bool model_draws_shown(const ModelScene& scene, std::uint32_t number) noexcept;

[[nodiscard]] std::string model_scene_failure_text(const ModelSceneFailure& failure,
                                                   std::string_view asset);

} // namespace bw::rendering

#endif

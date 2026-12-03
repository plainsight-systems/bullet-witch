#ifndef BW_RENDERING_STAGE_SCENE_HPP
#define BW_RENDERING_STAGE_SCENE_HPP

#include "bw/animation/clip_asset.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/loader.hpp"
#include "bw/content/stage_asset.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/materials/material_buffer.hpp"
#include "bw/rendering/model_draw.hpp"
#include "bw/rendering/model_resources.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/scene/cpu_order.hpp"
#include "bw/rendering/scene/culling.hpp"
#include "bw/rendering/scene/depth_hierarchy.hpp"
#include "bw/rendering/scene/depth_pass.hpp"
#include "bw/rendering/scene/draw_records.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/frame_views.hpp"
#include "bw/rendering/scene/instance_set.hpp"
#include "bw/rendering/scene/reflection_capture.hpp"
#include "bw/rendering/scene/scene_geometry.hpp"
#include "bw/rendering/scene/view.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: a stage package (bw/content/stage_asset.hpp) as one
// scene on the frame graph (docs/architecture/scene.md, "A stage"): every
// mesh it names loaded once (model_resources.hpp, sharing their textures
// through one cache), all their materials made in one material buffer and
// drawn by one multi-model draw (model_draw.hpp, contract 2f), every mesh
// in one set of scene tables, and every placed instance's draws, plus the
// sky's, entered as instances, drawn through the same culling dispatch,
// depth pass, hierarchy and forward pass as a model scene; its sky drawn
// behind every surface, its visibility volumes applied each frame, its
// material clips played and its environment given to the lighting.
// Nothing here reads options or prints: every failure is returned by name.
//
// Contract.
//   1. build_stage_scene(device, loader, package, target_format,
//      shader_directory, out), each failure ending it:
//      a. each mesh of the package, in order, loaded with
//         model_texture_parameters() through one ModelTextureCache
//         (ModelLoadFailed, `load` set, detail the mesh id); a material's
//         own environment cube is one of its textures, so a missing
//         cooked cube a material names fails here;
//      a2. each preload mesh of the package (the gimmicks the stage keeps
//         resident), loaded the same way and appended to `models` after the
//         package's meshes (preload p is model mesh_count + p): its
//         materials, draw and tables made with the others at b to d, and
//         no instance of it, so none is drawn or reaches a pass until the
//         game places it (7) (ModelLoadFailed, detail the mesh id);
//      a3. the cube of every Cube capture, once each, loaded into the
//         same cache (load_shared_texture; CubeMissing, `load` set, detail
//         the cube id): a cube a capture names and the cache does not hold
//         is never replaced by another or by the default;
//      a4. each clip the package plays, loaded as an AnimationClip and
//         decoded (ClipLoadFailed, detail the clip id and the failing
//         layer's text);
//      b. one material buffer with room for every model's materials and
//         every bound draw's own instance at kMaxMaterialBlockBytes
//         (MaterialBufferFailed);
//      c. create_models_draw over the models in package order, binding
//         each mesh's track bindings (model_draw.hpp, contract 2f;
//         ModelDrawFailed, `draw` set);
//      c2. the package's captures, at most scene::kMaxCaptures
//         (SceneFailed otherwise), written into capture_light's capture
//         fields (scene/fixture_light.hpp, Captures): capture c's shape,
//         its mode (kEnvironmentCube with its cube's descriptor index for a
//         Cube capture, kEnvironmentColour for a Black one), its colour,
//         and for c above 0 its volume as stage_capture_volumes gives it,
//         sampled with the draw's sampler;
//      d. every model in one SceneGeometry sized to hold them all
//         (SceneFailed), the instance set with room for one instance per
//         draw of every instance, of the sky and of every preload; a mesh
//         with visibility volumes holds one draw
//         volume word per draw (SceneFailed otherwise); then, for each
//         instance of the package in order, one scene instance per draw
//         of its mesh at the instance's transform (stage_asset.hpp,
//         "Transforms"), with the draw's geometry, its material slot
//         (draw_slot), blend mode and pipeline index, kind Mesh, casting
//         a shadow; then, when the package draws a sky, one instance per
//         draw of the sky mesh at the sky's transform, a background
//         instance (scene/instance.hpp, kInstanceBackground) with no
//         pipeline index and no shadow, so the CPU issues it after the
//         opaque draws and before the blended ones and no depth draw
//         meets it (SceneFailed when the set refuses one); every pipeline
//         index's clusters at most the device's multi-draw maximum
//         (SceneFailed); the culling dispatch, the depth hierarchy and the
//         depth pass (SceneFailed with the step's text).
//      On a failure `out` is partly built and is only destroyed.
//   2. The sky stands where the camera is and behind every surface:
//      prepare_stage_frame moves each sky instance to the sky's transform
//      with the view's eye added to its translation, every frame the eye
//      differs from the last frame's, and moves no other instance; the
//      forward pass draws it at the far depth, unlit
//      (scene/forward_pass.hpp, contracts 2 and 3), so it shows exactly
//      where no surface of the stage or of a character was drawn. A
//      package with no sky has no such instance, and a pixel no draw
//      covers holds the target's clear value.
//   3. prepare_stage_frame(scene, device, graph, size, view, camera_cut,
//      seconds, pre_exposure, inputs) declares the frame's part before the
//      shared depth texture, in the model scene's order (model_scene.hpp,
//      contract 2): the scene blocks from the view and the light of 3d
//      (SceneBlocksFailed); the instance set's
//      frame start; the sky's move (2); the visibility of 3b; the clips of
//      3c and the material upload; the main view with `camera_cut` and
//      `seconds`; the geometry's upload; the hierarchy's begin_frame at
//      `size`; the CPU order of the blended instances and its record
//      buffer; the instance records' upload (SceneFailed for any of
//      these). The culling, depth draws and forward pass are declared by
//      the caller from the members, as for a model scene, the forward
//      pass declaring material_upload.handle Sampled when it is valid;
//      `record` records the multi-model draw.
//   3b. Visibility volumes. A draw of a mesh with volumes is shown in a
//      frame exactly when stage_volume_visible holds for its volume (the
//      record its word names), with the volume's centre under the draw's
//      instance transform (the identity for terrain, the moved sky
//      transform for the sky), the main view's left, right, bottom and top
//      planes, the eye, the unit vector from the eye to the view's target,
//      and the cutoff inputs.class_cutoffs gives the word's class; a draw
//      of a mesh without volumes is always shown. A draw that becomes
//      hidden leaves the instance set and one that becomes shown enters it
//      again with its description. A package with volumes and no cutoffs
//      in `inputs` is SceneFailed: there is no default to cull by.
//   3c. Material clips. Each clip plays from the stage's load and loops:
//      at `seconds`, its time is seconds * rate modulo its end, in frames;
//      every weight track of every clip, sampled there
//      (bw/animation/sampling.hpp), is published by its name to the draw's
//      track bindings (model_draw.hpp, apply_model_tracks).
//   3d. Light. The frame's light block is capture_light (its captures,
//      so each pixel reflects the capture that holds it) with, from
//      inputs.environment, the environment set the game selected for the
//      camera (bw/game/stage/stage_package.hpp, stage_environment): the
//      direction toward the light, the negated light_direction; the
//      colour, light_illuminance; the ambient, sky_luminance; the content
//      luminance, the set's content_luminance; and the
//      set's height fog, its minimum transmittance 1 - fog_max_opacity.
//      With no set (a package that has none) the light, ambient and
//      content luminance are fixture_light()'s and there is no fog.
//   3e. stage_capture_volumes(package) is the volumes of captures 1 on,
//      in order: a Sphere's centre (transform row 3) and radius (extent
//      x); a Box's centre, axes (rows 0 to 2) and half extents.
//      stage_capture_at(package, point) is the capture a point takes by
//      the scene's rule (scene/reflection_capture.hpp, capture_at) over
//      those volumes: 1 plus the index capture_at gives, else 0, the
//      stage's default.
//   4. stage_scene_failure_text(failure, package) is one line naming the
//      package and the failure; its wording is not part of the contract.
//   5. A StagePackageScene is neither copied nor moved (its `record`
//      points at it), as a ModelScene.
//   6. stage_volume_visible(planes, eye, forward, cutoff, centre, radius)
//      is true when the sphere (centre, radius) lies on the inner side of
//      or across each of the four planes (a c.x + b c.y + c c.z + d >=
//      -radius), z = dot(forward, centre - eye) is at least -radius (the
//      plane through the eye, not the near plane) and z is at most cutoff
//      + radius: forward depth, not distance. The near plane shapes the
//      side planes only; the GPU clips at it as usual.
//      No engine source is followed: the test is the game's own visibility
//      rule (a sphere per volume against the camera's side planes, the eye
//      plane and a per-class forward-depth cutoff) as its data states it.
//   7. place_stage_preload(scene, preload, transform) draws preload
//      `preload` (below the package's preload_count) at `transform` from
//      the next prepared frame: the first call enters one instance per
//      draw of it, as 1d's placed instances (casting a shadow, no
//      visibility volume), and each later call moves them (SceneFailed
//      when the set refuses one). The game calls it for a gimmick it has
//      started (bw/game/stage/gimmicks.hpp).
//   8. stage_draw_boxes(scene) is, for each entry of the package's placed
//      instances (1d; not the sky's, not a preload's), in entry order, its
//      draw's box in its mesh's space under the entry's transform
//      (scene/instance.hpp, world_box, no pad), whether or not the
//      visibility volumes show it this frame: the stage's drawn geometry
//      in the world.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Components/StaticMeshComponent.cpp:662-677
//      (CalcBounds: the mesh's bounds under the component's transform). Omitted: its
//      BoundsScale, 1 for every stage draw.
//   9. Development capture only (BW_CAPTURE_TRACE; a build without it has
//      none of this). LightComponents is one value per component scale of
//      the light block (scene/fixture_light.hpp, Component scales), each 1
//      by default. apply_light_components(light, components) writes the
//      eight scales into `light` and changes nothing else of it.
//      set_stage_light_components(scene, components) applies them to
//      scene.capture_light, the block 3d starts from, so every frame
//      prepared afterwards draws the stage, and a character drawn under
//      the stage's block (model_scene.hpp, contract 2d), with those
//      scales; nothing else of the frame changes.
//
// Core guidelines read: I.1, E.27, C.21, R.3 (as model_scene.hpp).
// Performance guidelines read: MEM.9 (everything made at build; a frame
// moves the sky and the draws whose visibility changed), GPU.9 (one table
// of each kind for every mesh).
namespace bw::rendering {

struct StagePackageScene {
  struct Record {
    StagePackageScene* scene;
    void operator()(graph::RecordContext& context) const;
  };

  SceneBlocks blocks{};
  scene::FrameViews views{};
  scene::Culling culling{};
  scene::DepthHierarchy hierarchy{};
  scene::DepthPass depth_pass{};
  ModelTextureCache textures{};
  // The package's meshes, then its preloads (contract 1a2).
  std::vector<ModelResources> models{};
  std::uint32_t preload_base{};
  materials::MaterialBuffer material_buffer{};
  ModelDraw draw{};
  scene::PipelineTable pipelines{};
  scene::SceneGeometry geometry{scene::SceneGeometryCapacity{}};
  scene::GeometryBuffers geometry_buffers{};
  std::vector<scene::SceneMesh> meshes{};
  scene::InstanceSet instances{0};
  scene::InstanceBuffer instance_buffer{};
  // One per instance draw entered at build or placed (7), in entry
  // order: its model and
  // draw, its transform, its instance while shown, its volume (an index
  // into `volumes`, or kNoStageVolume) and class, and whether it is a sky
  // draw.
  struct Entry {
    std::uint32_t model{};
    std::uint32_t draw{};
    math::Matrix4f transform{};
    scene::InstanceId id{};
    std::uint32_t volume{};
    std::uint32_t visibility_class{};
    bool shown{true};
    bool sky{};
  };
  std::vector<Entry> entries{};
  std::vector<content::StageVolumeRecord> volumes{};
  // Contract 1a3: each Cube capture's cube id and its index in `textures`.
  std::vector<std::pair<std::string, std::uint32_t>> cubes{};
  // Contract 1a4 and 3c: the clips, and the frame's published tracks.
  std::vector<content::AssetHandle> clip_assets{};
  std::vector<animation::ClipAssetView> clips{};
  std::vector<std::string> track_names{};
  std::vector<std::string_view> track_name_views{};
  std::vector<float> track_values{};
  materials::MaterialUpload material_upload{};
  // Contract 1c2: the light block's capture fields.
  scene::FixtureLight capture_light{};
  // The sky's authored transform, and the eye its entries were last
  // moved for.
  math::Matrix4f sky_transform{};
  math::Vector3f sky_eye{};
  bool sky_placed{};
  scene::CullingFrame culling_frame{};
  postprocess::FramePreExposure pre_exposure{};
  scene::CpuOrder order{};
  std::vector<scene::DrawRecord> cpu_record_data{};
  rhi::Ref<rhi::Buffer> cpu_records{};
  rhi::Ref<rhi::ShaderResourceView> cpu_records_view{};
  Record record{this};

  StagePackageScene() = default;
  StagePackageScene(const StagePackageScene&) = delete;
  StagePackageScene& operator=(const StagePackageScene&) = delete;
  StagePackageScene(StagePackageScene&&) = delete;
  StagePackageScene& operator=(StagePackageScene&&) = delete;
  ~StagePackageScene() = default;
};

inline constexpr std::uint32_t kNoStageVolume = 0xFFFFFFFFU;

// Contract 3: what the game states for the frame: the environment set the
// camera takes (none for a package with none) and the class cutoffs.
struct StageFrameInputs {
  std::optional<content::StageEnvironmentRecord> environment{};
  std::optional<std::array<float, content::kStageVisibilityClasses>> class_cutoffs{};
};

enum class StageSceneError : std::uint8_t {
  None,
  ModelLoadFailed,
  CubeMissing,
  ClipLoadFailed,
  MaterialBufferFailed,
  ModelDrawFailed,
  SceneBlocksFailed,
  SceneFailed,
};

struct StageSceneFailure {
  StageSceneError error{StageSceneError::None};
  ModelLoadFailure load{};
  materials::MaterialBufferFailure material_buffer{};
  ModelDrawFailure draw{};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == StageSceneError::None; }
};

// The engine's row-vector transform of a package record (stage_asset.hpp).
[[nodiscard]] math::Matrix4f
stage_transform(const std::array<float, content::kStageTransformFloats>& t) noexcept;

[[nodiscard]] StageSceneFailure
build_stage_scene(rhi::Device& device, const content::Loader& loader,
                  const content::StagePayloadView& package, rhi::Format target_format,
                  const std::filesystem::path& shader_directory, StagePackageScene& out);

[[nodiscard]] StageSceneFailure
prepare_stage_frame(StagePackageScene& scene, rhi::Device& device, graph::FrameGraph& graph,
                    rhi::Extent2 size, const scene::PerspectiveView& view, bool camera_cut,
                    double seconds, const postprocess::FramePreExposure& pre_exposure,
                    const StageFrameInputs& inputs);

[[nodiscard]] std::vector<scene::CaptureVolume>
stage_capture_volumes(const content::StagePayloadView& package);

[[nodiscard]] std::uint32_t stage_capture_at(const content::StagePayloadView& package,
                                             const math::Vector3f& point);

[[nodiscard]] StageSceneFailure place_stage_preload(StagePackageScene& scene, std::uint32_t preload,
                                                    const math::Matrix4f& transform);

[[nodiscard]] std::vector<scene::Box> stage_draw_boxes(const StagePackageScene& scene);

[[nodiscard]] bool stage_volume_visible(std::span<const scene::Plane> planes,
                                        const math::Vector3f& eye, const math::Vector3f& forward,
                                        float cutoff, const math::Vector3f& centre,
                                        float radius) noexcept;

[[nodiscard]] std::string stage_scene_failure_text(const StageSceneFailure& failure,
                                                   std::string_view package);

#if BW_CAPTURE_TRACE
// Contract 9, in the order of the light block's scales.
struct LightComponents {
  std::array<float, 3> precomputed_indirect{1.0F, 1.0F, 1.0F};
  float direct_lighting{1.0F};
  float sky_light{1.0F};
  float reflection{1.0F};
  float emissive{1.0F};
  float background{1.0F};
  float fog_inscattering{1.0F};
  float fog_transmittance{1.0F};
};

void apply_light_components(scene::FixtureLight& light, const LightComponents& components) noexcept;
void set_stage_light_components(StagePackageScene& scene,
                                const LightComponents& components) noexcept;
#endif // BW_CAPTURE_TRACE

} // namespace bw::rendering

#endif

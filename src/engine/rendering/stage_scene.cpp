// A stage package as one scene (bw/rendering/stage_scene.hpp).
#include "bw/rendering/stage_scene.hpp"

#include "bw/animation/clip_asset.hpp"
#include "bw/animation/sampling.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/stage_asset.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/mesh_resources.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/materials/material_buffer.hpp"
#include "bw/rendering/model_draw.hpp"
#include "bw/rendering/model_resources.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/instance.hpp"
#include "bw/rendering/scene/reflection_capture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bw::rendering {
namespace {

StageSceneFailure scene_failed(std::string step, std::string detail) {
  StageSceneFailure failure{};
  failure.error = StageSceneError::SceneFailed;
  failure.detail = std::move(step) + ": " + std::move(detail);
  return failure;
}

std::string_view table_name(scene::GeometryTable table) noexcept {
  switch (table) {
  case scene::GeometryTable::Clusters:
    return "the cluster table";
  case scene::GeometryTable::Levels:
    return "the level table";
  case scene::GeometryTable::Indices:
    return "the index table";
  }
  return "a table";
}

// Instance description of draw `d` of model `k` at `transform`; a sky
// draw is a background instance the CPU issues (contract 1d).
scene::InstanceDescription describe(const StagePackageScene& scene, std::size_t k, std::uint32_t d,
                                    const math::Matrix4f& transform, bool sky) {
  const std::uint32_t flat = scene.draw.model_first_draw[k] + d;
  const std::uint32_t material = scene.draw.draw_materials[flat];
  scene::InstanceDescription description{};
  description.geometry = scene.meshes[k].draws[d];
  description.material = scene.material_buffer.reference(draw_slot(scene.draw, 0, flat));
  description.blend_mode = scene.draw.instances[material].blend_mode();
  description.pipeline =
      sky ? scene::kNone : scene.draw.pipelines[scene.draw.draw_pipelines[flat]].table_index;
  description.transform = transform;
  description.kind = scene::InstanceKind::Mesh;
  description.flags = sky ? scene::kInstanceBackground : scene::kInstanceCastsShadow;
  return description;
}

math::Matrix4f sky_at(const StagePackageScene& scene, const math::Vector3f& eye) {
  math::Matrix4f moved = scene.sky_transform;
  moved.m[3][0] += eye.x;
  moved.m[3][1] += eye.y;
  moved.m[3][2] += eye.z;
  return moved;
}

// A row vector times the transform.
math::Vector3f transformed(const math::Matrix4f& m, const std::array<float, 3>& p) noexcept {
  return {(p[0] * m.m[0][0]) + (p[1] * m.m[1][0]) + (p[2] * m.m[2][0]) + m.m[3][0],
          (p[0] * m.m[0][1]) + (p[1] * m.m[1][1]) + (p[2] * m.m[2][1]) + m.m[3][1],
          (p[0] * m.m[0][2]) + (p[1] * m.m[1][2]) + (p[2] * m.m[2][2]) + m.m[3][2]};
}

} // namespace

math::Matrix4f
stage_transform(const std::array<float, content::kStageTransformFloats>& t) noexcept {
  math::Matrix4f::Rows rows{};
  for (std::size_t i = 0; i < 4U; ++i) {
    for (std::size_t j = 0; j < 3U; ++j) {
      rows[i][j] = t[(i * 3U) + j];
    }
    rows[i][3] = i == 3U ? 1.0F : 0.0F;
  }
  return math::Matrix4f(rows);
}

void StagePackageScene::Record::operator()(graph::RecordContext& context) const {
  bind_scene_blocks(context.list(), scene->blocks);
  postprocess::bind_pre_exposure(context.list(), scene->pre_exposure);
  ModelDrawFrame frame{};
  frame.culling = &scene->culling_frame;
  frame.records = context.buffer(scene->culling_frame.records);
  frame.counts = context.buffer(scene->culling_frame.counts);
  frame.instance_buffer = &scene->instance_buffer;
  frame.geometry_buffers = &scene->geometry_buffers;
  frame.order = &scene->order;
  frame.instances = &scene->instances;
  frame.geometry = &scene->geometry;
  if (!scene->order.blended.empty()) {
    frame.cpu_records_index = scene->cpu_records_view->buffer_index();
  }
  record_model_draw(context.list(), scene->draw, frame);
}

StageSceneFailure build_stage_scene(rhi::Device& device, const content::Loader& loader,
                                    const content::StagePayloadView& package,
                                    rhi::Format target_format,
                                    const std::filesystem::path& shader_directory,
                                    StagePackageScene& out) {
  StageSceneFailure failure{};
  const content::StagePayloadHeader& header = package.header();
  // a. Every mesh, once, sharing textures; the preloads after them (a2).
  out.models.resize(std::size_t{header.mesh_count} + header.preload_count);
  for (std::uint32_t m = 0; m < header.mesh_count; ++m) {
    const content::AssetIdResult id = content::make_asset_id(package.mesh(m));
    if (!id.ok()) {
      failure.error = StageSceneError::ModelLoadFailed;
      failure.detail = std::string(package.mesh(m)) + ": the id does not validate";
      return failure;
    }
    failure.load =
        load_model(device, loader, id.id, model_texture_parameters(), out.models[m], &out.textures);
    if (!failure.load.ok()) {
      failure.error = StageSceneError::ModelLoadFailed;
      failure.detail = std::string(package.mesh(m));
      return failure;
    }
  }
  // a2. The preloaded gimmicks, after the meshes, resident and not drawn.
  out.preload_base = header.mesh_count;
  for (std::uint32_t m = 0; m < header.preload_count; ++m) {
    const content::AssetIdResult id = content::make_asset_id(package.preload(m));
    if (!id.ok()) {
      failure.error = StageSceneError::ModelLoadFailed;
      failure.detail = std::string(package.preload(m)) + ": the id does not validate";
      return failure;
    }
    failure.load = load_model(device, loader, id.id, model_texture_parameters(),
                              out.models[out.preload_base + m], &out.textures);
    if (!failure.load.ok()) {
      failure.error = StageSceneError::ModelLoadFailed;
      failure.detail = std::string(package.preload(m));
      return failure;
    }
  }
  // a3. Every Cube capture's cube, in the same cache, once each.
  for (std::uint32_t c = 0; c < header.capture_count; ++c) {
    const content::StageCaptureRecord capture = package.capture(c);
    if (capture.cube_state != static_cast<std::uint32_t>(content::StageCubeState::Cube)) {
      continue;
    }
    const std::string cube(package.text(capture.cube));
    if (std::any_of(out.cubes.begin(), out.cubes.end(),
                    [&](const std::pair<std::string, std::uint32_t>& held) {
                      return held.first == cube;
                    })) {
      continue;
    }
    std::uint32_t index = 0;
    failure.load = load_shared_texture(device, loader, cube, out.textures, index);
    if (!failure.load.ok()) {
      failure.error = StageSceneError::CubeMissing;
      failure.detail = cube;
      return failure;
    }
    out.cubes.emplace_back(cube, index);
  }
  // a4. The clips the stage plays.
  for (std::uint32_t c = 0; c < header.clip_count; ++c) {
    const std::string text(package.clip(c));
    const content::AssetIdResult id = content::make_asset_id(text);
    failure.error = StageSceneError::ClipLoadFailed;
    if (!id.ok()) {
      failure.detail = text + ": the id does not validate";
      return failure;
    }
    content::LoadResult loaded = loader.load(id.id, content::AssetKind::AnimationClip);
    if (!loaded.ok()) {
      failure.detail = text + ": " + content::load_failure_text(loaded.failure);
      return failure;
    }
    animation::ClipAssetView view;
    const animation::ClipAssetFailure decoded =
        animation::decode_clip_asset(loaded.handle.payload(), view);
    if (decoded.error != animation::ClipAssetError::None) {
      failure.detail = text + ": decode error " +
                       std::to_string(static_cast<unsigned>(decoded.error)) + " at " +
                       std::to_string(decoded.index);
      return failure;
    }
    failure.error = StageSceneError::None;
    out.clip_assets.push_back(std::move(loaded.handle));
    out.clips.push_back(view);
  }
  // b. The material buffer.
  std::size_t blocks = 0;
  for (const ModelResources& model : out.models) {
    blocks += model.materials.size();
    std::vector<std::uint32_t> bound;
    bound.reserve(model.mesh_view.track_binding_count());
    for (std::uint32_t b = 0; b < model.mesh_view.track_binding_count(); ++b) {
      bound.push_back(model.mesh_view.track_binding(b).draw);
    }
    std::sort(bound.begin(), bound.end());
    blocks += static_cast<std::size_t>(std::unique(bound.begin(), bound.end()) - bound.begin());
  }
  const auto capacity = static_cast<std::uint32_t>(std::max<std::size_t>(blocks, 1U) *
                                                   materials::kMaxMaterialBlockBytes);
  failure.material_buffer = materials::create_material_buffer(
      device, capacity, "stage scene material buffer", out.material_buffer);
  if (!failure.material_buffer.ok()) {
    failure.error = StageSceneError::MaterialBufferFailed;
    return failure;
  }
  // c. One draw over every model.
  std::vector<const ModelResources*> models;
  models.reserve(out.models.size());
  for (const ModelResources& model : out.models) {
    models.push_back(&model);
  }
  // The sky's mesh draws background instances (contract 1d).
  const std::array<std::uint32_t, 1> sky_model{header.sky_mesh};
  failure.draw = create_models_draw(
      device, models, shader_directory, out.material_buffer, out.pipelines, target_format, out.draw,
      header.sky_mesh != content::kNoStageMesh ? std::span<const std::uint32_t>(sky_model)
                                               : std::span<const std::uint32_t>{});
  if (!failure.draw.ok()) {
    failure.error = StageSceneError::ModelDrawFailed;
    return failure;
  }
  // a5. The captures the forward pass selects from, with their cubes
  // through the draw's sampler (contract 3d).
  if (header.capture_count > scene::kMaxCaptures) {
    return scene_failed("the captures", std::to_string(header.capture_count) +
                                            " captures, above the block's " +
                                            std::to_string(scene::kMaxCaptures));
  }
  out.capture_light.capture_count = header.capture_count;
  out.capture_light.environment_sampler = out.draw.sampler->index();
  const std::vector<scene::CaptureVolume> volumes = stage_capture_volumes(package);
  for (std::uint32_t c = 0; c < header.capture_count; ++c) {
    const content::StageCaptureRecord capture = package.capture(c);
    std::uint32_t mode = scene::kEnvironmentColour;
    std::uint32_t cube = 0;
    if (capture.cube_state == static_cast<std::uint32_t>(content::StageCubeState::Cube)) {
      const std::string_view id = package.text(capture.cube);
      const auto held = std::find_if(
          out.cubes.begin(), out.cubes.end(),
          [&](const std::pair<std::string, std::uint32_t>& entry) { return entry.first == id; });
      mode = scene::kEnvironmentCube;
      cube = out.textures.textures[held->second].view->texture_index().value;
    }
    out.capture_light.capture_kind[c] = shaders::Uint4{capture.shape, mode, cube, 0U};
    out.capture_light.capture_colour[c] =
        shaders::Float4{capture.colour[0], capture.colour[1], capture.colour[2], capture.colour[3]};
    if (c == 0U) {
      continue;
    }
    const scene::CaptureVolume& volume = volumes[c - 1U];
    const std::array<float, 3> extent{volume.extent.x, volume.extent.y, volume.extent.z};
    const std::array<shaders::Float4*, 3> axes{&out.capture_light.capture_axis_x[c],
                                               &out.capture_light.capture_axis_y[c],
                                               &out.capture_light.capture_axis_z[c]};
    for (std::size_t a = 0; a < 3; ++a) {
      *axes.at(a) = shaders::Float4{volume.axes.at(a).x, volume.axes.at(a).y, volume.axes.at(a).z,
                                    extent.at(a)};
    }
    out.capture_light.capture_centre[c] =
        shaders::Float4{volume.centre.x, volume.centre.y, volume.centre.z,
                        volume.shape == scene::CaptureShape::Sphere ? volume.extent.x : 0.0F};
  }
  // d. The tables, the instances and the passes.
  scene::SceneGeometryCapacity tables{};
  for (const ModelResources& model : out.models) {
    tables.clusters += model.mesh_view.cluster_count();
    tables.levels += model.mesh_view.draw_count() * model.mesh_view.level_count();
    for (std::uint32_t g = 0; g < model.mesh_view.group_count(); ++g) {
      tables.indices += model.mesh_view.group(g).index_count;
    }
  }
  out.geometry = scene::SceneGeometry(tables);
  out.meshes.resize(out.models.size());
  for (std::size_t k = 0; k < out.models.size(); ++k) {
    std::vector<geometry::VertexStreams> streams;
    streams.reserve(out.models[k].mesh.groups.size());
    for (const geometry::MeshGroupResources& group : out.models[k].mesh.groups) {
      streams.push_back(group.block);
    }
    const scene::GeometryFailure added =
        out.geometry.add_mesh(out.models[k].mesh_view, streams, out.meshes[k]);
    if (!added.ok()) {
      return scene_failed("the stage's tables", std::string(table_name(added.table)) + " is full");
    }
  }
  std::uint32_t capacity_instances = 0;
  for (std::uint32_t i = 0; i < header.instance_count; ++i) {
    capacity_instances += out.models[package.instance(i).mesh].mesh_view.draw_count();
  }
  const bool sky = header.sky_mesh != content::kNoStageMesh;
  if (sky) {
    capacity_instances += out.models[header.sky_mesh].mesh_view.draw_count();
  }
  for (std::uint32_t p = 0; p < header.preload_count; ++p) {
    capacity_instances += out.models[out.preload_base + p].mesh_view.draw_count();
  }
  // Each mesh's volumes: the draw's volume index and class (contract 3b).
  for (std::uint32_t v = 0; v < header.volume_count; ++v) {
    out.volumes.push_back(package.volume(v));
  }
  const auto volume_of = [&](StagePackageScene::Entry& entry) {
    entry.volume = kNoStageVolume;
    if (entry.model >= header.mesh_count) {
      return; // A preload has no volumes.
    }
    const content::StageMeshVolumeRecord range = package.mesh_volumes(entry.model);
    if (range.draw_count == 0U) {
      return;
    }
    const std::uint32_t word = package.draw_volume(range.first_draw + entry.draw);
    for (std::uint32_t v = range.first_volume; v < range.first_volume + range.volume_count; ++v) {
      if (out.volumes[v].id == (word & content::kStageVolumeIdMask)) {
        entry.volume = v;
      }
    }
    entry.visibility_class = word >> content::kStageVolumeIdBits;
  };
  for (std::uint32_t m = 0; m < header.mesh_count; ++m) {
    const content::StageMeshVolumeRecord range = package.mesh_volumes(m);
    if (range.draw_count != 0U && range.draw_count != out.models[m].mesh_view.draw_count()) {
      return scene_failed("the visibility volumes",
                          std::string(package.mesh(m)) + " has " +
                              std::to_string(out.models[m].mesh_view.draw_count()) + " draws and " +
                              std::to_string(range.draw_count) + " volume words");
    }
  }
  out.instances = scene::InstanceSet(capacity_instances);
  const auto enter = [&](StagePackageScene::Entry entry) {
    volume_of(entry);
    const bool entered =
        out.instances.enter(describe(out, entry.model, entry.draw, entry.transform, entry.sky),
                            entry.id) == scene::InstanceError::None;
    out.entries.push_back(entry);
    return entered;
  };
  for (std::uint32_t i = 0; i < header.instance_count; ++i) {
    const content::StageInstanceRecord record = package.instance(i);
    const math::Matrix4f transform = stage_transform(record.transform);
    for (std::uint32_t d = 0; d < out.models[record.mesh].mesh_view.draw_count(); ++d) {
      if (!enter({.model = record.mesh, .draw = d, .transform = transform})) {
        return scene_failed("an instance", "the instance set refused instance " +
                                               std::to_string(i) + " draw " + std::to_string(d));
      }
    }
  }
  if (sky) {
    out.sky_transform = stage_transform(header.sky_transform);
    for (std::uint32_t d = 0; d < out.models[header.sky_mesh].mesh_view.draw_count(); ++d) {
      if (!enter(
              {.model = header.sky_mesh, .draw = d, .transform = out.sky_transform, .sky = true})) {
        return scene_failed("the sky", "the instance set refused sky draw " + std::to_string(d));
      }
    }
  }
  const std::uint32_t maximum = device.capabilities().max_multi_draw_count;
  for (const ModelPipeline& pipeline : out.draw.pipelines) {
    if (pipeline.table_index == scene::kNone) {
      continue;
    }
    const std::uint32_t clusters = out.instances.cluster_capacity(pipeline.table_index);
    if (clusters > maximum) {
      return scene_failed("the draw lists",
                          "pipeline index " + std::to_string(pipeline.table_index) + " has " +
                              std::to_string(clusters) +
                              " clusters, above the device's multi-draw maximum of " +
                              std::to_string(maximum));
    }
  }
  const scene::CullingFailure culling =
      scene::create_culling(device, shader_directory, out.culling);
  if (!culling.ok()) {
    return scene_failed("the culling dispatch", culling.detail);
  }
  const scene::DepthHierarchyFailure hierarchy =
      scene::create_depth_hierarchy(device, shader_directory, out.hierarchy);
  if (!hierarchy.ok()) {
    return scene_failed("the depth hierarchy", hierarchy.detail);
  }
  scene::DepthPassFailure depth =
      scene::create_depth_pass(device, shader_directory, kModelDepthFormat, out.depth_pass);
  if (depth.ok()) {
    depth = out.depth_pass.prepare(device, out.pipelines);
  }
  if (!depth.ok()) {
    return scene_failed("the depth pass", depth.detail);
  }
  return {};
}

namespace {

// Contract 3d: the frame's light block.
scene::FixtureLight stage_light(const StagePackageScene& scene, const StageFrameInputs& inputs) {
  const scene::FixtureLight fixture = scene::fixture_light();
  scene::FixtureLight light = scene.capture_light;
  light.direction = fixture.direction;
  light.color = fixture.color;
  light.ambient = fixture.ambient;
  light.content_luminance = fixture.content_luminance;
  light.fog_min_transmittance = 1.0F;
  if (!inputs.environment.has_value()) {
    return light;
  }
  const content::StageEnvironmentRecord& e = *inputs.environment;
  // The fixture's direction is from a surface toward the light; the set
  // states the direction the light travels.
  light.direction =
      shaders::Float3{-e.light_direction[0], -e.light_direction[1], -e.light_direction[2]};
  light.color =
      shaders::Float3{e.light_illuminance[0], e.light_illuminance[1], e.light_illuminance[2]};
  light.ambient = shaders::Float3{e.sky_luminance[0], e.sky_luminance[1], e.sky_luminance[2]};
  light.content_luminance =
      shaders::Float3{e.content_luminance[0], e.content_luminance[1], e.content_luminance[2]};
  light.fog_density = e.fog_density;
  light.fog_inscattering =
      shaders::Float3{e.fog_inscattering[0], e.fog_inscattering[1], e.fog_inscattering[2]};
  light.fog_height_falloff = e.fog_height_falloff;
  light.fog_height = e.fog_height;
  light.fog_start_distance = e.fog_start_distance;
  light.fog_cutoff_distance = e.fog_cutoff_distance;
  light.fog_min_transmittance = 1.0F - e.fog_max_opacity;
  return light;
}

} // namespace

std::vector<scene::CaptureVolume> stage_capture_volumes(const content::StagePayloadView& package) {
  std::vector<scene::CaptureVolume> volumes;
  const std::uint32_t count = package.header().capture_count;
  volumes.reserve(count > 0U ? count - 1U : 0U);
  for (std::uint32_t c = 1; c < count; ++c) {
    const content::StageCaptureRecord record = package.capture(c);
    const std::array<float, content::kStageTransformFloats>& t = record.transform;
    scene::CaptureVolume volume{};
    volume.shape = record.shape == static_cast<std::uint32_t>(content::StageCaptureShape::Sphere)
                       ? scene::CaptureShape::Sphere
                       : scene::CaptureShape::Box;
    volume.axes = {math::Vector3f{t[0], t[1], t[2]}, math::Vector3f{t[3], t[4], t[5]},
                   math::Vector3f{t[6], t[7], t[8]}};
    volume.centre = math::Vector3f{t[9], t[10], t[11]};
    volume.extent = math::Vector3f{record.extent[0], record.extent[1], record.extent[2]};
    volumes.push_back(volume);
  }
  return volumes;
}

std::uint32_t stage_capture_at(const content::StagePayloadView& package,
                               const math::Vector3f& point) {
  const std::vector<scene::CaptureVolume> volumes = stage_capture_volumes(package);
  const std::optional<std::uint32_t> held = scene::capture_at(volumes, point);
  return held.has_value() ? *held + 1U : 0U;
}

std::vector<scene::Box> stage_draw_boxes(const StagePackageScene& scene) {
  std::vector<scene::Box> boxes;
  for (const StagePackageScene::Entry& entry : scene.entries) {
    if (entry.sky || entry.model >= scene.preload_base) {
      continue;
    }
    boxes.push_back(scene::world_box(scene.meshes[entry.model].draws[entry.draw].bounds,
                                     entry.transform, 0.0F));
  }
  return boxes;
}

StageSceneFailure place_stage_preload(StagePackageScene& scene, std::uint32_t preload,
                                      const math::Matrix4f& transform) {
  const std::uint32_t model = scene.preload_base + preload;
  bool moved = false;
  for (StagePackageScene::Entry& entry : scene.entries) {
    if (entry.model != model) {
      continue;
    }
    entry.transform = transform;
    if (scene.instances.move(entry.id, transform) != scene::InstanceError::None) {
      return scene_failed("a preload", "an instance's move was refused");
    }
    moved = true;
  }
  if (moved) {
    return {};
  }
  for (std::uint32_t d = 0; d < scene.models[model].mesh_view.draw_count(); ++d) {
    StagePackageScene::Entry entry{.model = model, .draw = d, .transform = transform};
    entry.volume = kNoStageVolume;
    if (scene.instances.enter(describe(scene, model, d, transform, false), entry.id) !=
        scene::InstanceError::None) {
      return scene_failed("a preload", "the instance set refused preload " +
                                           std::to_string(preload) + " draw " + std::to_string(d));
    }
    scene.entries.push_back(entry);
  }
  return {};
}

bool stage_volume_visible(std::span<const scene::Plane> planes, const math::Vector3f& eye,
                          const math::Vector3f& forward, float cutoff, const math::Vector3f& centre,
                          float radius) noexcept {
  for (const scene::Plane& p : planes) {
    if ((p.a * centre.x) + (p.b * centre.y) + (p.c * centre.z) + p.d < -radius) {
      return false;
    }
  }
  const float z = (forward.x * (centre.x - eye.x)) + (forward.y * (centre.y - eye.y)) +
                  (forward.z * (centre.z - eye.z));
  return z >= -radius && z <= cutoff + radius;
}

StageSceneFailure prepare_stage_frame(StagePackageScene& scene, rhi::Device& device,
                                      graph::FrameGraph& graph, rhi::Extent2 size,
                                      const scene::PerspectiveView& view, bool camera_cut,
                                      double seconds,
                                      const postprocess::FramePreExposure& pre_exposure,
                                      const StageFrameInputs& inputs) {
  scene.pre_exposure = pre_exposure;
  const float aspect = static_cast<float>(size.width) / static_cast<float>(size.height);
  const math::Matrix4f world_to_clip = scene::world_to_clip(view, aspect);
  const scene::View view_block = scene::make_view(
      world_to_clip, view.eye, static_cast<float>(size.width), static_cast<float>(size.height));
  // 3d. The captures, and the light, sky and fog of the environment set
  // the game selected, or the fixture light when it selected none.
  scene::FixtureLight light = stage_light(scene, inputs);
  const rhi::Status<rhi::ResourceError> updated =
      update_scene_blocks(device, view_block, light, scene.blocks);
  if (!updated.ok()) {
    StageSceneFailure failure{};
    failure.error = StageSceneError::SceneBlocksFailed;
    failure.detail = std::string(updated.detail());
    return failure;
  }
  scene.instances.begin_frame();
  if (!scene.sky_placed || scene.sky_eye.x != view.eye.x || scene.sky_eye.y != view.eye.y ||
      scene.sky_eye.z != view.eye.z) {
    const math::Matrix4f sky = sky_at(scene, view.eye);
    for (StagePackageScene::Entry& entry : scene.entries) {
      if (!entry.sky) {
        continue;
      }
      entry.transform = sky;
      if (entry.shown && scene.instances.move(entry.id, sky) != scene::InstanceError::None) {
        return scene_failed("the sky", "an instance's move was refused");
      }
    }
    scene.sky_eye = view.eye;
    scene.sky_placed = true;
  }
  // 3b. The visibility volumes.
  if (!scene.volumes.empty()) {
    if (!inputs.class_cutoffs.has_value()) {
      return scene_failed("the visibility volumes",
                          "the stage has volumes and the frame states no class cutoffs");
    }
    const std::array<scene::Plane, scene::kFrustumPlanes> planes =
        scene::frustum_planes(world_to_clip);
    const std::span<const scene::Plane> sides(planes.data(), 4);
    math::Vector3f forward = view.target - view.eye;
    static_cast<void>(forward.normalize());
    for (StagePackageScene::Entry& entry : scene.entries) {
      if (entry.volume == kNoStageVolume) {
        continue;
      }
      const content::StageVolumeRecord& volume = scene.volumes[entry.volume];
      const bool visible = stage_volume_visible(
          sides, view.eye, forward, (*inputs.class_cutoffs)[entry.visibility_class],
          transformed(entry.transform, volume.centre), volume.radius);
      if (visible == entry.shown) {
        continue;
      }
      if (!visible) {
        if (scene.instances.remove(entry.id) != scene::InstanceError::None) {
          return scene_failed("the visibility volumes", "an instance's removal was refused");
        }
        entry.id = {};
      } else if (scene.instances.enter(
                     describe(scene, entry.model, entry.draw, entry.transform, entry.sky),
                     entry.id) != scene::InstanceError::None) {
        return scene_failed("the visibility volumes", "the instance set refused a draw");
      }
      entry.shown = visible;
    }
  }
  // 3c. The material clips, looping from the load.
  scene.material_upload.handle = {};
  if (scene.draw.bindings.size() != 0U) {
    scene.track_names.clear();
    scene.track_values.clear();
    for (const animation::ClipAssetView& clip : scene.clips) {
      const float rate = clip.header().rate;
      const float end = clip.header().end;
      const double frames =
          std::fmod(seconds * static_cast<double>(rate), static_cast<double>(end));
      const std::size_t first = scene.track_values.size();
      scene.track_values.resize(first + clip.weight_track_count());
      animation::sample_weight_tracks(
          clip, static_cast<float>(frames),
          std::span<float>(scene.track_values).subspan(first, clip.weight_track_count()));
      for (std::uint32_t w = 0; w < clip.weight_track_count(); ++w) {
        scene.track_names.emplace_back(clip.weight_track_name(w));
      }
    }
    scene.track_name_views.assign(scene.track_names.begin(), scene.track_names.end());
    const materials::MaterialBufferFailure applied = apply_model_tracks(
        scene.draw, scene.track_name_views, scene.track_values, scene.material_buffer);
    if (!applied.ok()) {
      return scene_failed("the material tracks",
                          "error " + std::to_string(static_cast<unsigned>(applied.error)));
    }
    const materials::MaterialBufferFailure uploaded = materials::declare_material_upload(
        device, scene.material_buffer, scene.material_upload, graph);
    if (!uploaded.ok()) {
      return scene_failed("the material upload",
                          "error " + std::to_string(static_cast<unsigned>(uploaded.resource)) +
                              ": " + uploaded.detail);
    }
  }
  scene::SceneViewDescription main{};
  main.world_to_clip = world_to_clip;
  main.view_to_clip =
      math::Matrix4f::perspective(view.vertical_fov, aspect, view.near_plane, view.far_plane);
  main.eye = view.eye;
  main.viewport_width = static_cast<float>(size.width);
  main.viewport_height = static_cast<float>(size.height);
  main.purpose = scene::ViewPurpose::Main;
  scene.views.begin_frame(scene::make_scene_view(main), camera_cut, seconds);
  const scene::GeometryUploadFailure geometry =
      scene::upload_geometry(device, scene.geometry, scene.geometry_buffers);
  if (!geometry.ok()) {
    return scene_failed("the mesh tables", geometry.detail);
  }
  const scene::DepthHierarchyFailure begun = scene.hierarchy.begin_frame(device, size);
  if (!begun.ok()) {
    return scene_failed("the depth hierarchy", begun.detail);
  }
  scene::order_cpu_draws(scene.views.main(), scene.instances.records(), scene.geometry.levels(),
                         scene.order);
  scene.cpu_record_data.assign(scene.order.blended.size(), scene::DrawRecord{});
  for (std::size_t k = 0; k < scene.order.blended.size(); ++k) {
    scene.cpu_record_data[k].instance = scene.order.blended[k].instance;
    scene.cpu_record_data[k].detail_level = scene.order.blended[k].detail_level;
  }
  scene.cpu_records = {};
  scene.cpu_records_view = {};
  if (!scene.cpu_record_data.empty()) {
    rhi::BufferDescription records{};
    records.size = scene.cpu_record_data.size() * sizeof(scene::DrawRecord);
    records.usage = rhi::BufferUsage::ShaderResource;
    records.initial_access = rhi::kShaderResourceMask;
    records.debug_name = "stage scene cpu records";
    rhi::BufferResult made = device.create_buffer(
        records, std::as_bytes(std::span<const scene::DrawRecord>(scene.cpu_record_data)));
    if (!made.ok()) {
      return scene_failed("the CPU records", std::string(made.detail()));
    }
    rhi::ShaderResourceViewResult viewed =
        device.create_shader_resource_view(made.value(), rhi::BufferViewDescription{});
    if (!viewed.ok()) {
      return scene_failed("the CPU records", std::string(viewed.detail()));
    }
    scene.cpu_records = std::move(made.value());
    scene.cpu_records_view = std::move(viewed.value());
  }
  const scene::InstanceUploadFailure instances =
      scene::declare_instance_upload(device, scene.instances, scene.instance_buffer, graph);
  if (!instances.ok()) {
    return scene_failed("the instance records", instances.detail);
  }
  return {};
}

#if BW_CAPTURE_TRACE
// Contract 9: the eight scales, field for field.
void apply_light_components(scene::FixtureLight& light,
                            const LightComponents& components) noexcept {
  light.precomputed_indirect_scale =
      shaders::Float3{components.precomputed_indirect[0], components.precomputed_indirect[1],
                      components.precomputed_indirect[2]};
  light.direct_lighting_scale = components.direct_lighting;
  light.sky_light_scale = components.sky_light;
  light.reflection_scale = components.reflection;
  light.emissive_scale = components.emissive;
  light.background_scale = components.background;
  light.fog_inscattering_scale = components.fog_inscattering;
  light.fog_transmittance_scale = components.fog_transmittance;
}

// stage_light() starts from capture_light, so the scales reach every
// frame's block.
void set_stage_light_components(StagePackageScene& scene,
                                const LightComponents& components) noexcept {
  apply_light_components(scene.capture_light, components);
}
#endif // BW_CAPTURE_TRACE

std::string stage_scene_failure_text(const StageSceneFailure& failure, std::string_view package) {
  std::string text = "the stage scene of " + std::string(package) + " failed: ";
  switch (failure.error) {
  case StageSceneError::None:
    return text + "nothing";
  case StageSceneError::ModelLoadFailed:
    return text + "loading " + failure.detail + " (" + failure.load.id + ": " +
           failure.load.detail + ")";
  case StageSceneError::CubeMissing:
    return text + "the capture cube " + failure.detail + " (" + failure.load.detail + ")";
  case StageSceneError::ClipLoadFailed:
    return text + "the material clip " + failure.detail;
  case StageSceneError::MaterialBufferFailed:
    return text + "the material buffer: " + failure.material_buffer.detail;
  case StageSceneError::ModelDrawFailed:
    return text + "the draw: " + failure.draw.detail + " " + failure.draw.name;
  case StageSceneError::SceneBlocksFailed:
    return text + "the scene blocks: " + failure.detail;
  case StageSceneError::SceneFailed:
    return text + failure.detail;
  }
  return text + "unknown";
}

} // namespace bw::rendering

#include "bw/rendering/model_scene.hpp"

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/controls.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/cloth/simulation.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/loader.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/mesh_resources.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/skinned_instances.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/graph/access.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/materials/material.hpp"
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
#include "bw/rendering/scene/instance.hpp"
#include "bw/rendering/scene/instance_set.hpp"
#include "bw/rendering/scene/scene_geometry.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/rendering/shaders/parameter_block.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/rendering/model_scene.hpp. The
// steps and their order are the ones game_host's model draw took before the
// module existed; nothing here prints.
namespace bw::rendering {
namespace {

math::Vector3f centre_of(const geometry::MeshResources& mesh) {
  return math::Vector3f{mesh.center[0], mesh.center[1], mesh.center[2]};
}

std::string sphere_text(const geometry::MeshResources& mesh) {
  std::ostringstream text;
  text << "centre (" << mesh.center[0] << ", " << mesh.center[1] << ", " << mesh.center[2]
       << ") radius " << mesh.radius;
  return text.str();
}

ModelSceneFailure scene_failed(std::string step, std::string detail) {
  ModelSceneFailure failure{};
  failure.error = ModelSceneError::SceneFailed;
  failure.detail = std::move(step) + ": " + std::move(detail);
  return failure;
}

std::string_view table_name(scene::GeometryTable table) {
  switch (table) {
  case scene::GeometryTable::Clusters:
    return "clusters";
  case scene::GeometryTable::Levels:
    return "levels";
  case scene::GeometryTable::Indices:
    return "indices";
  }
  return "a table";
}

// One draw of one copy as an instance (contract 1e), at `transform`; its
// material range is the copy's own for a draw a track binding names
// (model_draw.hpp, contract 4a).
scene::InstanceDescription describe_draw(const ModelScene& scene, std::uint32_t copy,
                                         std::uint32_t d, const math::Matrix4f& transform) {
  const std::uint32_t material = scene.model.mesh.draws[d].material;
  const materials::MaterialInstance& instance = scene.draw.instances[material];
  scene::InstanceDescription description{};
  description.geometry = scene.mesh.draws[d];
  description.material = scene.material_buffer.reference(draw_slot(scene.draw, copy, d));
  description.blend_mode = instance.blend_mode();
  description.pipeline = scene.draw.pipelines[scene.draw.draw_pipelines[d]].table_index;
  description.transform = transform;
  description.kind = scene::InstanceKind::Mesh;
  description.flags = scene::kInstanceCastsShadow;
  return description;
}

// Step e: the mesh in the scene's tables, grid * grid copies of its draws
// as instances, and the culling dispatch, hierarchy and depth pass.
void build_scene(rhi::Device& device, const std::filesystem::path& shader_directory,
                 std::uint32_t grid, ModelScene& out, ModelSceneFailure& failure) {
  const geometry::MeshAssetView& mesh = out.model.mesh_view;
  std::uint32_t indices = 0;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    indices += mesh.group(g).index_count;
  }
  out.geometry = scene::SceneGeometry(scene::SceneGeometryCapacity{
      mesh.cluster_count(), mesh.draw_count() * mesh.level_count(), indices});
  std::vector<geometry::VertexStreams> blocks;
  blocks.reserve(out.model.mesh.groups.size());
  for (const geometry::MeshGroupResources& group : out.model.mesh.groups) {
    blocks.push_back(group.block);
  }
  const scene::GeometryFailure added = out.geometry.add_mesh(mesh, blocks, out.mesh);
  if (!added.ok()) {
    failure = scene_failed("the mesh's tables", std::string(table_name(added.table)) + " is full");
    return;
  }
  const std::uint32_t draws = mesh.draw_count();
  out.instances = scene::InstanceSet(grid * grid * draws);
  const float spacing = kModelGridSpacing * out.model.mesh.radius;
  out.copy_offsets.clear();
  out.instance_ids.clear();
  for (std::uint32_t i = 0; i < grid; ++i) {
    for (std::uint32_t j = 0; j < grid; ++j) {
      out.copy_offsets.push_back(math::Matrix4f::translation(
          math::Vector3f{static_cast<float>(i) * spacing, 0.0F, -static_cast<float>(j) * spacing}));
    }
  }
  for (std::uint32_t c = 0; c < out.copy_offsets.size(); ++c) {
    for (std::uint32_t d = 0; d < draws; ++d) {
      scene::InstanceId id{};
      if (out.instances.enter(describe_draw(out, c, d, out.copy_offsets[c]), id) !=
          scene::InstanceError::None) {
        failure = scene_failed("an instance", "the instance set is full");
        return;
      }
      out.instance_ids.push_back(id);
    }
  }
  // Each pipeline index's list holds every cluster of its instances
  // (culling.hpp, contract 6), and a counted multi-draw takes at most the
  // device's maximum.
  const std::uint32_t maximum = device.capabilities().max_multi_draw_count;
  for (const ModelPipeline& pipeline : out.draw.pipelines) {
    if (pipeline.table_index == scene::kNone) {
      continue;
    }
    const std::uint32_t clusters = out.instances.cluster_capacity(pipeline.table_index);
    if (clusters > maximum) {
      failure =
          scene_failed("the draw lists", "pipeline index " + std::to_string(pipeline.table_index) +
                                             " has " + std::to_string(clusters) +
                                             " clusters, above the device's multi-draw "
                                             "maximum of " +
                                             std::to_string(maximum));
      return;
    }
  }
  const scene::CullingFailure culling =
      scene::create_culling(device, shader_directory, out.culling);
  if (!culling.ok()) {
    failure = scene_failed("the culling dispatch", culling.detail);
    return;
  }
  const scene::DepthHierarchyFailure hierarchy =
      scene::create_depth_hierarchy(device, shader_directory, out.hierarchy);
  if (!hierarchy.ok()) {
    failure = scene_failed("the depth hierarchy", hierarchy.detail);
    return;
  }
  scene::DepthPassFailure depth =
      scene::create_depth_pass(device, shader_directory, kModelDepthFormat, out.depth_pass);
  if (depth.ok()) {
    depth = out.depth_pass.prepare(device, out.pipelines);
  }
  if (!depth.ok()) {
    failure = scene_failed("the depth pass", depth.detail);
  }
}

ModelSceneFailure animation_failed(std::string step, std::string detail) {
  ModelSceneFailure failure{};
  failure.error = ModelSceneError::AnimationFailed;
  failure.detail = std::move(step) + ": " + std::move(detail);
  return failure;
}

std::string error_text(unsigned error, std::uint32_t index) {
  return "error " + std::to_string(error) + " at index " + std::to_string(index);
}

// The geometry feed's room for every copy of the model: a bone range, the
// boxes, and a copy and a delta buffer for every group, each with room for
// its alignment.
geometry::FeedCapacity feed_capacity(const ModelScene& scene, std::uint32_t bone_count) {
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  const auto copies = static_cast<std::uint32_t>(scene.copy_offsets.size());
  constexpr std::uint64_t kRangeAlignment = 256;
  std::uint64_t copy_bytes = 0;
  std::uint64_t delta_bytes = 0;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const geometry::MeshGroupRecord group = mesh.group(g);
    copy_bytes += (std::uint64_t{group.vertex_count} * group.stride0) + kRangeAlignment;
    if (group.morph_set != geometry::kNoMorphSet) {
      delta_bytes +=
          (std::uint64_t{group.vertex_count} * geometry::kShapeDeltaFloats * sizeof(float)) +
          kRangeAlignment;
    }
  }
  geometry::FeedCapacity capacity{};
  capacity.placed_meshes = copies;
  capacity.bone_transforms = copies * 2U * bone_count;
  capacity.boxes = copies * 2U * (mesh.draw_count() + mesh.cluster_count());
  capacity.copy_bytes = copy_bytes * copies;
  capacity.delta_bytes = delta_bytes * copies;
  capacity.cloth_particles =
      scene.model.cloth_asset.has_value() ? copies * scene.model.cloth.particle_count() : 0U;
  return capacity;
}

ModelSceneFailure cloth_failed(std::string step, std::string detail) {
  ModelSceneFailure failure{};
  failure.error = ModelSceneError::ClothFailed;
  failure.detail = std::move(step) + ": " + std::move(detail);
  return failure;
}

// Step f's cloth: the bodies the cloth names, every bone it and they name
// checked against the skeleton, and the cloth's state.
void build_cloth(const content::Loader& loader, ModelScene& out, ModelSceneFailure& failure) {
  if (!out.model.cloth_asset.has_value()) {
    return;
  }
  if (!out.has_player) {
    failure = cloth_failed("the cloth", "the model has no player, so no pose to step it after");
    return;
  }
  const cloth::ClothAssetView& asset = out.model.cloth;
  const std::string_view bodies_text = asset.bodies_id();
  const content::AssetIdResult bodies_id = content::make_asset_id(bodies_text);
  if (!bodies_id.ok()) {
    failure = cloth_failed("the bodies id " + std::string(bodies_text),
                           error_text(static_cast<unsigned>(bodies_id.error), 0));
    return;
  }
  const std::string bodies_name(bodies_id.id.view());
  content::LoadResult loaded = loader.load(bodies_id.id, content::AssetKind::Bodies);
  if (!loaded.ok()) {
    failure = cloth_failed("the bodies " + bodies_name, content::load_failure_text(loaded.failure));
    return;
  }
  out.bodies_asset = std::move(loaded.handle);
  const cloth::BodiesAssetFailure decoded =
      cloth::decode_bodies_asset(out.bodies_asset->payload(), out.bodies);
  if (decoded.error != cloth::BodiesAssetError::None) {
    failure = cloth_failed("the bodies " + bodies_name,
                           error_text(static_cast<unsigned>(decoded.error), decoded.index));
    return;
  }
  const std::uint32_t bones = out.skeleton.bone_count();
  for (std::uint32_t i = 0; i < asset.particle_count(); ++i) {
    const cloth::ClothParticleRecord particle = asset.particle(i);
    for (std::size_t k = 0; k < particle.bones.size(); ++k) {
      if (particle.weights[k] > 0.0F && particle.bones[k] >= bones) {
        failure = cloth_failed("a particle's bone", "bone " + std::to_string(particle.bones[k]) +
                                                        " at index " + std::to_string(i));
        return;
      }
    }
  }
  if (asset.constants().reference_bone >= bones) {
    failure = cloth_failed("the reference bone",
                           "bone " + std::to_string(asset.constants().reference_bone));
    return;
  }
  for (std::uint32_t j = 0; j < out.bodies.body_count(); ++j) {
    if (out.bodies.body(j).bone >= bones) {
      failure = cloth_failed("a body's bone", "bone " + std::to_string(out.bodies.body(j).bone) +
                                                  " at index " + std::to_string(j));
      return;
    }
  }
  for (std::uint32_t v = 0; v < out.bodies.collider_vertex_count(); ++v) {
    const cloth::ColliderVertexRecord vertex = out.bodies.collider_vertex(v);
    for (std::size_t k = 0; k < vertex.bones.size(); ++k) {
      if (vertex.weights[k] > 0.0F && vertex.bones[k] >= bones) {
        failure =
            cloth_failed("a collider vertex's bone", "bone " + std::to_string(vertex.bones[k]) +
                                                         " at index " + std::to_string(v));
        return;
      }
    }
  }
  out.cloth_state = cloth::make_cloth_state(asset, out.bodies);
  out.cloth_particles.assign(std::size_t{asset.particle_count()} * cloth::kParticleOutputFloats,
                             0.0F);
  out.has_cloth = true;
}

// Step f's rig: the one the model's skeleton names, bound to it, and its
// player.
void build_player(const content::Loader& loader, ModelScene& out, ModelSceneFailure& failure) {
  // The rig is the one the model's skeleton names; a skeleton naming none
  // leaves the model with no player (contract 1f).
  const std::string_view rig_text = out.model.skeleton.rig_id();
  if (rig_text.empty()) {
    return;
  }
  const content::AssetIdResult rig_id = content::make_asset_id(rig_text);
  if (!rig_id.ok()) {
    failure = animation_failed("the rig id " + std::string(rig_text),
                               error_text(static_cast<unsigned>(rig_id.error), 0));
    return;
  }
  const std::string rig_name(rig_id.id.view());
  content::LoadResult loaded = loader.load(rig_id.id, content::AssetKind::Rig);
  if (!loaded.ok()) {
    failure = animation_failed("the rig " + rig_name, content::load_failure_text(loaded.failure));
    return;
  }
  out.rig_asset = std::move(loaded.handle);
  const animation::RigAssetFailure decoded =
      animation::decode_rig_asset(out.rig_asset->payload(), out.rig);
  if (decoded.error != animation::RigAssetError::None) {
    failure = animation_failed("the rig " + rig_name,
                               error_text(static_cast<unsigned>(decoded.error), decoded.index));
    return;
  }
  const animation::RigBindFailure bound = animation::bind_rig(out.rig, out.skeleton, out.bound_rig);
  if (!bound.ok()) {
    std::string detail = "bind " + error_text(static_cast<unsigned>(bound.error), bound.index);
    if (bound.error == animation::RigBindError::BoneUnknown) {
      detail += ": the skeleton has no bone " + bound.name;
    } else if (bound.error == animation::RigBindError::BoundInvalid) {
      detail +=
          ": bound form " + error_text(static_cast<unsigned>(bound.bound.error), bound.bound.index);
    }
    failure = animation_failed("the rig " + rig_name, detail);
    return;
  }
  const animation::PlayerFailure player =
      animation::create_player(out.skeleton, out.bound_rig.view, out.player);
  if (!player.ok()) {
    failure = animation_failed("the player",
                               error_text(static_cast<unsigned>(player.error), player.index));
    return;
  }
  out.has_player = true;
}

// Step f: the skeleton, the feed, the rig the skeleton names, bound to it,
// and its player, the cloth, and every copy registered in the feed.
void build_animation(rhi::Device& device, const content::Loader& loader,
                     const content::AssetId& mesh_id, const std::filesystem::path& shader_directory,
                     ModelScene& out, ModelSceneFailure& failure) {
  if (!out.model.skeleton_asset.has_value()) {
    if (out.model.cloth_asset.has_value()) {
      failure =
          cloth_failed("the cloth", "the model has no skeleton, so no player to step it after");
    }
    return;
  }
  const animation::SkeletonFailure skeleton =
      animation::make_skeleton(out.model.skeleton, out.skeleton);
  if (!skeleton.ok()) {
    failure = animation_failed("the skeleton",
                               error_text(static_cast<unsigned>(skeleton.error), skeleton.index));
    return;
  }
  failure.feed = geometry::create_skinned_instances(
      device, shader_directory, feed_capacity(out, out.skeleton.bone_count()), out.feed);
  if (!failure.feed.ok()) {
    failure.error = ModelSceneError::FeedFailed;
    return;
  }
  // The rig and its player, then the cloth, then the registrations
  // (contract 1f).
  build_player(loader, out, failure);
  if (failure.ok()) {
    build_cloth(loader, out, failure);
  }
  if (!failure.ok()) {
    return;
  }
  std::vector<geometry::MorphTargetsView> morph_sets;
  morph_sets.reserve(out.model.morph_sets.size());
  for (const ModelMorphSet& set : out.model.morph_sets) {
    morph_sets.push_back(set.view);
  }
  geometry::SkinnedMeshDescription description{};
  description.mesh = &out.model.mesh_view;
  description.resources = &out.model.mesh;
  description.morph_sets = morph_sets;
  description.bone_count = out.skeleton.bone_count();
  description.first_cluster = out.mesh.first_cluster;
  description.cloth_particle_count = out.has_cloth ? out.model.cloth.particle_count() : 0U;
  description.debug_name = mesh_id.view();
  out.feed_ids.clear();
  for (std::size_t c = 0; c < out.copy_offsets.size(); ++c) {
    geometry::SkinnedInstanceId id{};
    failure.feed = geometry::add_skinned_instance(out.feed, device, description, id);
    if (!failure.feed.ok()) {
      failure.error = ModelSceneError::FeedFailed;
      return;
    }
    out.feed_ids.push_back(id);
  }
  out.has_feed = true;
}

} // namespace

ModelSceneFailure build_model_scene(rhi::Device& device, const content::Loader& loader,
                                    const content::AssetId& mesh_id, rhi::Format target_format,
                                    const std::filesystem::path& shader_directory,
                                    std::uint32_t grid, ModelScene& out) {
  ModelSceneFailure failure{};
  failure.load = load_model(device, loader, mesh_id, model_texture_parameters(), out.model);
  if (!failure.load.ok()) {
    failure.error = ModelSceneError::ModelLoadFailed;
    return failure;
  }
  const geometry::MeshResources& mesh = out.model.mesh;
  // A square target puts the eye nearest the centre, so a sphere framed
  // here is framed at every aspect.
  if (!scene::frame_sphere(centre_of(mesh), mesh.radius, 1.0F).has_value()) {
    failure.error = ModelSceneError::SphereUnframeable;
    failure.detail = sphere_text(mesh);
    return failure;
  }
  // Room for every material's block and every copy's bound instances
  // (model_draw.hpp, contract 2e) at the largest block size.
  std::vector<std::uint32_t> bound_draws;
  for (std::uint32_t b = 0; b < out.model.mesh_view.track_binding_count(); ++b) {
    const std::uint32_t d = out.model.mesh_view.track_binding(b).draw;
    if (std::find(bound_draws.begin(), bound_draws.end(), d) == bound_draws.end()) {
      bound_draws.push_back(d);
    }
  }
  const std::size_t blocks =
      out.model.materials.size() + (std::size_t{grid} * grid * bound_draws.size());
  const auto capacity = static_cast<std::uint32_t>(std::max<std::size_t>(blocks, 1U) *
                                                   materials::kMaxMaterialBlockBytes);
  failure.material_buffer = materials::create_material_buffer(
      device, capacity, "model scene material buffer", out.material_buffer);
  if (!failure.material_buffer.ok()) {
    failure.error = ModelSceneError::MaterialBufferFailed;
    return failure;
  }
  failure.draw = create_model_draw(device, out.model, shader_directory, out.material_buffer,
                                   out.pipelines, target_format, grid * grid, out.draw);
  if (!failure.draw.ok()) {
    failure.error = ModelSceneError::ModelDrawFailed;
    return failure;
  }
  build_scene(device, shader_directory, grid, out, failure);
  if (failure.ok()) {
    build_animation(device, loader, mesh_id, shader_directory, out, failure);
  }
  // Contract 1g: a character's scene starts with the placed numbers
  // hidden, whatever the model; its clips' Vis events show them (1c).
  if (failure.ok() && out.has_player) {
    for (std::uint32_t n = kPlacedHiddenFirst; n <= kPlacedHiddenLast; ++n) {
      failure = show_model_draws(out, n, false);
      if (!failure.ok()) {
        break;
      }
    }
  }
  return failure;
}

namespace {

// Each draw bound whole to one bone: its instance's box from its clusters'
// cooked boxes under the bone's skinning transform; no value for another
// draw.
std::vector<std::optional<geometry::Bounds>> bone_boxes(const geometry::MeshAssetView& mesh,
                                                        std::size_t draws,
                                                        std::span<const float> skinning) {
  std::vector<std::optional<geometry::Bounds>> boxes(draws);
  for (std::uint32_t k = 0; k < mesh.cluster_count(); ++k) {
    const geometry::MeshClusterRecord cluster = mesh.cluster(k);
    if (cluster.bone == geometry::kNoClusterBone) {
      continue;
    }
    const geometry::Bounds placed = geometry::bone_bound_box(
        geometry::Bounds{cluster.box_min, cluster.box_max},
        skinning.subspan(std::size_t{cluster.bone} * geometry::kBoneTransformFloats)
            .first<geometry::kBoneTransformFloats>());
    std::optional<geometry::Bounds>& box = boxes[cluster.draw];
    if (!box.has_value()) {
      box = placed;
    } else {
      for (std::size_t a = 0; a < 3; ++a) {
        box->min[a] = std::min(box->min[a], placed.min[a]);
        box->max[a] = std::max(box->max[a], placed.max[a]);
      }
    }
  }
  return boxes;
}

ModelSceneFailure set_bone_box(ModelScene& scene, std::size_t i,
                               const std::optional<geometry::Bounds>& box) {
  if (!box.has_value()) {
    return {};
  }
  const scene::Box local{math::Vector3f{box->min[0], box->min[1], box->min[2]},
                         math::Vector3f{box->max[0], box->max[1], box->max[2]}};
  if (scene.instances.set_local_bounds(scene.instance_ids[i], local) !=
      scene::InstanceError::None) {
    return scene_failed("an instance", "set_local_bounds refused instance " + std::to_string(i));
  }
  return {};
}

// Contract 2c: the feed's frame.
ModelSceneFailure declare_feed(ModelScene& scene, rhi::Device& device, graph::FrameGraph& graph) {
  geometry::begin_feed_frame(scene.feed);
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  const std::size_t draws = scene.mesh.draws.size();
  if (scene.has_player) {
    const animation::Publication published = scene.player.publication();
    if (published.pose_changed) {
      for (std::size_t c = 0; c < scene.feed_ids.size(); ++c) {
        const geometry::FeedFailure set =
            geometry::set_pose(scene.feed, scene.feed_ids[c], published.skinning);
        if (!set.ok()) {
          return scene_failed("the pose upload",
                              "error " + std::to_string(static_cast<unsigned>(set.error)));
        }
      }
      const std::vector<std::optional<geometry::Bounds>> boxes =
          bone_boxes(mesh, draws, published.skinning);
      for (std::size_t i = 0; i < scene.instance_ids.size(); ++i) {
        if (!scene.instance_ids[i].valid()) {
          continue; // A hidden draw (contract 1g).
        }
        const ModelSceneFailure bounded = set_bone_box(scene, i, boxes[i % draws]);
        if (!bounded.ok()) {
          return bounded;
        }
      }
    }
    // The published tracks reach every copy's shapes every frame.
    for (const geometry::SkinnedInstanceId id : scene.feed_ids) {
      const geometry::FeedFailure bound =
          geometry::set_tracks(scene.feed, id, published.track_names, published.track_values);
      if (!bound.ok()) {
        return scene_failed("the track binding",
                            "error " + std::to_string(static_cast<unsigned>(bound.error)));
      }
    }
  }
  // Once the cloth has stepped, the particles of its latest step reach every
  // copy on every frame declared (contract 2c), so a frame declared again
  // without a tick between, or one that follows a frame never executed,
  // still carries them.
  if (scene.has_cloth && scene.cloth_stepped) {
    for (const geometry::SkinnedInstanceId id : scene.feed_ids) {
      const geometry::FeedFailure set = geometry::set_cloth(scene.feed, id, scene.cloth_particles);
      if (!set.ok()) {
        return scene_failed("the cloth upload",
                            "error " + std::to_string(static_cast<unsigned>(set.error)));
      }
    }
  }
  // The bound material parameters take the published tracks and their
  // changed blocks are copied by a command of this frame
  // (materials/material_buffer.hpp, contract 5a).
  scene.material_upload.handle = {};
  if (scene.draw.bindings.size() != 0U) {
    const animation::Publication published =
        scene.has_player ? scene.player.publication() : animation::Publication{};
    const materials::MaterialBufferFailure applied = apply_model_tracks(
        scene.draw, published.track_names, published.track_values, scene.material_buffer);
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
  const geometry::FeedFailure declared =
      geometry::declare_feed_frame(scene.feed, device, graph, scene.feed_frame);
  if (!declared.ok()) {
    return scene_failed("the geometry feed",
                        "error " + std::to_string(static_cast<unsigned>(declared.error)) + ": " +
                            declared.detail);
  }
  for (std::size_t i = 0; i < scene.instance_ids.size(); ++i) {
    if (!scene.instance_ids[i].valid()) {
      continue; // A hidden draw (contract 1g).
    }
    const std::size_t copy = i / draws;
    const geometry::DrawDeformation deformation = geometry::draw_deformation(
        scene.feed, scene.feed_ids[copy], static_cast<std::uint32_t>(i % draws));
    if (scene.instances.set_deformation(scene.instance_ids[i], deformation) !=
        scene::InstanceError::None) {
      return scene_failed("an instance", "set_deformation refused instance " + std::to_string(i));
    }
  }
  return {};
}

// Contract 2c, the CPU order of blended draws, made after the frame's
// set_local_bounds. A blended weighted draw of a model with a feed (its
// record names a box in the feed's box buffer) has its posed box on the
// GPU alone, so the order is given its instance's place as the box's
// centre, which it is sorted by, and an extent no frustum plane can
// exclude; the unbounded extent also selects the draw's finest detail
// level. Then the CPU records buffer of contract 2.
ModelSceneFailure order_blended(ModelScene& scene, rhi::Device& device) {
  const std::span<const scene::InstanceRecord> records = scene.instances.records();
  const auto weighted_blended = [](const scene::InstanceRecord& record) {
    return record.pipeline == scene::kNone && record.box_current != geometry::kNoDeformation;
  };
  std::vector<scene::InstanceRecord> placed;
  std::span<const scene::InstanceRecord> ordered = records;
  if (scene.has_feed && std::any_of(records.begin(), records.end(), weighted_blended)) {
    placed.assign(records.begin(), records.end());
    constexpr float kUnbounded = std::numeric_limits<float>::max();
    for (scene::InstanceRecord& record : placed) {
      if (!weighted_blended(record)) {
        continue;
      }
      const shaders::Float4& place = record.object_to_world.rows[3];
      record.bounds_center = shaders::Float3{place.x, place.y, place.z};
      record.bounds_extent = shaders::Float3{kUnbounded, kUnbounded, kUnbounded};
    }
    ordered = placed;
  }
  scene::order_cpu_draws(scene.views.main(), ordered, scene.geometry.levels(), scene.order);
  scene.cpu_record_data.assign(scene.order.blended.size(), scene::DrawRecord{});
  for (std::size_t k = 0; k < scene.order.blended.size(); ++k) {
    const scene::CpuDraw& entry = scene.order.blended[k];
    scene.cpu_record_data[k].instance = entry.instance;
    scene.cpu_record_data[k].detail_level = entry.detail_level;
    // A draw bound whole to one bone carries it on every cluster, so the
    // one record of a CPU draw names it as a culled record would.
    const scene::InstanceRecord& record = records[entry.instance];
    const scene::LevelRecord& level =
        scene.geometry.levels()[record.first_level + entry.detail_level];
    if (level.cluster_count != 0U) {
      scene.cpu_record_data[k].bone = scene.geometry.clusters()[level.first_cluster].bone;
    }
  }
  scene.cpu_records = {};
  scene.cpu_records_view = {};
  if (!scene.cpu_record_data.empty()) {
    rhi::BufferDescription description{};
    description.size = scene.cpu_record_data.size() * sizeof(scene::DrawRecord);
    description.usage = rhi::BufferUsage::ShaderResource;
    description.initial_access = rhi::kShaderResourceMask;
    description.debug_name = "model scene cpu records";
    rhi::BufferResult made = device.create_buffer(
        description, std::as_bytes(std::span<const scene::DrawRecord>(scene.cpu_record_data)));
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
  return {};
}

} // namespace

// The forward pass writes pre-exposed light (scene/forward_pass.hpp,
// contract 3), so the frame's pre-exposure block is bound beside the scene
// blocks before the draws.
void ModelScene::Record::operator()(graph::RecordContext& context) const {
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
  // The record buffer exists only in a frame with a blended entry, and only
  // such a frame reads its index.
  if (!scene->order.blended.empty()) {
    frame.cpu_records_index = scene->cpu_records_view->buffer_index();
  }
  if (scene->has_feed) {
    frame.bones_index = scene->feed_frame.bones_index;
  }
  record_model_draw(context.list(), scene->draw, frame);
}

// The scene blocks follow the view (model_draw.hpp, update_scene_blocks).
// The depth texture is frame-only: the graph creates it at the target's size
// for the frame and gives it back after the pass, so a resized target needs
// no step here. The CPU records buffer is made only in a frame whose order
// has a blended entry; a frame with none drops the scene's Ref, and a frame
// in flight keeps its buffer through the device's deferred release. The
// frame's pre-exposure is kept for the record function, which binds its
// block; its texel is declared Sampled by the forward pass.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
ModelSceneFailure declare_model_scene(ModelScene& scene, rhi::Device& device,
                                      graph::FrameGraph& graph, graph::TextureHandle target,
                                      rhi::Extent2 size, const scene::PerspectiveView& view,
                                      const math::Matrix4f& object_to_world, bool camera_cut,
                                      double seconds,
                                      const postprocess::FramePreExposure& pre_exposure) {
  ModelSceneFailure failure{};
  scene.pre_exposure = pre_exposure;
  const float aspect = static_cast<float>(size.width) / static_cast<float>(size.height);
  const math::Matrix4f world_to_clip = scene::world_to_clip(view, aspect);
  const scene::View view_block = scene::make_view(
      world_to_clip, view.eye, static_cast<float>(size.width), static_cast<float>(size.height));
  const rhi::Status<rhi::ResourceError> updated =
      update_scene_blocks(device, view_block, scene::fixture_light(), scene.blocks);
  if (!updated.ok()) {
    failure.error = ModelSceneError::SceneBlocksFailed;
    failure.resource = updated.error();
    failure.detail = std::string(updated.detail());
    return failure;
  }
  scene.instances.begin_frame();
  if (!scene.placed || scene.placed_object_to_world.m != object_to_world.m) {
    for (std::size_t i = 0; i < scene.instance_ids.size(); ++i) {
      if (!scene.instance_ids[i].valid()) {
        continue; // A hidden draw (contract 1g); showing enters it placed.
      }
      const std::size_t copy = i / std::max<std::size_t>(scene.mesh.draws.size(), 1U);
      const scene::InstanceError moved =
          scene.instances.move(scene.instance_ids[i], object_to_world * scene.copy_offsets[copy]);
      if (moved != scene::InstanceError::None) {
        return scene_failed("an instance", "move refused instance " + std::to_string(i) +
                                               ": error " +
                                               std::to_string(static_cast<unsigned>(moved)));
      }
    }
    scene.placed_object_to_world = object_to_world;
    scene.placed = true;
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
  if (scene.has_feed) {
    const ModelSceneFailure fed = declare_feed(scene, device, graph);
    if (!fed.ok()) {
      return fed;
    }
  }
  if (ModelSceneFailure ordered = order_blended(scene, device); !ordered.ok()) {
    return ordered;
  }
  const scene::InstanceUploadFailure instances =
      scene::declare_instance_upload(device, scene.instances, scene.instance_buffer, graph);
  if (!instances.ok()) {
    return scene_failed("the instance records", instances.detail);
  }

  const scene::DepthHierarchyFrame hierarchy =
      scene::declare_depth_hierarchy(scene.hierarchy, graph);
  const geometry::FeedFrame* feed = scene.has_feed ? &scene.feed_frame : nullptr;
  // The material buffer's handle when this frame declared its upload
  // (contract 2c); invalid otherwise.
  const graph::BufferHandle materials_handle =
      scene.has_feed ? scene.material_upload.handle : graph::BufferHandle{};
  const scene::CullingInputs inputs{&scene.views,
                                    &scene.instances,
                                    &scene.instance_buffer,
                                    &scene.geometry,
                                    &scene.geometry_buffers,
                                    &scene.hierarchy,
                                    hierarchy.history,
                                    feed};
  const scene::CullingFailure culled =
      scene::declare_culling_phase_one(scene.culling, device, graph, inputs, scene.culling_frame);
  if (!culled.ok()) {
    return scene_failed("the culling dispatch", culled.detail);
  }
  // Cleared to the far plane (the default clear depth, 1).
  const graph::TextureHandle depth = graph.create_texture(
      graph::FrameTextureDescription{size, kModelDepthFormat, {}, "model scene depth"});
  scene::DepthDrawInputs draw{depth,
                              graph::Contents::Clear,
                              &scene.culling_frame,
                              scene::DrawPhase::PhaseOne,
                              &scene.instance_buffer,
                              &scene.geometry_buffers,
                              scene.blocks.view.get(),
                              feed,
                              materials_handle};
  scene::declare_depth_draw(scene.depth_pass, graph, draw);
  scene::declare_depth_hierarchy_build(scene.hierarchy, graph, hierarchy, depth,
                                       scene::DepthHierarchyBuild::First);
  scene::declare_culling_phase_two(scene.culling, graph, scene.culling_frame,
                                   hierarchy.first_build);
  draw.contents = graph::Contents::Keep;
  draw.phase = scene::DrawPhase::PhaseTwo;
  scene::declare_depth_draw(scene.depth_pass, graph, draw);
  scene::declare_depth_hierarchy_build(scene.hierarchy, graph, hierarchy, depth,
                                       scene::DepthHierarchyBuild::Second);
  const std::array<graph::TextureUse, 3> uses{
      graph::TextureUse{target, graph::Access::Attachment, graph::Contents::Clear, 0},
      graph::TextureUse{depth, graph::Access::DepthTest, graph::Contents::Keep, 0},
      graph::TextureUse{pre_exposure.factor, graph::Access::Sampled, graph::Contents::Keep, 0}};
  // Both forward stages read the instance records; with a feed the vertex
  // stage also fetches its copies and bones (draw_records.hpp, contract 2a).
  std::array<graph::BufferUse, 6> lists{
      graph::BufferUse{scene.culling_frame.records, graph::Access::Arguments},
      graph::BufferUse{scene.culling_frame.counts, graph::Access::Arguments},
      graph::BufferUse{scene.instance_buffer.handle, graph::Access::Sampled},
      {},
      {},
      {}};
  std::size_t list_count = 3;
  if (feed != nullptr) {
    lists[list_count++] = graph::BufferUse{feed->bones, graph::Access::Sampled};
    lists[list_count++] = graph::BufferUse{feed->copies, graph::Access::Sampled};
  }
  if (materials_handle.valid()) {
    lists[list_count++] = graph::BufferUse{materials_handle, graph::Access::Sampled};
  }
  graph.add_pass(graph::PassDeclaration{"model scene", graph::PassKind::Raster, uses,
                                        std::span<const graph::BufferUse>(lists).first(list_count),
                                        scene.record});
  return failure;
}

namespace {

ModelSceneFailure source_failed(const content::AssetId& id, std::string detail) {
  ModelSceneFailure failure{};
  failure.error = ModelSceneError::SourceFailed;
  failure.detail = std::string(id.view()) + ": " + std::move(detail);
  return failure;
}

} // namespace

ModelSceneFailure model_scene_source(ModelScene& scene, const content::Loader& loader,
                                     const content::AssetId& id, animation::SourceId& source) {
  if (!scene.has_player) {
    ModelSceneFailure failure{};
    failure.error = ModelSceneError::NoPlayer;
    return failure;
  }
  for (const std::unique_ptr<ModelScene::Source>& held : scene.sources) {
    if (held->id.view() == id.view()) {
      source = held->source;
      return {};
    }
  }
  content::LoadResult loaded = loader.load(id, content::AssetKind::AnimationClip);
  if (loaded.failure.error == content::LoadError::KindMismatch) {
    content::LoadResult set = loader.load(id, content::AssetKind::ClipSet);
    if (!set.ok()) {
      return source_failed(id, content::load_failure_text(set.failure));
    }
    auto held = std::make_unique<ModelScene::Source>();
    held->id = id;
    held->asset = std::move(set.handle);
    const animation::ClipSetAssetFailure decoded =
        animation::decode_clip_set_asset(held->asset.payload(), held->set);
    if (decoded.error != animation::ClipSetAssetError::None) {
      return source_failed(id, "the clip set decoder: " +
                                   error_text(static_cast<unsigned>(decoded.error), decoded.index));
    }
    std::vector<animation::SourceId> clips;
    for (std::uint32_t k = 0; k < held->set.sample_count(); ++k) {
      const content::AssetIdResult clip_id = content::make_asset_id(held->set.clip_id(k));
      if (!clip_id.ok()) {
        return source_failed(id, "sample " + std::to_string(k) + " names no asset id");
      }
      animation::SourceId clip{};
      const ModelSceneFailure given = model_scene_source(scene, loader, clip_id.id, clip);
      if (!given.ok()) {
        return given;
      }
      clips.push_back(clip);
    }
    const animation::PlayerError added = scene.player.add_set(held->set, clips, held->source);
    if (added != animation::PlayerError::None) {
      return source_failed(id, "the player refused the set: error " +
                                   std::to_string(static_cast<unsigned>(added)));
    }
    source = held->source;
    scene.sources.push_back(std::move(held));
    return {};
  }
  if (!loaded.ok()) {
    return source_failed(id, content::load_failure_text(loaded.failure));
  }
  auto held = std::make_unique<ModelScene::Source>();
  held->id = id;
  held->asset = std::move(loaded.handle);
  const animation::ClipAssetFailure decoded =
      animation::decode_clip_asset(held->asset.payload(), held->clip);
  if (decoded.error != animation::ClipAssetError::None) {
    return source_failed(id, "the clip decoder: " +
                                 error_text(static_cast<unsigned>(decoded.error), decoded.index));
  }
  const animation::PlayerError added = scene.player.add_clip(held->clip, held->source);
  if (added != animation::PlayerError::None) {
    return source_failed(id, "the player refused the clip: error " +
                                 std::to_string(static_cast<unsigned>(added)));
  }
  source = held->source;
  scene.sources.push_back(std::move(held));
  return {};
}

// Contract 1c, the advance half: the root motion of this advance is then
// scene.player.root_motion(), for movement to read before the evaluate half.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/CharacterMovementComponent.cpp:12027-12066
void advance_model_scene(ModelScene& scene, float step) {
  if (!scene.has_player) {
    return;
  }
  scene.player.advance(step);
  scene.advanced_step = step;
}

// Contract 1c, the evaluate half. Precondition: it follows one advance half
// and no other evaluate half follows that one, so the cloth and the gust
// move once by each advance's step. The character's transform is passed as
// three rows of four (animation/pose.hpp): row r is column r of the
// row-vector matrix.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Character.cpp:151-155
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Components/SkinnedMeshComponent.cpp:1873-1890
void evaluate_model_scene(ModelScene& scene, const math::Matrix4f& object_to_world) {
  if (!scene.has_player) {
    return;
  }
  const float step = scene.advanced_step;
  std::array<float, animation::kTransformFloats> rows{};
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < 4; ++c) {
      rows[r * 4 + c] = object_to_world.m[c][r];
    }
  }
  scene.player.evaluate(rows);
  // Contract 1c: the advance's Vis events, in order. The value is the
  // entry's second word read as signed; it is widened before negating so
  // the most negative value names nothing rather than overflowing.
  constexpr std::int64_t kNumbers = geometry::kVisibilityNumbers;
  for (const animation::PublishedEvent& event : scene.player.publication().events) {
    if (event.kind != animation::ClipEventKind::Vis || event.word_count < 2U) {
      continue;
    }
    const std::int64_t value = static_cast<std::int32_t>(event.words[1]);
    const bool shown = value > 0;
    const std::int64_t number = shown ? value : -value;
    if (number < 1 || number >= kNumbers) {
      continue;
    }
    // Neither step of show_model_draws can fail here: the instance set's
    // capacity is every draw of every copy, so entering a draw that was
    // removed always finds room, and its bone box is set on the id just
    // entered. The result is discarded for that reason.
    static_cast<void>(show_model_draws(scene, static_cast<std::uint32_t>(number), shown));
  }
  // Contract 1c: the cloth after the pose, with the gust's wind of 1d.
  if (!scene.has_cloth || !(step > 0.0F)) {
    return;
  }
  cloth::ClothStepInput input{};
  ModelScene::Gust& gust = scene.gust;
  if (gust.left > 0.0F) {
    const float rise = 0.5F * (1.0F - std::cos(2.0F * std::numbers::pi_v<float> *
                                               (gust.seconds - gust.left) / gust.seconds));
    for (std::size_t a = 0; a < 3; ++a) {
      input.wind[a] = gust.strength * rise * gust.direction[a];
    }
    gust.left = std::max(0.0F, gust.left - step);
  }
  const animation::Publication published = scene.player.publication();
  input.dt = step;
  input.skinning = published.skinning;
  input.bone_model = published.model;
  input.model_to_world = rows;
  input.noise = animation::chain_noise(scene.cloth_clock);
  input.reset = scene.cloth_reset;
  cloth::step(scene.cloth_state, scene.model.cloth, scene.bodies, input, scene.cloth_particles);
  scene.cloth_clock += step;
  scene.cloth_reset = false;
  scene.cloth_stepped = true;
}

void tick_model_scene(ModelScene& scene, float step, const math::Matrix4f& object_to_world) {
  advance_model_scene(scene, step);
  evaluate_model_scene(scene, object_to_world);
}

// Contract 1d. The gust's direction is held normalized; a direction of
// length 0 gives no wind.
ModelSceneFailure gust_model_scene(ModelScene& scene, const std::array<float, 3>& direction,
                                   float strength, float seconds) {
  if (!scene.has_player) {
    ModelSceneFailure failure{};
    failure.error = ModelSceneError::NoPlayer;
    return failure;
  }
  // Refused before any chain takes it, whatever the rig's chains.
  const char* refused = nullptr;
  if (!std::isfinite(direction[0]) || !std::isfinite(direction[1]) ||
      !std::isfinite(direction[2])) {
    refused = "the direction is not finite";
  } else if (!std::isfinite(strength)) {
    refused = "the strength is not finite";
  } else if (strength < 0.0F) {
    refused = "the strength is below 0";
  } else if (!std::isfinite(seconds)) {
    refused = "the seconds are not finite";
  } else if (!(seconds > 0.0F)) {
    refused = "the seconds are not above 0";
  }
  if (refused != nullptr) {
    ModelSceneFailure failure{};
    failure.error = ModelSceneError::GustRefused;
    failure.detail = refused;
    return failure;
  }
  for (std::uint32_t chain = 0; chain < scene.bound_rig.view.chain_count(); ++chain) {
    const animation::RequestError error =
        scene.player.gust(chain, std::span<const float, 3>(direction), strength, seconds);
    if (error != animation::RequestError::None) {
      ModelSceneFailure failure{};
      failure.error = ModelSceneError::GustRefused;
      failure.detail = "chain " + std::to_string(chain) + ": error " +
                       std::to_string(static_cast<unsigned>(error));
      return failure;
    }
  }
  const float length = std::sqrt((direction[0] * direction[0]) + (direction[1] * direction[1]) +
                                 (direction[2] * direction[2]));
  ModelScene::Gust& gust = scene.gust;
  gust.direction = {};
  if (length > 0.0F) {
    gust.direction = {direction[0] / length, direction[1] / length, direction[2] / length};
  }
  gust.strength = strength;
  gust.seconds = seconds;
  gust.left = seconds;
  return {};
}

void restart_model_scene(ModelScene& scene) noexcept {
  if (!scene.has_player) {
    return;
  }
  scene.player.restart_chains();
  scene.cloth_reset = true;
}

// Contract 1g. A hidden draw's instance leaves the set and its id becomes
// the default; showing enters it at the placed transform (the copy's
// offset alone before the first frame), and, for a model with a player,
// gives a draw bound whole to one bone its box from the pose of the last
// tick. The frame's deformation is written by the next declare, before
// the instance upload, as for every shown draw (contract 2c).
ModelSceneFailure show_model_draws(ModelScene& scene, std::uint32_t number, bool shown) {
  if (number >= geometry::kVisibilityNumbers) {
    ModelSceneFailure failure{};
    failure.error = ModelSceneError::NumberInvalid;
    failure.detail = "visibility number " + std::to_string(number);
    return failure;
  }
  if (scene.hidden.test(number) != shown) {
    return {};
  }
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  const std::size_t draws = scene.mesh.draws.size();
  std::vector<std::optional<geometry::Bounds>> boxes;
  // Before the first tick the player has published no pose, and the first
  // declared frame states its pose changed, which sets the box then.
  if (shown && scene.has_player && !scene.player.publication().skinning.empty()) {
    boxes = bone_boxes(mesh, draws, scene.player.publication().skinning);
  }
  for (std::size_t i = 0; i < scene.instance_ids.size(); ++i) {
    const auto d = static_cast<std::uint32_t>(i % draws);
    if (mesh.draw(d).visibility != number) {
      continue;
    }
    scene::InstanceId& id = scene.instance_ids[i];
    if (!shown) {
      if (scene.instances.remove(id) != scene::InstanceError::None) {
        return scene_failed("an instance", "remove refused instance " + std::to_string(i));
      }
      id = scene::InstanceId{};
      continue;
    }
    const math::Matrix4f& offset = scene.copy_offsets[i / draws];
    const math::Matrix4f transform = scene.placed ? scene.placed_object_to_world * offset : offset;
    if (scene.instances.enter(
            describe_draw(scene, static_cast<std::uint32_t>(i / draws), d, transform), id) !=
        scene::InstanceError::None) {
      return scene_failed("an instance", "the instance set is full");
    }
    if (!boxes.empty()) {
      const ModelSceneFailure bounded = set_bone_box(scene, i, boxes[d]);
      if (!bounded.ok()) {
        return bounded;
      }
    }
  }
  scene.hidden.set(number, !shown);
  return {};
}

bool model_draws_shown(const ModelScene& scene, std::uint32_t number) noexcept {
  return !scene.hidden[number];
}

std::string model_scene_failure_text(const ModelSceneFailure& failure, std::string_view asset) {
  std::ostringstream text;
  switch (failure.error) {
  case ModelSceneError::None:
    text << "the model scene of " << asset << " reported no failure";
    break;
  case ModelSceneError::ModelLoadFailed:
    text << "loading the model " << asset << " failed: error "
         << static_cast<unsigned>(failure.load.error) << " for " << failure.load.id << ": "
         << failure.load.detail;
    break;
  case ModelSceneError::SphereUnframeable:
    text << "the mesh " << asset << " has the bounding sphere " << failure.detail
         << " and cannot be framed";
    break;
  case ModelSceneError::MaterialBufferFailed:
    text << "the material buffer of " << asset << " failed: error "
         << static_cast<unsigned>(failure.material_buffer.error) << ": "
         << failure.material_buffer.detail;
    break;
  case ModelSceneError::ModelDrawFailed:
    text << "the draw of " << asset << " with its materials failed: error "
         << static_cast<unsigned>(failure.draw.error) << " at index " << failure.draw.index;
    if (!failure.draw.name.empty()) {
      text << " (" << failure.draw.name << ")";
    }
    text << ": " << failure.draw.detail;
    break;
  case ModelSceneError::SceneBlocksFailed:
    text << "the scene blocks of " << asset << " failed: error "
         << static_cast<unsigned>(failure.resource) << ": " << failure.detail;
    break;
  case ModelSceneError::SceneFailed:
    text << "the scene of " << asset << " failed: " << failure.detail;
    break;
  case ModelSceneError::AnimationFailed:
    text << "the animation of " << asset << " failed: " << failure.detail;
    break;
  case ModelSceneError::FeedFailed:
    text << "the geometry feed of " << asset << " failed: error "
         << static_cast<unsigned>(failure.feed.error) << " at index " << failure.feed.index << ": "
         << failure.feed.detail;
    break;
  case ModelSceneError::NoPlayer:
    text << "the model " << asset << " has no player";
    break;
  case ModelSceneError::SourceFailed:
    text << "a source of " << asset << " failed: " << failure.detail;
    break;
  case ModelSceneError::NumberInvalid:
    text << "the model " << asset << " has no " << failure.detail << ": a number is below "
         << geometry::kVisibilityNumbers;
    break;
  case ModelSceneError::ClothFailed:
    text << "the cloth of " << asset << " failed: " << failure.detail;
    break;
  case ModelSceneError::GustRefused:
    text << "the gust on " << asset << " was refused: " << failure.detail;
    break;
  }
  return text.str();
}

} // namespace bw::rendering

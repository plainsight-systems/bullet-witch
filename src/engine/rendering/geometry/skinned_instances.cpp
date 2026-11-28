#include "bw/rendering/geometry/skinned_instances.hpp"

#include "bw/rendering/geometry/bone_buffer.hpp"
#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/mesh_resources.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/geometry/weight_binding.hpp"
#include "bw/rendering/graph/access.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/rhi/access.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/pipeline_states.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/shaders/artifact_file.hpp"
#include "bw/rendering/shaders/permutation.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of
// bw/rendering/geometry/skinned_instances.hpp: registration (contract 2),
// the pose and particle uploads and the track binding (contract 3), the
// shape, skinning and bounds dispatches of a frame (contracts 4 to 6),
// draw_deformation (contract 7), bone_bound_box (contract 8) and copy_range
// (contract 9).
//
// Layout of the feed's device memory. One copy buffer holds every group's
// copy of stream 0, each starting at a multiple of kCopyAlignment, with a
// sampled view of its own, which is what a record's deformed_current names
// and what the vertex fetch reads at the mesh's own stride and base vertex.
// The skinning kernel writes every group through one storage view of the
// whole copy buffer, at the group's output_offset. One delta buffer holds
// every shaped group's deltas, zero-filled when it is made, written by the
// shape kernel through one storage view and read by the skinning kernel
// through one sampled view, both of the whole buffer, at the group's offset.
// One box buffer holds every placed mesh's boxes, made holding empty boxes,
// written by the bounds kernel through one storage view and read by culling
// through one sampled view. The whole-buffer views are made with the feed,
// so the number of placed meshes is not bounded by the device's storage
// descriptors. A placed mesh's tables, each with a sampled view, are made
// at registration: its bone map entries as 32-bit skeleton bone positions;
// each shaped group's delta block as cooked; the 16-bit indices of the
// groups its weighted clusters are in; and the bounds kernel's range words
// (geometry_bounds.hlsl states their layout).
//
// A placed mesh's boxes are two slots, each its draws' boxes then its
// clusters' boxes, in mesh order; a dispatch writes the slot its last
// dispatch did not, and the first writes slot 0.
//
// One particle buffer holds every placed mesh's particles, at its particle
// range, kClothParticleFloats floats a particle; set_cloth writes the
// range into a host-side image of it, and the frame copies each range set
// that frame to the device through one upload buffer, in a copy pass
// declared beside the bone buffer's. A placed mesh's binding records are a
// table of its own, made at registration with its other tables: each bound
// group's records in vertex order, the groups in mesh order; the block's
// binding_first is the group's first record in that table. The flag
// kSkinHasCloth is set on a bound group's dispatches once the placed mesh's
// cloth has been set; before that the kernel leaves its vertices skinned.
//
// A frame declares up to three compute passes, each one dispatch per item:
// the shape pass (a dispatch per shaped group whose binding changed), the
// skinning pass (a dispatch per draw of every group with a copy of every
// dispatched placed mesh, a draw bound whole to one bone with kSkinNoBones)
// and the bounds pass (a dispatch per dispatched placed mesh). Dispatches
// of one pass write disjoint ranges (mesh_asset.hpp, rule 13, for the
// weighted draws; a bone-bound draw writes its own vertices as stored).
namespace bw::geometry {
namespace {

// Each copy and delta range starts at a multiple of this, which every
// backend's raw view offset admits.
constexpr std::uint64_t kCopyAlignment = 256;
constexpr std::uint64_t kMinimumBufferBytes = 16;
constexpr std::uint32_t kShapeGroupSize = 64;
constexpr std::uint32_t kSkinGroupSize = 64;
constexpr std::uint64_t kAddressableBytes = std::uint64_t{1} << 32U;
constexpr std::uint64_t kDeltaVertexBytes = std::uint64_t{kShapeDeltaFloats} * sizeof(float);
constexpr std::uint64_t kBoxBytes = std::uint64_t{kBoxFloats} * sizeof(float);
constexpr std::uint64_t kParticleBytes = std::uint64_t{kClothParticleFloats} * sizeof(float);
// The bounds kernel's range words (geometry_bounds.hlsl): four a draw,
// eight a cluster.
constexpr std::size_t kDrawWords = 4;
constexpr std::size_t kClusterWords = 8;

std::uint64_t align_up(std::uint64_t value) noexcept {
  return (value + kCopyAlignment - 1U) / kCopyAlignment * kCopyAlignment;
}

struct GroupEntry {
  bool has_copy{};
  bool shaped{};
  std::uint64_t copy_offset{};
  std::uint64_t copy_size{};
  rhi::Ref<rhi::ShaderResourceView> copy_view{};
  std::uint64_t delta_offset{};
  VertexStreams block{};
  std::uint32_t vertex_count{};
  // A shaped group: its morph set's delta block on the device, its target
  // names (one string, each name a slice of it), the frame's binding and
  // that of the group's last shape dispatch.
  rhi::Ref<rhi::Buffer> morph{};
  rhi::Ref<rhi::ShaderResourceView> morph_view{};
  std::string target_text{};
  std::vector<std::pair<std::uint32_t, std::uint32_t>> target_slices{};
  ShapeWeights binding{};
  ShapeWeights dispatched{};
  // A bound group: its first record in the placed mesh's binding table.
  bool bound{};
  std::uint32_t binding_first{};
};

struct DrawEntry {
  std::uint32_t group{};
  std::uint32_t base_vertex{};
  std::uint32_t first_vertex{};
  std::uint32_t vertex_count{};
  std::uint32_t map_first{};
  bool bone_bound{};
};

struct Entry {
  BoneRange range{};
  std::vector<GroupEntry> groups{};
  std::vector<DrawEntry> draws{};
  std::uint32_t cluster_count{};
  std::uint32_t first_cluster{};
  // The bounds kernel's cluster words: one per cluster of a weighted draw.
  std::uint32_t cluster_words{};
  rhi::Ref<rhi::Buffer> bone_map{};
  rhi::Ref<rhi::ShaderResourceView> bone_map_view{};
  rhi::Ref<rhi::Buffer> indices{};
  rhi::Ref<rhi::ShaderResourceView> indices_view{};
  rhi::Ref<rhi::Buffer> ranges{};
  rhi::Ref<rhi::ShaderResourceView> ranges_view{};
  // The bound groups' binding records, when the mesh has a bound group.
  rhi::Ref<rhi::Buffer> bindings{};
  rhi::Ref<rhi::ShaderResourceView> bindings_view{};
  // The placed mesh's particle range; whether set_cloth ran this frame and
  // whether it ever has.
  std::uint32_t particle_first{};
  std::uint32_t particle_count{};
  bool cloth_set{};
  bool cloth_ever_set{};
  // The first of the placed mesh's boxes; the slot its last dispatch wrote,
  // and whether the other slot holds the dispatch before (a frame of a
  // dispatch after the first).
  std::uint32_t box_base{};
  std::uint32_t box_slot{};
  bool box_previous_differs{};
  bool pose_set{};
  bool dispatched_before{};
};

FeedFailure failed(FeedError error, std::uint32_t index = 0) {
  FeedFailure failure{};
  failure.error = error;
  failure.index = index;
  return failure;
}

FeedFailure device_failed(FeedError error, rhi::ResourceError resource, std::string_view what,
                          std::string_view detail) {
  FeedFailure failure{};
  failure.error = error;
  failure.resource = resource;
  failure.detail = std::string(what) + ": " + std::string(detail);
  return failure;
}

} // namespace

struct SkinnedInstances::State {
  // Each records one of the frame's compute passes.
  struct ShapePass {
    State* state{};
    void operator()(graph::RecordContext& context) const;
  };
  struct SkinPass {
    State* state{};
    void operator()(graph::RecordContext& context) const;
  };
  struct BoundsPass {
    State* state{};
    void operator()(graph::RecordContext& context) const;
  };
  // Copies the frame's particle runs from the upload buffer.
  struct ClothUpload {
    State* state{};
    void operator()(graph::RecordContext& context) const;
  };
  // One placed mesh's particles set this frame: `count` particles from
  // `first`, read from the upload buffer where the runs before it end.
  struct ParticleRun {
    std::uint32_t first{};
    std::uint32_t count{};
  };

  explicit State(const FeedCapacity& c)
      : capacity(c), bones(c.bone_transforms),
        particle_floats(std::size_t{c.cloth_particles} * kClothParticleFloats, 0.0F) {
    particle_packed.reserve(particle_floats.size());
  }

  FeedCapacity capacity{};
  rhi::Ref<rhi::ComputePipeline> shape{};
  rhi::Ref<rhi::ComputePipeline> skin{};
  rhi::Ref<rhi::ComputePipeline> bounds{};
  BoneBuffer bones;
  BoneBufferGpu bones_gpu{};
  rhi::Ref<rhi::Buffer> copies{};
  // The kernels' views of every copy, every delta and every box.
  rhi::Ref<rhi::UnorderedAccessView> copies_storage{};
  std::uint64_t copy_used{};
  rhi::Ref<rhi::Buffer> deltas{};
  rhi::Ref<rhi::ShaderResourceView> deltas_view{};
  rhi::Ref<rhi::UnorderedAccessView> deltas_storage{};
  std::uint64_t delta_used{};
  rhi::Ref<rhi::Buffer> boxes{};
  rhi::Ref<rhi::ShaderResourceView> boxes_view{};
  rhi::Ref<rhi::UnorderedAccessView> boxes_storage{};
  std::uint32_t boxes_used{};
  // The particle buffer, its sampled view and its host-side image.
  rhi::Ref<rhi::Buffer> particles{};
  rhi::Ref<rhi::ShaderResourceView> particles_view{};
  std::vector<float> particle_floats{};
  std::uint32_t particles_used{};
  // The frame declared last: its particle runs, their packed floats, the
  // upload buffer and both buffers' handles.
  std::vector<ParticleRun> particle_runs{};
  std::vector<float> particle_packed{};
  rhi::Ref<rhi::Buffer> particle_upload{};
  graph::BufferHandle particles_handle{};
  graph::BufferHandle particle_upload_handle{};
  std::vector<Entry> entries{};
  // The frame declared last: its dispatches.
  std::vector<ShapeDispatch> shape_dispatches{};
  std::vector<SkinDispatch> dispatches{};
  std::vector<BoundsDispatch> bounds_dispatches{};
  std::vector<std::uint32_t> bounds_groups{};
  ShapePass shape_pass{this};
  SkinPass skin_pass{this};
  BoundsPass bounds_pass{this};
  ClothUpload cloth_upload{this};
};

struct SkinnedInstancesAccess {
  using State = SkinnedInstances::State;
  [[nodiscard]] static State& state(SkinnedInstances& feed) noexcept { return *feed.state_; }
  [[nodiscard]] static const State& state(const SkinnedInstances& feed) noexcept {
    return *feed.state_;
  }
  static void set(SkinnedInstances& feed, std::unique_ptr<State> state) noexcept {
    feed.state_ = std::move(state);
  }
};

namespace {
using FeedState = SkinnedInstancesAccess::State;
} // namespace

SkinnedInstances::SkinnedInstances() = default;
SkinnedInstances::SkinnedInstances(SkinnedInstances&&) noexcept = default;
SkinnedInstances& SkinnedInstances::operator=(SkinnedInstances&&) noexcept = default;
SkinnedInstances::~SkinnedInstances() = default;

namespace {

// A buffer of `size` bytes readable and writable by shaders, holding
// `initial` when it is not empty.
rhi::BufferResult feed_buffer(rhi::Device& device, std::uint64_t size,
                              std::span<const std::byte> initial, std::string_view name) {
  rhi::BufferDescription description{};
  description.size = std::max(size, kMinimumBufferBytes);
  description.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess;
  description.initial_access = rhi::kShaderResourceMask;
  description.debug_name = name;
  if (initial.empty()) {
    return device.create_buffer(description);
  }
  return device.create_buffer(description, initial);
}

// A buffer the frame's copy pass writes and the kernels read.
rhi::BufferResult copied_buffer(rhi::Device& device, std::uint64_t size, std::string_view name) {
  rhi::BufferDescription description{};
  description.size = std::max(size, kMinimumBufferBytes);
  description.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDestination;
  description.initial_access = rhi::kShaderResourceMask;
  description.debug_name = name;
  return device.create_buffer(description);
}

// Contract 2c for a group that gets a copy.
bool layout_supported(const VertexStreamLayout& layout) noexcept {
  if (layout.stream_count != 2U) {
    return false;
  }
  bool position = false;
  bool normal = false;
  bool slots = false;
  bool weights = false;
  for (std::size_t i = 0; i < layout.attribute_count; ++i) {
    const VertexAttributeDescription& a = layout.attributes[i];
    if (a.stream == 0U) {
      switch (a.attribute) {
      case VertexAttribute::Position:
        position = a.type == VertexElementType::Float3;
        break;
      case VertexAttribute::Normal:
        normal = a.type == VertexElementType::Short4Norm;
        break;
      case VertexAttribute::Tangent:
        if (a.type != VertexElementType::Short4Norm) {
          return false;
        }
        break;
      default:
        return false;
      }
    } else if (a.attribute == VertexAttribute::BoneSlots) {
      slots = a.type == VertexElementType::UByte4;
    } else if (a.attribute == VertexAttribute::BoneWeights) {
      weights = a.type == VertexElementType::UByte4Norm;
    }
  }
  return position && normal && slots && weights;
}

} // namespace

namespace {

// Reads one kernel's artifact and makes its pipeline (contract 1).
FeedFailure make_kernel(rhi::Device& device, const std::filesystem::path& shader_directory,
                        std::string_view name, rhi::Ref<rhi::ComputePipeline>& out) {
  shaders::ArtifactFile artifact;
  const shaders::ArtifactFileFailure read =
      shaders::read_artifact_file(shader_directory, name, shaders::PermutationId{0}, artifact);
  if (!read.ok()) {
    FeedFailure failure = failed(FeedError::ArtifactFailed);
    failure.detail = shaders::artifact_file_failure_text(read, name);
    return failure;
  }
  rhi::ComputePipelineResult pipeline =
      device.compute_pipeline(rhi::ComputePipelineDescription{&artifact.artifact, name});
  if (!pipeline.ok()) {
    FeedFailure failure = failed(FeedError::PipelineFailed);
    failure.detail = std::string(name) + ": " + std::string(pipeline.detail());
    return failure;
  }
  out = std::move(pipeline.value());
  return {};
}

// A sampled and a storage view of the whole of `buffer`.
FeedFailure whole_views(rhi::Device& device, const rhi::Ref<rhi::Buffer>& buffer,
                        std::string_view what, rhi::Ref<rhi::ShaderResourceView>* sampled,
                        rhi::Ref<rhi::UnorderedAccessView>& storage) {
  if (sampled != nullptr) {
    rhi::ShaderResourceViewResult viewed =
        device.create_shader_resource_view(buffer, rhi::BufferViewDescription{});
    if (!viewed.ok()) {
      return device_failed(FeedError::BufferFailed, viewed.error(),
                           std::string(what) + "'s sampled view", viewed.detail());
    }
    *sampled = std::move(viewed.value());
  }
  rhi::UnorderedAccessViewResult written =
      device.create_unordered_access_view(buffer, rhi::BufferViewDescription{});
  if (!written.ok()) {
    return device_failed(FeedError::BufferFailed, written.error(),
                         std::string(what) + "'s storage view", written.detail());
  }
  storage = std::move(written.value());
  return {};
}

} // namespace

FeedFailure create_skinned_instances(rhi::Device& device,
                                     const std::filesystem::path& shader_directory,
                                     const FeedCapacity& capacity, SkinnedInstances& out) {
  out = SkinnedInstances{};
  auto state = std::make_unique<FeedState>(capacity);
  const std::array<std::pair<std::string_view, rhi::Ref<rhi::ComputePipeline>*>, 3> kernels{
      {{kShapeShader, &state->shape},
       {kSkinShader, &state->skin},
       {kBoundsShader, &state->bounds}}};
  for (const auto& [name, pipeline] : kernels) {
    if (FeedFailure made = make_kernel(device, shader_directory, name, *pipeline); !made.ok()) {
      return made;
    }
  }
  rhi::BufferResult copies = feed_buffer(device, capacity.copy_bytes, {}, "geometry feed copies");
  if (!copies.ok()) {
    return device_failed(FeedError::BufferFailed, copies.error(), "the copy buffer",
                         copies.detail());
  }
  state->copies = std::move(copies.value());
  if (FeedFailure viewed =
          whole_views(device, state->copies, "the copy buffer", nullptr, state->copies_storage);
      !viewed.ok()) {
    return viewed;
  }
  if (capacity.delta_bytes != 0U) {
    const std::vector<std::byte> zeros(
        static_cast<std::size_t>(std::max(capacity.delta_bytes, kMinimumBufferBytes)),
        std::byte{0});
    rhi::BufferResult deltas =
        feed_buffer(device, capacity.delta_bytes, zeros, "geometry feed deltas");
    if (!deltas.ok()) {
      return device_failed(FeedError::BufferFailed, deltas.error(), "the delta buffer",
                           deltas.detail());
    }
    state->deltas = std::move(deltas.value());
    if (FeedFailure viewed = whole_views(device, state->deltas, "the delta buffer",
                                         &state->deltas_view, state->deltas_storage);
        !viewed.ok()) {
      return viewed;
    }
  }
  // Every box starts empty: minimum above maximum.
  const std::uint64_t box_bytes = std::max<std::uint64_t>(capacity.boxes, 1U) * kBoxBytes;
  std::vector<float> empty(static_cast<std::size_t>(box_bytes / sizeof(float)));
  for (std::size_t k = 0; k < empty.size(); ++k) {
    empty[k] = (k % kBoxFloats) < 3U ? std::numeric_limits<float>::max()
                                     : -std::numeric_limits<float>::max();
  }
  rhi::BufferResult boxes = feed_buffer(
      device, box_bytes, std::as_bytes(std::span<const float>(empty)), "geometry feed boxes");
  if (!boxes.ok()) {
    return device_failed(FeedError::BufferFailed, boxes.error(), "the box buffer", boxes.detail());
  }
  state->boxes = std::move(boxes.value());
  if (FeedFailure viewed = whole_views(device, state->boxes, "the box buffer", &state->boxes_view,
                                       state->boxes_storage);
      !viewed.ok()) {
    return viewed;
  }
  rhi::BufferResult particles = copied_buffer(
      device, std::uint64_t{capacity.cloth_particles} * kParticleBytes, "geometry feed particles");
  if (!particles.ok()) {
    return device_failed(FeedError::BufferFailed, particles.error(), "the particle buffer",
                         particles.detail());
  }
  rhi::ShaderResourceViewResult particles_view =
      device.create_shader_resource_view(particles.value(), rhi::BufferViewDescription{});
  if (!particles_view.ok()) {
    return device_failed(FeedError::BufferFailed, particles_view.error(),
                         "the particle buffer's sampled view", particles_view.detail());
  }
  state->particles = std::move(particles.value());
  state->particles_view = std::move(particles_view.value());
  SkinnedInstancesAccess::set(out, std::move(state));
  return {};
}

namespace {

// A table the kernels read: `bytes` uploaded once, with a sampled view;
// `what` names it in a failure and is its debug name.
FeedFailure make_table(rhi::Device& device, std::span<const std::byte> bytes, std::string_view what,
                       rhi::Ref<rhi::Buffer>& buffer, rhi::Ref<rhi::ShaderResourceView>& view) {
  std::vector<std::byte> padded(bytes.begin(), bytes.end());
  padded.resize(std::max<std::size_t>(padded.size(), kMinimumBufferBytes), std::byte{0});
  rhi::BufferDescription table{};
  table.size = padded.size();
  table.usage = rhi::BufferUsage::ShaderResource;
  table.initial_access = rhi::kShaderResourceMask;
  table.debug_name = what;
  rhi::BufferResult made = device.create_buffer(table, padded);
  if (!made.ok()) {
    return device_failed(FeedError::TableFailed, made.error(), what, made.detail());
  }
  rhi::ShaderResourceViewResult viewed =
      device.create_shader_resource_view(made.value(), rhi::BufferViewDescription{});
  if (!viewed.ok()) {
    return device_failed(FeedError::TableFailed, viewed.error(), std::string(what) + "'s view",
                         viewed.detail());
  }
  buffer = std::move(made.value());
  view = std::move(viewed.value());
  return {};
}

} // namespace

FeedFailure add_skinned_instance(SkinnedInstances& feed, rhi::Device& device,
                                 const SkinnedMeshDescription& description, SkinnedInstanceId& id) {
  FeedState& state = SkinnedInstancesAccess::state(feed);
  const MeshAssetView& mesh = *description.mesh;
  const MeshResources& resources = *description.resources;
  // a. A skinned mesh, and its bone maps within the skeleton.
  if (mesh.skeleton_id().empty() || description.bone_count == 0U) {
    return failed(FeedError::MeshNotSkinned);
  }
  for (std::uint32_t m = 0; m < mesh.bone_map_count(); ++m) {
    const MeshBoneMapRecord map = mesh.bone_map(m);
    for (std::uint32_t e = 0; e < map.entry_count; ++e) {
      if (mesh.bone_entry(map.first_entry + e) >= description.bone_count) {
        return failed(FeedError::BoneMapEntryOutOfRange, m);
      }
    }
  }
  // Every draw of a group with BoneSlots has a bone map, since its slots
  // index that map.
  for (std::uint32_t d = 0; d < mesh.draw_count(); ++d) {
    if (mesh.draw(d).bone_map != kNoBoneMap) {
      continue;
    }
    const VertexStreamLayout layout = mesh.layout(mesh.group(resources.draws[d].group));
    for (std::size_t a = 0; a < layout.attribute_count; ++a) {
      if (layout.attributes[a].attribute == VertexAttribute::BoneSlots) {
        return failed(FeedError::DrawBoneMapMissing, d);
      }
    }
  }
  // Every particle a bound group's records name is one of the model's
  // cloth.
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const MeshGroupRecord group = mesh.group(g);
    if (group.cloth_binding_offset == kNoClothBinding) {
      continue;
    }
    for (std::uint32_t v = 0; v < group.vertex_count; ++v) {
      const MeshClothBindingRecord record = mesh.cloth_binding(group, v);
      if (std::any_of(record.particles.begin(), record.particles.end(),
                      [&](std::uint32_t i) { return i >= description.cloth_particle_count; })) {
        return failed(FeedError::ClothParticleOutOfRange, g);
      }
    }
  }
  // b. Each shaped group's morph set.
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const MeshGroupRecord group = mesh.group(g);
    if (group.morph_set == kNoMorphSet) {
      continue;
    }
    if (group.morph_set >= description.morph_sets.size()) {
      return failed(FeedError::MorphSetMissing, g);
    }
    const MorphTargetsView& set = description.morph_sets[group.morph_set];
    if (set.header().vertex_count != group.vertex_count) {
      return failed(FeedError::MorphSetMismatch, g);
    }
    if (set.target_count() > kMaxShapeTargets) {
      return failed(FeedError::TooManyTargets, g);
    }
  }
  // Which draws are bound whole to one bone: those whose clusters carry
  // one.
  std::vector<bool> bone_bound(mesh.draw_count(), false);
  for (std::uint32_t c = 0; c < mesh.cluster_count(); ++c) {
    const MeshClusterRecord cluster = mesh.cluster(c);
    if (cluster.bone != kNoClusterBone) {
      bone_bound[cluster.draw] = true;
    }
  }
  Entry entry{};
  entry.groups.resize(mesh.group_count());
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const MeshGroupRecord group = mesh.group(g);
    GroupEntry& out = entry.groups[g];
    out.shaped = group.morph_set != kNoMorphSet;
    bool weighted = false;
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      weighted = weighted || !bone_bound[d];
    }
    out.bound = group.cloth_binding_offset != kNoClothBinding;
    out.has_copy = out.shaped || weighted || out.bound;
    out.block = resources.groups[g].block;
    // c. The layout the kernel reads.
    if (out.has_copy && !layout_supported(mesh.layout(group))) {
      return failed(FeedError::StreamLayoutUnsupported, g);
    }
  }
  // d. Room, then the device objects, then the bone range, so a refusal
  // keeps nothing.
  if (state.entries.size() >= state.capacity.placed_meshes) {
    return failed(FeedError::InstancesFull);
  }
  if (std::uint64_t{2} * description.bone_count >
      std::uint64_t{state.bones.capacity()} - state.bones.used()) {
    return failed(FeedError::BoneRangeFull);
  }
  const std::uint64_t boxes = 2ULL * (std::uint64_t{mesh.draw_count()} + mesh.cluster_count());
  if (boxes > std::uint64_t{state.capacity.boxes} - state.boxes_used) {
    return failed(FeedError::BoxesFull);
  }
  std::uint64_t copy_end = state.copy_used;
  std::uint64_t delta_end = state.delta_used;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const MeshGroupRecord group = mesh.group(g);
    GroupEntry& out = entry.groups[g];
    if (out.has_copy) {
      out.copy_offset = align_up(copy_end);
      out.copy_size = std::uint64_t{group.vertex_count} * group.stride0;
      copy_end = out.copy_offset + out.copy_size;
    }
  }
  // The kernel addresses both buffers by 32-bit byte offsets, so room past
  // them is no room.
  if (copy_end > std::min(state.capacity.copy_bytes, kAddressableBytes)) {
    return failed(FeedError::CopyFull);
  }
  std::vector<std::uint64_t> delta_offsets(mesh.group_count(), 0U);
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    if (entry.groups[g].shaped) {
      delta_offsets[g] = align_up(delta_end);
      delta_end =
          delta_offsets[g] + (std::uint64_t{mesh.group(g).vertex_count} * kDeltaVertexBytes);
    }
  }
  if (delta_end > std::min(state.capacity.delta_bytes, kAddressableBytes)) {
    return failed(FeedError::DeltaFull);
  }
  if (description.cloth_particle_count >
      std::uint64_t{state.capacity.cloth_particles} - state.particles_used) {
    return failed(FeedError::ClothFull);
  }
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    GroupEntry& out = entry.groups[g];
    if (out.has_copy) {
      const rhi::BufferViewDescription range{out.copy_offset, out.copy_size};
      rhi::ShaderResourceViewResult viewed =
          device.create_shader_resource_view(state.copies, range);
      if (!viewed.ok()) {
        FeedFailure failure =
            device_failed(FeedError::TableFailed, viewed.error(), "a copy's view", viewed.detail());
        failure.index = g;
        return failure;
      }
      out.copy_view = std::move(viewed.value());
    }
    out.delta_offset = delta_offsets[g];
  }
  std::vector<std::uint32_t> entries(std::max(mesh.header().bone_entry_count, 1U), 0U);
  for (std::uint32_t e = 0; e < mesh.header().bone_entry_count; ++e) {
    entries[e] = mesh.bone_entry(e);
  }
  if (FeedFailure made = make_table(device, std::as_bytes(std::span<const std::uint32_t>(entries)),
                                    "the bone map table", entry.bone_map, entry.bone_map_view);
      !made.ok()) {
    return made;
  }
  // Each shaped group's delta block, target after target as cooked, and its
  // target names.
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const MeshGroupRecord group = mesh.group(g);
    GroupEntry& out = entry.groups[g];
    out.vertex_count = group.vertex_count;
    if (!out.shaped) {
      continue;
    }
    const MorphTargetsView& set = description.morph_sets[group.morph_set];
    std::vector<std::byte> block;
    for (std::uint32_t t = 0; t < set.target_count(); ++t) {
      const std::span<const std::byte> deltas = set.deltas(t);
      block.insert(block.end(), deltas.begin(), deltas.end());
      const std::string_view name = set.name(t);
      out.target_slices.emplace_back(static_cast<std::uint32_t>(out.target_text.size()),
                                     static_cast<std::uint32_t>(name.size()));
      out.target_text.append(name);
    }
    if (FeedFailure made =
            make_table(device, block, "a morph set's delta block", out.morph, out.morph_view);
        !made.ok()) {
      made.index = g;
      return made;
    }
  }
  entry.draws.reserve(mesh.draw_count());
  for (std::uint32_t d = 0; d < mesh.draw_count(); ++d) {
    const MeshDrawRecord draw = mesh.draw(d);
    DrawEntry out{};
    out.group = resources.draws[d].group;
    out.base_vertex = draw.base_vertex;
    out.first_vertex = draw.base_vertex + draw.min_index;
    out.vertex_count = draw.vertex_count;
    out.map_first = draw.bone_map == kNoBoneMap ? 0U : mesh.bone_map(draw.bone_map).first_entry;
    out.bone_bound = bone_bound[d];
    entry.draws.push_back(out);
  }
  // The bounds kernel's tables: the indices of every group with a weighted
  // draw, each group's run starting on a whole word, and the range words of
  // each weighted draw's clusters, draw by draw (geometry_bounds.hlsl).
  std::vector<std::uint16_t> indices;
  std::vector<std::uint32_t> index_first(mesh.group_count(), 0U);
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const MeshGroupRecord group = mesh.group(g);
    bool weighted = false;
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      weighted = weighted || !bone_bound[d];
    }
    if (!weighted) {
      continue;
    }
    indices.resize((indices.size() + 1U) & ~std::size_t{1});
    index_first[g] = static_cast<std::uint32_t>(indices.size());
    const std::span<const std::byte> bytes = mesh.index_bytes(group);
    const std::size_t at = indices.size();
    indices.resize(at + (bytes.size() / sizeof(std::uint16_t)));
    std::memcpy(indices.data() + at, bytes.data(), bytes.size());
  }
  std::vector<std::uint32_t> ranges(std::size_t{mesh.draw_count()} * kDrawWords, 0U);
  for (std::uint32_t d = 0; d < mesh.draw_count(); ++d) {
    const DrawEntry& draw = entry.draws[d];
    const GroupEntry& group = entry.groups[draw.group];
    const std::size_t first =
        (ranges.size() - (std::size_t{mesh.draw_count()} * kDrawWords)) / kClusterWords;
    std::uint32_t count = 0;
    if (!draw.bone_bound) {
      const MeshGroupRecord record = mesh.group(draw.group);
      const VertexStreamLayout layout = mesh.layout(record);
      std::uint32_t position_offset = 0;
      for (std::size_t a = 0; a < layout.attribute_count; ++a) {
        if (layout.attributes[a].attribute == VertexAttribute::Position) {
          position_offset = layout.attributes[a].offset;
        }
      }
      for (std::uint32_t c = 0; c < mesh.cluster_count(); ++c) {
        const MeshClusterRecord cluster = mesh.cluster(c);
        if (cluster.draw != d) {
          continue;
        }
        const std::array<std::uint32_t, kClusterWords> words{
            c,
            index_first[draw.group] + cluster.first_index,
            cluster.index_count,
            group.copy_view->buffer_index().value,
            (draw.base_vertex * record.stride0) + position_offset,
            record.stride0,
            record.vertex_count - std::min(record.vertex_count, draw.base_vertex),
            0U};
        ranges.insert(ranges.end(), words.begin(), words.end());
        ++count;
      }
    }
    ranges[std::size_t{d} * kDrawWords] = static_cast<std::uint32_t>(first);
    ranges[(std::size_t{d} * kDrawWords) + 1U] = count;
  }
  entry.cluster_count = mesh.cluster_count();
  entry.first_cluster = description.first_cluster;
  entry.cluster_words = static_cast<std::uint32_t>(
      (ranges.size() - (std::size_t{mesh.draw_count()} * kDrawWords)) / kClusterWords);
  if (FeedFailure made = make_table(device, std::as_bytes(std::span<const std::uint16_t>(indices)),
                                    "the index table", entry.indices, entry.indices_view);
      !made.ok()) {
    return made;
  }
  if (FeedFailure made = make_table(device, std::as_bytes(std::span<const std::uint32_t>(ranges)),
                                    "the range table", entry.ranges, entry.ranges_view);
      !made.ok()) {
    return made;
  }
  // The bound groups' binding records, group after group.
  std::vector<MeshClothBindingRecord> records;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    GroupEntry& out = entry.groups[g];
    if (!out.bound) {
      continue;
    }
    const MeshGroupRecord group = mesh.group(g);
    out.binding_first = static_cast<std::uint32_t>(records.size());
    for (std::uint32_t v = 0; v < group.vertex_count; ++v) {
      records.push_back(mesh.cloth_binding(group, v));
    }
  }
  if (!records.empty()) {
    if (FeedFailure made =
            make_table(device, std::as_bytes(std::span<const MeshClothBindingRecord>(records)),
                       "the binding table", entry.bindings, entry.bindings_view);
        !made.ok()) {
      return made;
    }
  }
  const BoneBufferError allocated = state.bones.allocate(description.bone_count, entry.range);
  if (allocated != BoneBufferError::None) {
    return failed(FeedError::BoneRangeFull);
  }
  entry.box_base = state.boxes_used;
  state.boxes_used += static_cast<std::uint32_t>(boxes);
  entry.particle_first = state.particles_used;
  entry.particle_count = description.cloth_particle_count;
  state.particles_used += description.cloth_particle_count;
  state.copy_used = copy_end;
  state.delta_used = delta_end;
  id = SkinnedInstanceId{static_cast<std::uint32_t>(state.entries.size())};
  state.dispatches.reserve(state.dispatches.capacity() + mesh.draw_count());
  state.shape_dispatches.reserve(state.shape_dispatches.capacity() + mesh.group_count());
  state.bounds_dispatches.reserve(state.bounds_dispatches.capacity() + 1U);
  state.bounds_groups.reserve(state.bounds_groups.capacity() + 1U);
  state.particle_runs.reserve(state.particle_runs.capacity() + 1U);
  state.entries.push_back(std::move(entry));
  return {};
}

void begin_feed_frame(SkinnedInstances& feed) noexcept {
  FeedState& state = SkinnedInstancesAccess::state(feed);
  state.bones.begin_frame();
  for (Entry& entry : state.entries) {
    entry.pose_set = false;
    entry.cloth_set = false;
  }
}

FeedFailure set_pose(SkinnedInstances& feed, SkinnedInstanceId id,
                     std::span<const float> transforms) {
  FeedState& state = SkinnedInstancesAccess::state(feed);
  if (!id.valid() || id.index >= state.entries.size()) {
    return failed(FeedError::IdInvalid);
  }
  Entry& entry = state.entries[id.index];
  switch (state.bones.upload(entry.range, transforms)) {
  case BoneBufferError::None:
    entry.pose_set = true;
    return {};
  case BoneBufferError::SizeMismatch:
    return failed(FeedError::PoseSizeMismatch);
  case BoneBufferError::UploadedTwice:
    return failed(FeedError::PoseSetTwice);
  case BoneBufferError::Full:
  case BoneBufferError::CountInvalid:
  case BoneBufferError::RangeInvalid:
    break;
  }
  return failed(FeedError::IdInvalid);
}

// Contract 3: the placed mesh's particles into the host-side image, for the
// frame's upload.
FeedFailure set_cloth(SkinnedInstances& feed, SkinnedInstanceId id,
                      std::span<const float> particles) {
  FeedState& state = SkinnedInstancesAccess::state(feed);
  if (!id.valid() || id.index >= state.entries.size()) {
    return failed(FeedError::IdInvalid);
  }
  Entry& entry = state.entries[id.index];
  if (particles.size() != std::size_t{entry.particle_count} * kClothParticleFloats) {
    return failed(FeedError::ClothSizeMismatch);
  }
  if (entry.cloth_set) {
    return failed(FeedError::ClothSetTwice);
  }
  std::copy(
      particles.begin(), particles.end(),
      state.particle_floats.begin() +
          static_cast<std::ptrdiff_t>(std::size_t{entry.particle_first} * kClothParticleFloats));
  entry.cloth_set = true;
  entry.cloth_ever_set = true;
  return {};
}

// Contract 3: each shaped group's targets bound to the tracks, held for the
// frame and kept until the next call.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/Animation/AnimationRuntime.cpp:2763-2842
FeedFailure set_tracks(SkinnedInstances& feed, SkinnedInstanceId id,
                       std::span<const std::string_view> names, std::span<const float> values) {
  FeedState& state = SkinnedInstancesAccess::state(feed);
  if (!id.valid() || id.index >= state.entries.size()) {
    return failed(FeedError::IdInvalid);
  }
  if (names.size() != values.size()) {
    return failed(FeedError::TrackCountMismatch);
  }
  for (GroupEntry& group : state.entries[id.index].groups) {
    if (!group.shaped) {
      continue;
    }
    std::array<std::string_view, kMaxShapeTargets> targets{};
    const std::size_t count = group.target_slices.size();
    for (std::size_t t = 0; t < count; ++t) {
      targets.at(t) = std::string_view(group.target_text)
                          .substr(group.target_slices[t].first, group.target_slices[t].second);
    }
    group.binding = bind_shape_weights(std::span<const std::string_view>(targets).first(count),
                                       names, values, state.capacity.max_shape_weight);
  }
  return {};
}

namespace {

// Contract 4a: a shaped group's shape dispatch, the frame's binding as its
// weights.
ShapeDispatch shape_block(const FeedState& state, const GroupEntry& group) {
  ShapeDispatch block{};
  block.deltas = group.morph_view->buffer_index();
  block.output = state.deltas_storage->storage_buffer_index();
  block.vertex_count = group.vertex_count;
  block.target_count = static_cast<std::uint32_t>(group.target_slices.size());
  for (std::uint32_t t = 0; t < kMaxShapeTargets; ++t) {
    shaders::Float4& row = block.weights[t / 4U];
    const float weight = group.binding.weights.at(t);
    switch (t % 4U) {
    case 0:
      row.x = weight;
      break;
    case 1:
      row.y = weight;
      break;
    case 2:
      row.z = weight;
      break;
    default:
      row.w = weight;
      break;
    }
  }
  block.output_offset = static_cast<std::uint32_t>(group.delta_offset);
  return block;
}

// Contract 5: the skinning dispatch of one draw of a group with a copy.
SkinDispatch skin_block(const FeedState& state, const Entry& entry, const DrawEntry& draw,
                        shaders::BufferIndex bones) {
  const GroupEntry& group = entry.groups[draw.group];
  const std::uint32_t current = state.bones.slots(entry.range) & 1U;
  SkinDispatch block{};
  block.streams = group.block;
  block.streams.base_vertex = draw.base_vertex;
  block.delta = group.shaped ? state.deltas_view->buffer_index() : shaders::BufferIndex{};
  block.bone_map = entry.bone_map_view->buffer_index();
  block.bones = bones;
  block.output = state.copies_storage->storage_buffer_index();
  block.output_offset = static_cast<std::uint32_t>(group.copy_offset);
  block.delta_offset = static_cast<std::uint32_t>(group.delta_offset);
  block.first_vertex = draw.first_vertex;
  block.vertex_count = draw.vertex_count;
  block.map_first = draw.map_first;
  block.bone_first = entry.range.first + (current * entry.range.bone_count);
  block.flags = (group.shaped ? kSkinHasDelta : 0U) | (draw.bone_bound ? kSkinNoBones : 0U);
  if (group.bound && entry.cloth_ever_set) {
    block.flags |= kSkinHasCloth;
    block.particles = state.particles_view->buffer_index();
    block.bindings = entry.bindings_view->buffer_index();
    block.particle_first = entry.particle_first;
    block.binding_first = group.binding_first;
  }
  return block;
}

// The first box of a placed mesh's slot: its draws' boxes, then its
// clusters'.
std::uint32_t slot_first(const Entry& entry, std::uint32_t slot) noexcept {
  const auto per_slot = static_cast<std::uint32_t>(entry.draws.size()) + entry.cluster_count;
  return entry.box_base + (slot * per_slot);
}

// Contract 6: the bounds dispatch of a placed mesh, into its slot `slot`.
BoundsDispatch bounds_block(const FeedState& state, const Entry& entry, std::uint32_t slot) {
  BoundsDispatch block{};
  block.ranges = entry.ranges_view->buffer_index();
  block.indices = entry.indices_view->buffer_index();
  block.boxes = state.boxes_storage->storage_buffer_index();
  block.cluster_count = entry.cluster_words;
  block.instance_box_first = slot_first(entry, slot);
  block.box_first = block.instance_box_first + static_cast<std::uint32_t>(entry.draws.size());
  block.draw_count = static_cast<std::uint32_t>(entry.draws.size());
  return block;
}

graph::BufferHandle import_kept(graph::FrameGraph& graph, rhi::Buffer& buffer) {
  const graph::BufferHandle handle = graph.import_buffer(
      graph::ImportedBuffer{&buffer, rhi::kShaderResourceMask, rhi::kShaderResourceMask});
  graph.mark_history(handle);
  return handle;
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Shaders/Private/GpuSkinCacheComputeShader.usf:247-256, 351, 359-369, 372-385
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/SkeletalRenderGPUSkin.cpp:134-140, 863, 3141
FeedFailure declare_feed_frame(SkinnedInstances& feed, rhi::Device& device,
                               graph::FrameGraph& graph, FeedFrame& frame) {
  FeedState& state = SkinnedInstancesAccess::state(feed);
  frame = FeedFrame{};
  // The particle runs set this frame and their upload buffer, made before
  // anything is declared so that a refusal declares nothing.
  state.particle_runs.clear();
  state.particle_packed.clear();
  for (const Entry& entry : state.entries) {
    if (entry.cloth_set && entry.particle_count != 0U) {
      state.particle_runs.push_back({entry.particle_first, entry.particle_count});
      const auto first =
          state.particle_floats.begin() +
          static_cast<std::ptrdiff_t>(std::size_t{entry.particle_first} * kClothParticleFloats);
      state.particle_packed.insert(
          state.particle_packed.end(), first,
          first + static_cast<std::ptrdiff_t>(std::size_t{entry.particle_count} *
                                              kClothParticleFloats));
    }
  }
  state.particle_upload = {};
  if (!state.particle_runs.empty()) {
    rhi::BufferDescription description{};
    description.size = state.particle_packed.size() * sizeof(float);
    description.usage = rhi::BufferUsage::CopySource;
    description.initial_access = rhi::Access::CopySource;
    description.debug_name = "geometry feed particle upload";
    rhi::BufferResult created = device.create_buffer(
        description, std::as_bytes(std::span<const float>(state.particle_packed)));
    if (!created.ok()) {
      return device_failed(FeedError::BufferFailed, created.error(), "the particle upload",
                           created.detail());
    }
    state.particle_upload = std::move(created.value());
  }
  const BoneUploadFailure uploaded =
      declare_bone_upload(device, state.bones, state.bones_gpu, graph);
  if (!uploaded.ok()) {
    FeedFailure failure = failed(FeedError::BufferFailed);
    failure.resource = uploaded.resource;
    failure.detail = "the bone buffer: " + uploaded.detail;
    return failure;
  }
  frame.bones = state.bones_gpu.handle;
  frame.bones_index = state.bones_gpu.view->buffer_index();
  frame.pose_uploads = static_cast<std::uint32_t>(state.bones_gpu.runs.size());
  frame.copies = import_kept(graph, *state.copies);
  frame.boxes = import_kept(graph, *state.boxes);
  frame.boxes_index = state.boxes_view->buffer_index();
  const graph::BufferHandle deltas =
      state.deltas ? import_kept(graph, *state.deltas) : graph::BufferHandle{};
  state.particles_handle = import_kept(graph, *state.particles);
  frame.cloth_uploads = static_cast<std::uint32_t>(state.particle_runs.size());
  if (!state.particle_runs.empty()) {
    state.particle_upload_handle = graph.import_buffer(graph::ImportedBuffer{
        state.particle_upload.get(), rhi::Access::CopySource, rhi::Access::CopySource});
    const std::array<graph::BufferUse, 2> uses{
        graph::BufferUse{state.particles_handle, graph::Access::CopyDestination},
        graph::BufferUse{state.particle_upload_handle, graph::Access::CopySource}};
    graph.add_pass(graph::PassDeclaration{
        "geometry feed particle upload", graph::PassKind::Copy, {}, uses, state.cloth_upload});
  }

  state.shape_dispatches.clear();
  state.dispatches.clear();
  state.bounds_dispatches.clear();
  state.bounds_groups.clear();
  for (Entry& entry : state.entries) {
    // a. A shape dispatch where the binding moved since the group's last.
    bool shaped_now = false;
    for (GroupEntry& group : entry.groups) {
      if (group.shaped && shape_weights_differ(group.binding, group.dispatched)) {
        state.shape_dispatches.push_back(shape_block(state, group));
        group.dispatched = group.binding;
        shaped_now = true;
      }
    }
    // b and c. Dispatched when posed, its cloth set, shaped or new;
    // otherwise nothing.
    entry.box_previous_differs = false;
    if (!entry.pose_set && !entry.cloth_set && !shaped_now && entry.dispatched_before) {
      continue;
    }
    if (entry.dispatched_before) {
      entry.box_slot ^= 1U;
      entry.box_previous_differs = true;
    }
    entry.dispatched_before = true;
    ++frame.dispatched_meshes;
    for (const DrawEntry& draw : entry.draws) {
      if (entry.groups[draw.group].has_copy) {
        state.dispatches.push_back(skin_block(state, entry, draw, frame.bones_index));
      }
    }
    state.bounds_dispatches.push_back(bounds_block(state, entry, entry.box_slot));
    state.bounds_groups.push_back(static_cast<std::uint32_t>(entry.draws.size()));
  }
  frame.shape_dispatches = static_cast<std::uint32_t>(state.shape_dispatches.size());
  frame.skin_dispatches = static_cast<std::uint32_t>(state.dispatches.size());

  if (!state.shape_dispatches.empty()) {
    const std::array<graph::BufferUse, 1> uses{
        graph::BufferUse{deltas, graph::Access::ComputeWrite}};
    graph.add_pass(graph::PassDeclaration{
        "geometry feed shapes", graph::PassKind::Compute, {}, uses, state.shape_pass});
  }
  if (!state.dispatches.empty()) {
    std::array<graph::BufferUse, 4> uses{
        graph::BufferUse{frame.bones, graph::Access::Sampled},
        graph::BufferUse{frame.copies, graph::Access::ComputeWrite},
        graph::BufferUse{state.particles_handle, graph::Access::Sampled}, graph::BufferUse{}};
    std::size_t use_count = 3;
    if (deltas.valid()) {
      uses[use_count++] = graph::BufferUse{deltas, graph::Access::Sampled};
    }
    graph.add_pass(graph::PassDeclaration{"geometry feed skinning",
                                          graph::PassKind::Compute,
                                          {},
                                          std::span<const graph::BufferUse>(uses).first(use_count),
                                          state.skin_pass});
  }
  if (!state.bounds_dispatches.empty()) {
    const std::array<graph::BufferUse, 2> uses{
        graph::BufferUse{frame.copies, graph::Access::Sampled},
        graph::BufferUse{frame.boxes, graph::Access::ComputeWrite}};
    graph.add_pass(graph::PassDeclaration{
        "geometry feed bounds", graph::PassKind::Compute, {}, uses, state.bounds_pass});
  }
  return {};
}

void SkinnedInstances::State::ShapePass::operator()(graph::RecordContext& context) const {
  rhi::CommandList& list = context.list();
  list.set_compute_pipeline(*state->shape);
  for (const ShapeDispatch& block : state->shape_dispatches) {
    list.set_draw_block(block);
    list.dispatch(rhi::DispatchArguments{
        (block.vertex_count + kShapeGroupSize - 1U) / kShapeGroupSize, 1, 1});
  }
}

void SkinnedInstances::State::SkinPass::operator()(graph::RecordContext& context) const {
  rhi::CommandList& list = context.list();
  list.set_compute_pipeline(*state->skin);
  for (const SkinDispatch& block : state->dispatches) {
    list.set_draw_block(block);
    list.dispatch(
        rhi::DispatchArguments{(block.vertex_count + kSkinGroupSize - 1U) / kSkinGroupSize, 1, 1});
  }
}

void SkinnedInstances::State::ClothUpload::operator()(graph::RecordContext& context) const {
  rhi::Buffer* source = context.buffer(state->particle_upload_handle);
  rhi::Buffer* destination = context.buffer(state->particles_handle);
  std::uint64_t offset = 0;
  for (const ParticleRun& run : state->particle_runs) {
    const std::uint64_t bytes = std::uint64_t{run.count} * kParticleBytes;
    context.list().copy_buffer(
        *source, *destination,
        rhi::BufferCopy{offset, std::uint64_t{run.first} * kParticleBytes, bytes});
    offset += bytes;
  }
}

// One thread group per draw (geometry_bounds.hlsl).
void SkinnedInstances::State::BoundsPass::operator()(graph::RecordContext& context) const {
  rhi::CommandList& list = context.list();
  list.set_compute_pipeline(*state->bounds);
  for (std::size_t k = 0; k < state->bounds_dispatches.size(); ++k) {
    list.set_draw_block(state->bounds_dispatches[k]);
    list.dispatch(rhi::DispatchArguments{state->bounds_groups[k], 1, 1});
  }
}

DrawDeformation draw_deformation(const SkinnedInstances& feed, SkinnedInstanceId id,
                                 std::uint32_t draw) noexcept {
  const FeedState& state = SkinnedInstancesAccess::state(feed);
  const Entry& entry = state.entries[id.index];
  const DrawEntry& drawn = entry.draws[draw];
  const GroupEntry& group = entry.groups[drawn.group];
  DrawDeformation out{};
  if (group.has_copy) {
    out.deformed_current = group.copy_view->buffer_index().value;
    out.deformed_previous = out.deformed_current;
  }
  out.bone_first = entry.range.first;
  out.bone_count = entry.range.bone_count;
  out.bone_slot = state.bones.slots(entry.range);
  if (drawn.bone_bound) {
    return out;
  }
  const auto draws = static_cast<std::uint32_t>(entry.draws.size());
  const std::uint32_t current = slot_first(entry, entry.box_slot);
  const std::uint32_t previous =
      entry.box_previous_differs ? slot_first(entry, entry.box_slot ^ 1U) : current;
  // Unsigned arithmetic wraps modulo 2^32, as the record's offset is read.
  out.box_current = current + draw;
  out.box_previous = previous + draw;
  out.cluster_box_current = current + draws - entry.first_cluster;
  out.cluster_box_previous = previous + draws - entry.first_cluster;
  return out;
}

CopyRange copy_range(const SkinnedInstances& feed, SkinnedInstanceId id,
                     std::uint32_t group) noexcept {
  const FeedState& state = SkinnedInstancesAccess::state(feed);
  const GroupEntry& entry = state.entries[id.index].groups[group];
  if (!entry.has_copy) {
    return {};
  }
  return CopyRange{state.copies.get(), entry.copy_offset, entry.copy_size};
}

Bounds bone_bound_box(const Bounds& box,
                      std::span<const float, kBoneTransformFloats> bone) noexcept {
  if (box.min[0] > box.max[0] || box.min[1] > box.max[1] || box.min[2] > box.max[2]) {
    return box;
  }
  Bounds out{};
  for (std::uint32_t k = 0; k < 8U; ++k) {
    const std::array<float, 3> corner{(k & 1U) != 0U ? box.max[0] : box.min[0],
                                      (k & 2U) != 0U ? box.max[1] : box.min[1],
                                      (k & 4U) != 0U ? box.max[2] : box.min[2]};
    for (std::size_t r = 0; r < 3; ++r) {
      const float value = bone[r * 4] * corner[0] + bone[r * 4 + 1] * corner[1] +
                          bone[r * 4 + 2] * corner[2] + bone[r * 4 + 3];
      out.min[r] = k == 0U ? value : std::min(out.min[r], value);
      out.max[r] = k == 0U ? value : std::max(out.max[r], value);
    }
  }
  return out;
}

} // namespace bw::geometry

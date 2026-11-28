#ifndef BW_RENDERING_GEOMETRY_SKINNED_INSTANCES_HPP
#define BW_RENDERING_GEOMETRY_SKINNED_INSTANCES_HPP

#include "bw/rendering/geometry/bone_buffer.hpp"
#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/mesh_resources.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/weight_binding.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/shaders/parameter_block.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>

// Responsibility: the geometry feed (docs/architecture/geometry.md): the
// registry of placed skinned meshes, each with its bone range, its copies
// of stream 0, its delta buffers, its cloth particle range and its boxes,
// and the frame's work declared into a frame graph before culling: the
// pose and particle uploads, the shape, skinning and bounds dispatches.
// Every pass afterwards fetches the copy as if the mesh were rigid; no
// raster vertex shader skins or morphs.
//
// Terms. A placed mesh is one mesh under one pose: the scene holds one
// instance per draw of it (bw/rendering/scene/instance.hpp), and the feed
// holds one entry for all of them. A draw is weighted when its clusters
// carry no bone, and bound whole to one bone when they do (mesh_asset.hpp,
// cluster record). A group is shaped when it names a morph set, and bound
// when it has a cloth binding (mesh_asset.hpp, rule 15).
//
// Contract.
//   1. create_skinned_instances reads the three kernels' artifacts from
//      `shader_directory` and makes their pipelines (ArtifactFailed,
//      PipelineFailed), its copy, delta and box buffers and their views
//      (BufferFailed), and fixes the capacities: placed meshes, bone
//      transforms, boxes, copy bytes and delta bytes. Nothing grows.
//   2. add_skinned_instance(feed, device, description, id) registers a
//      placed mesh, in this order, each failure ending it with nothing
//      kept:
//      a. the mesh has a skeleton id and description.bone_count is not 0
//         (MeshNotSkinned); every bone map entry is below bone_count
//         (BoneMapEntryOutOfRange, index the map); every draw of a group
//         whose layout has BoneSlots has a bone map (DrawBoneMapMissing,
//         index the draw), since its slots index that map;
//         every particle index of every bound group's binding records is
//         below description.cloth_particle_count (ClothParticleOutOfRange,
//         index the group): a binding names only particles of the model's
//         cloth, and a model with no cloth has a count of 0;
//      b. for each shaped group, description.morph_sets holds its set
//         (MorphSetMissing, index the group) with the group's vertex
//         count (MorphSetMismatch) and at most kMaxShapeTargets targets
//         (TooManyTargets);
//      c. each group that gets a copy (below) has stream 0 holding
//         Position as float3, Normal as short4n and, when the layout has
//         one, Tangent as short4n, and nothing else, with BoneSlots as
//         ubyte4 and BoneWeights as ubyte4n in stream 1
//         (StreamLayoutUnsupported, index the group);
//      d. a bone range of 2 * bone_count transforms (BoneRangeFull), one
//         box per draw and per cluster in each of two slots (BoxesFull),
//         a copy of stream 0 for every group that is shaped or has a
//         weighted draw (CopyFull), a delta buffer of kShapeDeltaFloats
//         floats a vertex for every shaped group, holding zeros
//         (DeltaFull), a particle range of description.cloth_particle_count
//         particles when it is not 0 (ClothFull), and the tables the
//         kernels read, the bound groups' binding records among them
//         (TableFailed, with the device's error and detail). A full
//         registry is InstancesFull.
//      A group that is neither shaped nor bound nor has a weighted draw
//      gets no copy: its draws read the mesh's own stream 0 and a bone. A
//      bound group gets a copy.
//      Nothing is skipped or drawn in bind pose in place of a refused
//      registration (geometry.md, invariant 13).
//   3. A frame, in this order: begin_feed_frame(feed); for each placed
//      mesh whose pose animation marked changed, set_pose(feed, id,
//      transforms); for each placed mesh,
//      set_tracks(feed, id, names, values) with animation's published
//      tracks, every frame; for each placed mesh whose cloth has stepped
//      at least once, set_cloth(feed, id, particles) with the cloth's
//      latest output, every frame, not only the frame after a step;
//      declare_feed_frame(feed, device, graph, frame); then
//      draw_deformation for each draw, written into the scene's records
//      before the instance upload is declared.
//      set_pose uploads into the bone buffer (bone_buffer.hpp, contract
//      3; PoseSizeMismatch, PoseSetTwice). set_cloth uploads `particles`,
//      cloth_particle_count particles of kClothParticleFloats floats
//      (deformation_shaders.hpp, contract 3a), into the placed mesh's
//      particle range (ClothSizeMismatch otherwise, nothing written; at
//      most once a frame, ClothSetTwice); the upload is declared with the
//      bone buffer's. set_tracks binds each shaped
//      group's targets (weight_binding.hpp, contract 1, with the feed's
//      maximum shape weight) and holds the result for the frame
//      (TrackCountMismatch when the spans' sizes differ). A placed mesh
//      whose tracks are not set in a frame keeps the binding of its last
//      set_tracks; before the first, no target is active.
//   4. What declare_feed_frame declares, for each placed mesh:
//      a. the shape dispatch of a shaped group when the frame's binding
//         and that of the group's last shape dispatch differ
//         (shape_weights_differ; before the first, the binding with no
//         active target): the group's delta buffer is rewritten whole,
//         by deformation_shaders.hpp's contract 2, so a group whose last
//         active target stopped being active is rewritten to zero once;
//      b. the placed mesh is dispatched when its pose was set this frame,
//         when its cloth was set this frame, when a shape dispatch of one
//         of its groups is declared this frame, or when it has not been
//         dispatched before. A placed mesh with cloth is therefore
//         dispatched every frame once its cloth has stepped. For a
//         dispatched placed mesh, the skinning dispatch of every draw of
//         every group with a copy writes the group's current copy
//         (contract 5), and the bounds dispatch writes its boxes
//         (contract 6);
//      c. a placed mesh that is not dispatched declares nothing: its
//         copies and boxes stay those of its last dispatch.
//      The bone buffer's upload is declared first (bone_buffer.hpp,
//      contract 5). `frame` is filled with the bone buffer's, the box
//      buffer's and the copy buffer's handles in `graph` and their
//      indices in the buffer array, and with the counts of what was
//      declared. Every pass whose shaders fetch a copy, a bone or a box
//      declares the handle Sampled.
//      A device refusal is BufferFailed with the device's error and
//      detail and nothing declared.
//   5. The copy. Vertex v of a group, in stream 0's own layout at v times
//      stream 0's stride. With p, n, t the vertex's stored position,
//      normal and tangent (t.w kept as stored), d_p and d_n the group's
//      delta for v (zero when the group is not shaped):
//        p' = p + d_p
//        n' = normalize(n + d_n) when the group is shaped, else n
//        t' = normalize(t - n' * dot(t, n')) when the group is shaped,
//             else t
//      For a weighted draw, with w_i the vertex's four stored weights
//      over 255, as stored and not renormalized, and B_i the current
//      transform of the skeleton bone the draw's bone map gives for slot
//      i (deformation_shaders.hpp, contract 1):
//        position = sum of w_i * (B_i applied to p')
//        normal   = normalize(sum of w_i * (B_i's three-by-three * n'))
//        tangent  = normalize(sum of w_i * (B_i's three-by-three * t'))
//      For a draw bound whole to one bone: position p', normal n',
//      tangent t'; the bone is every pass's vertex shader's to apply
//      (bw/rendering/scene/draw_records.hpp, contract 2a).
//      For a vertex of a bound group, after it is skinned as above, with
//      its binding record (mesh_asset.hpp, rule 15) of particles i = 0 to 2
//      and, from this frame's particles (contract 3, set_cloth), P_i and N_i
//      their positions and normals: a place of barycentrics b and distance
//      d is sum over i of b_i * (P_i + N_i * d); the simulated position s
//      is the place of the position's barycentrics and distance, its third
//      barycentric taken as 1 - b_0 - b_1 and not as stored (the normal
//      and tangent tips take all three as stored); the
//      simulated normal is normalize(the normal tip's place - s) and the
//      simulated tangent normalize(the tangent tip's place - s); and the
//      vertex's position, normal and tangent are lerp(skinned, simulated,
//      1 - blend), so a blend of 1 leaves the skinned vertex and 0 gives
//      the simulated one; the blended normal and tangent are not
//      renormalized. A vertex whose blend is 1 or above keeps its skinned
//      values and its record's places are not evaluated (the records
//      outside a garment hold zeros). The tangent's w is kept as stored. Before the
//      placed mesh's first set_cloth its bound vertices are the skinned
//      ones, as though every blend were 1.
//      Not built: the component's scale on the normal offsets; the model's
//      transform to the world is rigid and no character is scaled, so the
//      scale is 1 wherever the game reaches this.
//      Not built: a component-wide cloth blend weight on top of each
//      vertex's blend; no caller fades a whole cloth.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Shaders/Private/GpuSkinVertexFactory.ush:419-488, 650-766, 842-849
//      Normals and tangents are stored short4n, each component rounded to
//      the nearest of 32767 times its value. Nothing is recomputed from
//      triangles.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Shaders/Private/GpuSkinCacheComputeShader.usf:247-256, 351, 359-369, 384-385
//   6. The boxes, written by the bounds dispatch of a dispatched placed
//      mesh, in the placed mesh's own space (deformation_shaders.hpp,
//      contract 3). The box of a weighted draw's cluster is the minimum
//      and maximum of the current copy's positions over the vertices the
//      cluster's index range names. The box of a weighted draw is the
//      union of its clusters' boxes. A draw bound whole to one bone has no
//      box here: its clusters are culled by their cooked boxes under the
//      bone (bw/rendering/scene/culling.hpp, contract 2a) and its
//      instance's box is its publisher's (bone_bound_box below).
//      Minimum and maximum are order-independent, so a frame's boxes are
//      the same for the same pose whatever the dispatch order.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Shaders/Private/GpuSkinCacheComputeShader.usf:372-383
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Shaders/Private/Nanite/NaniteVertexDeformation.ush:255-277
//      Departs from that function for a weighted cluster: it moves the
//      cooked box by each influencing bone and takes the union; here the
//      box is the minimum and maximum of the cluster's skinned positions,
//      which the copy already holds and which is tighter. A cluster bound
//      whole to one bone is the source's case (bone_bound_box).
//      Omitted: the rounding of the box outward to whole units
//      (GpuSkinCacheComputeShader.usf:372-383); that is for the source's
//      integer atomics, and a lane here reduces floats.
//      Omitted: the padding by a template's maximum displacement at the feed
//      (geometry.md, invariant 9); culling pads each box as it tests it, so
//      the feed's boxes are unpadded.
//   7. draw_deformation(feed, id, draw) is what the scene's record of
//      that draw's instance holds this frame, valid after
//      declare_feed_frame:
//        deformed_current   the index of the view of the draw's group's
//                           copy, or kNoDeformation when the group has no
//                           copy;
//        deformed_previous  equal to deformed_current;
//        bone_first, bone_count, bone_slot  the placed mesh's bone range
//                           and BoneBuffer::slots of it;
//        box_current, cluster_box_current   for a weighted draw, the
//                           index of the draw's box in the slot the last
//                           bounds dispatch wrote, and the offset that,
//                           added modulo 2^32 to a cluster's index in the
//                           scene's cluster table (description
//                           .first_cluster plus its index in the mesh),
//                           gives that cluster's box; kNoDeformation for
//                           a draw bound whole to one bone;
//        box_previous, cluster_box_previous  the same for the other slot
//                           in the frame of a dispatch after the first,
//                           and equal to the current pair in every other
//                           frame (geometry.md, invariants 4 and 9).
//      Precondition: draw is below the mesh's draw count.
//      Omitted: the previous copy of positions (geometry.md, invariants 3
//      and 4; GPUSkinCache.h:266, GPUSkinCache.cpp:341, 1639-1668). Nothing
//      in the tree reads a motion vector, so one copy is kept and
//      deformed_previous names it.
//   8. bone_bound_box(box, bone) is the axis-aligned box of the eight
//      corners of `box` under the bone transform; an empty box stays
//      empty. A publisher makes the box of an instance whose draw is bound
//      whole to one bone as the union of this over the draw's clusters'
//      cooked boxes with the bone's current transform.
//   9. copy_range(feed, id, group) is the device buffer and byte range of
//      that group's copy, or a null buffer when the group has none; a
//      test reads the copy back through it.
//   A SkinnedInstances is movable and not copyable; the device outlives
//   it. One thread drives a feed.
//
// Omitted: the write-out buffers, the offset instances and the rebuild
// signal (geometry.md, invariants 11 and 12; GPUSkinCache.cpp and
// RayTracingDynamicGeometryUpdateManager.cpp). They feed acceleration
// structures and no target of the tree traces rays.
// Omitted: the release of a placed mesh's copies when it stops being
// dispatched (geometry.md, the Dispatched instance row). A placed mesh here
// keeps its copies for the feed's life; the game removes a character with
// its stage.
// Omitted: the per-section revision tracker that finds a position buffer by
// bone-buffer revision (GPUSkinCache.cpp:461-472, 1632-1649); animation's
// changed note states the same fact.
//
// Core guidelines read: I.1, E.27 (a named error per step, with the
// device's own failure beside it), C.21, R.1, R.3 (the description's
// pointers are observers for the call), F.20. Performance guidelines read:
// GPU.1 (a pose crosses to the device only when it changed; nothing is
// read back), GPU.6 (one skinning dispatch per draw, one bounds dispatch
// per placed mesh), GPU.9 (one copy buffer, one delta buffer and one box
// buffer, ranges inside each), GDSA.2, MEM.9 (everything is made at
// registration; a frame allocates nothing on the CPU).
namespace bw::geometry {
inline constexpr std::uint32_t kNoDeformation = 0xFFFFFFFFU;

// The nine geometry-feed fields of the scene's instance record, in the
// record's order.
struct DrawDeformation {
  std::uint32_t deformed_current{kNoDeformation};
  std::uint32_t deformed_previous{kNoDeformation};
  std::uint32_t bone_first{kNoDeformation};
  std::uint32_t bone_count{};
  std::uint32_t bone_slot{};
  std::uint32_t box_current{kNoDeformation};
  std::uint32_t box_previous{kNoDeformation};
  std::uint32_t cluster_box_current{kNoDeformation};
  std::uint32_t cluster_box_previous{kNoDeformation};
  [[nodiscard]] friend constexpr bool operator==(const DrawDeformation&,
                                                 const DrawDeformation&) noexcept = default;
};

// An axis-aligned box. Empty when min is above max on any axis.
struct Bounds {
  std::array<float, 3> min{};
  std::array<float, 3> max{};
};

[[nodiscard]] Bounds bone_bound_box(const Bounds& box,
                                    std::span<const float, kBoneTransformFloats> bone) noexcept;

struct FeedCapacity {
  std::uint32_t placed_meshes{};
  std::uint32_t bone_transforms{};
  std::uint32_t boxes{};
  std::uint64_t copy_bytes{};
  std::uint64_t delta_bytes{};
  std::uint32_t cloth_particles{};
  float max_shape_weight{kDefaultMaxShapeWeight};
};

// What add_skinned_instance reads. Observers for the call: the feed keeps
// what it needs.
struct SkinnedMeshDescription {
  const MeshAssetView* mesh{};
  const MeshResources* resources{};
  // Morph set n of the mesh ("<mesh id>.shapes.<n>") at index n.
  std::span<const MorphTargetsView> morph_sets{};
  // The skeleton's bone count.
  std::uint32_t bone_count{};
  // The index of the mesh's first cluster in the scene's cluster table.
  std::uint32_t first_cluster{};
  // The particle count of the model's cloth; 0 when it has none.
  std::uint32_t cloth_particle_count{};
  std::string_view debug_name{};
};

struct SkinnedInstanceId {
  std::uint32_t index{kNoDeformation};
  [[nodiscard]] constexpr bool valid() const noexcept { return index != kNoDeformation; }
  [[nodiscard]] friend constexpr bool operator==(SkinnedInstanceId,
                                                 SkinnedInstanceId) noexcept = default;
};

enum class FeedError : std::uint8_t {
  None,
  ArtifactFailed,
  PipelineFailed,
  MeshNotSkinned,
  BoneMapEntryOutOfRange,
  MorphSetMissing,
  MorphSetMismatch,
  TooManyTargets,
  StreamLayoutUnsupported,
  // A draw of a group with BoneSlots that has no bone map.
  DrawBoneMapMissing,
  InstancesFull,
  BoneRangeFull,
  BoxesFull,
  CopyFull,
  DeltaFull,
  TableFailed,
  BufferFailed,
  IdInvalid,
  PoseSizeMismatch,
  PoseSetTwice,
  TrackCountMismatch,
  // A binding record names a particle at or past cloth_particle_count.
  ClothParticleOutOfRange,
  ClothFull,
  ClothSizeMismatch,
  ClothSetTwice,
};

struct FeedFailure {
  FeedError error{FeedError::None};
  // The group or bone map concerned, or 0.
  std::uint32_t index{};
  // Set for TableFailed and BufferFailed, with the device's detail text;
  // the artifact's or pipeline's text for the first two.
  rhi::ResourceError resource{rhi::ResourceError::None};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == FeedError::None; }
};

// What a frame's declaration gives the passes after it.
struct FeedFrame {
  graph::BufferHandle bones{};
  shaders::BufferIndex bones_index{};
  graph::BufferHandle boxes{};
  shaders::BufferIndex boxes_index{};
  // The buffer every copy is a range of.
  graph::BufferHandle copies{};
  // What this frame declared (contract 4).
  std::uint32_t pose_uploads{};
  std::uint32_t cloth_uploads{};
  std::uint32_t shape_dispatches{};
  std::uint32_t dispatched_meshes{};
  std::uint32_t skin_dispatches{};
};

struct CopyRange {
  rhi::Buffer* buffer{};
  std::uint64_t offset{};
  std::uint64_t size{};
};

class SkinnedInstances {
public:
  SkinnedInstances();
  SkinnedInstances(const SkinnedInstances&) = delete;
  SkinnedInstances& operator=(const SkinnedInstances&) = delete;
  SkinnedInstances(SkinnedInstances&&) noexcept;
  SkinnedInstances& operator=(SkinnedInstances&&) noexcept;
  ~SkinnedInstances();

private:
  friend struct SkinnedInstancesAccess;
  struct State;
  std::unique_ptr<State> state_;
};

[[nodiscard]] FeedFailure create_skinned_instances(rhi::Device& device,
                                                   const std::filesystem::path& shader_directory,
                                                   const FeedCapacity& capacity,
                                                   SkinnedInstances& out);

[[nodiscard]] FeedFailure add_skinned_instance(SkinnedInstances& feed, rhi::Device& device,
                                               const SkinnedMeshDescription& description,
                                               SkinnedInstanceId& id);

void begin_feed_frame(SkinnedInstances& feed) noexcept;

[[nodiscard]] FeedFailure set_pose(SkinnedInstances& feed, SkinnedInstanceId id,
                                   std::span<const float> transforms);

[[nodiscard]] FeedFailure set_cloth(SkinnedInstances& feed, SkinnedInstanceId id,
                                    std::span<const float> particles);

[[nodiscard]] FeedFailure set_tracks(SkinnedInstances& feed, SkinnedInstanceId id,
                                     std::span<const std::string_view> names,
                                     std::span<const float> values);

[[nodiscard]] FeedFailure declare_feed_frame(SkinnedInstances& feed, rhi::Device& device,
                                             graph::FrameGraph& graph, FeedFrame& frame);

[[nodiscard]] DrawDeformation draw_deformation(const SkinnedInstances& feed, SkinnedInstanceId id,
                                               std::uint32_t draw) noexcept;

[[nodiscard]] CopyRange copy_range(const SkinnedInstances& feed, SkinnedInstanceId id,
                                   std::uint32_t group) noexcept;

} // namespace bw::geometry

#endif

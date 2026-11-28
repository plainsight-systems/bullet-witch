#ifndef BW_RENDERING_GEOMETRY_DEFORMATION_SHADERS_HPP
#define BW_RENDERING_GEOMETRY_DEFORMATION_SHADERS_HPP

#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/shaders/parameter_block.hpp"

#include <cstdint>
#include <string_view>

// Responsibility: the geometry feed's compute shaders as the engine
// declares them (docs/architecture/geometry.md, "The frame"): the shape,
// skinning and bounds kernels with their names and per-dispatch blocks, and
// the layouts of the four buffers other modules read: bone transforms, the
// per-vertex delta, the boxes and the cloth particles. The passes that run the kernels are
// skinned_instances.hpp's; this header names nothing of the RHI or the
// render graph, so the shader registry, which is compiled at configure
// time, reads it.
//
// Contract.
//   1. A bone transform is kBoneTransformFloats floats: three rows of four,
//      row r at floats 4r to 4r + 3, so a position p becomes
//      (dot(row0, (p, 1)), dot(row1, (p, 1)), dot(row2, (p, 1))) and a
//      direction is taken by the three leading floats of each row. It is
//      model space times inverse bind, in skeleton bone order
//      (docs/architecture/animation.md, "What is published").
//      Source: Unreal Engine, f45729c0b6f0, Engine/Shaders/Shared/SkinningDefinitions.h:5, 195, 218
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Shaders/Private/Skinning/SkinningDataDecode.ush:78-83
//      Omitted: the compressed 32-byte transform of
//      Skinning/SkinningDataDecode.ush:11-29; it is off in the source and no
//      character of the game has enough bones to need it.
//   2. A delta is kShapeDeltaFloats floats per vertex of a group: the
//      position delta then the normal delta, each the sum over the group's
//      active targets, in target order, of weight times the target's
//      stored delta. No atomic operation and no fixed-point step enters
//      the sum: one lane owns one vertex and adds in target order, so the
//      same weights give the same floats on every run of one device.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/SkeletalRenderGPUSkin.h:172-186 (six floats a vertex:
//      position delta, tangent-Z delta).
//      Omitted: the sparse bit-packed per-target vertex lists, the integer
//      InterlockedAdd accumulation and the normalize pass of
//      Engine/Shaders/Private/MorphTargets.usf:14-183. The game's sets are
//      dense, at most kMaxShapeTargets targets over at most a few thousand
//      vertices, so a lane per vertex sums them directly.
//   3. A box is kBoxFloats floats: the minimum then the maximum corner. An
//      empty box has its minimum above its maximum.
//   3a. A cloth particle is kClothParticleFloats floats: its position in
//      the model's space, then its unit normal in the model's space, as the
//      cloth step writes them (bw/cloth/simulation.hpp, step 9), in the
//      cloth asset's particle order.
//   4. The kernels. Each is a compute shader with no permutation, no
//      static block and no buffer block, entry main, with the per-dispatch
//      block named beside it:
//        kShapeShader   ShapeDispatch   one lane per vertex of a group
//        kSkinShader    SkinDispatch    one lane per vertex of a draw
//        kBoundsShader  BoundsDispatch  one lane per cluster
//      What each writes is skinned_instances.hpp's contract. Thread group
//      sizes and the layout of the cluster range words are the
//      implementation's, stated beside the kernels, and no test asserts
//      them.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Shaders/Private/GpuSkinCacheComputeShader.usf:240-258, 351-385
//      The skinning kernel also applies a group's cloth binding
//      (skinned_instances.hpp, contract 5).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Shaders/Private/GpuSkinVertexFactory.ush:419-470, 843-849
//      Omitted: the unlimited influence stream (:139-144), the
//      previous-position dispatch (GPUSkinCache.cpp:1921-1931) and the
//      recompute-tangents passes; the vertex format has four influences,
//      and nothing in the tree reads a previous position.
//      Omitted: the atomic minimum and maximum of
//      GpuSkinCacheComputeShader.usf:372-383. A cluster is at most 384
//      indices, so one lane reduces its own cluster with no atomic and in an
//      order that cannot change the result.
//
// Core guidelines read: I.1 (every input of a kernel is in its block or a
// buffer the block names), Con.5, C.131. Performance guidelines read:
// GDSA.2 (each reduction's order is fixed and stated), GPU.6 (one dispatch
// per group or draw, not per vertex batch), CACHE.2.
namespace bw::geometry {
inline constexpr std::string_view kShapeShader = "geometry_shape";
inline constexpr std::string_view kSkinShader = "geometry_skin";
inline constexpr std::string_view kBoundsShader = "geometry_bounds";

inline constexpr std::uint32_t kBoneTransformFloats = 12;
inline constexpr std::uint32_t kShapeDeltaFloats = 6;
inline constexpr std::uint32_t kBoxFloats = 6;
inline constexpr std::uint32_t kClothParticleFloats = 6;
// The targets of one morph set: the most any set of the game holds.
inline constexpr std::uint32_t kMaxShapeTargets = 16;

// SkinDispatch::flags.
// The delta buffer holds this group's deltas and is added before the bones.
inline constexpr std::uint32_t kSkinHasDelta = 1U << 0U;
// The draw is bound whole to one bone: no bone is applied, and the copy
// holds the shaped bind-pose vertex (docs/architecture/geometry.md,
// invariant 10).
inline constexpr std::uint32_t kSkinNoBones = 1U << 1U;
// The group has a cloth binding: each vertex is blended with its simulated
// place after it is skinned (skinned_instances.hpp, contract 5).
inline constexpr std::uint32_t kSkinHasCloth = 1U << 2U;

// Offsets: deltas 0, output 4, vertex_count 8, target_count 12, weights 16
// (four Float4: target t at row t / 4, component t % 4), output_offset 80,
// three reserved words; size 96. `deltas` is the morph set's delta block
// as cooked (morph_targets_asset.hpp): target-major, kMorphDeltaBytes a
// vertex. A target whose weight is 0 adds nothing. `output` is the feed's
// one delta buffer and output_offset the byte at which this group's
// deltas start in it.
struct alignas(shaders::kBlockAlignment) ShapeDispatch {
  shaders::BufferIndex deltas{};
  shaders::StorageBufferIndex output{};
  std::uint32_t vertex_count{};
  std::uint32_t target_count{};
  shaders::Array<shaders::Float4, 4> weights{};
  std::uint32_t output_offset{};
  std::uint32_t reserved0{};
  std::uint32_t reserved1{};
  std::uint32_t reserved2{};
};
inline constexpr std::uint32_t kShapeDispatchBytes = 96;
static_assert(sizeof(ShapeDispatch) == kShapeDispatchBytes);

// Offsets: streams 0 (the group's block with the draw's base vertex),
// delta 80, bone_map 84, bones 88, output 92, first_vertex 96 (the draw's
// first vertex in the group), vertex_count 100, map_first 104 (the draw's
// first entry in bone_map, 32-bit skeleton bone positions), bone_first 108
// (the first transform of the range's current slot), flags 112,
// output_offset 116, delta_offset 120, particles 124 (the feed's particle
// buffer), bindings 128 (the placed mesh's binding table), particle_first 132 (the
// placed mesh's first particle in it), binding_first 136 (the group's first
// record in the binding table, at its vertex 0), one reserved word; size
// 144. The four cloth words are read only when flags holds kSkinHasCloth.
// `output` is the feed's one copy buffer and output_offset the byte at
// which the group's copy of stream 0 starts in it, in stream 0's own
// layout; `delta` is the feed's one delta buffer and delta_offset the byte
// at which the group's deltas start. One view of each buffer serves every
// group, so the number of placed meshes is not bounded by a descriptor
// table.
struct alignas(shaders::kBlockAlignment) SkinDispatch {
  VertexStreams streams{};
  shaders::BufferIndex delta{};
  shaders::BufferIndex bone_map{};
  shaders::BufferIndex bones{};
  shaders::StorageBufferIndex output{};
  std::uint32_t first_vertex{};
  std::uint32_t vertex_count{};
  std::uint32_t map_first{};
  std::uint32_t bone_first{};
  std::uint32_t flags{};
  std::uint32_t output_offset{};
  std::uint32_t delta_offset{};
  shaders::BufferIndex particles{};
  shaders::BufferIndex bindings{};
  std::uint32_t particle_first{};
  std::uint32_t binding_first{};
  std::uint32_t reserved{};
};
inline constexpr std::uint32_t kSkinDispatchBytes = 144;
static_assert(sizeof(SkinDispatch) == kSkinDispatchBytes);

// Offsets: ranges 0 (the placed mesh's cluster range words), indices 4
// (the 16-bit indices its clusters name), boxes 8, cluster_count 12,
// box_first 16 (the placed mesh's first cluster box of the slot being
// written), instance_box_first 20, draw_count 24, reserved 28; size 32.
// Each cluster's range words name the copy its vertices are in.
struct alignas(shaders::kBlockAlignment) BoundsDispatch {
  shaders::BufferIndex ranges{};
  shaders::BufferIndex indices{};
  shaders::StorageBufferIndex boxes{};
  std::uint32_t cluster_count{};
  std::uint32_t box_first{};
  std::uint32_t instance_box_first{};
  std::uint32_t draw_count{};
  std::uint32_t reserved{};
};
inline constexpr std::uint32_t kBoundsDispatchBytes = 32;
static_assert(sizeof(BoundsDispatch) == kBoundsDispatchBytes);

} // namespace bw::geometry

using ShapeDispatch = bw::geometry::ShapeDispatch;
BW_PARAMETER_BLOCK_LAYOUT(ShapeDispatch, BW_PARAMETER_MEMBER(ShapeDispatch, deltas),
                          BW_PARAMETER_MEMBER(ShapeDispatch, output),
                          BW_PARAMETER_MEMBER(ShapeDispatch, vertex_count),
                          BW_PARAMETER_MEMBER(ShapeDispatch, target_count),
                          BW_PARAMETER_MEMBER(ShapeDispatch, weights),
                          BW_PARAMETER_MEMBER(ShapeDispatch, output_offset),
                          BW_PARAMETER_MEMBER(ShapeDispatch, reserved0),
                          BW_PARAMETER_MEMBER(ShapeDispatch, reserved1),
                          BW_PARAMETER_MEMBER(ShapeDispatch, reserved2));
using SkinDispatch = bw::geometry::SkinDispatch;
BW_PARAMETER_BLOCK_LAYOUT(
    SkinDispatch, BW_PARAMETER_MEMBER(SkinDispatch, streams),
    BW_PARAMETER_MEMBER(SkinDispatch, delta), BW_PARAMETER_MEMBER(SkinDispatch, bone_map),
    BW_PARAMETER_MEMBER(SkinDispatch, bones), BW_PARAMETER_MEMBER(SkinDispatch, output),
    BW_PARAMETER_MEMBER(SkinDispatch, first_vertex),
    BW_PARAMETER_MEMBER(SkinDispatch, vertex_count), BW_PARAMETER_MEMBER(SkinDispatch, map_first),
    BW_PARAMETER_MEMBER(SkinDispatch, bone_first), BW_PARAMETER_MEMBER(SkinDispatch, flags),
    BW_PARAMETER_MEMBER(SkinDispatch, output_offset),
    BW_PARAMETER_MEMBER(SkinDispatch, delta_offset), BW_PARAMETER_MEMBER(SkinDispatch, particles),
    BW_PARAMETER_MEMBER(SkinDispatch, bindings), BW_PARAMETER_MEMBER(SkinDispatch, particle_first),
    BW_PARAMETER_MEMBER(SkinDispatch, binding_first), BW_PARAMETER_MEMBER(SkinDispatch, reserved));
using BoundsDispatch = bw::geometry::BoundsDispatch;
BW_PARAMETER_BLOCK_LAYOUT(BoundsDispatch, BW_PARAMETER_MEMBER(BoundsDispatch, ranges),
                          BW_PARAMETER_MEMBER(BoundsDispatch, indices),
                          BW_PARAMETER_MEMBER(BoundsDispatch, boxes),
                          BW_PARAMETER_MEMBER(BoundsDispatch, cluster_count),
                          BW_PARAMETER_MEMBER(BoundsDispatch, box_first),
                          BW_PARAMETER_MEMBER(BoundsDispatch, instance_box_first),
                          BW_PARAMETER_MEMBER(BoundsDispatch, draw_count),
                          BW_PARAMETER_MEMBER(BoundsDispatch, reserved));

#endif

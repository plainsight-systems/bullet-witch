// The geometry feed's bounds kernel (bw/rendering/geometry/
// deformation_shaders.hpp, contracts 3 and 4; skinned_instances.hpp,
// contract 6): the boxes of one dispatched placed mesh, in its own space,
// from its current copies.
//
// Registry entry (src/engine/rendering/shaders/permutation.cpp,
// GeometryBounds): compute, entry main, no permutation, no static block, no
// buffer block, per-dispatch block BoundsDispatch.
//
// The dispatch is one thread group per draw of the placed mesh, so the draw
// is group.x; one lane per cluster of that draw (a draw with more clusters
// than the group's 64 lanes gives lane i its clusters i, i + 64, ...).
// A lane reads its cluster's index range, at most 384 indices, and takes
// the minimum and maximum of the copy's positions over the vertices they
// name, writing the box at box_first plus the cluster's index in the mesh.
// The group then writes the draw's box, the union of its lanes' boxes taken
// by lane 0 in lane order, at instance_box_first plus the draw. Minimum and
// maximum do not depend on the order they are taken in, and no atomic is
// used. A draw bound whole to one bone lists no cluster here: its box is
// written empty and its clusters' boxes are not written.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Shaders/Private/GpuSkinCacheComputeShader.usf:372-383
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Shaders/Private/Nanite/NaniteVertexDeformation.ush:255-277
// Omitted: the atomic minimum and maximum of GpuSkinCacheComputeShader.usf
// :372-383; a lane reduces its own cluster.
//
// Range words, raw 32-bit (the implementation's, deformation_shaders.hpp,
// contract 4), built by skinned_instances.cpp at registration:
//   draw d at d * 16: first cluster word, cluster word count, two zeros.
//   cluster word w at draw_count * 16 + w * 32: the cluster's index in the
//   mesh, its first index in `indices`, its index count, the buffer index of
//   its group's copy; then the byte of the draw's base vertex's position in
//   that copy, the copy's stride, the vertices from the base vertex to the
//   group's end, and a zero.
// `indices` holds 16-bit indices, two to a word, low half first. An index
// at or past the vertex count from the base is not read, so a box never
// reads past its copy.
#include "bw/bindless.hlsli"
#include "bw/generated/geometry_bounds.hlsli"

#define BW_BOUNDS_GROUP 64u
#define BW_DRAW_WORD_BYTES 16u
#define BW_CLUSTER_WORD_BYTES 32u
// deformation_shaders.hpp, kBoxFloats (six floats, 24 bytes).
#define BW_BOX_BYTES 24u
#define BW_FLOAT_MAX 3.402823466e+38

groupshared float3 g_lo[BW_BOUNDS_GROUP];
groupshared float3 g_hi[BW_BOUNDS_GROUP];

void bw_store_box(uint box, float3 lo, float3 hi) {
  RWByteAddressBuffer boxes = BW_STORAGE_BUFFER(BoundsDispatch.boxes);
  boxes.Store3(box * BW_BOX_BYTES, asuint(lo));
  boxes.Store3(box * BW_BOX_BYTES + 12u, asuint(hi));
}

uint bw_index(uint i) {
  const uint word = BW_BUFFER(BoundsDispatch.indices).Load((i >> 1) * 4u);
  return (i & 1u) != 0u ? word >> 16 : word & 0xFFFFu;
}

[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
  const uint draw = group.x;
  float3 draw_lo = float3(BW_FLOAT_MAX, BW_FLOAT_MAX, BW_FLOAT_MAX);
  float3 draw_hi = float3(-BW_FLOAT_MAX, -BW_FLOAT_MAX, -BW_FLOAT_MAX);
  if (draw < BoundsDispatch.draw_count) {
    const uint2 words = BW_BUFFER(BoundsDispatch.ranges).Load2(draw * BW_DRAW_WORD_BYTES);
    const uint clusters_base = BoundsDispatch.draw_count * BW_DRAW_WORD_BYTES;
    for (uint k = lane; k < words.y; k += BW_BOUNDS_GROUP) {
      const uint w = words.x + k;
      if (w >= BoundsDispatch.cluster_count) {
        break;
      }
      const uint4 a =
          BW_BUFFER(BoundsDispatch.ranges).Load4(clusters_base + w * BW_CLUSTER_WORD_BYTES);
      const uint4 b =
          BW_BUFFER(BoundsDispatch.ranges).Load4(clusters_base + w * BW_CLUSTER_WORD_BYTES + 16u);
      float3 lo = float3(BW_FLOAT_MAX, BW_FLOAT_MAX, BW_FLOAT_MAX);
      float3 hi = float3(-BW_FLOAT_MAX, -BW_FLOAT_MAX, -BW_FLOAT_MAX);
      for (uint i = 0; i < a.z; ++i) {
        const uint vertex = bw_index(a.y + i);
        if (vertex >= b.z) {
          continue;
        }
        const float3 p = asfloat(BW_BUFFER(a.w).Load3(b.x + vertex * b.y));
        lo = min(lo, p);
        hi = max(hi, p);
      }
      bw_store_box(BoundsDispatch.box_first + a.x, lo, hi);
      draw_lo = min(draw_lo, lo);
      draw_hi = max(draw_hi, hi);
    }
  }
  g_lo[lane] = draw_lo;
  g_hi[lane] = draw_hi;
  GroupMemoryBarrierWithGroupSync();
  if (lane == 0u && draw < BoundsDispatch.draw_count) {
    float3 lo = g_lo[0];
    float3 hi = g_hi[0];
    for (uint k = 1u; k < BW_BOUNDS_GROUP; ++k) {
      lo = min(lo, g_lo[k]);
      hi = max(hi, g_hi[k]);
    }
    bw_store_box(BoundsDispatch.instance_box_first + draw, lo, hi);
  }
}

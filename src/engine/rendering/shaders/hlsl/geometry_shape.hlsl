// The geometry feed's shape kernel (bw/rendering/geometry/
// deformation_shaders.hpp, contracts 2 and 4; skinned_instances.hpp,
// contract 4a): one lane per vertex of one shaped group, writing the
// vertex's six delta floats into the feed's one delta buffer at the group's
// output_offset.
//
// Registry entry (src/engine/rendering/shaders/permutation.cpp,
// GeometryShape): compute, entry main, no permutation, no static block, no
// buffer block, per-dispatch block ShapeDispatch.
//
// The morph set's delta block is target-major, 16 bytes a vertex: the
// position delta as four half-floats, then the normal delta as four
// half-floats (morph_targets_asset.hpp). A lane adds, in target order,
// weight times each target's stored position and normal delta; a target
// whose weight is 0 adds nothing and is not read. The sum is written
// whole, so a group whose targets all stopped is rewritten to zero. No
// atomic and no fixed-point step: the lane owns its vertex.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/SkeletalRenderGPUSkin.h:172-186
// Omitted: the sparse per-target vertex lists, the integer InterlockedAdd
// accumulation and the normalize pass of
// Engine/Shaders/Private/MorphTargets.usf:14-183; the game's sets are dense
// and small, so a lane per vertex sums them directly.
//
// The thread group is 64 lanes (the implementation's, deformation_shaders.hpp,
// contract 4).
#include "bw/bindless.hlsli"
#include "bw/generated/geometry_shape.hlsli"

// morph_targets_asset.hpp, kMorphDeltaBytes; deformation_shaders.hpp,
// kShapeDeltaFloats (six floats, 24 bytes).
#define BW_MORPH_DELTA_BYTES 16u
#define BW_SHAPE_DELTA_BYTES 24u

[numthreads(64, 1, 1)] void main(uint3 thread : SV_DispatchThreadID) {
  if (thread.x >= ShapeDispatch.vertex_count) {
    return;
  }
  const uint vertex = thread.x;
  float3 position = float3(0.0, 0.0, 0.0);
  float3 normal = float3(0.0, 0.0, 0.0);
  for (uint t = 0; t < ShapeDispatch.target_count; ++t) {
    const float weight = ShapeDispatch.weights[t >> 2][t & 3u];
    if (weight == 0.0) {
      continue;
    }
    const uint address = (t * ShapeDispatch.vertex_count + vertex) * BW_MORPH_DELTA_BYTES;
    const uint4 words = BW_BUFFER(ShapeDispatch.deltas).Load4(address);
    const float3 stored_position =
        float3(f16tof32(words.x), f16tof32(words.x >> 16), f16tof32(words.y));
    const float3 stored_normal =
        float3(f16tof32(words.z), f16tof32(words.z >> 16), f16tof32(words.w));
    position += weight * stored_position;
    normal += weight * stored_normal;
  }
  RWByteAddressBuffer output = BW_STORAGE_BUFFER(ShapeDispatch.output);
  const uint base = ShapeDispatch.output_offset + vertex * BW_SHAPE_DELTA_BYTES;
  output.Store3(base, asuint(position));
  output.Store3(base + 12u, asuint(normal));
}

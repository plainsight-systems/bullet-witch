// The geometry feed's skinning kernel (bw/rendering/geometry/
// deformation_shaders.hpp, contract 4; skinned_instances.hpp, contract 5):
// one lane per vertex of one draw, writing the draw's vertices of its
// group's copy of stream 0, in stream 0's own layout.
//
// Registry entry (src/engine/rendering/shaders/permutation.cpp,
// GeometrySkin): compute, entry main, no permutation, no static block, no
// buffer block, per-dispatch block SkinDispatch.
//
// A lane's vertex is first_vertex + its index, a vertex of the group. It
// reads the vertex's position (float3), normal and tangent (short4n) from
// the group's stream 0 and, for a weighted draw, its four bone slots
// (ubyte4) and weights (ubyte4n) from stream 1, at the offsets the
// attribute table gives; the registration checked those types. With
// kSkinHasDelta it adds the group's position delta, adds the normal delta
// and normalizes, and makes the tangent orthogonal to the normal again.
// Without kSkinNoBones it blends the four transforms the draw's bone map
// names for the slots, each weight as stored over 255 with no
// renormalization, and applies the blend to the position and its
// three-by-three to the normal and tangent, both normalized. Each
// normal and tangent component is written as the nearest of 32767 times its
// value; the fourth component of each is kept as stored.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Shaders/Private/GpuSkinCacheComputeShader.usf:247-256, 351, 359-369, 384-385
// Omitted: the unlimited influence stream, the previous position output
// and the recompute-tangents pass of that file; the game has four
// influences, and nothing reads a previous position.
// With kSkinHasCloth, after the vertex is skinned, it reads the vertex's
// binding record (mesh_asset.hpp, rule 15) at binding_first + vertex in the
// binding table and its three particles at particle_first + index in the
// particle buffer (deformation_shaders.hpp, contract 3a): the simulated
// position is the place of the position's barycentrics and distance, the
// simulated normal and tangent the normalized differences of their tips'
// places from it, and the vertex's position, normal and tangent are the
// lerp from the skinned ones to the simulated ones by 1 - blend, not
// normalized again. A blend of 1 leaves the skinned vertex as it is.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Shaders/Private/GpuSkinVertexFactory.ush:419-488, 650-766, 842-849
//
// The thread group is 64 lanes (the implementation's, deformation_shaders.hpp,
// contract 4).
#include "bw/bindless.hlsli"
#include "bw/generated/geometry_skin.hlsli"
#include "bw/vertex_fetch.hlsli"

// deformation_shaders.hpp: kSkinHasDelta, kSkinNoBones, kBoneTransformFloats
// (twelve floats, 48 bytes) and kShapeDeltaFloats (six floats, 24 bytes).
#define BW_SKIN_HAS_DELTA 1u
#define BW_SKIN_NO_BONES 2u
#define BW_BONE_TRANSFORM_BYTES 48u
#define BW_SHAPE_DELTA_BYTES 24u
// kSkinHasCloth; kClothParticleFloats (six floats, 24 bytes); a
// MeshClothBindingRecord (64 bytes: particles at 0, the position's
// barycentrics and distance at 12, the normal tip's at 28, the tangent
// tip's at 44, the blend at 60).
#define BW_SKIN_HAS_CLOTH 4u
#define BW_CLOTH_PARTICLE_BYTES 24u
#define BW_CLOTH_BINDING_BYTES 64u

// The rows of a bone transform (deformation_shaders.hpp, contract 1).
struct BwBoneRows {
  float4 r0;
  float4 r1;
  float4 r2;
};

BwBoneRows bw_bone_rows(uint transform) {
  const uint address = transform * BW_BONE_TRANSFORM_BYTES;
  BwBoneRows rows;
  rows.r0 = asfloat(BW_BUFFER(SkinDispatch.bones).Load4(address));
  rows.r1 = asfloat(BW_BUFFER(SkinDispatch.bones).Load4(address + 16u));
  rows.r2 = asfloat(BW_BUFFER(SkinDispatch.bones).Load4(address + 32u));
  return rows;
}

// Four signed 16-bit components, each the nearest of 32767 times xyz, and w
// as the stored 16 bits.
uint2 bw_pack_short4n(float3 v, uint stored_w) {
  const int3 c = int3(round(clamp(v, -1.0, 1.0) * 32767.0));
  return uint2((uint(c.x) & 0xFFFFu) | (uint(c.y) << 16), (uint(c.z) & 0xFFFFu) | (stored_w << 16));
}

float3 bw_unpack_short3n(uint2 words) {
  const int3 raw = int3(int(words.x << 16), int(words.x), int(words.y << 16)) >> 16;
  return max(-1.0, float3(raw) / 32767.0);
}

// A particle's position and normal in the model's space.
struct BwParticle {
  float3 position;
  float3 normal;
};

BwParticle bw_particle(uint index) {
  const uint address = (SkinDispatch.particle_first + index) * BW_CLOTH_PARTICLE_BYTES;
  BwParticle particle;
  particle.position = asfloat(BW_BUFFER(SkinDispatch.particles).Load3(address));
  particle.normal = asfloat(BW_BUFFER(SkinDispatch.particles).Load3(address + 12u));
  return particle;
}

// The place of barycentrics b and distance d (the four floats at `address`
// of the binding table) over the three particles. For the position the
// third barycentric is derived as 1 - b0 - b1 (`derive_third`); the normal
// and tangent tips take all three as stored (skinned_instances.hpp,
// contract 5).
float3 bw_cloth_place(uint address, BwParticle particles[3], bool derive_third) {
  float4 entry = asfloat(BW_BUFFER(SkinDispatch.bindings).Load4(address));
  if (derive_third) {
    entry.z = 1.0 - entry.x - entry.y;
  }
  float3 place = float3(0.0, 0.0, 0.0);
  [unroll] for (uint i = 0; i < 3u; ++i) {
    place += entry[i] * (particles[i].position + particles[i].normal * entry.w);
  }
  return place;
}

[numthreads(64, 1, 1)] void main(uint3 thread : SV_DispatchThreadID) {
  if (thread.x >= SkinDispatch.vertex_count) {
    return;
  }
  const uint vertex = SkinDispatch.first_vertex + thread.x;
  const uint position_word = BW_ATTRIBUTE_WORD(SkinDispatch.streams, BW_ATTRIBUTE_POSITION);
  const uint normal_word = BW_ATTRIBUTE_WORD(SkinDispatch.streams, BW_ATTRIBUTE_NORMAL);
  const uint tangent_word = BW_ATTRIBUTE_WORD(SkinDispatch.streams, BW_ATTRIBUTE_TANGENT);
  const bool has_tangent = tangent_word != BW_ATTRIBUTE_ABSENT;
  const BwVertexStream stream0 = BW_VERTEX_STREAM(SkinDispatch.streams, 0);

  float3 p = bw_load_float3(stream0, vertex, bw_attribute_offset(position_word));
  const uint2 normal_raw =
      BW_BUFFER(stream0.buffer).Load2(bw_vertex_address(stream0, vertex, bw_attribute_offset(normal_word)));
  float3 n = bw_unpack_short3n(normal_raw);
  uint2 tangent_raw = uint2(0u, 0u);
  float3 t = float3(0.0, 0.0, 0.0);
  if (has_tangent) {
    tangent_raw = BW_BUFFER(stream0.buffer)
                      .Load2(bw_vertex_address(stream0, vertex, bw_attribute_offset(tangent_word)));
    t = bw_unpack_short3n(tangent_raw);
  }

  if ((SkinDispatch.flags & BW_SKIN_HAS_DELTA) != 0u) {
    const uint address = SkinDispatch.delta_offset + vertex * BW_SHAPE_DELTA_BYTES;
    p += asfloat(BW_BUFFER(SkinDispatch.delta).Load3(address));
    n = normalize(n + asfloat(BW_BUFFER(SkinDispatch.delta).Load3(address + 12u)));
    if (has_tangent) {
      t = normalize(t - n * dot(t, n));
    }
  }

  if ((SkinDispatch.flags & BW_SKIN_NO_BONES) == 0u) {
    const uint slots_word = BW_ATTRIBUTE_WORD(SkinDispatch.streams, BW_ATTRIBUTE_BONE_SLOTS);
    const uint weights_word = BW_ATTRIBUTE_WORD(SkinDispatch.streams, BW_ATTRIBUTE_BONE_WEIGHTS);
    const uint4 slots = bw_load_ubyte4(BW_VERTEX_STREAM(SkinDispatch.streams, bw_attribute_stream(slots_word)), vertex,
                                       bw_attribute_offset(slots_word));
    const float4 weights = bw_load_ubyte4n(BW_VERTEX_STREAM(SkinDispatch.streams, bw_attribute_stream(weights_word)),
                                           vertex, bw_attribute_offset(weights_word));
    float4 r0 = float4(0.0, 0.0, 0.0, 0.0);
    float4 r1 = float4(0.0, 0.0, 0.0, 0.0);
    float4 r2 = float4(0.0, 0.0, 0.0, 0.0);
    for (uint i = 0; i < 4u; ++i) {
      const uint bone =
          BW_BUFFER(SkinDispatch.bone_map).Load((SkinDispatch.map_first + slots[i]) * 4u);
      const BwBoneRows rows = bw_bone_rows(SkinDispatch.bone_first + bone);
      r0 += weights[i] * rows.r0;
      r1 += weights[i] * rows.r1;
      r2 += weights[i] * rows.r2;
    }
    const float4 h = float4(p, 1.0);
    p = float3(dot(r0, h), dot(r1, h), dot(r2, h));
    n = normalize(float3(dot(r0.xyz, n), dot(r1.xyz, n), dot(r2.xyz, n)));
    if (has_tangent) {
      t = normalize(float3(dot(r0.xyz, t), dot(r1.xyz, t), dot(r2.xyz, t)));
    }
  }

  if ((SkinDispatch.flags & BW_SKIN_HAS_CLOTH) != 0u) {
    const uint record = (SkinDispatch.binding_first + vertex) * BW_CLOTH_BINDING_BYTES;
    const float blend = asfloat(BW_BUFFER(SkinDispatch.bindings).Load(record + 60u));
    if (blend < 1.0) {
      const uint3 indices = BW_BUFFER(SkinDispatch.bindings).Load3(record);
      BwParticle particles[3];
      particles[0] = bw_particle(indices.x);
      particles[1] = bw_particle(indices.y);
      particles[2] = bw_particle(indices.z);
      const float3 s = bw_cloth_place(record + 12u, particles, true);
      const float simulated = 1.0 - blend;
      p = lerp(p, s, simulated);
      n = lerp(n, normalize(bw_cloth_place(record + 28u, particles, false) - s), simulated);
      if (has_tangent) {
        t = lerp(t, normalize(bw_cloth_place(record + 44u, particles, false) - s), simulated);
      }
    }
  }

  RWByteAddressBuffer output = BW_STORAGE_BUFFER(SkinDispatch.output);
  const uint base = SkinDispatch.output_offset + vertex * stream0.stride;
  output.Store3(base + bw_attribute_offset(position_word), asuint(p));
  output.Store2(base + bw_attribute_offset(normal_word), bw_pack_short4n(n, normal_raw.y >> 16));
  if (has_tangent) {
    output.Store2(base + bw_attribute_offset(tangent_word),
                  bw_pack_short4n(t, tangent_raw.y >> 16));
  }
}

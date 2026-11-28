// The vertex stage of a shader that draws records
// (bw/rendering/scene/draw_records.hpp, contract 2): the draw's record, the
// instance it names, the pulled vertex and its clip position. The forward
// lit vertex shader (forward_lit_mesh.hlsl) and the depth vertex shader
// (depth_lit_mesh.hlsl) both take their clip position from
// bw_record_position, so the depth pass and the forward pass give a
// pixel the same depth and the forward pass can test depth Equal against
// what the depth pass wrote (bw/rendering/scene/depth_shaders.hpp,
// contract 2).
//
// A shader includes bw/bindless.hlsli, its generated include and
// bw/vertex_fetch.hlsli first. The generated include must declare the per-draw block RecordDraw, the static
// block View and the buffer blocks DrawRecord and InstanceRecord, whose
// loaders bw_load_DrawRecord and bw_load_InstanceRecord this file calls.
// BW_DRAW_INDEX is a vertex-stage input, so only a vertex shader includes
// this file; a pixel stage receives the instance index from it.
//
// The clip position is `precise`: the value and every operation that feeds
// it, the record's bone and the two matrix products from the loaded
// position on, are compiled without reassociation or fused multiply-add contraction, so two
// shaders that call this function compute the same bits whatever else
// each shader computes. Without it each shader is optimized on its own and
// the two may round differently.
#ifndef BW_SCENE_RECORD_DRAW_HLSLI
#define BW_SCENE_RECORD_DRAW_HLSLI

#include "bw/scene/records.hlsli"

// instance.hpp, kNone; deformation_shaders.hpp, kBoneTransformFloats (48
// bytes).
#define BW_RECORD_NONE 0xFFFFFFFFu
#define BW_RECORD_BONE_BYTES 48u

// The draw's record: the DrawRecord at RecordDraw.list_offset + the draw's
// index * kDrawRecordBytes in the record buffer. A draw the CPU issues
// binds a list of one record and reads index 0 (draw_records.hpp,
// contract 2).
BW_DrawRecord bw_record_draw() {
  return bw_load_DrawRecord(RecordDraw.records,
                            RecordDraw.list_offset + BW_DRAW_INDEX * BW_DRAW_RECORD_BYTES);
}

// The InstanceRecord at `instance` in the instance buffer (instance.hpp,
// contract 1: the index is the record's position).
BW_InstanceRecord bw_record_instance(uint instance) {
  return bw_load_InstanceRecord(RecordDraw.instances, instance * BW_INSTANCE_RECORD_BYTES);
}

// The vertex a draw reads: SV_VertexID + the instance's base vertex
// (vertex_streams.hpp).
uint bw_record_vertex(BW_InstanceRecord instance, uint vertex_id) {
  return vertex_id + instance.streams.base_vertex;
}

// The stream an attribute word of the instance's streams names: stream 0
// from the geometry feed's copy when the instance's deformed_current names
// one, at stream 0's own stride (draw_records.hpp, contract 2a; a group
// with a copy holds position, normal and tangent alone in stream 0,
// mesh_asset.hpp rule 12), and otherwise the mesh's own stream.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Shaders/Private/LocalVertexFactory.ush:180-198 (the pass-through factory fetches
// the cache's positions).
// Omitted: the previous position fetch and the frame-counter test
// (LocalVertexFactory.ush:1233-1250); nothing in the tree reads a
// motion vector.
BwVertexStream bw_record_stream(BW_InstanceRecord instance, uint word) {
  const uint stream = bw_attribute_stream(word);
  if (stream == 0u && instance.deformed_current != BW_RECORD_NONE) {
    return bw_make_vertex_stream(instance.deformed_current, instance.streams.stride0);
  }
  return BW_VERTEX_STREAM(instance.streams, stream);
}

// The bone a record's cluster is bound whole to, as three rows of four:
// the bone buffer's transform bone_first + current slot * bone_count +
// bone (draw_records.hpp, contract 2a). `present` is false for a record
// with no bone and for an instance with no bone range, and then no bone is
// applied.
struct BwRecordBone {
  bool present;
  float4 r0;
  float4 r1;
  float4 r2;
};

BwRecordBone bw_record_bone(BW_DrawRecord record, BW_InstanceRecord instance) {
  BwRecordBone bone;
  bone.present = record.bone != BW_RECORD_NONE && instance.bone_first != BW_RECORD_NONE;
  bone.r0 = float4(1.0, 0.0, 0.0, 0.0);
  bone.r1 = float4(0.0, 1.0, 0.0, 0.0);
  bone.r2 = float4(0.0, 0.0, 1.0, 0.0);
  if (bone.present) {
    const uint transform =
        instance.bone_first + (instance.bone_slot & 1u) * instance.bone_count + record.bone;
    const uint address = transform * BW_RECORD_BONE_BYTES;
    bone.r0 = asfloat(BW_BUFFER(RecordDraw.bones).Load4(address));
    bone.r1 = asfloat(BW_BUFFER(RecordDraw.bones).Load4(address + 16u));
    bone.r2 = asfloat(BW_BUFFER(RecordDraw.bones).Load4(address + 32u));
  }
  return bone;
}

// A direction under the bone's three-by-three, before the instance
// transform; unchanged when no bone is applied.
float3 bw_record_bone_direction(BwRecordBone bone, float3 v) {
  if (!bone.present) {
    return v;
  }
  return float3(dot(bone.r0.xyz, v), dot(bone.r1.xyz, v), dot(bone.r2.xyz, v));
}

// The vertex's position, float3 (lit_template.hpp, kLitPositionType).
float3 bw_record_object_position(BW_InstanceRecord instance, uint vertex) {
  const uint word = BW_ATTRIBUTE_WORD(instance.streams, BW_ATTRIBUTE_POSITION);
  return bw_load_float3(bw_record_stream(instance, word), vertex, bw_attribute_offset(word));
}

// A vertex's world and clip positions.
struct BwRecordPosition {
  float4 world;
  float4 clip;
};

// The world position is the position, under the record's bone when one is
// applied, as a row vector times object_to_world; the clip position is
// that times View.world_to_clip (forward_pass.hpp, contract 2;
// depth_shaders.hpp, contract 2; draw_records.hpp, contract 2a). All three
// are one precise chain from the object position, so every shader that
// calls this function computes the same clip position.
BwRecordPosition bw_record_position(BW_InstanceRecord instance, BwRecordBone bone,
                                    float3 position) {
  precise float3 placed = position;
  if (bone.present) {
    const float4 h = float4(position, 1.0);
    placed = float3(dot(bone.r0, h), dot(bone.r1, h), dot(bone.r2, h));
  }
  precise const float4 world = mul(float4(placed, 1.0), instance.object_to_world);
  precise const float4 clip = mul(world, View.world_to_clip);
  BwRecordPosition result;
  result.world = world;
  result.clip = clip;
  return result;
}

#endif

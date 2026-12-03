// The forward pass's lit vertex shader (bw/rendering/scene/forward_pass.hpp,
// contracts 1, 2 and 4): a mesh drawn from records with pulled vertices and
// no input layout (docs/architecture/shaders.md, invariant 5), its
// attributes moved to world space for forward_lit.hlsl.
//
// Registry entry (src/engine/rendering/shaders/permutation.cpp,
// ForwardLitMesh): name forward_lit_mesh, entry point main, vertex stage,
// the lit template's domain and predicate (lit_template.hpp), static blocks
// View and FixtureLight, per-draw block RecordDraw, buffer blocks
// DrawRecord and InstanceRecord; it reads no material.
//
// The draw's record and the instance it names are bw/scene/record_draw.hlsli's;
// the streams and object_to_world are the instance's. The vertex is
// SV_VertexID + streams.base_vertex (vertex_streams.hpp). It reads exactly
// the attributes of lit_vertex_attributes for its permutation: position
// float3 and normal short4n always, tangent short4n with BW_NORMAL_MAP,
// texture coordinate set 0 half2 with BW_BASE_COLOR_MAP or BW_NORMAL_MAP,
// texture coordinate set 1 half2 with BW_BASE_COLOR_1_MAP and colour 0
// ubyte4n with BW_VERTEX_COLOR, both passed on as read, and colour 2
// ubyte4n with BW_VERTEX_LIGHT, decoded here from its shared exponent
// (forward_pass.hpp, contract 2) so that the decoded light, not the bytes,
// is interpolated.
// The world and clip positions are bw_record_position's, the expression
// the depth vertex shader uses (depth_shaders.hpp, contract 2); the normal
// and the tangent's xyz go through object_to_world's upper 3x3 and leave
// unit length (a zero tangent stays zero), tangent.w passes through. The instance index leaves for the
// pixel stage unchanged.
#include "bw/bindless.hlsli"
#include "bw/generated/forward_lit_mesh.hlsli"
#include "bw/vertex_fetch.hlsli"
#include "bw/forward_lit.hlsli"
#include "bw/scene/record_draw.hlsli"

BwForwardLitVaryings main(uint vertex_id : SV_VertexID) {
  const BW_DrawRecord record = bw_record_draw();
  const BW_InstanceRecord instance = bw_record_instance(record.instance);
  const uint vertex = bw_record_vertex(instance, vertex_id);
  const float3x3 rotation = (float3x3)instance.object_to_world;

  const BwRecordBone bone = bw_record_bone(record, instance);
  const BwRecordPosition position =
      bw_record_position(instance, bone, bw_record_object_position(instance, vertex));
  const uint normal_word = BW_ATTRIBUTE_WORD(instance.streams, BW_ATTRIBUTE_NORMAL);
  const float4 normal = bw_load_short4n(bw_record_stream(instance, normal_word), vertex,
                                        bw_attribute_offset(normal_word));

  BwForwardLitVaryings output;
  output.position = position.clip;
  // A background instance stands at the far plane, a step of 2^-22 in
  // front of it so that rounding never carries it past the plane and out
  // of the clip volume: it passes the LessEqual test only where no surface
  // was drawn.
  // Source: Unreal Engine, f45729c0b6f0, Engine/Shaders/Private/BasePassVertexShader.usf:66-75
  // (a sky material's clip depth set to the far depth value).
  // Omitted: that source sets the far depth only under an orthographic
  // projection and draws its sky dome at its own depth otherwise; the
  // game's sky is small geometry around the camera, so it is set to the far
  // plane in every projection.
  if ((instance.kind_and_flags & BW_INSTANCE_BACKGROUND) != 0) {
    output.position.z = output.position.w * (1.0 - 1.0 / 4194304.0);
  }
  output.world_position = position.world.xyz;
  output.normal = normalize(mul(bw_record_bone_direction(bone, normal.xyz), rotation));
#if BW_NORMAL_MAP
  const uint tangent_word = BW_ATTRIBUTE_WORD(instance.streams, BW_ATTRIBUTE_TANGENT);
  const float4 tangent = bw_load_short4n(bw_record_stream(instance, tangent_word), vertex,
                                         bw_attribute_offset(tangent_word));
  // A stored tangent of zero (a draw whose vertices carry no tangent frame)
  // stays zero rather than becoming not a number: the pixel stage's
  // normal-map basis then holds the normal alone.
  // Source: Unreal Engine, f45729c0b6f0, Engine/Shaders/Private/LocalVertexFactory.ush:600-613
  // (the tangent basis carried to the pixel stage as transformed, not normalized).
  const float3 world_tangent = mul(bw_record_bone_direction(bone, tangent.xyz), rotation);
  const float tangent_length = length(world_tangent);
  output.tangent = float4(tangent_length > 0.0 ? world_tangent / tangent_length : world_tangent,
                          tangent.w);
#endif
#if BW_BASE_COLOR_MAP || BW_NORMAL_MAP
  const uint uv_word = BW_ATTRIBUTE_WORD(instance.streams, BW_ATTRIBUTE_TEXCOORD0);
  output.uv0 =
      bw_load_half2(bw_record_stream(instance, uv_word), vertex, bw_attribute_offset(uv_word));
#endif
#if BW_BASE_COLOR_1_MAP
  const uint uv1_word = BW_ATTRIBUTE_WORD(instance.streams, BW_ATTRIBUTE_TEXCOORD1);
  output.uv1 =
      bw_load_half2(bw_record_stream(instance, uv1_word), vertex, bw_attribute_offset(uv1_word));
#endif
#if BW_VERTEX_COLOR
  const uint color_word = BW_ATTRIBUTE_WORD(instance.streams, BW_ATTRIBUTE_COLOR0);
  output.color = bw_load_ubyte4n(bw_record_stream(instance, color_word), vertex,
                                 bw_attribute_offset(color_word));
#endif
#if BW_VERTEX_LIGHT
  // RGB times two to the power of the fourth byte less 128, decoded per
  // vertex before interpolation.
  // Source: Unreal Engine, f45729c0b6f0, Engine/Shaders/Private/BasePassPixelShader.usf:2036,2049-2054
  // (precomputed diffuse indirect lighting as a coefficient of the diffuse colour).
  // Omitted: that source reads its precomputed light from a lightmap or a
  // volume per pixel; the game stores it per vertex, so it is decoded here.
  const uint light_word = BW_ATTRIBUTE_WORD(instance.streams, BW_ATTRIBUTE_COLOR2);
  const float4 light = bw_load_ubyte4n(bw_record_stream(instance, light_word), vertex,
                                       bw_attribute_offset(light_word));
  output.vertex_light = light.rgb * exp2(round(light.a * 255.0) - 128.0);
#endif
  output.instance = record.instance;
  return output;
}

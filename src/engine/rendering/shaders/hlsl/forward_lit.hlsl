// The forward pass's lit pixel shader (bw/rendering/scene/forward_pass.hpp,
// contracts 1, 3 and 4): the lit template's attributes for the pixel
// (bw/materials/lit.hlsli), shaded by the lit shading model under the
// fixture light (bw/scene/lit_shading.hlsli). It serves forward_lit_mesh.hlsl.
//
// Registry entry (src/engine/rendering/shaders/permutation.cpp, ForwardLit):
// name forward_lit, entry point main, pixel stage, the lit template's domain
// and predicate, static blocks View, FixtureLight and PreExposure, per-draw
// block RecordDraw, buffer blocks InstanceRecord and LitMaterial.
//
// The instance is the InstanceRecord at the index the vertex stage passed
// (forward_pass.hpp, contract 4), loaded from RecordDraw.instances; the
// material is the LitMaterial at the instance's material. A pixel stage has
// no draw index (bw/bindless.hlsli, BW_DRAW_INDEX), so it reads its
// instance at the index the vertex stage passes. V, the unit vector from the
// world position to View.eye_position, is computed once and given to both
// the template and the shading model. With BW_MASKED the pixel is
// discarded when the opacity mask is below 0. color is light in cd/m2
// (forward_pass.hpp, contract 3); the target, scene colour, receives
// float4(bw_pre_expose(color), opacity): the light times the frame's
// pre-exposure factor, bounded by the largest 16-bit float
// (bw/postprocess/pre_exposure.hlsli). The multiply is here, in the
// renderer's shader, and never in a material template; nothing is tone
// mapped or encoded. Alpha is not pre-exposed: it is the opacity the blend
// reads. FixtureLight's environment fields, or with captures the capture
// that holds the pixel's world position, go to the shading model; a
// background instance (a stage's sky) is unlit, its diffuse albedo times
// the content luminance, and every other pixel takes the height fog
// (forward_pass.hpp, contract 3). With BW_VERTEX_LIGHT the interpolated
// precomputed diffuse light goes to the shading model beside the ambient.
// The level transition keep rule is not applied: every converted mesh has one level.
#include "bw/bindless.hlsli"
#include "bw/generated/forward_lit.hlsli"
#include "bw/forward_lit.hlsli"
#include "bw/materials/attributes.hlsli"
#include "bw/materials/lit.hlsli"
#include "bw/postprocess/pre_exposure.hlsli"
#include "bw/scene/lit_shading.hlsli"
#include "bw/scene/records.hlsli"

float4 main(BwForwardLitVaryings input) : SV_Target0 {
  const BW_InstanceRecord instance = bw_load_InstanceRecord(
      RecordDraw.instances, input.instance * BW_INSTANCE_RECORD_BYTES);
  const BW_LitMaterial material =
      bw_load_LitMaterial(instance.material.buffer, instance.material.offset);
  const float3 view = normalize(View.eye_position - input.world_position);
  BwLitPixel pixel;
  pixel.normal = input.normal;
  pixel.view = view;
#if BW_NORMAL_MAP
  pixel.tangent = input.tangent;
#endif
#if BW_BASE_COLOR_MAP || BW_NORMAL_MAP
  pixel.uv0 = input.uv0;
#endif
#if BW_BASE_COLOR_1_MAP
  pixel.uv1 = input.uv1;
#endif
#if BW_VERTEX_COLOR
  pixel.color = input.color;
#endif
  const BwMaterialAttributes attributes = bw_lit_attributes(material, pixel);
#if BW_MASKED
  if (attributes.opacity_mask < 0.0) {
    discard;
  }
#endif
  BwEnvironment environment;
  environment.mode = FixtureLight.environment_mode;
  environment.cube = FixtureLight.environment;
  environment.sampler = FixtureLight.environment_sampler;
  environment.color = FixtureLight.environment_color;
  // With captures, the capture that holds the pixel's own world position.
  if (FixtureLight.capture_count > 0) {
    const uint capture = bw_capture_at(FixtureLight.capture_count, input.world_position);
    environment.mode = FixtureLight.capture_kind[capture].y;
    environment.cube = FixtureLight.capture_kind[capture].z;
    environment.color = FixtureLight.capture_colour[capture].rgb;
  }
  // The precomputed diffuse light, in content units (forward_pass.hpp,
  // contract 3, B): zero for a material without vertex_light.
  // Each term goes in times its component scale (fixture_light.hpp,
  // Component scales), 1 unless a development capture sets one.
#if BW_VERTEX_LIGHT
  const float3 vertex_light = input.vertex_light * FixtureLight.precomputed_indirect_scale;
#else
  const float3 vertex_light = float3(0.0, 0.0, 0.0);
#endif
  float3 color = bw_lit_shade(attributes, view, FixtureLight.direction,
                              FixtureLight.color * FixtureLight.direct_lighting_scale,
                              FixtureLight.ambient * FixtureLight.sky_light_scale, vertex_light,
                              environment, FixtureLight.content_luminance,
                              FixtureLight.reflection_scale, FixtureLight.emissive_scale);
  // A background instance (the stage's sky) is unlit: its surface colour as
  // an emissive, scaled by the content luminance, and takes no fog
  // (forward_pass.hpp, contract 3). Every other pixel takes the height fog
  // of the ray from the eye: its light times the transmittance, plus the
  // fog's inscattering.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/Engine/Classes/Components/ExponentialHeightFogComponent.h:126
  // Omitted: that source fogs a sky pixel along its ray unless it lies past the fog's
  // cutoff distance; the game authors separate fog values for its sky, which are not
  // converted, so the sky is drawn unfogged.
  if ((instance.kind_and_flags & BW_INSTANCE_BACKGROUND) != 0) {
    color = attributes.diffuse_albedo * FixtureLight.content_luminance * FixtureLight.background_scale;
  } else if (FixtureLight.fog_density > 0.0) {
    const float4 fog = bw_height_fog(input.world_position - View.eye_position, View.eye_position);
    color = color * fog.a + fog.rgb;
  }
  return float4(bw_pre_expose(color), attributes.opacity);
}

// The lit material template (bw/rendering/materials/lit_template.hpp): it
// reads a LitMaterial block and the inputs a pass gives it per pixel, and
// writes attributes (bw/materials/attributes.hlsli). It holds no lighting:
// the pass shades what it writes (bw/rendering/scene/forward_pass.hpp).
//
// Defines, one per switch of lit_template.hpp, contract 1: BW_BASE_COLOR_MAP,
// BW_NORMAL_MAP, BW_OCCLUSION_REFLECTANCE_MAP, BW_MASKED, BW_BASE_COLOR_1_MAP,
// BW_VERTEX_COLOR, BW_ENVIRONMENT_MAP, BW_VERTEX_LIGHT, and BW_MATERIAL_ATTRIBUTES, the lit row
// of the attribute table. BW_VERTEX_LIGHT writes no attribute: the forward pass reads the
// vertex's light itself (bw/rendering/scene/forward_pass.hpp, contract 3). With BW_ENVIRONMENT_MAP the environment attribute names the material's
// cube and is bound; the template samples no cube. A shader
// includes bw/bindless.hlsli, its generated include (which declares
// BW_LitMaterial) and bw/materials/attributes.hlsli first.
//
// Attributes written, lit_template.hpp, contract 5, given the unit vector V
// from the surface to the eye:
//   the base_color, normal and occlusion_reflectance textures are sampled
//     at texture coordinate set 0 plus (texcoord0_offset_u,
//     texcoord0_offset_v), and the base_color_1 texture at set 1 plus
//     (texcoord1_offset_u, texcoord1_offset_v), lit_template.hpp, contract
//     4a;
//   layer = (1, 1, 1, 1), the base_color texture with BW_BASE_COLOR_MAP;
//     with BW_BASE_COLOR_1_MAP, second = the base_color_1 texture and
//     layer.rgb = lerp(layer.rgb, second.rgb, second.a), layer.a kept;
//   base = base_color_tint * layer, times the vertex colour (all four
//     channels) with BW_VERTEX_COLOR;
//   diffuse albedo = base.rgb; with BW_MASKED, opacity mask = base.a -
//     opacity_mask_threshold;
//   normal = the interpolated vertex normal, unit length; with
//     BW_NORMAL_MAP, normalize(t.x * T + t.y * B + t.z * N), t.xy = 2 * (the
//     normal texture's first two channels) - 1, t.z = sqrt(saturate(1 -
//     dot(t.xy, t.xy))), N and T the interpolated normal and tangent as
//     interpolated, B = tangent.w * cross(N, T);
//   n_v = saturate(dot(normal, V)), curve(facing, grazing, e) = facing +
//     (grazing - facing) * (1 - n_v)^e;
//   roughness = the parameter;
//   r = saturate(curve(reflectance, grazing_reflectance, fresnel_exponent)
//     * mask), mask = lerp(1, luminance(base.rgb), reflectance_base_luminance)
//     times the occlusion_reflectance texture's second channel with
//     BW_OCCLUSION_REFLECTANCE_MAP, luminance weights (0.2126, 0.7152,
//     0.0722);
//   F0 = F90 = r * lerp(1, base.rgb / max(base.r, base.g, base.b, 1e-4),
//     specular_tint);
//   opacity = base.a * saturate(opacity_facing + (opacity_grazing -
//     opacity_facing) * pow(abs(1 - dot(N, V)), opacity_fresnel_exponent)),
//     N the shading normal (normal-mapped with BW_NORMAL_MAP), the dot not
//     saturated;
//   emissive = the emissive parameter times base.rgb;
//   ambient occlusion = 1, or the occlusion_reflectance texture's first
//     channel with BW_OCCLUSION_REFLECTANCE_MAP;
//   specular occlusion = saturate(specular_occlusion), how much of its
//     surroundings the surface reflects; a light's highlight does not
//     read it.
// x^0 is 1 for every x, 0 included, as the curve's arithmetic reads it; the
// curve states that case itself because pow lowers to exp2(e * log2(x)),
// which is not a number at x = 0, e = 0.
//
// The tangent frame: bitangent = sign * cross(normal, tangent), rebuilt per
// pixel, and the perturbed normal is built from the interpolated,
// unnormalized vectors and normalized after. The game bakes nothing, so
// there is no inverse transform back to tangent space.
#ifndef BW_MATERIALS_LIT_HLSLI
#define BW_MATERIALS_LIT_HLSLI

#if !defined(BW_BASE_COLOR_MAP) || !defined(BW_NORMAL_MAP) ||                                      \
    !defined(BW_OCCLUSION_REFLECTANCE_MAP) || !defined(BW_MASKED) ||                               \
    !defined(BW_BASE_COLOR_1_MAP) || !defined(BW_VERTEX_COLOR) || !defined(BW_ENVIRONMENT_MAP) ||  \
    !defined(BW_VERTEX_LIGHT)
#error "the lit template's shaders are compiled with its eight switch defines"
#endif

// What a pass gives the template for one pixel, in world space.
struct BwLitPixel {
  float3 normal;
  // The unit vector from the surface to the eye.
  float3 view;
#if BW_NORMAL_MAP
  // xyz as interpolated, w the bitangent sign.
  float4 tangent;
#endif
#if BW_BASE_COLOR_MAP || BW_NORMAL_MAP
  float2 uv0;
#endif
#if BW_BASE_COLOR_1_MAP
  // The vertex's texture coordinate set 1, before the offset.
  float2 uv1;
#endif
#if BW_VERTEX_COLOR
  float4 color;
#endif
};

float bw_lit_curve(float facing, float grazing, float exponent, float n_v) {
  const float shape = exponent == 0.0 ? 1.0 : pow(1.0 - n_v, exponent);
  return facing + (grazing - facing) * shape;
}

// Texture coordinate set 0 as every texture is sampled at it: the vertex's
// coordinate plus the material's offset (lit_template.hpp, contract 4a).
float2 bw_lit_uv0(BW_LitMaterial material, float2 uv0) {
  return uv0 + float2(material.texcoord0_offset_u, material.texcoord0_offset_v);
}

// Texture coordinate set 1 as the base_color_1 texture is sampled at it
// (lit_template.hpp, contract 4a).
float2 bw_lit_uv1(BW_LitMaterial material, float2 uv1) {
  return uv1 + float2(material.texcoord1_offset_u, material.texcoord1_offset_v);
}

// base for the pixel, given the vertex's texture coordinate sets 0 and 1
// before their offsets and the vertex's colour: uv0 is read only with
// BW_BASE_COLOR_MAP, uv1 only with BW_BASE_COLOR_1_MAP and color only with
// BW_VERTEX_COLOR. The forward pass and the depth pass's masked pixel
// stage both take base and the opacity mask from these two functions, so
// the two passes keep and discard the same pixels. The second layer moves
// layer.rgb only, so base.a does not read uv1.
float4 bw_lit_base(BW_LitMaterial material, float2 uv0, float2 uv1, float4 color) {
  float4 layer = float4(1.0, 1.0, 1.0, 1.0);
#if BW_BASE_COLOR_MAP
  layer = BW_TEXTURE2D(material.base_color)
              .Sample(BW_SAMPLER(material.sampler), bw_lit_uv0(material, uv0));
#endif
#if BW_BASE_COLOR_1_MAP
  const float4 second = BW_TEXTURE2D(material.base_color_1)
                            .Sample(BW_SAMPLER(material.sampler), bw_lit_uv1(material, uv1));
  layer.rgb = lerp(layer.rgb, second.rgb, second.a);
#endif
  float4 base = material.base_color_tint * layer;
#if BW_VERTEX_COLOR
  base *= color;
#endif
  return base;
}

#if BW_MASKED
float bw_lit_opacity_mask(BW_LitMaterial material, float4 base) {
  return base.a - material.opacity_mask_threshold;
}
#endif

BwMaterialAttributes bw_lit_attributes(BW_LitMaterial material, BwLitPixel pixel) {
  BwMaterialAttributes attributes = bw_material_attributes_initial();
#if BW_BASE_COLOR_MAP || BW_NORMAL_MAP
  const float2 base_uv0 = pixel.uv0;
#else
  const float2 base_uv0 = float2(0.0, 0.0);
#endif
#if BW_BASE_COLOR_1_MAP
  const float2 base_uv1 = pixel.uv1;
#else
  const float2 base_uv1 = float2(0.0, 0.0);
#endif
#if BW_VERTEX_COLOR
  const float4 base_color = pixel.color;
#else
  const float4 base_color = float4(1.0, 1.0, 1.0, 1.0);
#endif
  const float4 base = bw_lit_base(material, base_uv0, base_uv1, base_color);
  attributes.diffuse_albedo = base.rgb;
#if BW_MASKED
  attributes.opacity_mask = bw_lit_opacity_mask(material, base);
#endif
#if BW_BASE_COLOR_MAP || BW_NORMAL_MAP
  const float2 uv0 = bw_lit_uv0(material, pixel.uv0);
#endif
#if BW_NORMAL_MAP
  // The normal sampler: X and Y expanded from [0, 1], Z rebuilt from them,
  // whatever the texture stores in its third channel.
  // Source: Unreal Engine, f45729c0b6f0, Engine/Shaders/Private/Common.ush:1698-1711
  const float2 t_xy =
      2.0 * BW_TEXTURE2D(material.normal).Sample(BW_SAMPLER(material.sampler), uv0).xy - 1.0;
  const float t_z = sqrt(saturate(1.0 - dot(t_xy, t_xy)));
  const float3 n = pixel.normal;
  const float3 t = pixel.tangent.xyz;
  const float3 b = pixel.tangent.w * cross(n, t);
  attributes.normal = normalize(t_xy.x * t + t_xy.y * b + t_z * n);
#else
  attributes.normal = normalize(pixel.normal);
#endif
  const float n_v = saturate(dot(attributes.normal, pixel.view));

  float mask =
      lerp(1.0, dot(base.rgb, float3(0.2126, 0.7152, 0.0722)), material.reflectance_base_luminance);
  float ambient_occlusion = 1.0;
#if BW_OCCLUSION_REFLECTANCE_MAP
  const float2 packed =
      BW_TEXTURE2D(material.occlusion_reflectance).Sample(BW_SAMPLER(material.sampler), uv0).xy;
  ambient_occlusion = packed.x;
  mask *= packed.y;
#endif
  const float r = saturate(bw_lit_curve(material.reflectance, material.grazing_reflectance,
                                        material.fresnel_exponent, n_v) *
                           mask);
  const float3 hue = base.rgb / max(max(base.r, base.g), max(base.b, 1e-4));
  const float3 reflectance = r * lerp(float3(1.0, 1.0, 1.0), hue, material.specular_tint);
  attributes.f0 = reflectance;
  attributes.f90 = reflectance;
  attributes.roughness = material.roughness;
  // The view factor of the shading normal, its dot unsaturated and its
  // power of the distance from facing, clamped after scale and bias.
  const float view_shape =
      material.opacity_fresnel_exponent == 0.0
          ? 1.0
          : pow(abs(1.0 - dot(attributes.normal, pixel.view)), material.opacity_fresnel_exponent);
  attributes.opacity =
      base.a * saturate(material.opacity_facing +
                        (material.opacity_grazing - material.opacity_facing) * view_shape);
  attributes.emissive = material.emissive * base.rgb;
  attributes.ambient_occlusion = ambient_occlusion;
  attributes.specular_occlusion = saturate(material.specular_occlusion);
#if BW_ENVIRONMENT_MAP
  attributes.environment = material.environment;
  attributes.environment_bound = 1;
#endif
  return attributes;
}

#endif

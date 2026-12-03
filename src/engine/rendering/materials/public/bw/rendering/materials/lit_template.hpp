#ifndef BW_RENDERING_MATERIALS_LIT_TEMPLATE_HPP
#define BW_RENDERING_MATERIALS_LIT_TEMPLATE_HPP

#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/materials/material.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/materials/shading.hpp"
#include "bw/rendering/shaders/parameter_block.hpp"
#include "bw/rendering/shaders/permutation.hpp"

#include <cstdint>

// Responsibility: the lit material template: its parameter block, its
// static switches, the permutation domain they span with its predicate,
// the vertex attributes each permutation reads, and the attributes it
// writes (docs/architecture/materials.md, invariants 1 to 4 and 6). The
// HLSL is src/engine/rendering/materials/templates/bw/materials/lit.hlsli,
// included by a pass's shaders; it reads a LitMaterial block and writes
// attributes, and holds no lighting.
//
// Contract.
//   1. Switches. Seven named static switches, each one define, and the
//      masked dimension, which is set when the material's blend mode is
//      Masked and has no name in an asset:
//        switch                     define                        requires
//        base_color_map             BW_BASE_COLOR_MAP
//        normal_map                 BW_NORMAL_MAP
//        occlusion_reflectance_map  BW_OCCLUSION_REFLECTANCE_MAP  base_color_map
//        (masked)                   BW_MASKED                     base_color_map
//        base_color_1_map           BW_BASE_COLOR_1_MAP           base_color_map
//        vertex_color               BW_VERTEX_COLOR
//        environment_map            BW_ENVIRONMENT_MAP
//        vertex_light               BW_VERTEX_LIGHT
//      Each map switch is set when the material has that texture; masked
//      when its blend mode is Masked; vertex_color when the material's
//      draws carry a vertex colour that the surface is multiplied by;
//      vertex_light when its draws carry precomputed diffuse light per
//      vertex (forward_pass.hpp, contract 3).
//      lit_switches_admitted is exactly the requires column. The domain is
//      the eight dimensions in that order (the first least significant) and
//      one fixed dimension that sets kAttributeMaskDefine to
//      attribute_mask(ShadingModel::Lit); its count is 256, of which
//      kLitAdmittedPermutations (144) are admitted and built. A permutation
//      with vertex_light clear has the id it had before the switch was
//      added.
//   2. Vertex attributes. lit_vertex_attributes(switches) has bit
//      (1 << geometry::VertexAttribute) set for: Position and Normal
//      always; TexCoord0 with base_color_map or normal_map; Tangent with
//      normal_map; TexCoord1 with base_color_1_map; Color0 with
//      vertex_color; Color2 with vertex_light. The template's shaders decode
//      Position as float3, Normal and Tangent as short4n, a texture
//      coordinate as half2, the colour as ubyte4n and the light as ubyte4n
//      in shared-exponent form (kLitPositionType and the four beside it; the
//      decode is forward_pass.hpp's, contract 3); a mesh group that lacks a
//      required attribute, or carries it with another type, is not drawn
//      by this template, and whoever creates the draw fails by name.
//   3. Parameters. LitMaterial is the block; the member names are the
//      asset's parameter names. Defaults: base_color_tint (1, 1, 1, 1),
//      emissive (0, 0, 0), roughness 1, reflectance 0.04,
//      grazing_reflectance 1, fresnel_exponent 5, specular_tint 0,
//      reflectance_base_luminance 0, opacity_mask_threshold 0.5,
//      opacity_facing 1, opacity_grazing 1, opacity_fresnel_exponent 1,
//      texcoord0_offset_u 0, texcoord0_offset_v 0, specular_occlusion 1,
//      texcoord1_offset_u 0, texcoord1_offset_v 0, every texture index 0.
//      Each texture member is read only when its switch is set:
//      base_color with base_color_map, normal with normal_map,
//      occlusion_reflectance with occlusion_reflectance_map, base_color_1
//      with base_color_1_map, environment with environment_map. The
//      environment texture is a cube; the others are 2D.
//      The occlusion_reflectance texture's packing is this template's:
//      ambient occlusion in the first channel, a reflectance mask in the
//      second, nothing read from the others.
//   4. Blend modes drawn: Opaque, Masked, Translucent, Additive.
//   4a. The template's texture coordinate sets move
//      (docs/architecture/materials.md, invariant 9): the base_color,
//      normal and occlusion_reflectance textures are sampled at the
//      vertex's set 0 coordinate plus (texcoord0_offset_u,
//      texcoord0_offset_v), and the base_color_1 texture at its set 1
//      coordinate plus (texcoord1_offset_u, texcoord1_offset_v). The four
//      are scalar parameters like any other, so a mesh's track binding
//      may write them (bw/rendering/materials/track_binding.hpp).
//      Omitted: the set's rate and its curve (materials.md, invariant 9). No
//      pass of the tree gives a template the world's time, and the one
//      material this slice moves is moved by a bound track.
//   5. Attributes written, per pixel, given the unit vector V from the
//      surface to the eye, which the pass supplies:
//        layer = (1, 1, 1, 1); with base_color_map, the base_color
//          texture at texture coordinate set 0; with base_color_1_map,
//          second = the base_color_1 texture at set 1, and layer.rgb =
//          lerp(layer.rgb, second.rgb, second.a): the second layer lies
//          over the first by its own alpha, and layer.a stays the
//          first's;
//        base = base_color_tint * layer, and with vertex_color times the
//          vertex's colour, all four channels;
//        diffuse albedo = base.rgb;
//        with masked, opacity mask = base.a - opacity_mask_threshold (a
//          pass discards the pixel when it is below 0);
//        normal = the interpolated vertex normal, unit length; with
//          normal_map, t.x * T + t.y * B + t.z * N normalized, where
//          t.xy = 2 * (the normal texture's first two channels at texture
//          coordinate set 0) - 1, t.z = sqrt(saturate(1 - dot(t.xy,
//          t.xy))) whatever its third channel holds, N and T are the
//          interpolated vertex normal and tangent as interpolated, and
//          B = tangent.w * cross(N, T);
//        with n_v = saturate(dot(normal, V)) and
//          curve(facing, grazing, e) = facing + (grazing - facing) *
//          (1 - n_v)^e:
//        roughness = the parameter;
//        r = saturate(curve(reflectance, grazing_reflectance,
//          fresnel_exponent) * mask), where mask = lerp(1,
//          luminance(base.rgb), reflectance_base_luminance), times the
//          occlusion_reflectance texture's second channel at texture
//          coordinate set 0 with occlusion_reflectance_map, and
//          luminance(c) = dot(c, (0.2126, 0.7152, 0.0722));
//        F0 = F90 = r * lerp((1, 1, 1), base.rgb / max(base.r, base.g,
//          base.b, 1e-4), specular_tint): the template evaluates its own
//          curve over the view angle, so the two are equal;
//        opacity = base.a times the view factor saturate(opacity_facing
//          + (opacity_grazing - opacity_facing) * pow(abs(1 - dot(N, V)),
//          opacity_fresnel_exponent)), N the shading normal (the
//          normal-mapped one with normal_map), the dot not saturated
//          before the power and the clamp applied to the factor after the
//          scale and bias; opacity_facing and opacity_grazing are stored
//          as the material gives them, below 0 or above 1 included, and
//          equal ends give exactly their value;
//        emissive = the emissive parameter times base.rgb;
//        ambient occlusion = 1; with occlusion_reflectance_map, the
//          occlusion_reflectance texture's first channel at texture
//          coordinate set 0;
//        specular occlusion = saturate(the specular_occlusion
//          parameter): how much of its surroundings the surface
//          reflects. A light's highlight does not read it;
//        environment: with environment_map, the environment texture and
//          bound 1 (the surface reflects that cube in place of the
//          scene's environment, forward_pass.hpp contract 3); bound 0
//          otherwise. The template samples no cube itself.
//      It writes no other attribute.
//      vertex_light writes no attribute: the pass reads the light itself
//      (forward_pass.hpp, contract 3).
//   6. lit_material_template() is the template's MaterialTemplate: name
//      kLitTemplate, shading model Lit, the block and defaults of 3, the
//      seven switch names in the order of 1, the five textures of 3 with
//      their switches, the sampler member, the blend modes of 4, the
//      permutation of 1 (no value when not admitted) and the attributes
//      of 2.
//   The template has no blend mask between layers, no third base layer
//   and no illuminance map. It declares neither a switch nor a parameter
//   for them, so a material that carries a switch for one fails by name
//   when it is created (material.hpp, SwitchUnknown).
//
// A switch is resolved before compilation and selects the shader; a
// numeric or texture parameter never does. Every switch is static; none
// is a dynamic branch.
// The tangent frame: bitangent = sign * cross(normal, tangent), and the
// perturbed normal is built from the interpolated, unnormalized vectors and
// normalized after. The bitangent is rebuilt per pixel, which matches a
// baker that does the same. Nothing is baked by the game, so there is no
// inverse transform back to tangent space.
// curve is a material's own Fresnel term, pow(1 - max(0, N.V), exponent) *
// (1 - fraction) + fraction, with an exponent (default 5) and the fraction
// reflected face-on (default 0.04); a fraction of 1 disables the view
// term. curve names its two ends, for reflectance and for opacity; the
// translucent pass applies no view term of its own.
// The occlusion_reflectance texture's second channel is a per-texel factor
// on reflectance, and the tint colours it. reflectance_base_luminance is a
// material expression over the base color, the tint's hue is base / max
// component, and the luminance weights are Rec. 709.
// The occlusion_reflectance texture's first channel is the occlusion: one
// channel, affecting indirect lighting only.
// The frame needs tangent.w to be the handedness sign, -1 or +1, equal
// over a triangle; a mesh asset carries it.
//
// Read guidance: I.1, Con.5 (the predicate and the attribute set are
// constexpr over the switch values); CACHE.2 (the block is 128 bytes).
namespace bw::materials {

// Offsets: base_color_tint 0, emissive 16, roughness 32, reflectance 36,
// grazing_reflectance 40, fresnel_exponent 44, specular_tint 48,
// reflectance_base_luminance 52, opacity_mask_threshold 56,
// opacity_facing 60, opacity_grazing 64, opacity_fresnel_exponent 68,
// base_color 72, normal 76, occlusion_reflectance 80, sampler 84,
// texcoord0_offset_u 88, texcoord0_offset_v 92, specular_occlusion 96,
// base_color_1 100, texcoord1_offset_u 104, texcoord1_offset_v 108,
// environment 112; size 128.
struct alignas(shaders::kBlockAlignment) LitMaterial {
  shaders::Float4 base_color_tint{1.0F, 1.0F, 1.0F, 1.0F};
  shaders::Float3 emissive{};
  float roughness{1.0F};
  float reflectance{0.04F};
  float grazing_reflectance{1.0F};
  float fresnel_exponent{5.0F};
  float specular_tint{};
  float reflectance_base_luminance{};
  float opacity_mask_threshold{0.5F};
  float opacity_facing{1.0F};
  float opacity_grazing{1.0F};
  float opacity_fresnel_exponent{1.0F};
  shaders::TextureIndex base_color{};
  shaders::TextureIndex normal{};
  shaders::TextureIndex occlusion_reflectance{};
  shaders::SamplerIndex sampler{};
  float texcoord0_offset_u{};
  float texcoord0_offset_v{};
  float specular_occlusion{1.0F};
  shaders::TextureIndex base_color_1{};
  float texcoord1_offset_u{};
  float texcoord1_offset_v{};
  shaders::TextureIndex environment{};
};
inline constexpr std::uint32_t kLitMaterialBytes = 128;
static_assert(sizeof(LitMaterial) == kLitMaterialBytes);
static_assert(kLitMaterialBytes <= kMaxMaterialBlockBytes);

struct LitSwitches {
  bool base_color_map{};
  bool normal_map{};
  bool occlusion_reflectance_map{};
  bool masked{};
  bool base_color_1_map{};
  bool vertex_color{};
  bool environment_map{};
  bool vertex_light{};
  [[nodiscard]] friend constexpr bool operator==(const LitSwitches&,
                                                 const LitSwitches&) noexcept = default;
};

using LitBaseColorMap = shaders::BoolDimension<"BW_BASE_COLOR_MAP">;
using LitNormalMap = shaders::BoolDimension<"BW_NORMAL_MAP">;
using LitOcclusionReflectanceMap = shaders::BoolDimension<"BW_OCCLUSION_REFLECTANCE_MAP">;
using LitMasked = shaders::BoolDimension<"BW_MASKED">;
using LitBaseColor1Map = shaders::BoolDimension<"BW_BASE_COLOR_1_MAP">;
using LitVertexColor = shaders::BoolDimension<"BW_VERTEX_COLOR">;
using LitEnvironmentMap = shaders::BoolDimension<"BW_ENVIRONMENT_MAP">;
using LitVertexLight = shaders::BoolDimension<"BW_VERTEX_LIGHT">;
// One value: the define is the lit row of the attribute table.
using LitAttributes =
    shaders::IntDimension<kAttributeMaskDefine, 1,
                          static_cast<std::int32_t>(attribute_mask(ShadingModel::Lit))>;
using LitDomain =
    shaders::PermutationDomain<LitBaseColorMap, LitNormalMap, LitOcclusionReflectanceMap, LitMasked,
                               LitBaseColor1Map, LitVertexColor, LitEnvironmentMap, LitVertexLight,
                               LitAttributes>;

[[nodiscard]] constexpr bool lit_switches_admitted(const LitSwitches& s) noexcept {
  return (!s.occlusion_reflectance_map || s.base_color_map) && (!s.masked || s.base_color_map) &&
         (!s.base_color_1_map || s.base_color_map);
}

[[nodiscard]] constexpr LitSwitches lit_switches(const LitDomain& domain) noexcept {
  return LitSwitches{.base_color_map = domain.get<LitBaseColorMap>(),
                     .normal_map = domain.get<LitNormalMap>(),
                     .occlusion_reflectance_map = domain.get<LitOcclusionReflectanceMap>(),
                     .masked = domain.get<LitMasked>(),
                     .base_color_1_map = domain.get<LitBaseColor1Map>(),
                     .vertex_color = domain.get<LitVertexColor>(),
                     .environment_map = domain.get<LitEnvironmentMap>(),
                     .vertex_light = domain.get<LitVertexLight>()};
}

[[nodiscard]] constexpr LitDomain lit_domain(const LitSwitches& s) noexcept {
  LitDomain domain{};
  domain.set<LitBaseColorMap>(s.base_color_map);
  domain.set<LitNormalMap>(s.normal_map);
  domain.set<LitOcclusionReflectanceMap>(s.occlusion_reflectance_map);
  domain.set<LitMasked>(s.masked);
  domain.set<LitBaseColor1Map>(s.base_color_1_map);
  domain.set<LitVertexColor>(s.vertex_color);
  domain.set<LitEnvironmentMap>(s.environment_map);
  domain.set<LitVertexLight>(s.vertex_light);
  return domain;
}

inline constexpr std::uint32_t kLitAdmittedPermutations = 144;
namespace detail {
[[nodiscard]] constexpr std::uint32_t lit_admitted_count() noexcept {
  std::uint32_t admitted = 0;
  for (std::uint32_t id = 0; id < LitDomain::count; ++id) {
    const LitSwitches switches = lit_switches(LitDomain::from_id(shaders::PermutationId{id}));
    if (lit_switches_admitted(switches)) {
      admitted += 1U;
    }
  }
  return admitted;
}
} // namespace detail
static_assert(detail::lit_admitted_count() == kLitAdmittedPermutations,
              "the lit template admits 144 of its 256 switch combinations");

inline constexpr geometry::VertexElementType kLitPositionType = geometry::VertexElementType::Float3;
inline constexpr geometry::VertexElementType kLitFrameType =
    geometry::VertexElementType::Short4Norm;
inline constexpr geometry::VertexElementType kLitTexCoordType = geometry::VertexElementType::Half2;
inline constexpr geometry::VertexElementType kLitColorType =
    geometry::VertexElementType::UByte4Norm;
inline constexpr geometry::VertexElementType kLitLightType =
    geometry::VertexElementType::UByte4Norm;

[[nodiscard]] constexpr std::uint32_t lit_vertex_attributes(const LitSwitches& s) noexcept {
  const auto bit = [](geometry::VertexAttribute a) noexcept {
    return 1U << static_cast<std::uint32_t>(a);
  };
  std::uint32_t mask =
      bit(geometry::VertexAttribute::Position) | bit(geometry::VertexAttribute::Normal);
  if (s.base_color_map || s.normal_map) {
    mask |= bit(geometry::VertexAttribute::TexCoord0);
  }
  if (s.normal_map) {
    mask |= bit(geometry::VertexAttribute::Tangent);
  }
  if (s.base_color_1_map) {
    mask |= bit(geometry::VertexAttribute::TexCoord1);
  }
  if (s.vertex_color) {
    mask |= bit(geometry::VertexAttribute::Color0);
  }
  if (s.vertex_light) {
    mask |= bit(geometry::VertexAttribute::Color2);
  }
  return mask;
}

[[nodiscard]] const MaterialTemplate& lit_material_template() noexcept;

} // namespace bw::materials

using LitMaterial = bw::materials::LitMaterial;
BW_PARAMETER_BLOCK_LAYOUT(LitMaterial, BW_PARAMETER_MEMBER(LitMaterial, base_color_tint),
                          BW_PARAMETER_MEMBER(LitMaterial, emissive),
                          BW_PARAMETER_MEMBER(LitMaterial, roughness),
                          BW_PARAMETER_MEMBER(LitMaterial, reflectance),
                          BW_PARAMETER_MEMBER(LitMaterial, grazing_reflectance),
                          BW_PARAMETER_MEMBER(LitMaterial, fresnel_exponent),
                          BW_PARAMETER_MEMBER(LitMaterial, specular_tint),
                          BW_PARAMETER_MEMBER(LitMaterial, reflectance_base_luminance),
                          BW_PARAMETER_MEMBER(LitMaterial, opacity_mask_threshold),
                          BW_PARAMETER_MEMBER(LitMaterial, opacity_facing),
                          BW_PARAMETER_MEMBER(LitMaterial, opacity_grazing),
                          BW_PARAMETER_MEMBER(LitMaterial, opacity_fresnel_exponent),
                          BW_PARAMETER_MEMBER(LitMaterial, base_color),
                          BW_PARAMETER_MEMBER(LitMaterial, normal),
                          BW_PARAMETER_MEMBER(LitMaterial, occlusion_reflectance),
                          BW_PARAMETER_MEMBER(LitMaterial, sampler),
                          BW_PARAMETER_MEMBER(LitMaterial, texcoord0_offset_u),
                          BW_PARAMETER_MEMBER(LitMaterial, texcoord0_offset_v),
                          BW_PARAMETER_MEMBER(LitMaterial, specular_occlusion),
                          BW_PARAMETER_MEMBER(LitMaterial, base_color_1),
                          BW_PARAMETER_MEMBER(LitMaterial, texcoord1_offset_u),
                          BW_PARAMETER_MEMBER(LitMaterial, texcoord1_offset_v),
                          BW_PARAMETER_MEMBER(LitMaterial, environment));
#endif

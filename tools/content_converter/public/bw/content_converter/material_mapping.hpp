#ifndef BW_CONTENT_CONVERTER_MATERIAL_MAPPING_HPP
#define BW_CONTENT_CONVERTER_MATERIAL_MAPPING_HPP
#include "bw/content_converter/asset_data.hpp"
#include "bw/rendering/materials/shading.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: an exported character draw's material record to a
// material asset (docs/architecture/content.md, "Material mapping": the
// converter maps material records onto templates, switches and parameters
// and records what it could not map by name, in a file of its own beside
// the asset). The input is a neutral record: the draw's nine constant
// vectors by name, its texture ids by role, its vertex colour flag, its
// alpha handling and its two feature words, as the character import reads
// them from the export's material records (character_import.hpp).
//
// Mapping onto the lit template (bw/rendering/materials/lit_template.hpp),
// names from the table of material_asset.hpp. kMaterialMappingRevision
// numbers it: any change to a rule below changes the number, and the
// number is in every material's input hash (conversion.hpp), so a mapping
// change reconverts materials and nothing else.
//   Template: kLitTemplate for every material.
//   Textures, each a texture record and a switch record set when the id
//   is not empty and clear otherwise: base_color -> base_color and
//   base_color_map; normal -> normal and normal_map; occlusion_reflectance
//   -> occlusion_reflectance and occlusion_reflectance_map (ambient
//   occlusion in the first channel and a reflectance weight in the second,
//   the template's packing, taken as it is); base_color_1 -> base_color_1
//   and base_color_1_map: the second layer, laid over the first by its own
//   alpha and sampled at the second texture coordinate set.
//   Vertex colour: switch vertex_color, the record's flag; the record is
//   always written, as the template's other switches are.
//   Vertex light: switch vertex_light, the record's flag: its draws carry
//   precomputed diffuse light in Color2 (lit_template.hpp); the record is
//   always written, last.
//   Environment: environment -> environment and environment_map: the
//   cube the material reflects in place of the scene's environment (a
//   stage material's explicit LENV); the switch record is always written.
//   Omitted: the second layer's runtime tint and the variants that add,
//   multiply or overlay the second layer or weight it by the vertex
//   colour; the record does not say which a material uses.
//   Constants:
//     CCOL      -> vector base_color_tint, as stored.
//     LUMI x    -> vector emissive = (x, x, x, 0); the template multiplies
//                  it by the base color.
//     SPCC n    -> scalar roughness = roughness_from_exponent(n).
//     SPCC, REFP x, FRSR -> the reflectance curve, written only when the
//                  record has all three. With
//                  w = highlight_reflectance(SPCC n, SPCC k, REFP x):
//                  scalar reflectance = saturate(w * saturate(FRSR z)),
//                  scalar grazing_reflectance = saturate(w *
//                  saturate(FRSR y + FRSR z)),
//                  scalar fresnel_exponent = FRSR x.
//     REFP y    -> scalar specular_tint = saturate(REFP y).
//     REFP z    -> scalar reflectance_base_luminance = saturate(REFP z).
//     FRSA      -> scalars opacity_facing = FRSA z, opacity_grazing =
//                  FRSA z + FRSA y, both unclamped (below 0 or above 1
//                  kept), and opacity_fresnel_exponent = FRSA x: the
//                  template's view factor is saturate(facing + (grazing -
//                  facing) * pow(abs(1 - dot(N, V)), exponent)), N the
//                  shading normal, and multiplies the base alpha
//                  (lit_template.hpp). A neutral record (1, 0, 1, 0) gives
//                  exactly 1.
//     A record with no highlight (SPCC n <= 0 or k <= 0) gets roughness 1
//     and none of the reflectance scalars, so the template's defaults
//     apply (reflectance 0.04, the model's own curve).
//     Every material is written with scalar specular_occlusion = 0: the
//     records carry no environment texture, so no surface reflects its
//     surroundings; the highlight keeps the reflectance above.
//   Blend: alpha mode Cutout is Masked, with scalar opacity_mask_threshold
//   = reference / of; Blend is Translucent and Opaque is Opaque, and their
//   threshold is written as 0.5, which nothing reads for those surfaces.
//   The mode is the record's: nothing is inferred from the base texture's
//   alpha. (Opaque is a character draw of the opaque list and a stage
//   record with no blend state and no alpha test, stage_import.hpp.) The
//   scalar blend_mode carries the BlendMode enumerator's value.
//   Unmapped, each recorded by name with its value as text, in this order:
//   all nine constants by name, in the order PARF, CCOL, FRSA, FRSB, FRSR,
//   LUMI, REFP, SPCC, ENVP (the mapped ones too, so every authored value
//   is kept beside the cooked material), each its four floats as text
//   separated by ','; then "feature.<k>" for each feature word k, each "0x"
//   and eight lower-case hexadecimal digits. Floats are written shortest
//   round-trip, locale-independent, so equal records give equal text on
//   every host.
//   Record order: switches base_color_map, normal_map,
//   occlusion_reflectance_map, base_color_1_map, vertex_color,
//   environment_map, vertex_light; scalars
//   blend_mode, roughness, then reflectance, grazing_reflectance and
//   fresnel_exponent when the record has a highlight, specular_tint,
//   reflectance_base_luminance, opacity_facing, opacity_grazing,
//   opacity_fresnel_exponent, opacity_mask_threshold, specular_occlusion;
//   vectors base_color_tint, emissive; textures in the order above, the
//   environment last.
//
// Contract.
//   roughness_from_exponent(n) = (2 / (n + 2)) ^ 0.25, and 1 when n <= 0.
//   highlight_reflectance(n, k, reflectivity) = kLightSpecularRatio * k *
//   reflectivity * 8 * (2^(-n / 2) + n) / ((n + 2) * (n + 4)), and 0 when
//   n <= 0 or k <= 0: the reflectance at normal incidence of a normalised
//   lobe as bright as the highlight under the key light.
//   map_material: the material asset and the unmapped fields of a record,
//   by the rules above; or
//     SwitchesNotAdmitted  the lit template's predicate rejects the
//                          switch values the textures and the blend mode
//                          give (name: the first switch whose requirement
//                          is not met, or "masked" when it is the masked
//                          requirement);
//     AlphaReferenceInvalid a Cutout whose `of` is 0 or whose reference
//                          is above `of` (name: "alpha").
//   On a failure `asset` and `unmapped` are empty.
//   Unmapped fields file: the converter's own record, text, one line per
//   field in the order above: the name, a tab, the value, '\n'. No name or
//   value the rules above produce holds a tab or a line end.
//   render_unmapped_fields writes it; parse_unmapped_fields reads it back
//   and returns false, leaving `out` empty, for text that does not end
//   with '\n' when it is not empty, a line with no tab, or an empty name.
//   The cooked material does not carry these fields and the game never
//   opens the file (conversion.hpp, "Write").
//
// A Phong exponent n and a Beckmann width a_b are very similar when
// n = 2 * a_b^-2 - 2, so a_b = sqrt(2 / (n + 2)); a = roughness^2, so
// roughness = sqrt(a), and 0.5 specular is 4 percent. The roughness rule
// takes the Beckmann width as the GGX width: equal lobe widths.
// A Blinn-Phong lobe that reflects all incident light at normal incidence
// is (n + 2)(n + 4) / (8 pi (2^(-n / 2) + n)) * (N.H)^n; the highlight
// conversion is built on it. The original's highlight
// is k * reflectivity * (N.H)^n times the key light's specular colour,
// which the content authors at kLightSpecularRatio times its diffuse
// colour (the plan records the 31 stage records: exactly 100 in 12, from
// 50 to 213 over the rest). A lobe of reflectance rho under a light whose
// diffuse response is albedo * colour * N.L returns rho * pi * that factor
// * (N.H)^n * colour at normal incidence; equating the two gives
// highlight_reflectance. A stage whose ratio is not 100 is a property of
// its light, for the lighting slice.
// The base color factor's runtime tint is not carried: the original
// multiplies base brightness by a per-object colour set at run time, and
// the weight reads base color alone.
//
// Core guidelines read: I.1 and Con.5 (a pure mapping over the block and
// the table), E.27 (named failures), Enum.3. Performance guidelines read:
// none applies; recorded rather than cited.
namespace bw::content_converter {

inline constexpr std::uint32_t kMaterialMappingRevision = 10;

// The nine constant records of an exported material, in this order.
inline constexpr std::size_t kMaterialConstantCount = 9;
inline constexpr std::array<std::string_view, kMaterialConstantCount> kMaterialConstantNames{
    "PARF", "CCOL", "FRSA", "FRSB", "FRSR", "LUMI", "REFP", "SPCC", "ENVP"};

enum class ExportedAlphaMode : std::uint8_t {
  Cutout,
  Blend,
  Opaque,
};

// One exported draw's material record, neutral of the file it came from.
struct ExportedMaterial {
  // By kMaterialConstantNames order.
  std::array<std::array<float, 4>, kMaterialConstantCount> constants{};
  // Texture asset ids by role; empty for a role the record has no image
  // for.
  std::string base_color{};
  std::string normal{};
  std::string occlusion_reflectance{};
  std::string base_color_1{};
  // A cube texture asset id; empty when the record names none.
  std::string environment{};
  bool vertex_color{};
  // Its draws carry precomputed diffuse light per vertex.
  bool vertex_light{};
  ExportedAlphaMode alpha{ExportedAlphaMode::Cutout};
  // Cutout only: the alpha threshold as reference / of.
  std::uint32_t alpha_reference{};
  std::uint32_t alpha_of{};
  // The record's feature words: none or two.
  std::vector<std::uint32_t> feature{};
};

[[nodiscard]] float roughness_from_exponent(float exponent) noexcept;

// The key light's specular colour over its diffuse colour, as the content
// authors it.
inline constexpr float kLightSpecularRatio = 100.0F;

[[nodiscard]] float highlight_reflectance(float exponent, float coefficient,
                                          float reflectivity) noexcept;

enum class MaterialMappingError : std::uint8_t {
  None,
  SwitchesNotAdmitted,
  AlphaReferenceInvalid,
};

struct UnmappedField {
  std::string name{};
  std::string value{};
};
// Appended to a material's cooked file path to name its unmapped fields
// file.
inline constexpr std::string_view kUnmappedFieldsSuffix = ".unmapped";
[[nodiscard]] std::string render_unmapped_fields(std::span<const UnmappedField> fields);
[[nodiscard]] bool parse_unmapped_fields(std::string_view text, std::vector<UnmappedField>& out);

struct MaterialMapping {
  MaterialAssetData asset{};
  std::vector<UnmappedField> unmapped{};
  MaterialMappingError error{MaterialMappingError::None};
  std::string name{};
  [[nodiscard]] bool ok() const noexcept { return error == MaterialMappingError::None; }
};

[[nodiscard]] MaterialMapping map_material(const ExportedMaterial& material);

} // namespace bw::content_converter

#endif

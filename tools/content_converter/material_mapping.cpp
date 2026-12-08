#include "bw/content_converter/material_mapping.hpp"

#include "bw/content_converter/asset_data.hpp"
#include "bw/rendering/materials/lit_template.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/materials/shading.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of
// bw/content_converter/material_mapping.hpp: the texture table read from the
// sibling default.cpr, slot resolution, the base alpha class, the blend rule,
// the mapping of one material block onto the lit template (revision 5) and
// the unmapped fields file.
//
// Contract (the header's), with the readings it leaves open:
//   roughness_from_exponent takes the fourth root as two square roots,
//   which are correctly rounded on every host, so equal records give
//   equal bytes everywhere.
//   highlight_reflectance is evaluated in double and rounded once to float.
//   SwitchesNotAdmitted names, in the order of lit_template.hpp, contract
//   1, occlusion_reflectance_map when that texture is present without a
//   base texture, "masked" when the blend mode is Masked without one, then
//   base_color_1_map when a second base texture is present without one.
//   AlphaReferenceInvalid is checked before the switches. Floats are
//   written by to_chars (shortest round-trip, locale-independent).
//   parse_unmapped_fields splits each line at its first tab; the value is
//   the rest of the line, possibly empty.
//
// A Phong exponent n and a Beckmann width a_b are very similar when
// a_b = sqrt(2 / (n + 2)); roughness = sqrt(a), and 0.5 specular is 4
// percent. The roughness rule takes the Beckmann width as the GGX width.
// The header states the lobe normalisation the highlight conversion is
// built on.
namespace bw::content_converter {

namespace {

namespace m = materials;

// Indices into ExportedMaterial::constants, by kMaterialConstantNames.
constexpr std::size_t kCcol = 1;
constexpr std::size_t kFrsa = 2;
constexpr std::size_t kFrsr = 4;
constexpr std::size_t kLumi = 5;
constexpr std::size_t kRefp = 6;
constexpr std::size_t kSpcc = 7;
constexpr float kBlendThreshold = 0.5F;

void append_number(std::string& out, float value) {
  std::array<char, 32> buffer{};
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  // A float's shortest form always fits in 32 characters.
  if (error == std::errc{}) {
    out.append(buffer.data(), end);
  }
}

void append_number(std::string& out, std::uint32_t value) {
  std::array<char, 16> buffer{};
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  if (error == std::errc{}) {
    out.append(buffer.data(), end);
  }
}

std::string floats_text(const std::array<float, 4>& values) {
  std::string text;
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i != 0U) {
      text += ',';
    }
    append_number(text, values[i]);
  }
  return text;
}

std::string hex_text(std::uint32_t value) {
  std::array<char, 8> buffer{};
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value, 16);
  std::string digits = error == std::errc{} ? std::string(buffer.data(), end) : std::string{};
  return "0x" + std::string(8U - digits.size(), '0') + digits;
}

void add_unmapped(std::vector<UnmappedField>& unmapped, std::string name, std::string value) {
  const bool used = std::any_of(unmapped.begin(), unmapped.end(),
                                [&](const UnmappedField& u) { return u.name == name; });
  if (used) {
    name += '.';
    append_number(name, static_cast<std::uint32_t>(unmapped.size()));
  }
  unmapped.push_back(UnmappedField{std::move(name), std::move(value)});
}

} // namespace

float roughness_from_exponent(float exponent) noexcept {
  if (!(exponent > 0.0F)) {
    return 1.0F;
  }
  return std::sqrt(std::sqrt(2.0F / (exponent + 2.0F)));
}

// The exponent then the coefficient, SPCC's own order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
float highlight_reflectance(float exponent, float coefficient, float reflectivity) noexcept {
  if (!(exponent > 0.0F) || !(coefficient > 0.0F)) {
    return 0.0F;
  }
  const double n = exponent;
  const double lobe = 8.0 * (std::exp2(-n / 2.0) + n) / ((n + 2.0) * (n + 4.0));
  return static_cast<float>(static_cast<double>(kLightSpecularRatio) * coefficient * reflectivity *
                            lobe);
}

MaterialMapping map_material(const ExportedMaterial& material) {
  MaterialMapping result;
  const bool cutout = material.alpha == ExportedAlphaMode::Cutout;
  if (cutout && (material.alpha_of == 0U || material.alpha_reference > material.alpha_of)) {
    result.error = MaterialMappingError::AlphaReferenceInvalid;
    result.name = "alpha";
    return result;
  }
  const materials::BlendMode blend = cutout ? materials::BlendMode::Masked
                                     : material.alpha == ExportedAlphaMode::Opaque
                                         ? materials::BlendMode::Opaque
                                         : materials::BlendMode::Translucent;
  const materials::LitSwitches switches{.base_color_map = !material.base_color.empty(),
                                        .normal_map = !material.normal.empty(),
                                        .occlusion_reflectance_map =
                                            !material.occlusion_reflectance.empty(),
                                        .masked = blend == materials::BlendMode::Masked,
                                        .base_color_1_map = !material.base_color_1.empty(),
                                        .vertex_color = material.vertex_color,
                                        .environment_map = !material.environment.empty(),
                                        .vertex_light = material.vertex_light};
  if (!materials::lit_switches_admitted(switches)) {
    result.error = MaterialMappingError::SwitchesNotAdmitted;
    if (switches.occlusion_reflectance_map && !switches.base_color_map) {
      result.name = std::string(m::kOcclusionReflectanceMapSwitch);
    } else if (switches.masked && !switches.base_color_map) {
      result.name = "masked";
    } else {
      result.name = std::string(m::kBaseColor1MapSwitch);
    }
    return result;
  }

  MaterialAssetData& out = result.asset;
  out.template_name = std::string(m::kLitTemplate);
  const std::array<std::pair<const std::string*, std::pair<std::string_view, std::string_view>>, 4>
      textures{{
          {&material.base_color, {m::kBaseColorTexture, m::kBaseColorMapSwitch}},
          {&material.normal, {m::kNormalTexture, m::kNormalMapSwitch}},
          {&material.occlusion_reflectance,
           {m::kOcclusionReflectanceTexture, m::kOcclusionReflectanceMapSwitch}},
          {&material.base_color_1, {m::kBaseColor1Texture, m::kBaseColor1MapSwitch}},
      }};
  for (const auto& [id, names] : textures) {
    out.switches.push_back(NamedSwitch{std::string(names.second), !id->empty()});
    if (!id->empty()) {
      out.textures.push_back(NamedTexture{std::string(names.first), *id});
    }
  }
  if (!material.environment.empty()) {
    out.textures.push_back(NamedTexture{std::string(m::kEnvironmentTexture), material.environment});
  }
  out.switches.push_back(NamedSwitch{std::string(m::kVertexColorSwitch), material.vertex_color});
  out.switches.push_back(
      NamedSwitch{std::string(m::kEnvironmentMapSwitch), !material.environment.empty()});
  out.switches.push_back(NamedSwitch{std::string(m::kVertexLightSwitch), material.vertex_light});

  const auto& c = material.constants;
  const auto saturate = [](float v) { return std::clamp(v, 0.0F, 1.0F); };
  const bool highlight = c[kSpcc][0] > 0.0F && c[kSpcc][1] > 0.0F;
  const auto scalar = [&out](std::string_view name, float value) {
    out.scalars.push_back(NamedScalar{std::string(name), value});
  };
  scalar(m::kBlendModeParameter, static_cast<float>(static_cast<std::uint32_t>(blend)));
  scalar(m::kRoughness, highlight ? roughness_from_exponent(c[kSpcc][0]) : 1.0F);
  if (highlight) {
    const float w = highlight_reflectance(c[kSpcc][0], c[kSpcc][1], c[kRefp][0]);
    scalar(m::kReflectance, saturate(w * saturate(c[kFrsr][2])));
    scalar(m::kGrazingReflectance, saturate(w * saturate(c[kFrsr][1] + c[kFrsr][2])));
    scalar(m::kFresnelExponent, c[kFrsr][0]);
  }
  scalar(m::kSpecularTint, saturate(c[kRefp][1]));
  scalar(m::kReflectanceBaseLuminance, saturate(c[kRefp][2]));
  // Unclamped: the shader clamps the view factor after scale and bias.
  scalar(m::kOpacityFacing, c[kFrsa][2]);
  scalar(m::kOpacityGrazing, c[kFrsa][1] + c[kFrsa][2]);
  scalar(m::kOpacityFresnelExponent, c[kFrsa][0]);
  scalar(m::kOpacityMaskThreshold, cutout ? static_cast<float>(material.alpha_reference) /
                                                static_cast<float>(material.alpha_of)
                                          : kBlendThreshold);
  scalar(m::kSpecularOcclusion, 0.0F);
  out.vectors.push_back(NamedVector{std::string(m::kBaseColorTint), c[kCcol]});
  const float x = c[kLumi][0];
  out.vectors.push_back(NamedVector{std::string(m::kEmissive), {x, x, x, 0.0F}});

  for (std::size_t k = 0; k < kMaterialConstantCount; ++k) {
    add_unmapped(result.unmapped, std::string(kMaterialConstantNames.at(k)), floats_text(c.at(k)));
  }
  for (std::size_t k = 0; k < material.feature.size(); ++k) {
    add_unmapped(result.unmapped, "feature." + std::to_string(k), hex_text(material.feature[k]));
  }
  return result;
}

std::string render_unmapped_fields(std::span<const UnmappedField> fields) {
  std::string text;
  for (const UnmappedField& field : fields) {
    text += field.name;
    text += '\t';
    text += field.value;
    text += '\n';
  }
  return text;
}

bool parse_unmapped_fields(std::string_view text, std::vector<UnmappedField>& out) {
  out.clear();
  if (!text.empty() && !text.ends_with('\n')) {
    return false;
  }
  std::vector<UnmappedField> fields;
  while (!text.empty()) {
    const std::size_t end = text.find('\n');
    const std::string_view line = text.substr(0, end);
    text.remove_prefix(end + 1U);
    const std::size_t tab = line.find('\t');
    if (tab == std::string_view::npos || tab == 0U) {
      return false;
    }
    fields.push_back(
        UnmappedField{std::string(line.substr(0, tab)), std::string(line.substr(tab + 1U))});
  }
  out = std::move(fields);
  return true;
}

} // namespace bw::content_converter

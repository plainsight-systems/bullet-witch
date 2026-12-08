// Unit test: public contracts of bw/content_converter/material_mapping.hpp;
// each scenario names the declaration it asserts. The input records are
// built here as ExportedMaterial values.
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/material_mapping.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/materials/shading.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace cc = bw::content_converter;
namespace m = bw::materials;
using bw::testing::require;

bool hex_value(std::string_view text, std::uint32_t& value) {
  if (text.starts_with("0x") || text.starts_with("0X")) {
    text.remove_prefix(2);
  }
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value, 16);
  return error == std::errc{} && end == text.data() + text.size() && !text.empty();
}

// A record with the nine constants in their order, constant k holding (k,
// k + 0.5, k + 0.25, 1); SPCC is (n, k) = (40, 0.1); a base texture, cut out
// at 128 of 255.
cc::ExportedMaterial fixture_record() {
  cc::ExportedMaterial record;
  for (std::size_t k = 0; k < cc::kMaterialConstantCount; ++k) {
    const auto f = static_cast<float>(k);
    record.constants.at(k) = {f, f + 0.5F, f + 0.25F, 1.0F};
  }
  record.constants[7] = {40.0F, 0.1F, 0.0F, 0.0F};
  record.base_color = "model.pw0.texture.dds.a";
  record.alpha = cc::ExportedAlphaMode::Cutout;
  record.alpha_reference = 128;
  record.alpha_of = 255;
  record.feature = {0x00022490U, 0x167E0001U};
  return record;
}

// The value of a named scalar, or -1 when the mapping writes none.
float scalar_of(const cc::MaterialMapping& mapping, std::string_view name) {
  const auto found = std::find_if(mapping.asset.scalars.begin(), mapping.asset.scalars.end(),
                                  [name](const cc::NamedScalar& s) { return s.name == name; });
  return found == mapping.asset.scalars.end() ? -1.0F : found->value;
}

// (material_mapping.hpp, map_material and the mapping onto the lit
// template): row by row from a record with all four textures and a vertex
// colour: textures to texture and switch records, BTX1 the second layer;
// CCOL as stored, LUMI x as (x, x, x, 0); SPCC, REFP x and FRSR through
// highlight_reflectance to the reflectance curve; the tint, the base
// brightness weight clamped and the opacity ends kept unclamped; the alpha mode the
// record's: Cutout is Masked at reference over of (here 128 / 255, not the
// 0.5 a texture's alpha would suggest), Blend is Translucent; every
// constant and the feature words unmapped in the stated order. Then
// highlight_reflectance at two exponents and a record with no highlight
// keeping the template's defaults.
void lit_mapping() {
  cc::ExportedMaterial record = fixture_record();
  record.normal = "model.pw0.texture.dds.n";
  record.occlusion_reflectance = "model.pw0.texture.dds.g";
  record.base_color_1 = "model.pw0.texture.dds.a";
  record.vertex_color = true;
  record.constants[2] = {3.0F, 0.9F, 0.5F, 0.0F};    // FRSA
  record.constants[4] = {5.0F, 0.75F, 0.2F, 0.0F};   // FRSR
  record.constants[6] = {0.15F, 2.0F, -0.5F, 0.25F}; // REFP
  const cc::MaterialMapping mapped = cc::map_material(record);
  require(mapped.ok(), "the record maps");
  const cc::MaterialAssetData& data = mapped.asset;
  require(data.template_name == m::kLitTemplate, "the lit template");

  const std::array<std::pair<std::string_view, bool>, 7> switches{
      {{m::kBaseColorMapSwitch, true},
       {m::kNormalMapSwitch, true},
       {m::kOcclusionReflectanceMapSwitch, true},
       {m::kBaseColor1MapSwitch, true},
       {m::kVertexColorSwitch, true},
       {m::kEnvironmentMapSwitch, false},
       {m::kVertexLightSwitch, false}}};
  require(data.switches.size() == switches.size(),
          "the four texture switches, then vertex_color and environment_map");
  for (std::size_t i = 0; i < switches.size(); ++i) {
    require(data.switches[i].name == switches[i].first &&
                data.switches[i].value == switches[i].second,
            i, "switch in record order");
  }
  const std::array<std::pair<std::string_view, std::string_view>, 4> textures{
      {{m::kBaseColorTexture, "model.pw0.texture.dds.a"},
       {m::kNormalTexture, "model.pw0.texture.dds.n"},
       {m::kOcclusionReflectanceTexture, "model.pw0.texture.dds.g"},
       {m::kBaseColor1Texture, "model.pw0.texture.dds.a"}}};
  require(data.textures.size() == textures.size(), "the four textures");
  for (std::size_t i = 0; i < textures.size(); ++i) {
    require(data.textures[i].name == textures[i].first && data.textures[i].id == textures[i].second,
            i, "texture in role order");
  }
  const float w = cc::highlight_reflectance(40.0F, 0.1F, 0.15F);
  const std::array<std::pair<std::string_view, float>, 12> scalars{
      {{m::kBlendModeParameter, static_cast<float>(static_cast<int>(m::BlendMode::Masked))},
       {m::kRoughness, cc::roughness_from_exponent(40.0F)},
       {m::kReflectance, w * 0.2F},
       {m::kGrazingReflectance, w * (0.75F + 0.2F)},
       {m::kFresnelExponent, 5.0F},
       {m::kSpecularTint, 1.0F},
       {m::kReflectanceBaseLuminance, 0.0F},
       {m::kOpacityFacing, 0.5F},
       {m::kOpacityGrazing, 1.4F},
       {m::kOpacityFresnelExponent, 3.0F},
       {m::kOpacityMaskThreshold, 128.0F / 255.0F},
       {m::kSpecularOcclusion, 0.0F}}};
  require(data.scalars.size() == scalars.size(), "the twelve scalars");
  for (std::size_t i = 0; i < scalars.size(); ++i) {
    require(data.scalars[i].name == scalars[i].first && data.scalars[i].value == scalars[i].second,
            i,
            "scalar in record order, the reflectance curve's ends saturated, the opacity "
            "ends unclamped, the weights clamped");
  }
  require(std::abs(cc::roughness_from_exponent(40.0F) - 0.46714F) < 1e-4F &&
              cc::roughness_from_exponent(0.0F) == 1.0F,
          "(2 / (n + 2))^0.25, 1 at n 0");
  require(data.vectors.size() == 2U && data.vectors[0].name == m::kBaseColorTint &&
              data.vectors[0].value == record.constants[1] &&
              data.vectors[1].name == m::kEmissive &&
              data.vectors[1].value == std::array{5.0F, 5.0F, 5.0F, 0.0F},
          "CCOL as stored, LUMI's x as (x, x, x, 0)");

  const std::vector<cc::UnmappedField>& unmapped = mapped.unmapped;
  require(unmapped.size() == cc::kMaterialConstantCount + 2U, "every constant and feature word");
  for (std::size_t i = 0; i < cc::kMaterialConstantCount; ++i) {
    require(unmapped[i].name == cc::kMaterialConstantNames.at(i), i,
            "constants unmapped by name, in the stated order");
  }
  require(unmapped[4].value == "5,0.75,0.2,0" && unmapped[7].value == "40,0.1,0,0" &&
              unmapped[0].value == "0,0.5,0.25,1",
          "a constant's floats separated by ',', mapped ones whole");
  std::uint32_t feature = 0;
  require(unmapped[9].name == "feature.0" && hex_value(unmapped[9].value, feature) &&
              feature == record.feature[0] && unmapped[10].name == "feature.1",
          "the feature words in hexadecimal");

  // Blend: Translucent whatever the textures hold.
  cc::ExportedMaterial blended = fixture_record();
  blended.alpha = cc::ExportedAlphaMode::Blend;
  const cc::MaterialMapping translucent = cc::map_material(blended);
  require(translucent.ok() && scalar_of(translucent, m::kBlendModeParameter) ==
                                  static_cast<float>(static_cast<int>(m::BlendMode::Translucent)),
          "a blend record is Translucent");

  struct Highlight {
    float exponent;
    float expected;
  };
  // 100 * 8 * (2^(-n / 2) + n) / ((n + 2) * (n + 4)) at k = 1, reflectivity 1.
  const std::array<Highlight, 2> highlights{{{1.0F, 91.045695F}, {100.0F, 7.5414781F}}};
  for (std::size_t i = 0; i < highlights.size(); ++i) {
    const float got = cc::highlight_reflectance(highlights[i].exponent, 1.0F, 1.0F);
    require(std::abs(got - highlights[i].expected) <= 1e-5F * highlights[i].expected, i,
            "highlight_reflectance at an exponent");
  }

  cc::ExportedMaterial dull = fixture_record();
  dull.constants[7] = {40.0F, 0.0F, 0.0F, 0.0F};
  const cc::MaterialMapping dull_mapped = cc::map_material(dull);
  require(dull_mapped.ok() && !dull_mapped.asset.switches[4].value &&
              scalar_of(dull_mapped, m::kRoughness) == 1.0F &&
              scalar_of(dull_mapped, m::kReflectance) < 0.0F &&
              scalar_of(dull_mapped, m::kGrazingReflectance) < 0.0F &&
              scalar_of(dull_mapped, m::kFresnelExponent) < 0.0F,
          "no highlight: roughness 1 and no reflectance scalar, so the defaults apply; "
          "vertex_color clear");
}

// (material_mapping.hpp, render_unmapped_fields, parse_unmapped_fields):
// what render writes parses back to the same fields, an empty value
// included; text with no final line end, a line with no tab and an empty
// name are each refused, leaving the output empty.
void unmapped_fields_file() {
  const std::vector<cc::UnmappedField> fields{
      {"FRSR", "1,0,1,0"}, {"feature.0", "0x00022490"}, {"empty", ""}};
  const std::string text = cc::render_unmapped_fields(fields);
  std::vector<cc::UnmappedField> back;
  require(text == "FRSR\t1,0,1,0\nfeature.0\t0x00022490\nempty\t\n" &&
              cc::parse_unmapped_fields(text, back) && back.size() == fields.size(),
          "render then parse");
  for (std::size_t i = 0; i < fields.size(); ++i) {
    require(back[i].name == fields[i].name && back[i].value == fields[i].value, i,
            "the same field");
  }
  const std::array<std::pair<std::string_view, std::string_view>, 3> refused{{
      {"no final line end", "FRSR\t1,0,1,0"},
      {"a line with no tab", "FRSR\t1,0,1,0\nfeature.0\n"},
      {"an empty name", "\t1,0,1,0\n"},
  }};
  for (std::size_t i = 0; i < refused.size(); ++i) {
    std::vector<cc::UnmappedField> out{{"stale", "stale"}};
    require(!cc::parse_unmapped_fields(refused[i].second, out) && out.empty(), i, refused[i].first);
  }
}

// (material_mapping.hpp, map_material): one row per error name; the asset
// and the unmapped fields are empty on a failure.
void refusals_named() {
  cc::ExportedMaterial no_base = fixture_record();
  no_base.base_color.clear();
  no_base.occlusion_reflectance = "model.pw0.texture.dds.g";
  cc::ExportedMaterial bad_alpha = fixture_record();
  bad_alpha.alpha_reference = 256;
  struct Row {
    std::string_view note;
    cc::ExportedMaterial record;
    cc::MaterialMappingError error;
    std::string_view name;
  };
  const std::array<Row, 2> rows{{
      {"an occlusion and reflectance map without a base color map", no_base,
       cc::MaterialMappingError::SwitchesNotAdmitted, m::kOcclusionReflectanceMapSwitch},
      {"a cutout reference above its denominator", bad_alpha,
       cc::MaterialMappingError::AlphaReferenceInvalid, "alpha"},
  }};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const cc::MaterialMapping mapped = cc::map_material(rows[i].record);
    require(mapped.error == rows[i].error && mapped.name == rows[i].name &&
                mapped.asset.template_name.empty() && mapped.asset.switches.empty() &&
                mapped.unmapped.empty(),
            i, rows[i].note);
  }
}

constexpr std::array<bw::testing::Scenario<void>, 3> kScenarios{{
    {"lit_mapping", lit_mapping},
    {"refusals_named", refusals_named},
    {"unmapped_fields_file", unmapped_fields_file},
}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

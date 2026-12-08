// Unit test: bw/content_converter/stage_import.hpp, the stage material
// mapping as the runtime creates it (contract 3; bw/rendering/materials/
// material.hpp, contract 3).
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/stage_import.hpp"
#include "bw/rendering/materials/lit_template.hpp"
#include "bw/rendering/materials/material.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace cc = bw::content_converter;
namespace m = bw::materials;
using bw::testing::require;

// The material a stage draw is drawn with: mapped, encoded, decoded and
// created, every texture record bound to index 1.
m::Material created(const cc::StageMaterialRecord& record, const cc::StageMaterials& materials) {
  const cc::StageMaterialMapping mapped = cc::map_stage_material(record, materials, false);
  require(mapped.failure.ok() && mapped.mapping.ok(), "the record maps");
  cc::EncodeFailure failure;
  const std::vector<std::byte> payload = cc::encode_material_asset(mapped.mapping.asset, failure);
  require(failure.ok(), "the material encodes");
  m::MaterialAssetView view;
  require(m::decode_material_asset(payload, view).error == m::MaterialAssetError::None,
          "the material decodes");
  std::vector<m::MaterialTextureBinding> bindings;
  bindings.reserve(mapped.mapping.asset.textures.size());
  for (const cc::NamedTexture& texture : mapped.mapping.asset.textures) {
    bindings.push_back({texture.name, bw::shaders::TextureIndex{1}});
  }
  m::Material material;
  const m::MaterialFailure made = m::create_material(view, bindings, {}, material);
  require(made.ok(), "the runtime creates the material: " + made.name);
  return material;
}

// (stage_import.hpp, contract 3): an untextured constant-colour draw is
// drawn with its colour, not dropped; an explicit LENV is the material's
// own environment cube; an LENV naming no cube of the materials file is
// CubeMissing.
void stage_material_runtime() {
  cc::StageMaterials materials;
  materials.cubes.emplace("cube.water", "cubes/cube.water");
  materials.textures.emplace("texture.ground", "ground.png");
  cc::StageMaterialRecord constant;
  constant.parent = cc::StageMaterialParent::Constant;
  constant.constants[1] = {0.25F, 0.5F, 0.75F, 1.0F}; // CCOL
  const m::Material flat = created(constant, materials);
  require(!m::lit_switches(m::LitDomain::from_id(flat.permutation())).base_color_map,
          "an untextured draw samples no base colour");
  std::array<float, 4> tint{};
  std::memcpy(tint.data(), flat.block().data(), sizeof(tint));
  require(tint == constant.constants[1], "its tint is the record's colour");

  cc::StageMaterialRecord water;
  water.base_color = "texture.ground";
  water.environment = "cube.water";
  const m::Material reflecting = created(water, materials);
  require(m::lit_switches(m::LitDomain::from_id(reflecting.permutation())).environment_map,
          "an explicit LENV is the material's environment cube");

  water.environment = "cube.absent";
  require(cc::map_stage_material(water, materials, false).failure.error ==
              cc::StageImportError::CubeMissing,
          "an LENV naming no cube is CubeMissing");
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"stage_material_runtime", &stage_material_runtime},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

// Unit test: public contracts of bw/rendering/materials/track_binding.hpp
// and MaterialInstance::scalar (material.hpp, contract 6) over the lit
// template's default material (lit_template.hpp, contract 3).
#include "bw/rendering/materials/lit_template.hpp"
#include "bw/rendering/materials/material.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/materials/track_binding.hpp"
#include "bw/testing/harness.hpp"
#include "bw/testing/material_payload.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace {

namespace m = bw::materials;
namespace mp = bw::testing::materials;
using bw::testing::require;

constexpr std::string_view kU = "texcoord0_offset_u";
constexpr std::string_view kV = "texcoord0_offset_v";

// An opaque lit material with no texture and roughness 0.25.
m::MaterialInstance lit_instance() {
  const mp::Bytes payload = mp::build_payload({.switches = {{m::kBaseColorMapSwitch, 0},
                                                            {m::kNormalMapSwitch, 0},
                                                            {m::kOcclusionReflectanceMapSwitch, 0},
                                                            {m::kBaseColor1MapSwitch, 0},
                                                            {m::kVertexColorSwitch, 0},
                                                            {m::kEnvironmentMapSwitch, 0},
                                                            {m::kVertexLightSwitch, 0}},
                                               .scalars = {{m::kRoughness, 0.25F}}});
  m::MaterialAssetView view;
  require(m::decode_material_asset(payload, view).error == m::MaterialAssetError::None,
          "the payload decodes");
  m::Material material;
  require(m::create_material(view, {}, bw::shaders::SamplerIndex{0}, material).ok(),
          "the material creates");
  return m::MaterialInstance(material);
}

// (material.hpp, contract 6, scalar; track_binding.hpp, contract 1): scalar
// reads a scalar parameter as the block holds it and has no value for a
// vector or an unknown name; add refuses a name that is no scalar of the
// template, binding nothing.
void add_names_a_scalar() {
  m::MaterialInstance instance = lit_instance();
  require(instance.scalar(m::kRoughness) == std::optional<float>{0.25F} &&
              instance.scalar(kU) == std::optional<float>{0.0F},
          "scalar reads the block's values");
  require(!instance.scalar(m::kBaseColorTint).has_value() && !instance.scalar("none"),
          "a vector or unknown name has no scalar value");
  m::TrackBindings bindings;
  require(bindings.add(instance, 0, "t.u", m::kBaseColorTint) ==
                  m::MaterialError::ParameterUnknown &&
              bindings.add(instance, 0, "t.u", "none") == m::MaterialError::ParameterUnknown &&
              bindings.size() == 0U,
          "a binding to no scalar parameter is refused and binds nothing");
  require(bindings.add(instance, 0, "t.u", kU) == m::MaterialError::None && bindings.size() == 1U,
          "a binding to a scalar is added");
}

// (track_binding.hpp, contract 2): a published track is written as
// published into its parameter and its instance reported once; a frame of
// the same values reports nothing; a changed value is written again; the
// first of two equal names is the one taken; a track that stops restores
// the parent value, once.
void apply_writes_and_restores() {
  std::array<m::MaterialInstance, 2> instances{lit_instance(), lit_instance()};
  require(instances[1].set_scalar(kV, 0.5F) == m::MaterialError::None, "a parent value of 0.5");
  m::TrackBindings bindings;
  require(bindings.add(instances[1], 1, "a.u", kU) == m::MaterialError::None &&
              bindings.add(instances[1], 1, "a.v", kV) == m::MaterialError::None &&
              bindings.add(instances[0], 0, "b.u", kU) == m::MaterialError::None,
          "three bindings over two instances");
  std::vector<std::uint32_t> changed{7};
  const auto apply = [&](std::span<const std::string_view> names, std::span<const float> values) {
    bindings.apply(names, values, instances, changed);
  };
  const std::array<std::string_view, 3> names{"a.u", "a.v", "a.u"};
  apply(names, std::array{0.125F, -0.25F, 9.0F});
  require(changed == std::vector<std::uint32_t>{1} && instances[1].scalar(kU) == 0.125F &&
              instances[1].scalar(kV) == -0.25F && instances[0].scalar(kU) == 0.0F,
          "the first a.u and a.v are written into instance 1 alone, reported once");
  apply(names, std::array{0.125F, -0.25F, 3.0F});
  require(changed.empty(), "equal values write nothing");
  apply(names, std::array{0.375F, -0.25F, 3.0F});
  require(changed == std::vector<std::uint32_t>{1} && instances[1].scalar(kU) == 0.375F,
          "a changed value is written");
  const std::array<std::string_view, 2> only_b{"b.u", "x"};
  apply(only_b, std::array{2.0F, 1.0F});
  require(changed == std::vector<std::uint32_t>{0, 1} && instances[0].scalar(kU) == 2.0F &&
              instances[1].scalar(kU) == 0.0F && instances[1].scalar(kV) == 0.5F,
          "stopped tracks restore their parent values; b.u is written; both reported ascending");
  apply(only_b, std::array{2.0F, 1.0F});
  require(changed.empty(), "a restored parameter is not restored again");
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"add_names_a_scalar", &add_names_a_scalar},
    Scenario{"apply_writes_and_restores", &apply_writes_and_restores},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

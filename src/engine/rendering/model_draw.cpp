#include "bw/rendering/model_draw.hpp"

#include "bw/math/matrix/matrix4.hpp"
#include "bw/rendering/geometry/mesh_resources.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/materials/lit_template.hpp"
#include "bw/rendering/materials/material.hpp"
#include "bw/rendering/materials/material_buffer.hpp"
#include "bw/rendering/materials/shading.hpp"
#include "bw/rendering/model_resources.hpp"
#include "bw/rendering/rhi/access.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/rhi/pipeline_states.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/rhi/result.hpp"
#include "bw/rendering/scene/cpu_order.hpp"
#include "bw/rendering/scene/draw_records.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/forward_pass.hpp"
#include "bw/rendering/scene/instance.hpp"
#include "bw/rendering/scene/scene_geometry.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/rendering/shaders/artifact_file.hpp"
#include "bw/rendering/shaders/parameter_block.hpp"
#include "bw/rendering/shaders/permutation.hpp"
#include "bw/rendering/texture_asset.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/rendering/model_draw.hpp.
//
// Contract, with the readings the header leaves to the implementation:
//   - The one sampler is trilinear and is made before the first material
//     (its failure is StateFailed, index 0); the rasterizer, depth and blend
//     states are made once, before the first pipeline, whatever blend modes
//     the model uses.
//   - The forward lit shaders have the lit template's domain
//     (forward_pass.hpp, contract 1), so a material's permutation is a lit
//     permutation and the vertex types checked are the lit template's
//     (lit_template.hpp, contract 2). The lit template is the one template
//     material_templates() holds.
//   - Translucent and additive blend the alpha channel with the same
//     factors as the color.
//   - A draw whose material index is kNoMaterial or not below the model's
//     material count is DrawWithoutMaterial.
//   - A bound instance is a copy of its material's instance as step b made
//     it, which holds the material's block unchanged.
namespace bw::rendering {

namespace {

template <class Code>
ModelDrawFailure failed(ModelDrawError error, std::uint32_t index, std::string_view what, Code code,
                        std::string_view detail) {
  ModelDrawFailure failure{};
  failure.error = error;
  failure.index = index;
  failure.detail = std::string(what) + ": error " + std::to_string(static_cast<unsigned>(code));
  if (!detail.empty()) {
    failure.detail += ": ";
    failure.detail += detail;
  }
  return failure;
}

[[nodiscard]] std::string_view attribute_name(geometry::VertexAttribute attribute) noexcept {
  static constexpr std::array<std::string_view, geometry::kVertexAttributeCount> kNames{
      "Position",  "Normal",    "Tangent",   "Color0",    "Color1",    "Color2",
      "TexCoord0", "TexCoord1", "TexCoord2", "TexCoord3", "BoneSlots", "BoneWeights"};
  return kNames[static_cast<std::size_t>(attribute)];
}

// The element type the lit template decodes an attribute as.
[[nodiscard]] geometry::VertexElementType lit_type(geometry::VertexAttribute attribute) noexcept {
  switch (attribute) {
  case geometry::VertexAttribute::Position:
    return materials::kLitPositionType;
  case geometry::VertexAttribute::Normal:
  case geometry::VertexAttribute::Tangent:
    return materials::kLitFrameType;
  case geometry::VertexAttribute::Color0:
    return materials::kLitColorType;
  case geometry::VertexAttribute::Color2:
    return materials::kLitLightType;
  default:
    return materials::kLitTexCoordType;
  }
}

// Whether the layout carries the attribute with the type the template
// decodes.
[[nodiscard]] bool carries(const geometry::VertexStreamLayout& layout,
                           geometry::VertexAttribute attribute) noexcept {
  for (std::size_t i = 0; i < layout.attribute_count; ++i) {
    if (layout.attributes[i].attribute == attribute) {
      return layout.attributes[i].type == lit_type(attribute);
    }
  }
  return false;
}

ModelDrawFailure create_states(rhi::Device& device, ModelDraw& built) {
  // Back faces culled, as the depth pass culls them, so the Equal test meets
  // the layer that pass kept; contract 2 says why a model's two-sided
  // surfaces need it.
  rhi::RasterizerDescription cull_back{};
  cull_back.cull = rhi::CullMode::Clockwise;
  rhi::RasterizerStateResult rasterizer = device.rasterizer_state(cull_back);
  if (!rasterizer.ok()) {
    return failed(ModelDrawError::StateFailed, 0, "rasterizer state", rasterizer.error(),
                  rasterizer.detail());
  }
  built.rasterizer = std::move(rasterizer.value());
  // A background is seen from inside: no face is culled (contract 2f).
  rhi::RasterizerDescription cull_none = cull_back;
  cull_none.cull = rhi::CullMode::None;
  rhi::RasterizerStateResult inside = device.rasterizer_state(cull_none);
  if (!inside.ok()) {
    return failed(ModelDrawError::StateFailed, 0, "rasterizer state", inside.error(),
                  inside.detail());
  }
  built.rasterizer_inside = std::move(inside.value());
  // Equal for the opaque and masked records the depth pass drew first,
  // LessEqual for the blended draws; neither writes depth.
  for (const bool equal : {true, false}) {
    rhi::DepthStencilDescription depth{};
    depth.depth_write = false;
    depth.depth_test = equal ? rhi::CompareFunction::Equal : rhi::CompareFunction::LessEqual;
    rhi::DepthStencilStateResult state = device.depth_stencil_state(depth);
    if (!state.ok()) {
      return failed(ModelDrawError::StateFailed, 0, "depth stencil state", state.error(),
                    state.detail());
    }
    (equal ? built.depth_equal : built.depth_read) = std::move(state.value());
  }
  // None, source alpha over, added.
  const std::array<std::pair<rhi::BlendFactor, rhi::BlendFactor>, 3> factors{{
      {rhi::BlendFactor::One, rhi::BlendFactor::Zero},
      {rhi::BlendFactor::SourceAlpha, rhi::BlendFactor::InverseSourceAlpha},
      {rhi::BlendFactor::SourceAlpha, rhi::BlendFactor::One},
  }};
  const std::array<rhi::Ref<rhi::BlendState>*, 3> targets{&built.blend_none, &built.blend_over,
                                                          &built.blend_add};
  for (std::size_t i = 0; i < factors.size(); ++i) {
    rhi::BlendDescription blend{};
    blend.targets[0].color_source = factors[i].first;
    blend.targets[0].color_destination = factors[i].second;
    blend.targets[0].alpha_source = factors[i].first;
    blend.targets[0].alpha_destination = factors[i].second;
    rhi::BlendStateResult state = device.blend_state(blend);
    if (!state.ok()) {
      return failed(ModelDrawError::StateFailed, 0, "blend state", state.error(), state.detail());
    }
    *targets[i] = std::move(state.value());
  }
  return {};
}

// Step b: each material, its textures resolved, made and placed.
ModelDrawFailure create_materials(rhi::Device& device, const ModelResources& model,
                                  materials::MaterialBuffer& material_buffer, ModelDraw& built) {
  const std::span<const std::string_view> parameters = model_texture_parameters();
  for (std::uint32_t m = 0; m < model.materials.size(); ++m) {
    std::vector<materials::MaterialTextureBinding> bindings;
    for (const std::string_view parameter : parameters) {
      const ModelTexture* texture = model.texture(m, parameter);
      if (texture == nullptr) {
        continue;
      }
      const TextureAssetDimension wanted = parameter == materials::kEnvironmentTexture
                                               ? TextureAssetDimension::Cube
                                               : TextureAssetDimension::Texture2D;
      if (texture->dimension != wanted) {
        ModelDrawFailure failure{};
        failure.error = ModelDrawError::TextureNotTexture2D;
        failure.index = m;
        failure.name = std::string(parameter);
        failure.detail = std::string(texture->id.view()) + (wanted == TextureAssetDimension::Cube
                                                                ? " is not a cube texture"
                                                                : " is not a 2D texture");
        return failure;
      }
      bindings.push_back({parameter, texture->view->texture_index()});
    }
    materials::Material material;
    const materials::MaterialFailure made = materials::create_material(
        model.materials[m].view, bindings, built.sampler->index(), material);
    if (!made.ok()) {
      ModelDrawFailure failure{};
      failure.error = ModelDrawError::MaterialFailed;
      failure.index = m;
      failure.material_error = made.error;
      failure.name = made.name;
      failure.detail = std::string(model.materials[m].asset.id().view()) +
                       ": create_material error " +
                       std::to_string(static_cast<unsigned>(made.error)) + " " + made.name;
      return failure;
    }
    const materials::MaterialInstance instance(material);
    materials::MaterialSlot slot{};
    const materials::MaterialBufferFailure placed = material_buffer.add(device, instance, slot);
    if (!placed.ok()) {
      ModelDrawFailure failure = failed(ModelDrawError::MaterialBufferFailed, m, "material buffer",
                                        placed.error, placed.detail);
      return failure;
    }
    built.instances.push_back(instance);
    built.slots.push_back(slot);
  }
  return {};
}

// Step e: for each copy and each draw the mesh's bindings name, ascending,
// an instance of the draw's material placed in the buffer, and that draw's
// bindings bound to it in the mesh's order.
ModelDrawFailure bind_tracks(rhi::Device& device, const ModelResources& model,
                             materials::MaterialBuffer& material_buffer, std::uint32_t copies,
                             ModelDraw& built) {
  const geometry::MeshAssetView& mesh = model.mesh_view;
  for (std::uint32_t b = 0; b < mesh.track_binding_count(); ++b) {
    const std::uint32_t d = mesh.track_binding(b).draw;
    const auto at = std::lower_bound(built.bound_draws.begin(), built.bound_draws.end(), d);
    if (at == built.bound_draws.end() || *at != d) {
      built.bound_draws.insert(at, d);
    }
  }
  for (std::uint32_t c = 0; c < copies && !built.bound_draws.empty(); ++c) {
    for (const std::uint32_t d : built.bound_draws) {
      const std::uint32_t material = built.draw_materials[d];
      const materials::MaterialInstance instance = built.instances[material];
      materials::MaterialSlot slot{};
      const materials::MaterialBufferFailure placed = material_buffer.add(device, instance, slot);
      if (!placed.ok()) {
        return failed(ModelDrawError::MaterialBufferFailed, material, "material buffer",
                      placed.error, placed.detail);
      }
      const auto index = static_cast<std::uint32_t>(built.bound_instances.size());
      built.bound_instances.push_back(instance);
      built.bound_slots.push_back(slot);
      for (std::uint32_t b = 0; b < mesh.track_binding_count(); ++b) {
        if (mesh.track_binding(b).draw != d) {
          continue;
        }
        const std::string_view parameter = mesh.track_binding_parameter(b);
        if (built.bindings.add(instance, index, mesh.track_binding_track(b), parameter) !=
            materials::MaterialError::None) {
          ModelDrawFailure failure{};
          failure.error = ModelDrawError::TrackBindingFailed;
          failure.index = b;
          failure.name = std::string(parameter);
          failure.detail = "binding " + std::to_string(b) + " names " + failure.name +
                           ", no scalar of draw " + std::to_string(d) + "'s material template";
          return failure;
        }
      }
    }
  }
  return {};
}

// Step d, one pair: the two artifacts of the permutation, read here and
// dropped after the pipeline is made (a pipeline keeps their hashes only).
ModelDrawFailure create_pipeline(rhi::Device& device, const std::filesystem::path& shader_directory,
                                 shaders::PermutationId permutation, materials::BlendMode blend,
                                 std::uint32_t table_index, rhi::Format color_format,
                                 ModelDraw& built, bool background = false) {
  shaders::ArtifactFile vertex;
  shaders::ArtifactFile pixel;
  for (const auto& [name, file] : {std::pair{scene::kForwardLitVertexShader, &vertex},
                                   std::pair{scene::kForwardLitPixelShader, &pixel}}) {
    const shaders::ArtifactFileFailure read =
        shaders::read_artifact_file(shader_directory, name, permutation, *file);
    if (!read.ok()) {
      ModelDrawFailure failure{};
      failure.error = ModelDrawError::ArtifactFailed;
      failure.detail = shaders::artifact_file_failure_text(read, name);
      return failure;
    }
  }
  const bool blended =
      blend == materials::BlendMode::Translucent || blend == materials::BlendMode::Additive;
  rhi::GraphicsPipelineDescription description{};
  description.vertex_shader = &vertex.artifact;
  description.pixel_shader = &pixel.artifact;
  description.rasterizer = background ? &*built.rasterizer_inside : &*built.rasterizer;
  // A background draw meets no depth draw: it is tested LessEqual against
  // the surfaces drawn before it (contract 2f).
  description.depth_stencil = blended || background ? &*built.depth_read : &*built.depth_equal;
  description.blend = blend == materials::BlendMode::Translucent ? &*built.blend_over
                      : blend == materials::BlendMode::Additive  ? &*built.blend_add
                                                                 : &*built.blend_none;
  description.targets.color_formats[0] = color_format;
  description.targets.color_count = 1;
  description.targets.depth_stencil_format = kModelDepthFormat;
  description.targets.sample_count = 1;
  description.primitive = rhi::PrimitiveType::TriangleList;
  description.debug_name = "model draw forward lit";
  const rhi::Status<rhi::PipelineError> precompiled =
      device.precompile(std::span<const rhi::GraphicsPipelineDescription>{&description, 1}, {});
  if (!precompiled.ok()) {
    return failed(ModelDrawError::PipelineFailed, 0, "pipeline precompile", precompiled.error(),
                  precompiled.detail());
  }
  rhi::GraphicsPipelineResult pipeline = device.graphics_pipeline(description);
  if (!pipeline.ok()) {
    return failed(ModelDrawError::PipelineFailed, 0, "graphics pipeline", pipeline.error(),
                  pipeline.detail());
  }
  built.pipelines.push_back(
      ModelPipeline{permutation, blend, table_index, std::move(pipeline.value()), background});
  return {};
}

// A block's bytes as they are uploaded: each member's value at its offset,
// the padding around members zero, so equal values give equal bytes.
template <class Block>
[[nodiscard]] std::array<std::byte, sizeof(Block)> block_bytes(const Block& value) noexcept {
  std::array<std::byte, sizeof(Block)> image{};
  std::memcpy(image.data(), &value, sizeof(Block));
  std::array<std::byte, sizeof(Block)> out{};
  for (const shaders::MemberLayout& member : shaders::BlockLayoutOf<Block>::value.members) {
    const std::uint32_t size = shaders::place_in_hlsl(member, member.offset).size;
    std::memcpy(out.data() + member.offset, image.data() + member.offset, size);
  }
  return out;
}

// A uniform buffer holding block_bytes of one block.
template <class Block>
rhi::Status<rhi::ResourceError> make_block_buffer(rhi::Device& device, const Block& value,
                                                  std::string_view name,
                                                  rhi::Ref<rhi::Buffer>& out) {
  rhi::BufferDescription description{};
  description.size = sizeof(Block);
  description.usage = rhi::BufferUsage::Uniform;
  description.initial_access =
      rhi::Access::ShaderResourceNonPixel | rhi::Access::ShaderResourcePixel;
  description.debug_name = name;
  const std::array<std::byte, sizeof(Block)> bytes = block_bytes(value);
  rhi::BufferResult created = device.create_buffer(description, bytes);
  if (!created.ok()) {
    return {created.error(), created.detail()};
  }
  out = std::move(created.value());
  return {};
}

// Whether two values of a block upload the same bytes. The order of the two
// does not matter.
template <class Block>
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
[[nodiscard]] bool same_bytes(const Block& a, const Block& b) noexcept {
  return block_bytes(a) == block_bytes(b);
}

} // namespace

// An allocation failure while the list is first built ends the program, as
// any exception leaving a noexcept function does.
// NOLINTNEXTLINE(bugprone-exception-escape)
std::span<const std::string_view> model_texture_parameters() noexcept {
  // Every template's texture parameter names, each once, in template order.
  static const std::vector<std::string_view> kNames = [] {
    std::vector<std::string_view> names;
    for (const materials::MaterialTemplate* material_template : materials::material_templates()) {
      for (const materials::MaterialTextureParameter& texture : material_template->textures) {
        if (std::find(names.begin(), names.end(), texture.name) == names.end()) {
          names.push_back(texture.name);
        }
      }
    }
    return names;
  }();
  return kNames;
}

ModelDrawFailure create_model_draw(rhi::Device& device, const ModelResources& model,
                                   const std::filesystem::path& shader_directory,
                                   materials::MaterialBuffer& material_buffer,
                                   scene::PipelineTable& table, rhi::Format color_format,
                                   std::uint32_t copies, ModelDraw& out) {
  out = ModelDraw{};
  // a. Every draw names a material.
  for (std::uint32_t d = 0; d < model.mesh.draws.size(); ++d) {
    const std::uint32_t material = model.mesh.draws[d].material;
    if (material == geometry::kNoMaterial || material >= model.materials.size()) {
      ModelDrawFailure failure{};
      failure.error = ModelDrawError::DrawWithoutMaterial;
      failure.index = d;
      failure.detail = "the draw names no material of the model";
      return failure;
    }
  }
  ModelDraw built;
  built.material_buffer = &material_buffer;
  rhi::SamplerDescription trilinear{};
  trilinear.filter = rhi::Filter::Trilinear;
  rhi::SamplerResult sampler = device.sampler(trilinear);
  if (!sampler.ok()) {
    return failed(ModelDrawError::StateFailed, 0, "sampler", sampler.error(), sampler.detail());
  }
  built.sampler = std::move(sampler.value());
  // b. The materials.
  ModelDrawFailure failure = create_materials(device, model, material_buffer, built);
  if (!failure.ok()) {
    return failure;
  }
  // c. Each draw's group carries what its material's permutation reads.
  for (std::uint32_t d = 0; d < model.mesh.draws.size(); ++d) {
    const geometry::MeshDrawRange& draw = model.mesh.draws[d];
    const materials::MaterialInstance& instance = built.instances[draw.material];
    const std::uint32_t reads =
        instance.material_template()->vertex_attributes(instance.permutation());
    const geometry::VertexStreamLayout& layout = model.mesh.groups[draw.group].layout;
    for (std::uint32_t a = 0; a < geometry::kVertexAttributeCount; ++a) {
      const auto attribute = static_cast<geometry::VertexAttribute>(a);
      if ((reads & (1U << a)) != 0U && !carries(layout, attribute)) {
        ModelDrawFailure missing{};
        missing.error = ModelDrawError::VertexAttributeMissing;
        missing.index = d;
        missing.name = std::string(attribute_name(attribute));
        missing.detail = "group " + std::to_string(draw.group) + " lacks " + missing.name +
                         " with the type the lit template decodes";
        return missing;
      }
    }
  }
  // d. One pipeline per (permutation, blend mode), in first-use order.
  failure = create_states(device, built);
  if (!failure.ok()) {
    return failure;
  }
  for (const geometry::MeshDrawRange& draw : model.mesh.draws) {
    const materials::MaterialInstance& instance = built.instances[draw.material];
    std::size_t found = built.pipelines.size();
    for (std::size_t p = 0; p < built.pipelines.size(); ++p) {
      if (built.pipelines[p].permutation == instance.permutation() &&
          built.pipelines[p].blend_mode == instance.blend_mode()) {
        found = p;
      }
    }
    if (found == built.pipelines.size()) {
      // The pair's index in the scene's table when the culling dispatch
      // draws it (draw_records.hpp, contract 3); the CPU draws the rest.
      std::uint32_t table_index = scene::kNone;
      if (instance.blend_mode() == materials::BlendMode::Opaque ||
          instance.blend_mode() == materials::BlendMode::Masked) {
        const std::optional<std::uint32_t> index = table.index_of(scene::PipelineKey{
            instance.material_template(), instance.permutation(), instance.blend_mode()});
        if (!index.has_value()) {
          ModelDrawFailure full{};
          full.error = ModelDrawError::PipelineTableFull;
          full.detail = "the scene's pipeline table holds " + std::to_string(scene::kMaxPipelines) +
                        " other keys";
          return full;
        }
        table_index = *index;
      }
      failure = create_pipeline(device, shader_directory, instance.permutation(),
                                instance.blend_mode(), table_index, color_format, built);
      if (!failure.ok()) {
        return failure;
      }
    }
    built.draw_pipelines.push_back(static_cast<std::uint32_t>(found));
    built.draw_materials.push_back(draw.material);
  }
  // e. The track bindings, each bound draw of each copy an instance of its
  // own.
  failure = bind_tracks(device, model, material_buffer, copies, built);
  if (!failure.ok()) {
    return failure;
  }
  out = std::move(built);
  return {};
}

// The header names the copy and the draw in that order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
materials::MaterialSlot draw_slot(const ModelDraw& draw, std::uint32_t copy,
                                  std::uint32_t d) noexcept {
  const auto bound = std::lower_bound(draw.bound_draws.begin(), draw.bound_draws.end(), d);
  if (bound != draw.bound_draws.end() && *bound == d) {
    const auto k = static_cast<std::size_t>(bound - draw.bound_draws.begin());
    return draw.bound_slots[(std::size_t{copy} * draw.bound_draws.size()) + k];
  }
  return draw.slots[draw.draw_materials[d]];
}

materials::MaterialBufferFailure apply_model_tracks(ModelDraw& draw,
                                                    std::span<const std::string_view> track_names,
                                                    std::span<const float> track_values,
                                                    materials::MaterialBuffer& material_buffer) {
  if (draw.bindings.size() == 0U) {
    return {};
  }
  draw.bindings.apply(track_names, track_values, draw.bound_instances, draw.changed_instances);
  for (const std::uint32_t i : draw.changed_instances) {
    bool queued = false;
    const materials::MaterialBufferFailure placed =
        material_buffer.queue(draw.bound_slots[i], draw.bound_instances[i], queued);
    if (!placed.ok()) {
      return placed;
    }
  }
  return {};
}

ModelDrawFailure create_models_draw(rhi::Device& device,
                                    std::span<const ModelResources* const> models,
                                    const std::filesystem::path& shader_directory,
                                    materials::MaterialBuffer& material_buffer,
                                    scene::PipelineTable& table, rhi::Format color_format,
                                    ModelDraw& out, std::span<const std::uint32_t> background) {
  out = ModelDraw{};
  ModelDraw built;
  built.material_buffer = &material_buffer;
  std::uint32_t flat = 0;
  for (const ModelResources* model : models) {
    for (std::uint32_t d = 0; d < model->mesh.draws.size(); ++d, ++flat) {
      const std::uint32_t material = model->mesh.draws[d].material;
      if (material == geometry::kNoMaterial || material >= model->materials.size()) {
        ModelDrawFailure failure{};
        failure.error = ModelDrawError::DrawWithoutMaterial;
        failure.index = flat;
        failure.detail = std::string(model->mesh_asset.id().view()) + " draw " + std::to_string(d) +
                         " names no material of the model";
        return failure;
      }
    }
  }
  rhi::SamplerDescription trilinear{};
  trilinear.filter = rhi::Filter::Trilinear;
  rhi::SamplerResult sampler = device.sampler(trilinear);
  if (!sampler.ok()) {
    return failed(ModelDrawError::StateFailed, 0, "sampler", sampler.error(), sampler.detail());
  }
  built.sampler = std::move(sampler.value());
  std::vector<std::uint32_t> first_material;
  first_material.reserve(models.size());
  for (const ModelResources* model : models) {
    first_material.push_back(static_cast<std::uint32_t>(built.instances.size()));
    ModelDrawFailure failure = create_materials(device, *model, material_buffer, built);
    if (!failure.ok()) {
      failure.detail = std::string(model->mesh_asset.id().view()) + ": " + failure.detail;
      return failure;
    }
  }
  ModelDrawFailure failure = create_states(device, built);
  if (!failure.ok()) {
    return failure;
  }
  flat = 0;
  for (std::size_t k = 0; k < models.size(); ++k) {
    const ModelResources& model = *models[k];
    built.model_first_draw.push_back(flat);
    for (const geometry::MeshDrawRange& draw : model.mesh.draws) {
      const std::uint32_t material = first_material[k] + draw.material;
      const materials::MaterialInstance& instance = built.instances[material];
      const std::uint32_t reads =
          instance.material_template()->vertex_attributes(instance.permutation());
      const geometry::VertexStreamLayout& layout = model.mesh.groups[draw.group].layout;
      for (std::uint32_t a = 0; a < geometry::kVertexAttributeCount; ++a) {
        const auto attribute = static_cast<geometry::VertexAttribute>(a);
        if ((reads & (1U << a)) != 0U && !carries(layout, attribute)) {
          ModelDrawFailure missing{};
          missing.error = ModelDrawError::VertexAttributeMissing;
          missing.index = flat;
          missing.name = std::string(attribute_name(attribute));
          missing.detail = std::string(model.mesh_asset.id().view()) + " group " +
                           std::to_string(draw.group) + " lacks " + missing.name +
                           " with the type the lit template decodes";
          return missing;
        }
      }
      const bool behind = std::find(background.begin(), background.end(),
                                    static_cast<std::uint32_t>(k)) != background.end();
      std::size_t found = built.pipelines.size();
      for (std::size_t p = 0; p < built.pipelines.size(); ++p) {
        if (built.pipelines[p].permutation == instance.permutation() &&
            built.pipelines[p].blend_mode == instance.blend_mode() &&
            built.pipelines[p].background == behind) {
          found = p;
        }
      }
      if (found == built.pipelines.size()) {
        std::uint32_t table_index = scene::kNone;
        if (!behind && (instance.blend_mode() == materials::BlendMode::Opaque ||
                        instance.blend_mode() == materials::BlendMode::Masked)) {
          const std::optional<std::uint32_t> index = table.index_of(scene::PipelineKey{
              instance.material_template(), instance.permutation(), instance.blend_mode()});
          if (!index.has_value()) {
            ModelDrawFailure full{};
            full.error = ModelDrawError::PipelineTableFull;
            full.detail = "the scene's pipeline table holds " +
                          std::to_string(scene::kMaxPipelines) + " other keys";
            return full;
          }
          table_index = *index;
        }
        failure = create_pipeline(device, shader_directory, instance.permutation(),
                                  instance.blend_mode(), table_index, color_format, built, behind);
        if (!failure.ok()) {
          return failure;
        }
      }
      built.draw_pipelines.push_back(static_cast<std::uint32_t>(found));
      built.draw_materials.push_back(material);
      ++flat;
    }
  }
  // Step e over every model, one copy each: a bound draw's own instance,
  // its draw index counted over all the models.
  for (std::size_t k = 0; k < models.size(); ++k) {
    const geometry::MeshAssetView& mesh = models[k]->mesh_view;
    std::vector<std::uint32_t> local;
    for (std::uint32_t b = 0; b < mesh.track_binding_count(); ++b) {
      const std::uint32_t d = mesh.track_binding(b).draw;
      if (std::find(local.begin(), local.end(), d) == local.end()) {
        local.push_back(d);
      }
    }
    std::sort(local.begin(), local.end());
    for (const std::uint32_t d : local) {
      const std::uint32_t at = built.model_first_draw[k] + d;
      const materials::MaterialInstance instance = built.instances[built.draw_materials[at]];
      materials::MaterialSlot slot{};
      const materials::MaterialBufferFailure placed = material_buffer.add(device, instance, slot);
      if (!placed.ok()) {
        return failed(ModelDrawError::MaterialBufferFailed, built.draw_materials[at],
                      "material buffer", placed.error, placed.detail);
      }
      const auto index = static_cast<std::uint32_t>(built.bound_instances.size());
      built.bound_draws.push_back(at);
      built.bound_instances.push_back(instance);
      built.bound_slots.push_back(slot);
      for (std::uint32_t b = 0; b < mesh.track_binding_count(); ++b) {
        if (mesh.track_binding(b).draw != d) {
          continue;
        }
        const std::string_view parameter = mesh.track_binding_parameter(b);
        if (built.bindings.add(instance, index, mesh.track_binding_track(b), parameter) !=
            materials::MaterialError::None) {
          ModelDrawFailure bad{};
          bad.error = ModelDrawError::TrackBindingFailed;
          bad.index = b;
          bad.name = std::string(parameter);
          bad.detail = std::string(models[k]->mesh_asset.id().view()) + ": binding " +
                       std::to_string(b) + " names " + bad.name + ", no scalar of draw " +
                       std::to_string(d) + "'s material template";
          return bad;
        }
      }
    }
  }
  out = std::move(built);
  return {};
}

// Issues one multi-draw per pipeline over the compacted records; the opaque
// pass draws the records the depth pass drew. The static blocks are the
// caller's to bind (contract 3): the scene's and the frame's pre-exposure,
// which the forward pixel shader reads.
void record_model_draw(rhi::CommandList& list, const ModelDraw& draw, const ModelDrawFrame& frame) {
  const scene::DrawListLayout& layout = frame.culling->layout;
  const shaders::BufferIndex instances = frame.instance_buffer->view->buffer_index();
  list.set_index_buffer(*frame.geometry_buffers->indices, rhi::IndexFormat::Uint16, 0);
  for (const ModelPipeline& pipeline : draw.pipelines) {
    // A blended pipeline has no list; the CPU's draws below use it.
    if (pipeline.table_index == scene::kNone) {
      continue;
    }
    // At or past the layout's count, no instance of it has a cluster.
    if (pipeline.table_index >= layout.pipeline_count) {
      continue;
    }
    list.set_graphics_pipeline(*pipeline.pipeline);
    for (const scene::DrawPhase phase : {scene::DrawPhase::PhaseOne, scene::DrawPhase::PhaseTwo}) {
      const scene::DrawList drawn = layout.list(scene::kMainView, pipeline.table_index, phase);
      if (drawn.capacity == 0U) {
        continue;
      }
      list.set_draw_block(scene::RecordDraw{frame.culling->records_index,
                                            static_cast<std::uint32_t>(drawn.record_offset),
                                            instances, frame.bones_index});
      list.draw_indexed_indirect_count(*frame.records, *frame.counts,
                                       rhi::MultiDrawArguments{drawn.record_offset,
                                                               scene::kDrawRecordBytes,
                                                               drawn.count_offset, drawn.capacity});
    }
  }
  // The CPU's draws, in its order. An instance's pipeline is its
  // material's: the instance record names the material block it reads.
  const std::span<const scene::InstanceRecord> records = frame.instances->records();
  const std::span<const scene::LevelRecord> levels = frame.geometry->levels();
  const std::span<const scene::ClusterRecord> clusters = frame.geometry->clusters();
  auto bound = static_cast<std::uint32_t>(draw.pipelines.size());
  for (std::size_t k = 0; k < frame.order->blended.size(); ++k) {
    const scene::CpuDraw& entry = frame.order->blended[k];
    const scene::InstanceRecord& record = records[entry.instance];
    const bool behind = (record.kind_and_flags & scene::kInstanceBackground) != 0U;
    auto pipeline = static_cast<std::uint32_t>(draw.pipelines.size());
    // The record's material is one of the materials' ranges or one of the
    // bound instances' (contract 2e); an instance has its material's
    // permutation and blend mode.
    const auto find_pipeline = [&](std::span<const materials::MaterialSlot> slots,
                                   std::span<const materials::MaterialInstance> instances) {
      for (std::size_t m = 0; m < slots.size(); ++m) {
        const materials::MaterialReference reference = draw.material_buffer->reference(slots[m]);
        if (reference.buffer.value != record.material.buffer.value ||
            reference.offset != record.material.offset) {
          continue;
        }
        for (std::uint32_t p = 0; p < draw.pipelines.size(); ++p) {
          if (draw.pipelines[p].permutation == instances[m].permutation() &&
              draw.pipelines[p].blend_mode == instances[m].blend_mode() &&
              draw.pipelines[p].background == behind) {
            pipeline = p;
          }
        }
      }
    };
    find_pipeline(draw.slots, draw.instances);
    find_pipeline(draw.bound_slots, draw.bound_instances);
    if (pipeline == draw.pipelines.size()) {
      std::fputs("bw::rendering: record_model_draw was given a blended instance whose material "
                 "is none of the draw's slots (model_draw.hpp, contract 3)\n",
                 stderr);
      std::abort();
    }
    if (pipeline != bound) {
      list.set_graphics_pipeline(*draw.pipelines[pipeline].pipeline);
      bound = pipeline;
    }
    list.set_draw_block(scene::RecordDraw{frame.cpu_records_index,
                                          static_cast<std::uint32_t>(k * scene::kDrawRecordBytes),
                                          instances, frame.bones_index});
    const scene::LevelRecord& level = levels[record.first_level + entry.detail_level];
    for (std::uint32_t c = 0; c < level.cluster_count; ++c) {
      const scene::ClusterRecord& cluster = clusters[level.first_cluster + c];
      list.draw_indexed(
          rhi::DrawIndexedArguments{cluster.index_count, 1, cluster.first_index, 0, 0});
    }
  }
}

rhi::Status<rhi::ResourceError> update_scene_blocks(rhi::Device& device, const scene::View& view,
                                                    const scene::FixtureLight& light,
                                                    SceneBlocks& blocks) {
  rhi::Ref<rhi::Buffer> view_buffer = blocks.view;
  rhi::Ref<rhi::Buffer> light_buffer = blocks.fixture_light;
  if (!view_buffer || !same_bytes(view, blocks.view_value)) {
    const rhi::Status<rhi::ResourceError> made =
        make_block_buffer(device, view, "scene view block", view_buffer);
    if (!made.ok()) {
      return made;
    }
  }
  if (!light_buffer || !same_bytes(light, blocks.fixture_light_value)) {
    const rhi::Status<rhi::ResourceError> made =
        make_block_buffer(device, light, "scene fixture light block", light_buffer);
    if (!made.ok()) {
      return made;
    }
  }
  blocks.view = std::move(view_buffer);
  blocks.fixture_light = std::move(light_buffer);
  blocks.view_value = view;
  blocks.fixture_light_value = light;
  return {};
}

void bind_scene_blocks(rhi::CommandList& list, const SceneBlocks& blocks) {
  list.set_static_block(scene::kViewSlot, *blocks.view, 0);
  list.set_static_block(scene::kFixtureLightSlot, *blocks.fixture_light, 0);
}

} // namespace bw::rendering

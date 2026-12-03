#ifndef BW_RENDERING_MODEL_DRAW_HPP
#define BW_RENDERING_MODEL_DRAW_HPP

#include "bw/math/matrix/matrix4.hpp"
#include "bw/rendering/materials/material.hpp"
#include "bw/rendering/materials/material_buffer.hpp"
#include "bw/rendering/materials/shading.hpp"
#include "bw/rendering/materials/track_binding.hpp"
#include "bw/rendering/model_resources.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/rhi/pipeline_states.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/rhi/result.hpp"
#include "bw/rendering/scene/cpu_order.hpp"
#include "bw/rendering/scene/culling.hpp"
#include "bw/rendering/scene/draw_records.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/instance_set.hpp"
#include "bw/rendering/scene/scene_geometry.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/rendering/shaders/permutation.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: a loaded model drawn with its own materials: each
// material asset made into a material and an instance in the material
// buffer, one pipeline per (permutation, blend mode) the model's materials
// use, each with its index in the scene's pipeline table, and the scene's
// draw records drawn through the forward pass's lit shaders
// (docs/architecture/materials.md, "Material to pipelines";
// bw/rendering/scene/forward_pass.hpp). The host's window and the
// offscreen test both draw a model through these functions, inside a pass
// the render graph opened for them (bw/rendering/graph/executor.hpp).
//
// Contract.
//   1. A model drawn here is loaded with model_texture_parameters(): the
//      texture parameter names of every material template.
//   2. create_model_draw, in this order, each failure ending it:
//      a. every draw of the mesh names a material (DrawWithoutMaterial,
//         index the draw);
//      b. for each material of the model, in index order: each texture
//         the model holds for it is 2D, and its environment texture a cube
//         (materials::kEnvironmentTexture; TextureNotTexture2D, index the
//         material, name the parameter); create_material from its asset,
//         those textures and the one sampler (MaterialFailed, index the
//         material, material_error and name from create_material); an
//         instance of it is added to `material_buffer`
//         (MaterialBufferFailed);
//      c. for each draw, its group's layout carries every vertex
//         attribute its material's permutation reads, with the type the
//         template decodes (VertexAttributeMissing, index the draw, name
//         the attribute);
//      d. for each distinct (permutation, blend mode) among the materials
//         that a draw uses, its index in `table` when the mode is Opaque
//         or Masked (PipelineTableFull) and kNone otherwise, and
//         the two forward lit artifacts of that
//         permutation are read from `shader_directory` (ArtifactFailed,
//         detail artifact_file_failure_text) and one pipeline is made and
//         precompiled before it is created: back faces culled
//         (rhi::CullMode::Clockwise, the mesh asset's front faces being
//         counter-clockwise), the depth pass's state, so the Equal test
//         meets the triangles that pass drew; one color target of
//         `color_format`, which is the format of the texture the forward
//         pass draws into, scene colour's for a model on the post chain
//         (bw/rendering/postprocess/exposure.hpp, kSceneColorFormat);
//         depth kModelDepthFormat, one sample, triangle lists; and by
//         blend mode
//           Opaque, Masked  depth tested Equal and not written, since
//                           the depth pass drew the same records first
//                           (scene/depth_pass.hpp); no blending;
//           Translucent     depth tested LessEqual and not written,
//                           source alpha over (SourceAlpha,
//                           InverseSourceAlpha);
//           Additive        depth tested LessEqual and not written,
//                           added (SourceAlpha, One)
//         with the same factors for the alpha channel as for color
//         (StateFailed, PipelineFailed).
//         A material is one-sided: no material of the game's models
//         states two sides, and each surface that shows two is drawn as
//         two opposite-wound layers, each with its own normals and, where
//         the sides differ, its own texture region (a garment's outside
//         and its lining). With no cull either layer of such a pair can
//         win a pixel; on a garment the inner layer's normals point
//         inward, and on hair the back sheet often keeps the front's.
//         Source: Unreal Engine, f45729c0b6f0,
//         Engine/Source/Runtime/Renderer/Private/MeshPassProcessor.cpp:1859-1867
//         (a one-sided material culls back faces)
//         Not built: a two-sided material (no cull, the normal turned on
//         back faces); the game's materials state none.
//      The one sampler is made before the materials of b, since each
//      material takes its index; its failure is StateFailed with index 0.
//      e. track bindings (materials/track_binding.hpp;
//         docs/architecture/materials.md, invariant 10): for each of
//         `copies` placed copies of the model and each draw the mesh's
//         bindings name, a material instance of that copy's own, made
//         from the draw's material and added to `material_buffer`
//         (MaterialBufferFailed), and each binding of that draw bound to
//         it (TrackBindingFailed, index the binding, name the parameter,
//         when the template declares no such scalar). A draw no binding
//         names shares its material's one instance among every copy.
//      pipelines holds one entry per distinct pair, in first-use order by
//      draw; draw_pipelines has one entry per model.mesh.draws, the index
//      of the draw's pipeline. No vertex layout enters a pipeline.
//   3. record_model_draw records the scene's index buffer once and, for
//      each entry of pipelines in order, the pipeline and then, for the
//      main view's PhaseOne list and then its PhaseTwo list of that
//      pipeline's table index, a RecordDraw naming the list and one
//      counted multi-draw of it with the list's capacity as the maximum:
//      two multi-draws per dispatched pipeline, whatever is visible, and
//      no draw per instance of one; a list of capacity 0, and a pipeline
//      the frame's layout holds no list for (no instance of it has a
//      cluster), has no record and gets no multi-draw. Then, for each
//      entry of
//      frame.order->blended in order (scene/cpu_order.hpp), the instance's
//      pipeline when it changes, a RecordDraw naming the one-record list
//      at that entry's place in the buffer frame.cpu_records_index
//      names, whose record names the
//      instance, and one draw_indexed per cluster of the entry's detail
//      level: the CPU's draws, in its order, each reaching its instance
//      by index as a record does.
//      Preconditions: `list` is inside a render pass whose targets have
//      the formats in 2d with the viewport and scissor set
//      (the render graph's executor sets both for a pass, graph/executor.hpp
//      contract 1c); bind_scene_blocks and the frame's pre-exposure block
//      (bw/rendering/postprocess/exposure.hpp, bind_pre_exposure) were
//      recorded in this frame, and the pass declared that block's texel
//      Sampled; `draw` was
//      created from `model`; `material_buffer` outlives the draw; every
//      blended entry's instance carries the material of one of `draw`'s
//      slots, and a broken one stops the process with a line on stderr:
//      no blended draw is skipped.
//   4. Scene blocks. update_scene_blocks makes a uniform buffer holding
//      `view` and one holding `light` (usage Uniform, the block's bytes as
//      initial data) when `blocks` has none or the block's bytes differ
//      from those its buffer was made with; a replaced buffer is released
//      through its Ref, so frames in flight keep reading the old one. On a
//      failure `blocks` is unchanged. bind_scene_blocks records
//      set_static_block(scene::kViewSlot) and
//      set_static_block(scene::kFixtureLightSlot) with those buffers.
//   4a. draw_slot(draw, copy, d) is the range in the material buffer of
//      draw d of that copy: its own instance's when a binding names the
//      draw, its material's otherwise.
//      apply_model_tracks(draw, track_names, track_values,
//      material_buffer), once a frame before the frame's material upload
//      is declared, applies the bindings of every copy to the published
//      tracks (track_binding.hpp, contract 2) and queues each changed
//      instance's block (material_buffer.hpp, contract 5a). A model with
//      no binding does nothing.
//   2f. create_models_draw(device, models, ...) is create_model_draw over
//      several models drawn as one scene (a stage's meshes): a, b and c for
//      each model in order, every material an instance of its own in
//      `material_buffer` (instances and slots hold model 0's materials,
//      then model 1's, ...); one pipeline per distinct (permutation, blend
//      mode) over all of them, so each table index is recorded once; and
//      draw_pipelines and draw_materials over every model's draws in order,
//      model k's first at model_first_draw[k]; then e for every model with
//      one copy, the bound draws and draw_slot's d counted over every
//      model's draws (model k's draw d is model_first_draw[k] + d), models
//      in order. The models listed in `background` draw background
//      instances (scene/instance.hpp, kInstanceBackground): their draws
//      take pipelines of their own, keyed by (permutation, blend mode,
//      background), with no table index, no face culled (a background is
//      seen from inside) and depth tested LessEqual and not written,
//      whatever the blend mode, since no depth draw meets them;
//      record_model_draw issues a background record with such a pipeline.
//      A failure
//      names the model's mesh id in its detail and its index is the draw
//      or material counted over all the models.
//   5. On a failure of create_model_draw `out` is left empty. The detail
//      text is for a person; its wording is not part of the contract.
//
// Read guidance: I.1, E.27, R.1 (the Refs own every GPU object); GDSA.12
// (a material by buffer index and offset), GDSA.17 (pipelines are keyed by
// permutation and blend state and made before the first draw).
namespace bw::rendering {

inline constexpr rhi::Format kModelDepthFormat = rhi::Format::D32Float;

[[nodiscard]] std::span<const std::string_view> model_texture_parameters() noexcept;

struct ModelPipeline {
  shaders::PermutationId permutation{};
  materials::BlendMode blend_mode{materials::BlendMode::Opaque};
  // The pair's index in the scene's pipeline table; scene::kNone for a
  // blended mode, whose draws the CPU issues.
  std::uint32_t table_index{};
  rhi::Ref<rhi::GraphicsPipeline> pipeline{};
  // Contract 2f: a background model's pipeline.
  bool background{};
};

struct ModelDraw {
  // One per material of the model, in index order: the instance drawn and
  // its range in the material buffer. A caller that changes an instance
  // passes it and its slot to MaterialBuffer::update.
  std::vector<materials::MaterialInstance> instances{};
  std::vector<materials::MaterialSlot> slots{};
  std::vector<ModelPipeline> pipelines{};
  // One per model.mesh.draws: the index into pipelines.
  std::vector<std::uint32_t> draw_pipelines{};
  // One per model.mesh.draws: the draw's material, the index into
  // instances and slots.
  std::vector<std::uint32_t> draw_materials{};
  rhi::Ref<rhi::Sampler> sampler{};
  rhi::Ref<rhi::RasterizerState> rasterizer{};
  // Contract 2f: no face culled, for a background's pipelines.
  rhi::Ref<rhi::RasterizerState> rasterizer_inside{};
  // Depth tested Equal, and tested LessEqual; neither written.
  rhi::Ref<rhi::DepthStencilState> depth_equal{};
  rhi::Ref<rhi::DepthStencilState> depth_read{};
  // By blend mode: none, source alpha over, added.
  rhi::Ref<rhi::BlendState> blend_none{};
  rhi::Ref<rhi::BlendState> blend_over{};
  rhi::Ref<rhi::BlendState> blend_add{};
  // The buffer the slots are ranges of; observed, not owned.
  const materials::MaterialBuffer* material_buffer{};
  // Contract 2e. The bound draws, ascending; for copy c and bound draw k
  // the copy's own instance and its range at c * bound_draws.size() + k;
  // and every copy's bindings, whose instance indices are into
  // bound_instances.
  std::vector<std::uint32_t> bound_draws{};
  std::vector<materials::MaterialInstance> bound_instances{};
  std::vector<materials::MaterialSlot> bound_slots{};
  materials::TrackBindings bindings{};
  // The indices apply_model_tracks' last call changed; storage kept.
  std::vector<std::uint32_t> changed_instances{};
  // Contract 2f: for each model, the index of its first draw in
  // draw_pipelines and draw_materials; empty for create_model_draw.
  std::vector<std::uint32_t> model_first_draw{};
};

enum class ModelDrawError : std::uint8_t {
  None,
  DrawWithoutMaterial,
  TextureNotTexture2D,
  MaterialFailed,
  MaterialBufferFailed,
  VertexAttributeMissing,
  PipelineTableFull,
  TrackBindingFailed,
  ArtifactFailed,
  StateFailed,
  PipelineFailed,
};

struct ModelDrawFailure {
  ModelDrawError error{ModelDrawError::None};
  // The draw for DrawWithoutMaterial and VertexAttributeMissing, the
  // material for TextureNotTexture2D, MaterialFailed and
  // MaterialBufferFailed, otherwise 0.
  std::uint32_t index{};
  // Set for MaterialFailed.
  materials::MaterialError material_error{materials::MaterialError::None};
  // The parameter, the name create_material gave, or the attribute.
  std::string name{};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == ModelDrawError::None; }
};

[[nodiscard]] ModelDrawFailure create_model_draw(rhi::Device& device, const ModelResources& model,
                                                 const std::filesystem::path& shader_directory,
                                                 materials::MaterialBuffer& material_buffer,
                                                 scene::PipelineTable& table,
                                                 rhi::Format color_format, std::uint32_t copies,
                                                 ModelDraw& out);

[[nodiscard]] ModelDrawFailure create_models_draw(rhi::Device& device,
                                                  std::span<const ModelResources* const> models,
                                                  const std::filesystem::path& shader_directory,
                                                  materials::MaterialBuffer& material_buffer,
                                                  scene::PipelineTable& table,
                                                  rhi::Format color_format, ModelDraw& out,
                                                  std::span<const std::uint32_t> background = {});

// Preconditions: copy is below the copies `draw` was created with and d is
// below the model's draw count.
[[nodiscard]] materials::MaterialSlot draw_slot(const ModelDraw& draw, std::uint32_t copy,
                                                std::uint32_t d) noexcept;

[[nodiscard]] materials::MaterialBufferFailure
apply_model_tracks(ModelDraw& draw, std::span<const std::string_view> track_names,
                   std::span<const float> track_values, materials::MaterialBuffer& material_buffer);

// What record_model_draw draws from: the frame's lists, resolved to the
// frame's buffers, and the scene's buffers. Observers. The record buffer's
// index for RecordDraw is culling->records_index.
struct ModelDrawFrame {
  const scene::CullingFrame* culling{};
  rhi::Buffer* records{};
  rhi::Buffer* counts{};
  const scene::InstanceBuffer* instance_buffer{};
  const scene::GeometryBuffers* geometry_buffers{};
  // The CPU's draws: their order, the instance records and the scene's
  // tables to find each one's pipeline and clusters, and a buffer of one
  // DrawRecord per entry of order->blended, in that order, with its index
  // in the buffer array.
  const scene::CpuOrder* order{};
  const scene::InstanceSet* instances{};
  const scene::SceneGeometry* geometry{};
  shaders::BufferIndex cpu_records_index{};
  // The geometry feed's bone buffer for RecordDraw::bones, or 0 when the
  // scene holds no skinned instance.
  shaders::BufferIndex bones_index{};
};

void record_model_draw(rhi::CommandList& list, const ModelDraw& draw, const ModelDrawFrame& frame);

struct SceneBlocks {
  rhi::Ref<rhi::Buffer> view{};
  rhi::Ref<rhi::Buffer> fixture_light{};
  // The values the two buffers were made with.
  scene::View view_value{};
  scene::FixtureLight fixture_light_value{};
};

[[nodiscard]] rhi::Status<rhi::ResourceError> update_scene_blocks(rhi::Device& device,
                                                                  const scene::View& view,
                                                                  const scene::FixtureLight& light,
                                                                  SceneBlocks& blocks);

// Precondition: update_scene_blocks succeeded on `blocks`.
void bind_scene_blocks(rhi::CommandList& list, const SceneBlocks& blocks);

} // namespace bw::rendering

#endif

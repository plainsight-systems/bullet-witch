// Integration test: bw/rendering/model_draw.hpp on this Mac's Metal device
// with the build's forward lit artifacts. forward_lit_pixels and
// failures_named draw a synthetic model written to a temporary converted
// layer with the converter's encoders (asset_data.hpp) and loaded by
// load_model (model_resources.hpp); pw0_draws_with_materials draws PW0 from
// the cache the CTest fixture pw0_cache converted. Each frame is drawn into
// a target of scene colour's format under a pre-exposure factor the test
// states, as the forward pass draws on the post chain.
//
// Arguments after the scenario name: the Metal artifact directory and a
// scratch directory; pw0_draws_with_materials takes the PW0 cache third.
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/layers.hpp"
#include "bw/content/loader.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/clusters.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/graph/access.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/compiled_frame.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/graph/executor.hpp"
#include "bw/rendering/graph/schedule_policy.hpp"
#include "bw/rendering/materials/material.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/materials/material_buffer.hpp"
#include "bw/rendering/model_draw.hpp"
#include "bw/rendering/model_resources.hpp"
#include "bw/rendering/model_scene.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/post_chain.hpp"
#include "bw/rendering/postprocess/post_shaders.hpp"
#include "bw/rendering/rhi/access.hpp"
#include "bw/rendering/rhi/command_list.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/synchronization.hpp"
#include "bw/rendering/scene/cpu_order.hpp"
#include "bw/rendering/scene/culling.hpp"
#include "bw/rendering/scene/depth_hierarchy.hpp"
#include "bw/rendering/scene/depth_pass.hpp"
#include "bw/rendering/scene/draw_records.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/scene/forward_pass.hpp"
#include "bw/rendering/scene/frame_views.hpp"
#include "bw/rendering/scene/instance.hpp"
#include "bw/rendering/scene/instance_set.hpp"
#include "bw/rendering/scene/scene_geometry.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/rendering/texture_asset.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace cc = bw::content_converter;
namespace content = bw::content;
namespace geometry = bw::geometry;
namespace m = bw::materials;
namespace postprocess = bw::postprocess;
namespace rendering = bw::rendering;
namespace rhi = bw::rhi;
using bw::testing::require;

struct Arguments {
  fs::path shaders{};
  fs::path scratch{};
  fs::path pw0_cache{};
};

template <class T, class E> T take(rhi::Result<T, E> result, std::string_view what) {
  if (!result.ok()) {
    throw std::runtime_error(std::string(what) + " failed with code " +
                             std::to_string(static_cast<int>(result.error())) + ": " +
                             std::string(result.detail()));
  }
  return std::move(result.value());
}

std::unique_ptr<rhi::Device> metal_device() {
  rhi::DeviceDescription description{};
  description.backend = rhi::BackendKind::Metal;
  description.miss_policy = rhi::PipelineMissPolicy::CreateOnMiss;
  return take(rhi::Device::create(description), "Device::create");
}

// ---- the synthetic model ----------------------------------------------------

constexpr std::string_view kMeshId = "model.fixture.mesh";
constexpr std::string_view kTextureId = "model.fixture.texture.base";
constexpr std::string_view kNormalTextureId = "model.fixture.texture.normal";
constexpr std::string_view kPackedTextureId = "model.fixture.texture.packed";
constexpr std::string_view kCubeId = "model.fixture.texture.cube";
// The labelled cube: face k (+X, -X, +Y, -Y, +Z, -Z of the engine's frame)
// is (0.25 * (k + 1), 2 + k, 0.5, 1) in every texel, its green above 1.
constexpr std::array<std::uint16_t, 6> kFaceLabels{0x3400, 0x3800, 0x3A00, 0x3C00, 0x3D00, 0x3E00};
constexpr std::array<std::uint16_t, 6> kFaceGreens{0x4000, 0x4200, 0x4400, 0x4500, 0x4600, 0x4700};
constexpr std::uint32_t kColumns = 5;
constexpr std::uint32_t kRows = 5;
constexpr std::uint32_t kCellPixels = 4;
constexpr rhi::Extent2 kTarget{kColumns * kCellPixels, kRows* kCellPixels};
constexpr std::array<float, 4> kClear{0.25F, 0.5F, 0.75F, 1.0F};
// Each texture is 2 by 1, as halfs, with the 1 by 1 mip the payload
// requires as the average; a quad magnifies its texture, so the mip is never
// sampled. The base texture: one colour (0.5, 0.25, 1), alpha 0 in the left
// texel and 1 in the right. A quad's texture coordinate runs 0 to 1 left to
// right, so under the masked threshold 0.5 its leftmost pixel (alpha 0.25
// sampled with wrap) is discarded and its rightmost (0.75) drawn.
constexpr std::array<std::uint16_t, 8> kTexels{0x3800, 0x3400, 0x3C00, 0x0000,
                                               0x3800, 0x3400, 0x3C00, 0x3C00};
constexpr std::array<std::uint16_t, 4> kMip1{0x3800, 0x3400, 0x3C00, 0x3800};
// The normal map: both texels (0.75, 0.625), so t.xy = (0.5, 0.25).
constexpr std::array<std::uint16_t, 4> kNormalTexel{0x3A00, 0x3900, 0x3C00, 0x3C00};
// The occlusion and reflectance map: both texels (0.5, 0.25).
constexpr std::array<std::uint16_t, 4> kPackedTexel{0x3800, 0x3400, 0x0000, 0x3C00};

struct Quad {
  std::uint32_t cell{};
  // The vertex normal's x and z; (0, 1) faces the eye, (0, -1) faces away.
  std::array<float, 2> normal{0.0F, 1.0F};
  std::uint32_t material{};
  // The texture coordinate runs right to left, and the tangent is (-1, 0, 0)
  // with w +1 where an unmirrored quad has (1, 0, 0) with w -1.
  bool mirrored{};
  // Depth: the position's z, which is its depth through an identity
  // world_to_clip.
  float z{0.5F};
  // Wound the other way round.
  bool reversed{};
  // Authored this many cells to the right of its cell.
  float shift{};
  // The normal's y, 0 but where a scenario turns it out of the xz plane.
  float normal_y{};
  // With SyntheticModel::light, the Color2 bytes of its left (x0) and right
  // (x1) corners.
  std::array<std::array<std::uint8_t, 4>, 2> light{};
};

struct SyntheticModel {
  std::vector<cc::MaterialAssetData> materials{};
  std::vector<Quad> quads{};
  bool tangent{true};
  // The mesh carries Color2, each quad's Quad::light.
  bool light{};
  // The mesh's track bindings (mesh_asset.hpp, rule 14).
  std::vector<cc::MeshTrackBindingData> track_bindings{};
};

// A lit material asset under the table of material_asset.hpp; the defaults
// are the template's.
struct LitSpec {
  m::BlendMode blend{m::BlendMode::Opaque};
  bool base_color_map{};
  bool normal_map{};
  bool occlusion_reflectance_map{};
  std::array<float, 4> tint{1.0F, 1.0F, 1.0F, 1.0F};
  std::array<float, 4> emissive{};
  float roughness{1.0F};
  float reflectance{0.04F};
  float grazing_reflectance{1.0F};
  float fresnel_exponent{5.0F};
  float specular_tint{};
  float opacity_facing{1.0F};
  float opacity_grazing{1.0F};
  float opacity_fresnel_exponent{1.0F};
  float reflectance_base_luminance{};
  bool environment{};
  bool vertex_light{};
  std::string_view extra_switch{};
};
cc::MaterialAssetData lit_asset(const LitSpec& s) {
  cc::MaterialAssetData a;
  a.template_name = std::string(m::kLitTemplate);
  a.switches = {{std::string(m::kBaseColorMapSwitch), s.base_color_map},
                {std::string(m::kNormalMapSwitch), s.normal_map},
                {std::string(m::kOcclusionReflectanceMapSwitch), s.occlusion_reflectance_map},
                {std::string(m::kBaseColor1MapSwitch), false},
                {std::string(m::kVertexColorSwitch), false},
                {std::string(m::kEnvironmentMapSwitch), s.environment},
                {std::string(m::kVertexLightSwitch), s.vertex_light}};
  if (!s.extra_switch.empty()) {
    a.switches.push_back({std::string(s.extra_switch), true});
  }
  a.scalars = {{std::string(m::kBlendModeParameter), static_cast<float>(static_cast<int>(s.blend))},
               {std::string(m::kRoughness), s.roughness},
               {std::string(m::kReflectance), s.reflectance},
               {std::string(m::kGrazingReflectance), s.grazing_reflectance},
               {std::string(m::kFresnelExponent), s.fresnel_exponent},
               {std::string(m::kSpecularTint), s.specular_tint},
               {std::string(m::kReflectanceBaseLuminance), s.reflectance_base_luminance},
               {std::string(m::kOpacityFacing), s.opacity_facing},
               {std::string(m::kOpacityGrazing), s.opacity_grazing},
               {std::string(m::kOpacityFresnelExponent), s.opacity_fresnel_exponent}};
  a.vectors = {{std::string(m::kBaseColorTint), s.tint}, {std::string(m::kEmissive), s.emissive}};
  if (s.base_color_map) {
    a.textures.push_back({std::string(m::kBaseColorTexture), std::string(kTextureId)});
  }
  if (s.normal_map) {
    a.textures.push_back({std::string(m::kNormalTexture), std::string(kNormalTextureId)});
  }
  if (s.occlusion_reflectance_map) {
    a.textures.push_back(
        {std::string(m::kOcclusionReflectanceTexture), std::string(kPackedTextureId)});
  }
  if (s.environment) {
    a.textures.push_back({std::string(m::kEnvironmentTexture), std::string(kCubeId)});
  }
  return a;
}

template <class T> void append(std::vector<std::byte>& out, const T& value) {
  const auto* bytes = reinterpret_cast<const std::byte*>(&value);
  out.insert(out.end(), bytes, bytes + sizeof(T));
}

// The cell's rectangle in clip space; with an identity world_to_clip the
// world position is the clip position at z 0.5.
std::array<float, 4> cell_rect(std::uint32_t cell) {
  const std::uint32_t column = cell % kColumns;
  const std::uint32_t row = cell / kColumns;
  const float x0 = -1.0F + (2.0F * static_cast<float>(column) / kColumns);
  const float y1 = 1.0F - (2.0F * static_cast<float>(row) / kRows);
  return {x0, y1 - (2.0F / kRows), x0 + (2.0F / kColumns), y1};
}

std::int16_t snorm(float value) { return static_cast<std::int16_t>(value * 32767.0F); }

cc::MeshAssetData mesh_of(const SyntheticModel& model) {
  using geometry::VertexAttribute;
  using geometry::VertexElementType;
  cc::MeshGroupData group;
  geometry::VertexStreamLayout& layout = group.layout;
  std::uint32_t offset = 0;
  const auto add = [&](VertexAttribute attribute, VertexElementType type, std::uint32_t size) {
    layout.attributes[layout.attribute_count++] = {attribute, type, 0, offset};
    offset += size;
  };
  add(VertexAttribute::Position, VertexElementType::Float3, 12);
  add(VertexAttribute::Normal, VertexElementType::Short4Norm, 8);
  if (model.tangent) {
    add(VertexAttribute::Tangent, VertexElementType::Short4Norm, 8);
  }
  add(VertexAttribute::TexCoord0, VertexElementType::Half2, 4);
  if (model.light) {
    add(VertexAttribute::Color2, VertexElementType::UByte4Norm, 4);
  }
  layout.streams[0].stride = offset;
  layout.stream_count = 1;
  cc::MeshAssetData mesh;
  for (std::uint32_t q = 0; q < model.quads.size(); ++q) {
    const Quad& quad = model.quads[q];
    const auto [x0, y0, x1, y1] = cell_rect(quad.cell);
    const float dx = quad.shift * 2.0F / kColumns;
    const std::uint16_t left = quad.mirrored ? 0x3C00 : 0x0000;
    const std::uint16_t right = quad.mirrored ? 0x0000 : 0x3C00;
    const std::int16_t sign = quad.mirrored ? -32767 : 32767;
    std::array corners{std::tuple{x0, y0, left}, std::tuple{x1, y0, right},
                       std::tuple{x1, y1, right}, std::tuple{x0, y1, left}};
    if (quad.reversed) {
      std::swap(corners[1], corners[3]);
    }
    for (const auto& [x, y, u] : corners) {
      append(group.stream0, std::array{x + dx, y, quad.z});
      append(group.stream0, std::array<std::int16_t, 4>{snorm(quad.normal[0]), snorm(quad.normal_y),
                                                        snorm(quad.normal[1]), 0});
      if (model.tangent) {
        append(group.stream0,
               std::array<std::int16_t, 4>{sign, 0, 0, static_cast<std::int16_t>(-sign)});
      }
      append(group.stream0, std::array<std::uint16_t, 2>{u, 0x3800});
      if (model.light) {
        append(group.stream0, quad.light[x == x0 ? 0 : 1]);
      }
    }
    mesh.draws.push_back(geometry::MeshDrawRecord{.base_vertex = 4 * q,
                                                  .vertex_count = 4,
                                                  .index_count = 6,
                                                  .material = quad.material,
                                                  .bone_map = geometry::kNoBoneMap});
  }
  group.vertex_count = 4 * static_cast<std::uint32_t>(model.quads.size());
  group.indices = {0, 1, 2, 0, 2, 3};
  group.draw_count = static_cast<std::uint32_t>(model.quads.size());
  mesh.groups.push_back(std::move(group));
  mesh.material_count = static_cast<std::uint32_t>(model.materials.size());
  mesh.bounds_max = {1.4F, 1.0F, 0.75F};
  mesh.bounds_min = {-1.0F, -1.0F, 0.25F};
  mesh.center = {0.0F, 0.0F, 0.5F};
  mesh.radius = 1.5F;
  mesh.track_bindings = model.track_bindings;
  return mesh;
}

void write_asset(const fs::path& root, content::AssetKind kind, std::string_view id,
                 const std::vector<std::byte>& payload, const cc::EncodeFailure& failure) {
  require(failure.ok() && !payload.empty(), "the synthetic asset encodes: " + std::string(id));
  const content::AssetId asset = content::make_asset_id(id).id;
  const std::vector<std::byte> file = cc::encode_cooked_asset(kind, asset, {}, payload);
  const fs::path path = root / content::asset_relative_path(asset);
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
  require(out.good(), "written: " + path.string());
}

// A 2 by 1 half-float texture of the two texels with its 1 by 1 mip.
void write_texture(const fs::path& root, std::string_view id,
                   const std::array<std::uint16_t, 8>& texels,
                   const std::array<std::uint16_t, 4>& mip) {
  cc::TextureAssetData texture{.width = 2,
                               .height = 1,
                               .mip_levels = 2,
                               .format = rendering::TextureFormat::R16G16B16A16Float};
  texture.subresources.push_back({16, {}});
  append(texture.subresources[0].bytes, texels);
  texture.subresources.push_back({8, {}});
  append(texture.subresources[1].bytes, mip);
  cc::EncodeFailure failure;
  write_asset(root, content::AssetKind::Texture, id, cc::encode_texture_asset(texture, failure),
              failure);
}

std::array<std::uint16_t, 8> both(const std::array<std::uint16_t, 4>& texel) {
  return {texel[0], texel[1], texel[2], texel[3], texel[0], texel[1], texel[2], texel[3]};
}

// The model's converted layer under `root`, loaded with
// model_texture_parameters().
void load_synthetic(rhi::Device& device, const SyntheticModel& model, const fs::path& root,
                    rendering::ModelResources& out) {
  fs::remove_all(root);
  fs::create_directories(root);
  cc::EncodeFailure failure;
  // The cluster and level tables the scene reads (mesh_asset.hpp, rules
  // 10 and 11), as the converter writes them.
  cc::MeshAssetData mesh = mesh_of(model);
  require(cc::build_clusters(mesh).ok(), "the synthetic mesh's clusters build");
  write_asset(root, content::AssetKind::Mesh, kMeshId, cc::encode_mesh_asset(mesh, failure),
              failure);
  for (std::uint32_t i = 0; i < model.materials.size(); ++i) {
    write_asset(root, content::AssetKind::Material,
                std::string(kMeshId) + ".material." + std::to_string(i),
                cc::encode_material_asset(model.materials[i], failure), failure);
  }
  write_texture(root, kTextureId, kTexels, kMip1);
  write_texture(root, kNormalTextureId, both(kNormalTexel), kNormalTexel);
  write_texture(root, kPackedTextureId, both(kPackedTexel), kPackedTexel);
  // 4 by 4 faces, so a filtered sample near a face's centre reads that
  // face alone, with their 2 by 2 and 1 by 1 mips.
  cc::TextureAssetData cube{.width = 4,
                            .height = 4,
                            .faces = 6,
                            .mip_levels = 3,
                            .format = rendering::TextureFormat::R16G16B16A16Float,
                            .dimension = rendering::TextureAssetDimension::Cube};
  for (std::size_t k = 0; k < 6U; ++k) {
    for (const std::uint32_t edge : {4U, 2U, 1U}) {
      cube.subresources.push_back({edge * 8U, {}});
      for (std::uint32_t t = 0; t < edge * edge; ++t) {
        append(cube.subresources.back().bytes,
               std::array<std::uint16_t, 4>{kFaceLabels[k], kFaceGreens[k], 0x3800, 0x3C00});
      }
    }
  }
  write_asset(root, content::AssetKind::Texture, kCubeId, cc::encode_texture_asset(cube, failure),
              failure);
  const std::string record = content::encode_converted_cache_record(
      {content::kCookedFormatVersion, "synthetic", 0, "import-characters"});
  std::ofstream(root / content::kConvertedCacheRecordFile) << record;
  const content::OpenLayersResult opened = content::open_layers(std::nullopt, std::nullopt, root);
  require(opened.ok(), "the synthetic layer opens: " + opened.detail);
  const content::Loader loader(opened.layers);
  const rendering::ModelLoadFailure loaded =
      rendering::load_model(device, loader, content::make_asset_id(kMeshId).id,
                            rendering::model_texture_parameters(), out);
  require(loaded.ok(), "the synthetic model loads: " + loaded.id + ": " + loaded.detail);
}

// ---- drawing and reading back -------------------------------------------------

std::vector<float> to_floats(std::span<const std::byte> halves) {
  std::vector<float> out;
  for (std::size_t at = 0; at + 1 < halves.size(); at += 2) {
    const auto h =
        static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(halves[at]) |
                                   (std::to_integer<std::uint32_t>(halves[at + 1]) << 8U));
    const std::uint32_t exponent = (h >> 10U) & 0x1FU;
    const float mantissa = static_cast<float>(h & 0x3FFU);
    const float magnitude = exponent == 0U
                                ? std::ldexp(mantissa, -24)
                                : std::ldexp(1024.0F + mantissa, static_cast<int>(exponent) - 25);
    out.push_back((h & 0x8000U) != 0U ? -magnitude : magnitude);
  }
  return out;
}

// One frame of the model into a cleared target of `format` through the
// render graph, the way model_scene.hpp declares one: the model's draws
// entered as instances at `object_to_world`, the culling dispatch, the
// depth pass with the hierarchy built after each of its draws, and the
// forward pass drawing the main view's records and then the CPU order's
// blended draws (model_draw.hpp, contract 3) under the pre-exposure block
// of a 1 by 1 texel holding `factor` (post_shaders.hpp, contract 1); the
// target read back through the graph's readback mark.
struct Frame {
  rhi::StagingLayout layout{};
  std::vector<std::byte> bytes{};
};
Frame draw_frame(rhi::Device& device, const fs::path& shaders,
                 const rendering::ModelResources& model, const rendering::ModelDraw& draw,
                 const bw::scene::PipelineTable& table, rhi::Format format, rhi::Extent2 extent,
                 const bw::scene::View& view, const bw::math::Matrix4f& view_to_clip,
                 const bw::scene::FixtureLight& light, const bw::math::Matrix4f& object_to_world,
                 float factor) {
  namespace graph = bw::graph;
  namespace scene = bw::scene;
  rhi::TextureDescription target_description{};
  target_description.extent = rhi::Extent3{extent.width, extent.height, 1};
  target_description.format = format;
  target_description.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySource;
  target_description.initial_access = rhi::Access::RenderTarget;
  target_description.clear_value.color = kClear;
  target_description.debug_name = "model draw target";
  const rhi::Ref<rhi::Texture> target =
      take(device.create_texture(target_description), "create the target");
  rendering::SceneBlocks blocks;
  require(rendering::update_scene_blocks(device, view, light, blocks).ok(), "the scene blocks");
  // The factor's texel and the PreExposure block naming it.
  rhi::TextureDescription texel_description{};
  texel_description.extent = rhi::Extent3{1, 1, 1};
  texel_description.format = postprocess::kExposureFormat;
  texel_description.usage = rhi::TextureUsage::ShaderResource;
  texel_description.initial_access = rhi::kShaderResourceMask;
  texel_description.debug_name = "model draw factor";
  const std::array<rhi::SubresourceData, 1> texel_data{
      rhi::SubresourceData{std::as_bytes(std::span<const float, 1>{&factor, 1}), 4U, 0U}};
  const rhi::Ref<rhi::Texture> texel =
      take(device.create_texture(texel_description, texel_data), "create the factor texel");
  const rhi::Ref<rhi::ShaderResourceView> texel_view =
      take(device.create_shader_resource_view(texel, rhi::TextureViewDescription{}),
           "the factor texel's view");
  postprocess::PreExposure pre_exposure{};
  pre_exposure.factor = texel_view->texture_index();
  rhi::BufferDescription block_description{};
  block_description.size = sizeof(postprocess::PreExposure);
  block_description.usage = rhi::BufferUsage::Uniform;
  block_description.initial_access =
      rhi::Access::ShaderResourceNonPixel | rhi::Access::ShaderResourcePixel;
  block_description.debug_name = "model draw pre-exposure";
  const rhi::Ref<rhi::Buffer> block =
      take(device.create_buffer(
               block_description,
               std::as_bytes(std::span<const postprocess::PreExposure, 1>{&pre_exposure, 1})),
           "the pre-exposure block");

  // The scene: the mesh's tables and one instance per draw.
  const geometry::MeshAssetView& mesh = model.mesh_view;
  std::uint32_t indices = 0;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    indices += mesh.group(g).index_count;
  }
  scene::SceneGeometry tables(scene::SceneGeometryCapacity{
      mesh.cluster_count(), mesh.draw_count() * mesh.level_count(), indices});
  std::vector<geometry::VertexStreams> streams;
  streams.reserve(model.mesh.groups.size());
  for (const geometry::MeshGroupResources& group : model.mesh.groups) {
    streams.push_back(group.block);
  }
  scene::SceneMesh scene_mesh;
  require(tables.add_mesh(mesh, streams, scene_mesh).ok(), "the mesh's tables");
  scene::InstanceSet instances(mesh.draw_count());
  for (std::uint32_t d = 0; d < mesh.draw_count(); ++d) {
    const std::uint32_t material = model.mesh.draws[d].material;
    scene::InstanceDescription description{};
    description.geometry = scene_mesh.draws[d];
    description.material = draw.material_buffer->reference(draw.slots[material]);
    description.blend_mode = draw.instances[material].blend_mode();
    description.pipeline = draw.pipelines[draw.draw_pipelines[d]].table_index;
    description.transform = object_to_world;
    scene::InstanceId id{};
    require(instances.enter(description, id) == scene::InstanceError::None, "an instance");
  }
  scene::InstanceBuffer instance_buffer;
  scene::GeometryBuffers geometry_buffers;
  require(scene::upload_geometry(device, tables, geometry_buffers).ok(), "upload_geometry");
  bw::math::Matrix4f world_to_clip{};
  std::memcpy(&world_to_clip, &view.world_to_clip, sizeof(world_to_clip));
  scene::SceneViewDescription main{};
  main.world_to_clip = world_to_clip;
  main.view_to_clip = view_to_clip;
  main.eye = bw::math::Vector3f{view.eye_position.x, view.eye_position.y, view.eye_position.z};
  main.viewport_width = static_cast<float>(extent.width);
  main.viewport_height = static_cast<float>(extent.height);
  scene::FrameViews views;
  views.begin_frame(scene::make_scene_view(main), false, 0.0);
  scene::Culling culling;
  require(scene::create_culling(device, shaders, culling).ok(), "create_culling");
  scene::DepthHierarchy hierarchy;
  require(scene::create_depth_hierarchy(device, shaders, hierarchy).ok() &&
              hierarchy.begin_frame(device, extent).ok(),
          "the depth hierarchy");
  scene::DepthPass depth_pass;
  require(
      scene::create_depth_pass(device, shaders, rendering::kModelDepthFormat, depth_pass).ok() &&
          depth_pass.prepare(device, table).ok(),
      "the depth pass");
  scene::CpuOrder order;
  scene::order_cpu_draws(views.main(), instances.records(), tables.levels(), order);
  std::vector<scene::DrawRecord> cpu(std::max<std::size_t>(order.blended.size(), 1U));
  for (std::size_t k = 0; k < order.blended.size(); ++k) {
    cpu[k].instance = order.blended[k].instance;
    cpu[k].detail_level = order.blended[k].detail_level;
  }
  rhi::BufferDescription cpu_description{};
  cpu_description.size = cpu.size() * sizeof(scene::DrawRecord);
  cpu_description.usage = rhi::BufferUsage::ShaderResource;
  cpu_description.initial_access = rhi::kShaderResourceMask;
  cpu_description.debug_name = "cpu records";
  const rhi::Ref<rhi::Buffer> cpu_records = take(
      device.create_buffer(cpu_description, std::as_bytes(std::span<const scene::DrawRecord>(cpu))),
      "the CPU records");
  const rhi::Ref<rhi::ShaderResourceView> cpu_view = take(
      device.create_shader_resource_view(cpu_records, rhi::BufferViewDescription{}), "its view");

  Frame frame{rhi::staging_layout(target->description(), 0), {}};
  const rhi::Ref<rhi::StagingBuffer> staging =
      take(device.create_staging_buffer(frame.layout.total_bytes, "model draw readback"),
           "create_staging_buffer");
  const rhi::Ref<rhi::GpuFence> fence = take(device.create_fence("model draw"), "create_fence");

  graph::FrameGraph frame_graph;
  require(scene::declare_instance_upload(device, instances, instance_buffer, frame_graph).ok(),
          "declare_instance_upload");
  const graph::TextureHandle color = frame_graph.import_texture(
      graph::ImportedTexture{target.get(), rhi::Access::RenderTarget, rhi::Access::CopySource});
  const postprocess::FramePreExposure frame_pre_exposure{
      frame_graph.import_texture(
          graph::ImportedTexture{texel.get(), rhi::kShaderResourceMask, rhi::kShaderResourceMask}),
      block.get()};
  const scene::DepthHierarchyFrame built = scene::declare_depth_hierarchy(hierarchy, frame_graph);
  scene::CullingFrame lists;
  require(scene::declare_culling_phase_one(
              culling, device, frame_graph,
              scene::CullingInputs{&views, &instances, &instance_buffer, &tables, &geometry_buffers,
                                   &hierarchy, built.history},
              lists)
              .ok(),
          "culling phase one");
  const graph::TextureHandle depth = frame_graph.create_texture(graph::FrameTextureDescription{
      extent, rendering::kModelDepthFormat, rhi::ClearValue{}, "model draw depth"});
  scene::DepthDrawInputs depth_draw{depth,
                                    graph::Contents::Clear,
                                    &lists,
                                    scene::DrawPhase::PhaseOne,
                                    &instance_buffer,
                                    &geometry_buffers,
                                    blocks.view.get()};
  scene::declare_depth_draw(depth_pass, frame_graph, depth_draw);
  scene::declare_depth_hierarchy_build(hierarchy, frame_graph, built, depth,
                                       scene::DepthHierarchyBuild::First);
  scene::declare_culling_phase_two(culling, frame_graph, lists, built.first_build);
  depth_draw.contents = graph::Contents::Keep;
  depth_draw.phase = scene::DrawPhase::PhaseTwo;
  scene::declare_depth_draw(depth_pass, frame_graph, depth_draw);
  scene::declare_depth_hierarchy_build(hierarchy, frame_graph, built, depth,
                                       scene::DepthHierarchyBuild::Second);
  const std::array<graph::TextureUse, 3> uses{
      graph::TextureUse{color, graph::Access::Attachment, graph::Contents::Clear, 0},
      graph::TextureUse{depth, graph::Access::DepthTest, graph::Contents::Keep, 0},
      graph::TextureUse{frame_pre_exposure.factor, graph::Access::Sampled, graph::Contents::Keep,
                        0}};
  const std::array<graph::BufferUse, 3> list_uses{
      graph::BufferUse{lists.records, graph::Access::Arguments},
      graph::BufferUse{lists.counts, graph::Access::Arguments},
      graph::BufferUse{instance_buffer.handle, graph::Access::Sampled}};
  auto record = [&](graph::RecordContext& context) {
    rendering::bind_scene_blocks(context.list(), blocks);
    postprocess::bind_pre_exposure(context.list(), frame_pre_exposure);
    rendering::ModelDrawFrame drawn{};
    drawn.culling = &lists;
    drawn.records = context.buffer(lists.records);
    drawn.counts = context.buffer(lists.counts);
    drawn.instance_buffer = &instance_buffer;
    drawn.geometry_buffers = &geometry_buffers;
    drawn.order = &order;
    drawn.instances = &instances;
    drawn.geometry = &tables;
    drawn.cpu_records_index = cpu_view->buffer_index();
    rendering::record_model_draw(context.list(), draw, drawn);
  };
  frame_graph.add_pass(
      graph::PassDeclaration{"model draw", graph::PassKind::Raster, uses, list_uses, record});
  frame_graph.mark_readback(color, graph::ReadBack{staging.get(), fence.get(), 0});
  const graph::SchedulePolicy* policy = graph::schedule_policy_for(rhi::BackendKind::Metal);
  require(policy != nullptr, "the Metal schedule policy");
  graph::CompiledFrame compiled;
  require(frame_graph.compile(*policy, device.capabilities(), compiled).ok(), "the graph compiles");
  rhi::CommandList list;
  require(graph::execute(compiled, frame_graph, device, list).ok(), "the graph executes");
  require(device.execute(list).ok(), "execute succeeds");
  const rhi::EndFrameResult ended = device.end_frame();
  const rhi::StagingLock lock =
      take(device.lock_staging(*staging, *fence, rhi::WaitPolicy::Block), "lock_staging");
  require(!ended.gpu_fault, "the GPU reports no fault");
  frame.bytes.assign(lock.bytes.begin(), lock.bytes.end());
  require(device.unlock_staging(*staging) == rhi::StagingError::None, "unlock_staging");
  device.wait_idle();
  return frame;
}

const bw::math::Matrix4f kIdentity = bw::math::Matrix4f::translation(bw::math::Vector3f{0, 0, 0});

// ---- the lit template and shading model as their headers state them ------------

using V3 = std::array<float, 3>;
float dot(const V3& a, const V3& b) { return (a[0] * b[0]) + (a[1] * b[1]) + (a[2] * b[2]); }
V3 cross(const V3& a, const V3& b) {
  return {(a[1] * b[2]) - (a[2] * b[1]), (a[2] * b[0]) - (a[0] * b[2]),
          (a[0] * b[1]) - (a[1] * b[0])};
}
V3 normalized(const V3& v) {
  const float length = std::sqrt(dot(v, v));
  return {v[0] / length, v[1] / length, v[2] / length};
}
float saturate(float v) { return std::clamp(v, 0.0F, 1.0F); }
// A vertex normal as the stream stores it, decoded and made unit length.
V3 stored_normal(const std::array<float, 2>& xz) {
  return normalized({static_cast<float>(snorm(xz[0])) / 32767.0F, 0.0F,
                     static_cast<float>(snorm(xz[1])) / 32767.0F});
}

struct Attributes {
  V3 diffuse_albedo{};
  V3 f0{};
  V3 f90{};
  float roughness{};
  V3 normal{};
  V3 emissive{};
  float ambient_occlusion{1.0F};
  float opacity{1.0F};
};

// lit_template.hpp, contract 5, for a quad's pixel seen along v: the base
// texture's colour where the material samples it, the normal map's texel
// in the quad's tangent frame, the packed texture's two channels.
Attributes template_attributes(const LitSpec& s, const Quad& quad, const V3& v) {
  std::array<float, 4> base = s.tint;
  if (s.base_color_map) {
    base = {base[0] * 0.5F, base[1] * 0.25F, base[2], base[3]};
  }
  const V3 rgb{base[0], base[1], base[2]};
  Attributes a;
  a.diffuse_albedo = rgb;
  const V3 n = stored_normal(quad.normal);
  a.normal = n;
  if (s.normal_map) {
    const V3 t{quad.mirrored ? -1.0F : 1.0F, 0.0F, 0.0F};
    const float w = quad.mirrored ? 1.0F : -1.0F;
    const V3 b = cross(n, t);
    constexpr float tx = 0.5F;
    constexpr float ty = 0.25F;
    const float tz = std::sqrt(saturate(1.0F - (tx * tx) - (ty * ty)));
    a.normal = normalized({(tx * t[0]) + (ty * w * b[0]) + (tz * n[0]),
                           (tx * t[1]) + (ty * w * b[1]) + (tz * n[1]),
                           (tx * t[2]) + (ty * w * b[2]) + (tz * n[2])});
  }
  const float n_v = saturate(dot(a.normal, v));
  const auto curve = [n_v](float facing, float grazing, float e) {
    return facing + ((grazing - facing) * std::pow(1.0F - n_v, e));
  };
  float mask =
      1.0F + ((dot(rgb, {0.2126F, 0.7152F, 0.0722F}) - 1.0F) * s.reflectance_base_luminance);
  if (s.occlusion_reflectance_map) {
    a.ambient_occlusion = 0.5F;
    mask *= 0.25F;
  }
  const float r = saturate(curve(s.reflectance, s.grazing_reflectance, s.fresnel_exponent) * mask);
  const float top = std::max({rgb[0], rgb[1], rgb[2], 1e-4F});
  for (std::size_t c = 0; c < 3; ++c) {
    a.f0[c] = r * (1.0F + (((rgb[c] / top) - 1.0F) * s.specular_tint));
    a.emissive[c] = s.emissive[c] * rgb[c];
  }
  a.f90 = a.f0;
  a.roughness = s.roughness;
  // The opacity's view factor takes the shading normal's dot, unsaturated,
  // and is clamped after scale and bias.
  a.opacity = base[3] * saturate(s.opacity_facing + ((s.opacity_grazing - s.opacity_facing) *
                                                     std::pow(std::abs(1.0F - dot(a.normal, v)),
                                                              s.opacity_fresnel_exponent)));
  return a;
}

// forward_pass.hpp, contract 3.
V3 shade(const Attributes& a, const V3& v, const bw::scene::FixtureLight& light) {
  constexpr float pi = 3.14159265358979F;
  const V3 n = a.normal;
  const V3 l{light.direction.x, light.direction.y, light.direction.z};
  const V3 h = normalized({v[0] + l[0], v[1] + l[1], v[2] + l[2]});
  const float n_l = saturate(dot(n, l));
  const float n_h = saturate(dot(n, h));
  const float v_h = saturate(dot(v, h));
  const float n_v = std::abs(dot(n, v)) + 1e-5F;
  const float r = std::clamp(a.roughness, bw::scene::kMinimumRoughness, 1.0F);
  const float a2 = r * r * r * r;
  const float d_term = (n_h * n_h * (a2 - 1.0F)) + 1.0F;
  const float d = a2 / (pi * d_term * d_term);
  const float vis = 0.5F / ((n_l * std::sqrt((n_v * n_v * (1.0F - a2)) + a2)) +
                            (n_v * std::sqrt((n_l * n_l * (1.0F - a2)) + a2)));
  const float fade = saturate(bw::scene::kGrazingFadeScale * std::max({a.f0[0], a.f0[1], a.f0[2]}));
  const std::array<float, 4> q{(r * -1.0F) + 1.0F, (r * -0.0275F) + 0.0425F, (r * -0.572F) + 1.04F,
                               (r * 0.022F) - 0.04F};
  const float t = (std::min(q[0] * q[0], std::exp2(-9.28F * n_v)) * q[0]) + q[1];
  const float ab_x = (-1.04F * t) + q[2];
  const float ab_y = (1.04F * t) + q[3];
  V3 f90{};
  V3 e{};
  for (std::size_t c = 0; c < 3; ++c) {
    f90[c] = a.f90[c] * fade;
    e[c] = (a.f0[c] * ab_x) + (f90[c] * ab_y);
  }
  const float kept = 1.0F - dot(e, {0.2126F, 0.7152F, 0.0722F});
  const std::array<float, 3> color{light.color.x, light.color.y, light.color.z};
  const std::array<float, 3> ambient{light.ambient.x, light.ambient.y, light.ambient.z};
  V3 out{};
  for (std::size_t c = 0; c < 3; ++c) {
    const float f = a.f0[c] + ((f90[c] - a.f0[c]) * std::pow(1.0F - v_h, 5.0F));
    const float diffuse = a.diffuse_albedo[c] * kept;
    const float o = a.ambient_occlusion;
    const auto bounced = [o](float tint) {
      return std::max(o, ((((o * ((2.0404F * tint) - 0.3324F)) + 0.6417F - (4.7951F * tint)) * o) +
                          (2.7552F * tint) + 0.6903F) *
                             o);
    };
    const float sky =
        (a.diffuse_albedo[c] * bounced(a.diffuse_albedo[c])) + (e[c] * bounced(a.f0[c]));
    const V3 content{light.content_luminance.x, light.content_luminance.y,
                     light.content_luminance.z};
    out[c] = ((diffuse / pi) + (d * vis * f)) * color[c] * n_l + (ambient[c] * sky) +
             (a.emissive[c] * content[c]);
  }
  return out;
}

// The texel of `frame` at a column of a cell's middle row, and the world
// position of its centre.
struct Texel {
  V3 color{};
  V3 world{};
};
Texel texel_at(const Frame& frame, std::uint32_t cell, std::uint32_t column) {
  const std::uint32_t x = ((cell % kColumns) * kCellPixels) + column;
  const std::uint32_t y = ((cell / kColumns) * kCellPixels) + (kCellPixels / 2U);
  const std::vector<float> texel = to_floats(
      std::span(frame.bytes)
          .subspan((static_cast<std::size_t>(y) * frame.layout.row_pitch) + (std::size_t{x} * 8U),
                   8));
  return {{texel[0], texel[1], texel[2]},
          {((static_cast<float>(x) + 0.5F) / static_cast<float>(kTarget.width) * 2.0F) - 1.0F,
           1.0F - ((static_cast<float>(y) + 0.5F) / static_cast<float>(kTarget.height) * 2.0F),
           0.5F}};
}

// (forward_pass.hpp, contracts 2 and 3; lit_template.hpp, contract 5;
// model_draw.hpp, contracts 2 and 3; post_shaders.hpp, contract 1): one
// quad per row in a 5 by 5 grid, drawn through an identity world_to_clip
// into a target of scene colour's format under a pre-exposure factor of
// kFactor, texels of each cell against the stated attributes of its
// material and the stated shading of them times the factor, blended over a
// clear colour the factor does not touch: a metal in reflectance terms under the light (every term
// of D, Vis and F), a quad whose normal faces away
// (ambient and emissive alone), the base color texture times the tint, the
// masked quad (its pixel below the threshold stays the clear color, its
// pixel above is drawn), the translucent blend over the clear color, a
// normal map in an unmirrored and a mirrored quad (the frame's sign), the
// occlusion and reflectance texture (first channel on ambient, second on
// reflectance), the reflectance curve at a tilted view angle, a reflection
// tinted toward the base hue, the opacity curve, a reflectance under 2
// percent seen at a grazing half vector in a second frame whose light is
// the view mirrored about the quad's normal (the grazing fade), the
// additive blend over the clear color, the depth (a far opaque quad entered
// after a near one is hidden; a translucent quad in front of an opaque one
// blends over it, since blended draws follow every opaque one), a quad wound the other way (its
// back face culled: its pixel stays the clear color), and a dark base masking its reflectance by
// its luminance. The tinted reflection's quad is authored one cell to the right and read in a third
// frame whose object_to_world, a 90-degree turn about the view axis then a translation, brings it
// back (the vertex stage's row-vector transform). Each reads its LitMaterial through the generated
// loader on the GPU.
void forward_lit_pixels(const Arguments& args) {
  using B = m::BlendMode;
  // Vertex normals tilted toward +x, so that n.v is about 0.7 and 0.2.
  const std::array<float, 2> tilt_07{0.714F, 0.7F};
  const std::array<float, 2> tilt_02{0.9798F, 0.2F};
  // One material per cell, then the materials of the depth cells' second
  // quads.
  const std::vector<LitSpec> specs{
      {.tint = {0.9F, 0.6F, 0.3F, 1.0F},
       .roughness = 0.3F,
       .reflectance = 0.9F,
       .grazing_reflectance = 0.9F,
       .specular_tint = 1.0F},
      {.tint = {0.4F, 0.4F, 0.4F, 1.0F}, .emissive = {0.5F, 0.25F, 0.125F, 0.0F}},
      {.base_color_map = true, .tint = {0.5F, 1.0F, 1.0F, 1.0F}},
      {.blend = B::Masked, .base_color_map = true},
      {.blend = B::Translucent, .tint = {1.0F, 0.0F, 0.0F, 0.5F}},
      {.normal_map = true, .tint = {0.7F, 0.7F, 0.7F, 1.0F}, .roughness = 0.5F},
      {.normal_map = true, .tint = {0.7F, 0.7F, 0.7F, 1.0F}, .roughness = 0.5F},
      {.base_color_map = true,
       .occlusion_reflectance_map = true,
       .roughness = 0.4F,
       .reflectance = 0.5F,
       .grazing_reflectance = 0.5F},
      {.tint = {0.6F, 0.6F, 0.6F, 1.0F},
       .roughness = 0.5F,
       .reflectance = 0.05F,
       .grazing_reflectance = 0.8F,
       .fresnel_exponent = 2.0F},
      {.tint = {0.2F, 0.6F, 0.9F, 1.0F},
       .roughness = 0.4F,
       .reflectance = 0.3F,
       .grazing_reflectance = 0.3F,
       .specular_tint = 0.5F},
      {.blend = B::Translucent,
       .normal_map = true,
       .tint = {0.3F, 0.8F, 0.5F, 1.0F},
       .opacity_facing = 0.2F,
       .opacity_grazing = 0.6F,
       .opacity_fresnel_exponent = 2.0F},
      {.roughness = 0.4F, .reflectance = 0.01F, .grazing_reflectance = 0.01F},
      {.blend = B::Additive, .tint = {0.3F, 0.2F, 0.1F, 0.5F}},
      {.tint = {0.5F, 0.5F, 0.5F, 1.0F}, .roughness = 0.5F},
      {.blend = B::Translucent, .tint = {0.0F, 0.0F, 1.0F, 0.5F}},
      {.tint = {0.8F, 0.4F, 0.2F, 1.0F}},
      {.tint = {0.05F, 0.05F, 0.8F, 1.0F},
       .roughness = 0.5F,
       .reflectance = 1.0F,
       .grazing_reflectance = 1.0F,
       .reflectance_base_luminance = 1.0F},
      {.tint = {1.0F, 1.0F, 1.0F, 1.0F}, .emissive = {1.0F, 0.0F, 1.0F, 0.0F}},
      {.tint = {0.9F, 0.9F, 0.2F, 1.0F}, .roughness = 0.6F},
  };
  constexpr std::uint32_t kCells = 17;
  constexpr std::uint32_t kMovedCell = 9;
  constexpr std::uint32_t kGrazingCell = 11;
  constexpr std::uint32_t kHiddenCell = 13;
  constexpr std::uint32_t kShownCell = 14;
  constexpr std::uint32_t kReversedCell = 15;
  SyntheticModel model;
  for (std::uint32_t i = 0; i < specs.size(); ++i) {
    model.materials.push_back(lit_asset(specs[i]));
  }
  for (std::uint32_t i = 0; i < kCells; ++i) {
    model.quads.push_back({i, {0.0F, 1.0F}, i, false});
  }
  model.quads[1].normal = {0.0F, -1.0F};
  model.quads[6].mirrored = true;
  model.quads[8].normal = tilt_07;
  model.quads[10].normal = tilt_07;
  model.quads[11].normal = tilt_02;
  model.quads[kMovedCell].shift = 1.0F;
  model.quads[kShownCell].z = 0.25F;
  model.quads[kReversedCell].reversed = true;
  // Entered after every cell's quad: behind the near opaque quad of the
  // hidden cell, and an opaque quad behind the shown cell's translucent one.
  model.quads.push_back({.cell = kHiddenCell, .material = kCells, .z = 0.75F});
  model.quads.push_back({.cell = kShownCell, .material = kCells + 1});
  const std::unique_ptr<rhi::Device> device = metal_device();
  rendering::ModelResources resources;
  load_synthetic(*device, model, args.scratch / "forward_lit_pixels", resources);
  m::MaterialBuffer buffer;
  require(m::create_material_buffer(
              *device, static_cast<std::uint32_t>(specs.size()) * m::kMaxMaterialBlockBytes,
              "model draw", buffer)
              .ok(),
          "the material buffer");
  rendering::ModelDraw draw;
  bw::scene::PipelineTable table;
  const rendering::ModelDrawFailure made = rendering::create_model_draw(
      *device, resources, args.shaders, buffer, table, postprocess::kSceneColorFormat, 1, draw);
  require(made.ok(), "the draw is made: " + made.detail);
  // A factor of order one and not one, exact in binary, so the tolerance
  // below still separates a missing or doubled multiply.
  constexpr float kFactor = 0.5F;

  const V3 eye{0.0F, 0.0F, 10.0F};
  const bw::scene::View view =
      bw::scene::make_view(kIdentity, {eye[0], eye[1], eye[2]}, static_cast<float>(kTarget.width),
                           static_cast<float>(kTarget.height));
  bw::scene::FixtureLight light{};
  const V3 l = normalized({0.3F, -0.4F, 0.8F});
  light.direction = {l[0], l[1], l[2]};
  light.color = {2.0F, 2.0F, 2.0F};
  light.ambient = {0.1F, 0.2F, 0.3F};
  light.content_luminance = {0.5F, 0.7F, 0.9F};
  const Frame frame =
      draw_frame(*device, args.shaders, resources, draw, table, postprocess::kSceneColorFormat,
                 kTarget, view, kIdentity, light, kIdentity, kFactor);
  // The second frame's light: the view at the grazing cell's centre
  // mirrored about its normal.
  bw::scene::FixtureLight grazing_light = light;
  {
    const auto [x0, y0, x1, y1] = cell_rect(kGrazingCell);
    const V3 v =
        normalized({eye[0] - ((x0 + x1) / 2.0F), eye[1] - ((y0 + y1) / 2.0F), eye[2] - 0.5F});
    const V3 n = stored_normal(tilt_02);
    const float twice = 2.0F * dot(n, v);
    const V3 mirrored =
        normalized({(twice * n[0]) - v[0], (twice * n[1]) - v[1], (twice * n[2]) - v[2]});
    grazing_light.direction = {mirrored[0], mirrored[1], mirrored[2]};
    grazing_light.color = {4.0F, 4.0F, 4.0F};
  }
  const Frame grazing_frame =
      draw_frame(*device, args.shaders, resources, draw, table, postprocess::kSceneColorFormat,
                 kTarget, view, kIdentity, grazing_light, kIdentity, kFactor);
  // The third frame's object_to_world: (x, y) to (-y, x), then the
  // translation that takes the moved quad's authored centre to its cell's.
  bw::math::Matrix4f moved = kIdentity;
  {
    const auto [x0, y0, x1, y1] = cell_rect(kMovedCell);
    const float cx = (x0 + x1) / 2.0F;
    const float cy = (y0 + y1) / 2.0F;
    const float authored_x = cx + (2.0F / kColumns);
    const bw::math::Matrix4f turn(bw::math::Matrix4f::Rows{{{0.0F, 1.0F, 0.0F, 0.0F},
                                                            {-1.0F, 0.0F, 0.0F, 0.0F},
                                                            {0.0F, 0.0F, 1.0F, 0.0F},
                                                            {0.0F, 0.0F, 0.0F, 1.0F}}});
    moved =
        turn * bw::math::Matrix4f::translation(bw::math::Vector3f{cx + cy, cy - authored_x, 0.0F});
  }
  const Frame moved_frame =
      draw_frame(*device, args.shaders, resources, draw, table, postprocess::kSceneColorFormat,
                 kTarget, view, kIdentity, light, moved, kFactor);

  // Per cell, one or two texels: the column in the cell, drawn or left the
  // clear color; the quad whose shading is expected (the cell's own unless
  // named).
  struct Probe {
    std::uint32_t column{};
    bool drawn{true};
  };
  struct Row {
    std::string_view name;
    std::vector<Probe> probes;
    std::optional<std::uint32_t> quad{};
    // The opaque quad a blended one is drawn over, when not the clear
    // color.
    std::optional<std::uint32_t> under{};
  };
  constexpr std::uint32_t kCenter = kCellPixels / 2U;
  const std::array<Row, kCells> rows{{
      {"metal", {{kCenter}}},
      {"light behind", {{kCenter}}},
      {"texture times tint", {{kCenter}}},
      {"masked: discarded below the threshold, drawn above", {{0, false}, {kCellPixels - 1U}}},
      {"translucent over", {{kCenter}}},
      {"normal map, unmirrored", {{kCenter}}},
      {"normal map, mirrored", {{kCenter}}},
      {"occlusion and reflectance texture", {{kCenter}}},
      {"reflectance curve, n.v about 0.7", {{kCenter}}},
      {"tinted reflection, authored one cell over and moved back", {{kCenter}}},
      {"opacity curve", {{kCenter}}},
      {"reflectance under 2 percent at a grazing half vector", {{kCenter}}},
      {"additive over", {{kCenter}}},
      {"depth: a far opaque quad drawn after a near one is hidden", {{kCenter}}},
      {"depth: a translucent quad in front of an opaque one blends over it",
       {{kCenter}},
       std::nullopt,
       kCells + 1},
      {"back-facing quad culled", {{kCenter, false}}},
      {"reflectance masked by base luminance", {{kCenter}}},
  }};
  for (std::uint32_t cell = 0; cell < rows.size(); ++cell) {
    const bool grazing = cell == kGrazingCell;
    const Frame& read = grazing ? grazing_frame : cell == kMovedCell ? moved_frame : frame;
    const Quad& quad = model.quads[rows[cell].quad.value_or(cell)];
    const LitSpec& spec = specs[quad.material];
    for (const Probe& probe : rows[cell].probes) {
      const Texel texel = texel_at(read, cell, probe.column);
      const V3 v =
          normalized({eye[0] - texel.world[0], eye[1] - texel.world[1], eye[2] - texel.world[2]});
      V3 expected{kClear[0], kClear[1], kClear[2]};
      if (const std::optional<std::uint32_t> under = rows[cell].under; under.has_value()) {
        // The opaque quad behind, drawn before every blended draw
        // (model_draw.hpp, contract 3).
        const Quad& behind = model.quads[*under];
        const V3 lit = shade(template_attributes(specs[behind.material], behind, v), v, light);
        for (std::size_t c = 0; c < 3; ++c) {
          expected[c] = lit[c] * kFactor;
        }
      }
      if (probe.drawn) {
        const Attributes a = template_attributes(spec, quad, v);
        const V3 lit = shade(a, v, grazing ? grazing_light : light);
        const bool blended = spec.blend == B::Translucent || spec.blend == B::Additive;
        const float opacity = blended ? a.opacity : 1.0F;
        const float under = spec.blend == B::Additive ? 1.0F : 1.0F - opacity;
        for (std::size_t c = 0; c < 3; ++c) {
          expected[c] = (lit[c] * kFactor * opacity) + (expected[c] * under);
        }
      }
      for (std::size_t c = 0; c < 3; ++c) {
        require(std::abs(texel.color[c] - expected[c]) <= 0.004F + (0.004F * std::abs(expected[c])),
                cell,
                std::string(rows[cell].name) + ": column " + std::to_string(probe.column) +
                    " channel " + std::to_string(c) + " is " + std::to_string(texel.color[c]) +
                    ", the stated shading gives " + std::to_string(expected[c]));
      }
    }
  }
}

// (lit_template.hpp, contract 5, environment; forward_pass.hpp, contract
// 3; texture_asset.hpp, cube face order): one quad per face of the
// labelled cube, each a black mirror whose material names the cube, its
// normal turned so the view's reflection at the cell's centre is that
// face's axis; under no key light, an ambient of 1 and a content
// luminance of 1, its texel
// is that face's texel times E and M of a mirror and the frame's factor:
// each label lands on its own face's direction, and values above 1 stay.
void environment_cube_direction_hdr(const Arguments& args) {
  constexpr std::array<std::array<float, 3>, 6> kAxes{
      {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
  constexpr float kFactor = 0.5F;
  const V3 eye{0.0F, 0.0F, 10.0F};
  SyntheticModel model;
  model.materials.push_back(lit_asset({.tint = {0.0F, 0.0F, 0.0F, 1.0F},
                                       .roughness = 0.001F,
                                       .reflectance = 1.0F,
                                       .grazing_reflectance = 1.0F,
                                       .environment = true}));
  for (std::uint32_t k = 0; k < kAxes.size(); ++k) {
    const auto [x0, y0, x1, y1] = cell_rect(k);
    const V3 v =
        normalized({eye[0] - ((x0 + x1) / 2.0F), eye[1] - ((y0 + y1) / 2.0F), eye[2] - 0.5F});
    const V3 n = normalized({v[0] + kAxes[k][0], v[1] + kAxes[k][1], v[2] + kAxes[k][2]});
    model.quads.push_back({.cell = k, .normal = {n[0], n[2]}, .normal_y = n[1]});
  }
  const std::unique_ptr<rhi::Device> device = metal_device();
  rendering::ModelResources resources;
  load_synthetic(*device, model, args.scratch / "environment_cube", resources);
  m::MaterialBuffer buffer;
  require(m::create_material_buffer(*device, m::kMaxMaterialBlockBytes, "model draw", buffer).ok(),
          "the material buffer");
  rendering::ModelDraw draw;
  bw::scene::PipelineTable table;
  require(rendering::create_model_draw(*device, resources, args.shaders, buffer, table,
                                       postprocess::kSceneColorFormat, 1, draw)
              .ok(),
          "the draw is made with the cube");
  const bw::scene::View view =
      bw::scene::make_view(kIdentity, {eye[0], eye[1], eye[2]}, static_cast<float>(kTarget.width),
                           static_cast<float>(kTarget.height));
  bw::scene::FixtureLight light{};
  light.direction = {0.0F, 0.0F, 1.0F};
  light.ambient = {1.0F, 1.0F, 1.0F};
  light.content_luminance = {1.0F, 1.0F, 1.0F};
  const Frame frame =
      draw_frame(*device, args.shaders, resources, draw, table, postprocess::kSceneColorFormat,
                 kTarget, view, kIdentity, light, kIdentity, kFactor);
  // A mirror: f0 = f90 = 1 and roughness clamped to 0.04, so E = q.z + q.w
  // = 1 - 0.55 * 0.04, and M(1, 1) = 1.0001.
  const float scale = (1.0F - (0.55F * 0.04F)) * 1.0001F * kFactor;
  for (std::uint32_t k = 0; k < kAxes.size(); ++k) {
    const Texel texel = texel_at(frame, k, kCellPixels / 2U);
    const std::array<std::uint16_t, 2> halves{kFaceLabels[k], kFaceGreens[k]};
    const std::vector<float> face = to_floats(std::as_bytes(std::span(halves)));
    for (std::size_t c = 0; c < 2U; ++c) {
      const float expected = face[c] * scale;
      require(std::abs(texel.color[c] - expected) <= 0.004F + (0.004F * expected), k,
              "face " + std::to_string(k) + " channel " + std::to_string(c) + " is " +
                  std::to_string(texel.color[c]) + ", the cube gives " + std::to_string(expected));
    }
  }
}

// (forward_pass.hpp, contracts 2 and 3, B; lit_template.hpp, contracts 1
// and 2, vertex_light): quads whose mesh carries Color2 in shared-exponent
// form, under no key light and no ambient, a content luminance of 2 and a
// pre-exposure factor of kFactor. The vertex-light quad's left corners hold
// one exponent and its right corners another, so the decode of interpolated
// bytes differs from the interpolation of decoded light: each of its four
// columns is lerp(left, right, its fraction across the quad) times the
// content luminance, the albedo, M(albedo, 1) and the factor. The same quad
// with vertex_light clear is black: the bytes it carries give no light. A
// masked and a translucent quad, each with and without vertex_light: the
// masked pair discards the same pixels and draws the same ones, and the
// translucent pair blends over the clear colour by the same opacity.
void precomputed_diffuse_light(const Arguments& args) {
  using B = m::BlendMode;
  constexpr float kFactor = 0.5F;
  constexpr float kWhite = 2.0F;
  constexpr std::array<std::uint8_t, 4> kLeft{64, 128, 255, 129};
  constexpr std::array<std::uint8_t, 4> kRight{255, 128, 64, 126};
  const auto decode = [](const std::array<std::uint8_t, 4>& b) {
    const float scale = std::ldexp(1.0F, static_cast<int>(b[3]) - 128) / 255.0F;
    return V3{static_cast<float>(b[0]) * scale, static_cast<float>(b[1]) * scale,
              static_cast<float>(b[2]) * scale};
  };
  const std::vector<LitSpec> specs{
      {.tint = {0.8F, 0.6F, 0.4F, 1.0F}, .vertex_light = true},
      {.tint = {0.8F, 0.6F, 0.4F, 1.0F}},
      {.blend = B::Masked, .base_color_map = true, .vertex_light = true},
      {.blend = B::Masked, .base_color_map = true},
      {.blend = B::Translucent, .tint = {0.8F, 0.6F, 0.4F, 0.5F}, .vertex_light = true},
      {.blend = B::Translucent, .tint = {0.8F, 0.6F, 0.4F, 0.5F}},
  };
  SyntheticModel model;
  model.light = true;
  for (std::uint32_t i = 0; i < specs.size(); ++i) {
    model.materials.push_back(lit_asset(specs[i]));
    model.quads.push_back({.cell = i, .material = i, .light = {kLeft, kRight}});
  }
  const std::unique_ptr<rhi::Device> device = metal_device();
  rendering::ModelResources resources;
  load_synthetic(*device, model, args.scratch / "precomputed_diffuse_light", resources);
  m::MaterialBuffer buffer;
  require(m::create_material_buffer(
              *device, static_cast<std::uint32_t>(specs.size()) * m::kMaxMaterialBlockBytes,
              "model draw", buffer)
              .ok(),
          "the material buffer");
  rendering::ModelDraw draw;
  bw::scene::PipelineTable table;
  const rendering::ModelDrawFailure made = rendering::create_model_draw(
      *device, resources, args.shaders, buffer, table, postprocess::kSceneColorFormat, 1, draw);
  require(made.ok(), "the draw is made: " + made.detail);
  const V3 eye{0.0F, 0.0F, 10.0F};
  const bw::scene::View view =
      bw::scene::make_view(kIdentity, {eye[0], eye[1], eye[2]}, static_cast<float>(kTarget.width),
                           static_cast<float>(kTarget.height));
  bw::scene::FixtureLight light{};
  light.direction = {0.0F, 0.0F, 1.0F};
  light.content_luminance = {kWhite, kWhite, kWhite};
  const Frame frame =
      draw_frame(*device, args.shaders, resources, draw, table, postprocess::kSceneColorFormat,
                 kTarget, view, kIdentity, light, kIdentity, kFactor);
  const V3 left = decode(kLeft);
  const V3 right = decode(kRight);
  for (std::uint32_t cell = 0; cell < specs.size(); ++cell) {
    const LitSpec& spec = specs[cell];
    const auto [x0, y0, x1, y1] = cell_rect(cell);
    for (std::uint32_t column = 0; column < kCellPixels; ++column) {
      const Texel texel = texel_at(frame, cell, column);
      // The base texture's alpha is 0.25 at the left two columns' centres
      // and 0.75 at the right two (kTexels, sampled with wrap).
      const bool discarded = spec.blend == B::Masked && column < kCellPixels / 2U;
      V3 expected{kClear[0], kClear[1], kClear[2]};
      if (!discarded) {
        const V3 v =
            normalized({eye[0] - texel.world[0], eye[1] - texel.world[1], eye[2] - texel.world[2]});
        const Attributes a = template_attributes(spec, model.quads[cell], v);
        const float f = (texel.world[0] - x0) / (x1 - x0);
        const float opacity = spec.blend == B::Translucent ? a.opacity : 1.0F;
        for (std::size_t c = 0; c < 3; ++c) {
          const float p = spec.vertex_light ? left[c] + ((right[c] - left[c]) * f) : 0.0F;
          // M(albedo, 1) = max(1, 0.9996 + 0.0005 * albedo).
          const float bounce = std::max(1.0F, 0.9996F + (0.0005F * a.diffuse_albedo[c]));
          const float lit = p * kWhite * a.diffuse_albedo[c] * bounce * kFactor;
          expected[c] = (lit * opacity) + (expected[c] * (1.0F - opacity));
        }
      }
      for (std::size_t c = 0; c < 3; ++c) {
        require(std::abs(texel.color[c] - expected[c]) <= 0.004F + (0.004F * std::abs(expected[c])),
                cell,
                "column " + std::to_string(column) + " channel " + std::to_string(c) + " is " +
                    std::to_string(texel.color[c]) + ", the stated light gives " +
                    std::to_string(expected[c]));
      }
    }
  }
}

// (model_draw.hpp, contract 2): one row per error name the content and the
// caller can cause, each a two-quad model with two materials that creates
// but for one change to the second draw or material, whose index is named;
// MaterialFailed carries create_material's error.
void failures_named(const Arguments& args) {
  using E = rendering::ModelDrawError;
  struct Row {
    std::string_view note;
    std::function<void(SyntheticModel&, std::uint32_t&, fs::path&)> change;
    E error;
    std::uint32_t index;
    // The name the failure carries; nullopt where the header promises a name
    // and not its spelling.
    std::optional<std::string_view> name;
  };
  const std::array<Row, 6> rows{{
      {"a draw with no material",
       [](SyntheticModel& s, std::uint32_t&, fs::path&) {
         s.quads[1].material = geometry::kNoMaterial;
       },
       E::DrawWithoutMaterial, 1, ""},
      {"an illuminance map switch",
       [](SyntheticModel& s, std::uint32_t&, fs::path&) {
         s.materials[1] = lit_asset({.extra_switch = "illuminance_map"});
       },
       E::MaterialFailed, 1, "illuminance_map"},
      {"a buffer with room for one block",
       [](SyntheticModel&, std::uint32_t& capacity, fs::path&) { capacity = m::kLitMaterialBytes; },
       E::MaterialBufferFailed, 1, ""},
      {"a normal map on a group without tangents",
       [](SyntheticModel& s, std::uint32_t&, fs::path&) {
         s.materials[1] = lit_asset({.normal_map = true});
         s.tangent = false;
       },
       E::VertexAttributeMissing, 1, std::nullopt},
      {"a track binding to a scalar the template does not declare",
       [](SyntheticModel& s, std::uint32_t&, fs::path&) {
         s.track_bindings = {{"track.u", "no_such_scalar", 1}};
       },
       E::TrackBindingFailed, 0, "no_such_scalar"},
      {"no artifacts in the shader directory",
       [](SyntheticModel&, std::uint32_t&, fs::path& shaders) { shaders /= "absent"; },
       E::ArtifactFailed, 0, ""},
  }};
  const std::unique_ptr<rhi::Device> device = metal_device();
  for (std::size_t i = 0; i < rows.size(); ++i) {
    SyntheticModel model;
    model.materials = {lit_asset({}), lit_asset({})};
    model.quads = {{.cell = 0, .material = 0}, {.cell = 1, .material = 1}};
    std::uint32_t capacity = 2 * m::kMaxMaterialBlockBytes;
    fs::path shaders = args.shaders;
    rows[i].change(model, capacity, shaders);
    rendering::ModelResources resources;
    load_synthetic(*device, model, args.scratch / ("failures_named_" + std::to_string(i)),
                   resources);
    m::MaterialBuffer buffer;
    require(m::create_material_buffer(*device, capacity, "model draw", buffer).ok(), i,
            "the material buffer");
    rendering::ModelDraw draw;
    bw::scene::PipelineTable table;
    const rendering::ModelDrawFailure failure = rendering::create_model_draw(
        *device, resources, shaders, buffer, table, rhi::Format::R16G16B16A16Float, 1, draw);
    const std::optional<std::string_view> name = rows[i].name;
    const bool named = name.has_value() ? failure.name == *name : !failure.name.empty();
    const bool material_error = rows[i].error != E::MaterialFailed ||
                                failure.material_error == m::MaterialError::SwitchUnknown;
    require(failure.error == rows[i].error && failure.index == rows[i].index && named &&
                material_error && draw.pipelines.empty() && draw.instances.empty(),
            i, rows[i].note);
  }
}

// (model_draw.hpp, contracts 1 to 4) over PW0 from the pw0_cache fixture:
// its materials create, its draws each have a pipeline, and the frame,
// drawn into scene colour's format under the fixture light and the initial
// pre-exposure factor (exposure.hpp, kInitialExposure), executes with no
// GPU fault and covers the target; update_scene_blocks
// keeps a buffer whose bytes are unchanged and remakes one whose bytes
// changed.
void pw0_draws_with_materials(const Arguments& args) {
  const content::OpenLayersResult opened =
      content::open_layers(std::nullopt, std::nullopt, args.pw0_cache);
  require(opened.ok(), "the converted layer opens: " + opened.detail);
  const content::Loader loader(opened.layers);
  const std::unique_ptr<rhi::Device> device = metal_device();
  rendering::ModelResources model;
  const rendering::ModelLoadFailure loaded =
      rendering::load_model(*device, loader, content::make_asset_id("model.pw0.mesh").id,
                            rendering::model_texture_parameters(), model);
  require(loaded.ok(), "model.pw0.mesh loads: " + loaded.id + ": " + loaded.detail);
  m::MaterialBuffer buffer;
  require(m::create_material_buffer(*device,
                                    static_cast<std::uint32_t>(model.materials.size()) *
                                        m::kMaxMaterialBlockBytes,
                                    "pw0", buffer)
              .ok(),
          "a material buffer with room for every material");
  constexpr rhi::Format kColor = postprocess::kSceneColorFormat;
  rendering::ModelDraw draw;
  bw::scene::PipelineTable table;
  const rendering::ModelDrawFailure made =
      rendering::create_model_draw(*device, model, args.shaders, buffer, table, kColor, 1, draw);
  require(made.ok(), "PW0's draw is made: index " + std::to_string(made.index) + " " + made.name +
                         ": " + made.detail);
  require(draw.instances.size() == model.materials.size() &&
              draw.draw_pipelines.size() == model.mesh.draws.size(),
          "an instance per material and a pipeline per draw");

  constexpr rhi::Extent2 kExtent{64, 64};
  const std::array<float, 3>& c = model.mesh.center;
  const std::optional<bw::scene::PerspectiveView> view =
      bw::scene::frame_sphere(bw::math::Vector3f{c[0], c[1], c[2]}, model.mesh.radius, 1.0F);
  if (!view.has_value()) {
    throw std::runtime_error("the bounding sphere cannot be framed");
  }
  const bw::scene::View scene_view =
      bw::scene::make_view(bw::scene::world_to_clip(*view, 1.0F), view->eye, 64.0F, 64.0F);
  const Frame frame = draw_frame(
      *device, args.shaders, model, draw, table, kColor, kExtent, scene_view,
      bw::math::Matrix4f::perspective(view->vertical_fov, 1.0F, view->near_plane, view->far_plane),
      bw::scene::fixture_light(), kIdentity, postprocess::kInitialExposure);

  rendering::SceneBlocks blocks;
  require(
      rendering::update_scene_blocks(*device, scene_view, bw::scene::fixture_light(), blocks).ok(),
      "the scene blocks");
  const rhi::Buffer* view_buffer = blocks.view.get();
  const rhi::Buffer* light_buffer = blocks.fixture_light.get();
  require(rendering::update_scene_blocks(*device, scene_view, bw::scene::fixture_light(), blocks)
                  .ok() &&
              blocks.view.get() == view_buffer && blocks.fixture_light.get() == light_buffer,
          "equal blocks keep both buffers");
  bw::scene::View moved_eye = scene_view;
  moved_eye.eye_position.x += 1.0F;
  require(
      rendering::update_scene_blocks(*device, moved_eye, bw::scene::fixture_light(), blocks).ok() &&
          blocks.view.get() != view_buffer && blocks.fixture_light.get() == light_buffer,
      "a moved eye remakes the view buffer alone");
  std::size_t covered = 0;
  for (std::uint32_t y = 0; y < kExtent.height; ++y) {
    for (std::uint32_t x = 0; x < kExtent.width; ++x) {
      const std::vector<float> texel =
          to_floats(std::span(frame.bytes)
                        .subspan((static_cast<std::size_t>(y) * frame.layout.row_pitch) +
                                     (std::size_t{x} * 8U),
                                 8));
      bool differs = false;
      for (std::size_t ch = 0; ch < 3; ++ch) {
        differs = differs || std::abs(texel[ch] - kClear[ch]) > 1.0F / 255.0F;
      }
      covered += differs ? 1U : 0U;
    }
  }
  require(covered >= 128U, std::to_string(covered) + " texels differ from the clear color");
}

using Scenario = bw::testing::Scenario<Arguments>;
constexpr std::array kScenarios{
    Scenario{"forward_lit_pixels", &forward_lit_pixels},
    Scenario{"failures_named", &failures_named},
    Scenario{"environment_cube_direction_hdr", &environment_cube_direction_hdr},
    Scenario{"precomputed_diffuse_light", &precomputed_diffuse_light},
    Scenario{"pw0_draws_with_materials", &pw0_draws_with_materials},
};

} // namespace

int main(int argc, char** argv) {
  return bw::testing::run_scenario(
      argc, argv, kScenarios,
      "<metal artifact directory> <scratch directory>, then for pw0_draws_with_materials only "
      "<PW0 cache>",
      [](std::span<char* const> rest, Arguments& out) {
        if (rest.size() != 2U && rest.size() != 3U) {
          return false;
        }
        out = Arguments{rest[0], rest[1], rest.size() == 3U ? fs::path(rest[2]) : fs::path{}};
        return true;
      });
}

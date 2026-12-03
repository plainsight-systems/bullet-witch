// The preview floor's data (dev_viewer_assets.hpp).
#include "dev_viewer_assets.hpp"

#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/clusters.hpp"
#include "bw/content_converter/texture_reader.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/materials/shading.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/texture_asset.hpp"

#include "half_float.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace bw::content_converter {
namespace {

namespace g = geometry;
namespace m = materials;

// sRGB codes of the grid's field and its lines: a mid grey and a darker
// one, neutral.
constexpr std::uint8_t kFieldCode = 150;
constexpr std::uint8_t kLineCode = 90;

std::int16_t snorm16(float value) {
  return static_cast<std::int16_t>(std::lround(value * 32767.0F));
}

template <typename T, std::size_t N> void put(std::byte* at, const std::array<T, N>& values) {
  std::memcpy(at, values.data(), sizeof(T) * N);
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/AdvancedPreviewScene/Private/AdvancedPreviewScene.cpp:93-102 (a floor
// mesh under the previewed asset, drawn with a grid material); the plane is ours.
std::string build_floor_mesh(MeshAssetData& out) {
  out = MeshAssetData{};
  MeshGroupData group;
  std::uint8_t a = 0;
  std::uint32_t offset = 0;
  const auto add = [&](g::VertexAttribute attribute, g::VertexElementType type) {
    group.layout.attributes.at(a++) = {attribute, type, 0, offset};
    const std::uint32_t at = offset;
    offset += g::element_bytes(type);
    return at;
  };
  const std::uint32_t position = add(g::VertexAttribute::Position, g::VertexElementType::Float3);
  const std::uint32_t normal = add(g::VertexAttribute::Normal, g::VertexElementType::Short4Norm);
  const std::uint32_t tangent = add(g::VertexAttribute::Tangent, g::VertexElementType::Short4Norm);
  const std::uint32_t texcoord = add(g::VertexAttribute::TexCoord0, g::VertexElementType::Half2);
  group.layout.attribute_count = a;
  group.layout.stream_count = 1;
  group.layout.streams[0].stride = offset;

  // Corners counter-clockwise seen from above, the coordinates spanning 0
  // to kFloorSide so the one-metre texture repeats once a metre. Normal
  // +z; tangent +x, with w = +1 because the bitangent cross(normal,
  // tangent) is +y, the direction v grows.
  const float edge = kFloorSide * 0.5F;
  const std::array<std::array<float, 2>, 4> corners{
      {{-edge, -edge}, {edge, -edge}, {edge, edge}, {-edge, edge}}};
  std::vector<std::byte> vertex(offset);
  for (const std::array<float, 2>& corner : corners) {
    put(vertex.data() + position, std::array<float, 3>{corner[0], corner[1], 0.0F});
    put(vertex.data() + normal, std::array<std::int16_t, 4>{0, 0, snorm16(1.0F), 0});
    put(vertex.data() + tangent, std::array<std::int16_t, 4>{snorm16(1.0F), 0, 0, snorm16(1.0F)});
    put(vertex.data() + texcoord, std::array<std::uint16_t, 2>{half::from_float(corner[0] + edge),
                                                               half::from_float(corner[1] + edge)});
    group.stream0.insert(group.stream0.end(), vertex.begin(), vertex.end());
  }
  group.vertex_count = static_cast<std::uint32_t>(corners.size());
  // Each triangle's corners in the order whose cross product points against
  // its normal in the engine's left-handed frame: the view's reflection
  // (bw/math/matrix/matrix4.hpp, look_at) turns that order counter-clockwise
  // on screen, the front face the pipelines keep (character_import.hpp,
  // "Frame"). The other order is culled as a back face from above.
  group.indices = {0, 2, 1, 0, 3, 2};
  group.first_draw = 0;
  group.draw_count = 1;

  g::MeshDrawRecord draw{};
  draw.base_vertex = 0;
  draw.min_index = 0;
  draw.vertex_count = group.vertex_count;
  draw.first_index = 0;
  draw.index_count = static_cast<std::uint32_t>(group.indices.size());
  draw.material = 0;
  draw.bone_map = g::kNoBoneMap;
  draw.visibility = 0;
  out.draws.push_back(draw);
  out.material_count = 1;
  out.groups.push_back(std::move(group));
  out.bounds_min = {-edge, -edge, 0.0F};
  out.bounds_max = {edge, edge, 0.0F};
  out.center = {0.0F, 0.0F, 0.0F};
  out.radius = static_cast<float>(std::sqrt(2.0) * static_cast<double>(edge));
  if (const ClusterFailure clustered = build_clusters(out); !clustered.ok()) {
    return "floor clusters: error " + std::to_string(static_cast<std::uint32_t>(clustered.error));
  }
  return {};
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/AdvancedPreviewScene/Public/AssetViewerSettings.h:56-59 (the floor's
// grid material); this material and its texture are ours.
MaterialAssetData floor_material() {
  MaterialAssetData out;
  out.template_name = std::string(m::kLitTemplate);
  out.switches = {{std::string(m::kBaseColorMapSwitch), true},
                  {std::string(m::kNormalMapSwitch), false},
                  {std::string(m::kOcclusionReflectanceMapSwitch), false},
                  {std::string(m::kBaseColor1MapSwitch), false},
                  {std::string(m::kVertexColorSwitch), false},
                  {std::string(m::kEnvironmentMapSwitch), false},
                  {std::string(m::kVertexLightSwitch), false}};
  out.scalars = {
      {std::string(m::kBlendModeParameter),
       static_cast<float>(static_cast<std::uint32_t>(m::BlendMode::Opaque))},
      {std::string(m::kRoughness), 1.0F},
      {std::string(m::kSpecularTint), 0.0F},
  };
  out.textures = {{std::string(m::kBaseColorTexture), std::string(kFloorTextureId)}};
  return out;
}

TextureAssetData grid_texture() {
  // One cell: a line one texel wide on each edge, so the repeat joins two
  // into a line two texels wide and the field meets itself seamlessly.
  Rgba8Image image{kGridTexels, kGridTexels, {}};
  image.pixels.resize(std::size_t{kGridTexels} * kGridTexels * 4U);
  for (std::uint32_t y = 0; y < kGridTexels; ++y) {
    for (std::uint32_t x = 0; x < kGridTexels; ++x) {
      const bool line = x == 0U || y == 0U || x + 1U == kGridTexels || y + 1U == kGridTexels;
      const std::uint8_t code = line ? kLineCode : kFieldCode;
      const std::size_t at = ((std::size_t{y} * kGridTexels) + x) * 4U;
      image.pixels[at] = code;
      image.pixels[at + 1U] = code;
      image.pixels[at + 2U] = code;
      image.pixels[at + 3U] = 255U;
    }
  }
  const std::vector<WorkingImage> chain = working_mips(working_image(image, WorkingSpace::Srgb));
  TextureAssetData out;
  out.width = kGridTexels;
  out.height = kGridTexels;
  out.faces = 1;
  out.format = rendering::TextureFormat::R16G16B16A16Float;
  out.dimension = rendering::TextureAssetDimension::Texture2D;
  out.flags = 0U;
  out.mip_levels = static_cast<std::uint32_t>(chain.size());
  const rhi::Format format = rendering::to_rhi_format(out.format);
  for (const WorkingImage& level : chain) {
    out.subresources.push_back({rhi::row_bytes(format, level.width), half_texels(level)});
  }
  return out;
}

} // namespace bw::content_converter

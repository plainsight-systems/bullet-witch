#ifndef BW_TESTS_SUPPORT_BW_TESTING_FEED_FIXTURE_HPP
#define BW_TESTS_SUPPORT_BW_TESTING_FEED_FIXTURE_HPP
// Test fixture B of the animation slice: a two-bone mesh with one shaped
// group, as the converter's data structs (bw/content_converter/
// asset_data.hpp) hold it, for the geometry feed's integration tests. One
// group of seven vertices in the deformable split (mesh_asset.hpp, rule
// 12): stream 0 position, normal and tangent; stream 1 texture coordinate
// set 0, bone slots and bone weights. Draw 0 (vertices 0 to 3) is weighted
// over bones 0 and 1, one vertex's weights summing to 252; draw 1
// (vertices 4 to 6) is bound whole to bone 1 through its clusters. Vertex
// 1's tangent is not orthogonal to its normal. The group's morph set 0 has
// two targets, "smile" and "frown", whose position and normal deltas
// differ by vertex (delta() below), every value exact in half precision.

#include "bw/content_converter/asset_data.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace bw::testing::feed {

inline constexpr std::uint32_t kVertices = 7;
inline constexpr std::uint32_t kStride0 = 28;
inline constexpr std::uint32_t kStride1 = 12;
inline constexpr std::uint32_t kBones = 2;

struct Vertex {
  std::array<float, 3> position{};
  std::array<std::int16_t, 4> normal{};
  std::array<std::int16_t, 4> tangent{};
  std::array<std::uint8_t, 4> slots{};
  std::array<std::uint8_t, 4> weights{};
};

inline std::int16_t snorm(float value) {
  return static_cast<std::int16_t>(std::lround(value * 32767.0F));
}

inline std::array<Vertex, kVertices> vertices() {
  const std::array<std::int16_t, 4> up{0, 0, snorm(1.0F), 0};
  const std::array<std::int16_t, 4> slanted{snorm(0.6F), 0, snorm(0.8F), 0};
  const std::array<std::int16_t, 4> along_x{snorm(1.0F), 0, 0, snorm(1.0F)};
  const std::array<std::int16_t, 4> along_y{0, snorm(1.0F), 0, snorm(-1.0F)};
  return {{
      {{0.0F, 0.0F, 0.0F}, up, along_x, {0, 1, 0, 0}, {255, 0, 0, 0}},
      {{1.0F, 0.0F, 0.0F}, slanted, along_x, {0, 1, 0, 0}, {128, 127, 0, 0}},
      {{1.0F, 1.0F, 0.0F}, up, along_y, {0, 1, 0, 0}, {100, 152, 0, 0}},
      {{0.0F, 1.0F, 0.0F}, up, along_x, {0, 1, 0, 0}, {0, 255, 0, 0}},
      {{0.0F, 0.0F, 1.0F}, up, along_x, {0, 0, 0, 0}, {255, 0, 0, 0}},
      {{1.0F, 0.0F, 1.0F}, up, along_y, {0, 0, 0, 0}, {255, 0, 0, 0}},
      {{0.0F, 1.0F, 1.0F}, up, along_x, {0, 0, 0, 0}, {255, 0, 0, 0}},
  }};
}

inline geometry::VertexStreamLayout layout() {
  using geometry::VertexAttribute;
  using geometry::VertexElementType;
  geometry::VertexStreamLayout l{};
  l.attributes = {{{VertexAttribute::Position, VertexElementType::Float3, 0, 0},
                   {VertexAttribute::Normal, VertexElementType::Short4Norm, 0, 12},
                   {VertexAttribute::Tangent, VertexElementType::Short4Norm, 0, 20},
                   {VertexAttribute::TexCoord0, VertexElementType::Half2, 1, 0},
                   {VertexAttribute::BoneSlots, VertexElementType::UByte4, 1, 4},
                   {VertexAttribute::BoneWeights, VertexElementType::UByte4Norm, 1, 8}}};
  l.streams = {{{kStride0}, {kStride1}}};
  l.attribute_count = 6;
  l.stream_count = 2;
  return l;
}

inline content_converter::MeshAssetData mesh() {
  content_converter::MeshAssetData data{};
  content_converter::MeshGroupData group{};
  group.layout = layout();
  group.vertex_count = kVertices;
  group.stream0.resize(std::size_t{kVertices} * kStride0);
  group.stream1.resize(std::size_t{kVertices} * kStride1);
  const std::array<Vertex, kVertices> v = vertices();
  for (std::size_t k = 0; k < kVertices; ++k) {
    std::byte* zero = group.stream0.data() + (k * kStride0);
    std::memcpy(zero, v[k].position.data(), 12);
    std::memcpy(zero + 12, v[k].normal.data(), 8);
    std::memcpy(zero + 20, v[k].tangent.data(), 8);
    std::byte* one = group.stream1.data() + (k * kStride1);
    std::memcpy(one + 4, v[k].slots.data(), 4);
    std::memcpy(one + 8, v[k].weights.data(), 4);
  }
  group.indices = {0, 1, 2, 0, 2, 3, 0, 1, 2};
  group.first_draw = 0;
  group.draw_count = 2;
  group.morph_set = 0;
  data.groups.push_back(group);
  data.draws = {geometry::MeshDrawRecord{0, 0, 4, 0, 6, 0, 0, 0},
                geometry::MeshDrawRecord{4, 0, 3, 6, 3, 0, 1, 0}};
  data.material_count = 1;
  data.bone_maps = {{0, 1}, {1}};
  data.clusters = {
      geometry::MeshClusterRecord{0, 6, 0, geometry::kNoClusterBone, {0, 0, 0}, {1, 1, 0}},
      geometry::MeshClusterRecord{6, 3, 1, 1, {0, 0, 1}, {1, 1, 1}}};
  data.levels = {geometry::MeshLevelRecord{0, 2, 1.0F, 0}};
  data.bounds_min = {0.0F, 0.0F, 0.0F};
  data.bounds_max = {1.0F, 1.0F, 1.0F};
  data.center = {0.5F, 0.5F, 0.5F};
  data.radius = 1.0F;
  data.skeleton_id = "model.fixture.skeleton";
  return data;
}

inline constexpr std::array<const char*, 2> kTargets{"smile", "frown"};

// Target t's delta at vertex k: the position delta then the normal delta.
struct Delta {
  std::array<float, 3> position{};
  std::array<float, 3> normal{};
};
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
inline Delta delta(std::size_t t, std::size_t k) {
  const float step = 0.125F * static_cast<float>(k);
  if (t == 0U) {
    return {{0.5F, step, 0.0F}, {0.25F, 0.0F, -0.125F * static_cast<float>(k % 2U)}};
  }
  return {{-step, 0.0F, 0.25F}, {0.0F, 0.125F + step, 0.0F}};
}

// A float the fixture holds, all of them normal numbers exact in half
// precision, or zero, as a half.
inline std::uint16_t half_of(float value) {
  if (value == 0.0F) {
    return 0;
  }
  std::uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  const std::uint32_t sign = (bits >> 16U) & 0x8000U;
  const std::uint32_t exponent = ((bits >> 23U) & 0xFFU) - 127U + 15U;
  return static_cast<std::uint16_t>(sign | (exponent << 10U) | ((bits >> 13U) & 0x3FFU));
}

inline content_converter::MorphTargetsData shapes() {
  content_converter::MorphTargetsData data{};
  data.group = 0;
  data.vertex_count = kVertices;
  for (std::size_t t = 0; t < kTargets.size(); ++t) {
    content_converter::MorphTargetData target{};
    target.name = kTargets[t];
    target.deltas.resize(std::size_t{kVertices} * geometry::kMorphDeltaBytes);
    for (std::size_t k = 0; k < kVertices; ++k) {
      const Delta d = delta(t, k);
      const std::array<std::uint16_t, 8> halves{
          half_of(d.position[0]), half_of(d.position[1]), half_of(d.position[2]), 0,
          half_of(d.normal[0]),   half_of(d.normal[1]),   half_of(d.normal[2]),   0};
      std::memcpy(target.deltas.data() + (k * geometry::kMorphDeltaBytes), halves.data(),
                  sizeof(halves));
    }
    data.targets.push_back(target);
  }
  return data;
}

} // namespace bw::testing::feed

#endif

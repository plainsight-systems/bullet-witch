// Unit test: public contracts of bw/content_converter/asset_data.hpp; each
// scenario names the declaration it asserts. Every encoder's output is read
// back through the consuming system's own decoder.
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/texture_asset.hpp"
#include "bw/testing/harness.hpp"
#include "bw/testing/player_fixture.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace {

namespace cc = bw::content_converter;
namespace g = bw::geometry;
namespace r = bw::rendering;
namespace a = bw::animation;
namespace mat = bw::materials;
using bw::testing::require;
using Bytes = std::vector<std::byte>;

Bytes counting(std::size_t count, std::uint8_t first) {
  Bytes bytes(count);
  for (std::size_t i = 0; i < count; ++i) {
    bytes[i] = static_cast<std::byte>(first + i);
  }
  return bytes;
}
bool same(std::span<const std::byte> x, std::span<const std::byte> y) {
  return std::ranges::equal(x, y);
}
bool aligned(std::span<const std::byte> part, std::span<const std::byte> whole) {
  return static_cast<std::size_t>(part.data() - whole.data()) % 16U == 0U;
}
std::size_t offset_in(std::span<const std::byte> part, std::span<const std::byte> whole) {
  return static_cast<std::size_t>(part.data() - whole.data());
}

// A section of a payload as its layout header locates it.
struct Section {
  std::size_t offset;
  std::size_t size;
};
// The bytes of `payload` outside every section: how many, and whether all
// are zero. asset_data.hpp pads each section with zero bytes to the next
// 16-byte boundary, so the bytes no section claims are padding.
struct Padding {
  std::size_t count;
  bool zero;
};
Padding padding_of(std::span<const std::byte> payload, std::span<const Section> sections) {
  std::vector<bool> claimed(payload.size(), false);
  for (const Section& section : sections) {
    for (std::size_t i = section.offset; i < section.offset + section.size && i < payload.size();
         ++i) {
      claimed[i] = true;
    }
  }
  Padding padding{0, true};
  for (std::size_t i = 0; i < payload.size(); ++i) {
    if (!claimed[i]) {
      ++padding.count;
      padding.zero = padding.zero && payload[i] == std::byte{0};
    }
  }
  return padding;
}

// Both groups deformable (mesh_asset.hpp, rule 12). Group 0: position
// float3 and normal short4n in stream 0 (stride 20), texture coordinate
// half2 in stream 1 (stride 4), 4 vertices, 6 indices, two draws, morph
// set 0. Group 1: position and normal in stream 0 (stride 20), bone slots
// and bone weights in stream 1 (stride 8), 3 vertices, 3 indices, one draw.
// One cluster per draw, the last rigid to bone 124, in one level. One
// track binding on draw 0.
cc::MeshAssetData mesh_data() {
  using A = g::VertexAttribute;
  using T = g::VertexElementType;
  cc::MeshAssetData m;
  cc::MeshGroupData g0;
  g0.layout.attributes[0] = {A::Position, T::Float3, 0, 0};
  g0.layout.attributes[1] = {A::Normal, T::Short4Norm, 0, 12};
  g0.layout.attributes[2] = {A::TexCoord0, T::Half2, 1, 0};
  g0.layout.attribute_count = 3;
  g0.layout.stream_count = 2;
  g0.layout.streams = {g::VertexStreamDescription{20}, g::VertexStreamDescription{4}};
  g0.vertex_count = 4;
  g0.stream0 = counting(80, 1);
  g0.stream1 = counting(16, 100);
  g0.indices = {0, 1, 2, 0, 2, 3};
  g0.first_draw = 0;
  g0.draw_count = 2;
  g0.morph_set = 0;
  cc::MeshGroupData g1;
  g1.layout.attributes[0] = {A::Position, T::Float3, 0, 0};
  g1.layout.attributes[1] = {A::Normal, T::Short4Norm, 0, 12};
  g1.layout.attributes[2] = {A::BoneSlots, T::UByte4, 1, 0};
  g1.layout.attributes[3] = {A::BoneWeights, T::UByte4Norm, 1, 4};
  g1.layout.attribute_count = 4;
  g1.layout.stream_count = 2;
  g1.layout.streams = {g::VertexStreamDescription{20}, g::VertexStreamDescription{8}};
  g1.vertex_count = 3;
  g1.stream0 = counting(60, 160);
  g1.stream1 = counting(24, 40);
  g1.indices = {2, 1, 0};
  g1.first_draw = 2;
  g1.draw_count = 1;
  m.groups = {g0, g1};
  m.draws = {{0, 0, 4, 0, 3, 0, 0, 0},
             {0, 0, 4, 3, 3, 1, g::kNoBoneMap, 0},
             {0, 0, 3, 0, 3, g::kNoMaterial, 1, 0}};
  m.material_count = 2;
  m.bone_maps = {{5, 9}, {124}};
  m.clusters = {{0, 3, 0, g::kNoClusterBone, {0.0F, 1.0F, 2.0F}, {3.0F, 4.0F, 5.0F}},
                {3, 3, 1, g::kNoClusterBone, {-1.0F, -2.0F, -3.0F}, {1.0F, 2.0F, 3.0F}},
                {0, 3, 2, 124, {6.0F, 7.0F, 8.0F}, {9.0F, 10.0F, 11.0F}}};
  m.levels = {{0, 3, 0.5F, 0}};
  m.bounds_max = {1.0F, 2.0F, 3.0F};
  m.bounds_min = {-1.0F, -2.0F, -3.0F};
  m.center = {0.0F, 0.5F, 0.0F};
  m.radius = 4.0F;
  m.skeleton_id = "model.pw0.mesh.skeleton";
  m.track_bindings = {{"eye.u", "texcoord0_offset_u", 0}};
  return m;
}

void mesh_round_trip() {
  const cc::MeshAssetData m = mesh_data();
  cc::EncodeFailure failure;
  const Bytes payload = cc::encode_mesh_asset(m, failure);
  require(failure.ok() && !payload.empty(), "the mesh encodes");
  require(payload.size() % 16U == 0U, "sections padded to 16 bytes");
  g::MeshAssetView view;
  require(g::decode_mesh_asset(payload, view).error == g::MeshAssetError::None, "and decodes");
  const g::MeshPayloadHeader& h = view.header();
  require(h.group_count == 2U && h.draw_count == 3U && h.material_count == 2U &&
              h.bone_map_count == 2U && h.bounds_max == m.bounds_max &&
              h.bounds_min == m.bounds_min && h.center == m.center && h.radius == m.radius,
          "header fields");
  require(view.skeleton_id() == m.skeleton_id, "skeleton id");
  require(view.track_binding_count() == 1U && view.track_binding(0).draw == 0U &&
              view.track_binding_track(0) == "eye.u" &&
              view.track_binding_parameter(0) == "texcoord0_offset_u",
          "track binding");
  for (std::uint32_t gi = 0; gi < 2; ++gi) {
    const cc::MeshGroupData& src = m.groups[gi];
    const g::MeshGroupRecord rec = view.group(gi);
    require(view.layout(rec) == src.layout, gi, "layout");
    require(rec.vertex_count == src.vertex_count && rec.first_draw == src.first_draw &&
                rec.draw_count == src.draw_count && rec.morph_set == src.morph_set,
            gi, "group fields");
    require(same(view.stream_bytes(rec, 0), src.stream0) &&
                aligned(view.stream_bytes(rec, 0), payload),
            gi, "stream 0 bytes");
    if (src.layout.stream_count == 2U) {
      require(same(view.stream_bytes(rec, 1), src.stream1), gi, "stream 1 bytes");
    }
    std::vector<std::uint16_t> indices;
    const std::span<const std::byte> ib = view.index_bytes(rec);
    indices.reserve(ib.size() / 2U);
    for (std::size_t i = 0; i < ib.size(); i += 2) {
      indices.push_back(static_cast<std::uint16_t>(std::to_integer<unsigned>(ib[i]) |
                                                   (std::to_integer<unsigned>(ib[i + 1]) << 8U)));
    }
    require(indices == src.indices, gi, "16-bit little-endian indices");
  }
  for (std::uint32_t d = 0; d < 3; ++d) {
    const g::MeshDrawRecord x = view.draw(d);
    const g::MeshDrawRecord& y = m.draws[d];
    require(x.base_vertex == y.base_vertex && x.min_index == y.min_index &&
                x.vertex_count == y.vertex_count && x.first_index == y.first_index &&
                x.index_count == y.index_count && x.material == y.material &&
                x.bone_map == y.bone_map,
            d, "draw");
  }
  for (std::uint32_t b = 0; b < 2; ++b) {
    const g::MeshBoneMapRecord map = view.bone_map(b);
    std::vector<std::uint32_t> entries;
    entries.reserve(map.entry_count);
    for (std::uint32_t e = 0; e < map.entry_count; ++e) {
      entries.push_back(view.bone_entry(map.first_entry + e));
    }
    require(entries == m.bone_maps[b], b, "bone map entries");
  }
  require(view.cluster_count() == 3U && view.level_count() == 1U, "table counts");
  for (std::uint32_t c = 0; c < 3; ++c) {
    const g::MeshClusterRecord x = view.cluster(c);
    const g::MeshClusterRecord& y = m.clusters[c];
    require(x.first_index == y.first_index && x.index_count == y.index_count && x.draw == y.draw &&
                x.bone == y.bone && x.box_min == y.box_min && x.box_max == y.box_max,
            c, "cluster");
  }
  require(view.level(0).first_cluster == 0U && view.level(0).cluster_count == 3U &&
              view.level(0).screen_size == 0.5F,
          "level");

  std::vector<Section> sections{
      {0, sizeof(g::MeshPayloadHeader)},
      {h.groups_offset, h.group_count * sizeof(g::MeshGroupRecord)},
      {h.draws_offset, h.draw_count * sizeof(g::MeshDrawRecord)},
      {h.bone_maps_offset, h.bone_map_count * sizeof(g::MeshBoneMapRecord)},
      {h.bone_entries_offset, h.bone_entry_count * sizeof(std::uint32_t)},
      {h.strings_offset, h.string_bytes},
      {h.clusters_offset, h.cluster_count * sizeof(g::MeshClusterRecord)},
      {h.levels_offset, h.level_count * sizeof(g::MeshLevelRecord)},
      {h.track_bindings_offset, h.track_binding_count * sizeof(g::MeshTrackBindingRecord)}};
  for (std::uint32_t gi = 0; gi < h.group_count; ++gi) {
    const g::MeshGroupRecord rec = view.group(gi);
    sections.push_back({rec.stream0_offset, rec.stream0_size});
    sections.push_back({rec.stream1_offset, rec.stream1_size});
    sections.push_back({rec.index_offset, rec.index_count * sizeof(std::uint16_t)});
  }
  const Padding padding = padding_of(payload, sections);
  require(padding.count > 0U && padding.zero, "the padding between sections is zero");
  cc::EncodeFailure again;
  require(cc::encode_mesh_asset(mesh_data(), again) == payload, "equal data, equal bytes");
}

void morph_round_trip() {
  cc::MorphTargetsData set;
  set.group = 0;
  set.vertex_count = 4;
  set.targets = {{"smile", counting(std::size_t{4} * g::kMorphDeltaBytes, 1)},
                 {"blink", counting(std::size_t{4} * g::kMorphDeltaBytes, 50)}};
  cc::EncodeFailure failure;
  const Bytes payload = cc::encode_morph_targets(set, failure);
  require(failure.ok() && !payload.empty(), "the morph set encodes");
  g::MorphTargetsView view;
  require(g::decode_morph_targets(payload, view).error == g::MorphTargetsError::None, "decodes");
  require(view.header().group == 0U && view.header().vertex_count == 4U &&
              view.target_count() == 2U,
          "header");
  for (std::uint32_t t = 0; t < 2; ++t) {
    require(view.name(t) == set.targets[t].name && same(view.deltas(t), set.targets[t].deltas), t,
            "target name and deltas");
  }
  const g::MorphTargetsPayloadHeader& h = view.header();
  const std::array<Section, 4> sections{{
      {0, sizeof(g::MorphTargetsPayloadHeader)},
      {h.targets_offset, h.target_count * sizeof(g::MorphTargetRecord)},
      {h.deltas_offset,
       static_cast<std::size_t>(h.target_count) * h.vertex_count * g::kMorphDeltaBytes},
      {h.strings_offset, h.string_bytes},
  }};
  const Padding padding = padding_of(payload, sections);
  require(padding.count > 0U && padding.zero, "the padding between sections is zero");
  cc::EncodeFailure again;
  require(cc::encode_morph_targets(set, again) == payload, "equal data, equal bytes");
}

// A 4x4 cube in R8G8B8A8Unorm: six faces of three mips, each subresource's
// bytes counting from a different start.
cc::TextureAssetData cube_data() {
  cc::TextureAssetData t;
  t.width = 4;
  t.height = 4;
  t.faces = 6;
  t.mip_levels = 3;
  t.format = r::TextureFormat::R8G8B8A8Unorm;
  t.dimension = r::TextureAssetDimension::Cube;
  for (std::uint32_t face = 0; face < 6; ++face) {
    for (std::uint32_t mip = 0; mip < 3; ++mip) {
      const std::uint32_t side = 4U >> mip;
      cc::SubresourceData s;
      s.row_pitch = side * 4U;
      s.bytes = counting(static_cast<std::size_t>(side) * side * 4U,
                         static_cast<std::uint8_t>((face * 16U) + mip));
      t.subresources.push_back(s);
    }
  }
  return t;
}

void texture_round_trip() {
  cc::TextureAssetData t = cube_data();
  t.flags = 0;
  cc::EncodeFailure failure;
  const Bytes payload = cc::encode_texture_asset(t, failure);
  require(failure.ok() && !payload.empty(), "the cube encodes");
  r::TextureAssetView view;
  require(r::decode_texture_asset(payload, view).error == r::TextureAssetError::None, "decodes");
  const r::TexturePayloadHeader& h = view.header();
  require(h.width == 4U && h.height == 4U && h.faces == 6U && h.mip_levels == 3U &&
              view.format() == t.format && view.dimension() == t.dimension && h.flags == 0U &&
              view.subresource_count() == 18U,
          "header");
  for (std::uint32_t i = 0; i < 18; ++i) {
    const bw::rhi::SubresourceData s = view.subresource(i);
    require(same(s.bytes, t.subresources[i].bytes) && s.row_pitch == t.subresources[i].row_pitch &&
                aligned(s.bytes, payload),
            i, "subresource in slice-major, mip-minor order");
  }
  std::vector<Section> sections{
      {0, sizeof(r::TexturePayloadHeader)},
      {h.subresources_offset, h.subresource_count * sizeof(r::SubresourceRecord)}};
  for (std::uint32_t i = 0; i < h.subresource_count; ++i) {
    const std::span<const std::byte> bytes = view.subresource(i).bytes;
    sections.push_back({offset_in(bytes, payload), bytes.size()});
  }
  const Padding padding = padding_of(payload, sections);
  require(padding.count > 0U && padding.zero, "the padding between sections is zero");
  cc::EncodeFailure again;
  require(cc::encode_texture_asset(t, again) == payload, "equal data, equal bytes");
}

cc::MaterialAssetData material_data() {
  cc::MaterialAssetData m;
  m.template_name = std::string(mat::kLitTemplate);
  m.switches = {{std::string(mat::kNormalMapSwitch), true},
                {std::string(mat::kOcclusionReflectanceMapSwitch), false}};
  m.scalars = {{std::string(mat::kRoughness), 0.25F}, {std::string(mat::kReflectance), 3.0F}};
  m.vectors = {{std::string(mat::kBaseColorTint), {4.0F, 0.85F, 0.15F, 0.0F}},
               {std::string(mat::kEmissive), {40.0F, 0.1F, 0.0F, 0.0F}}};
  m.textures = {{std::string(mat::kBaseColorTexture), "model.pw0.texture.dds.pw0_body_m1_game_psd"},
                {std::string(mat::kNormalTexture), "model.pw0.texture.dds.pw0_body_n_game_psd"}};
  return m;
}

void material_round_trip() {
  const cc::MaterialAssetData m = material_data();
  cc::EncodeFailure failure;
  const Bytes payload = cc::encode_material_asset(m, failure);
  require(failure.ok() && !payload.empty(), "the material encodes");
  mat::MaterialAssetView view;
  require(mat::decode_material_asset(payload, view).error == mat::MaterialAssetError::None,
          "decodes");
  require(view.template_name() == m.template_name, "template name");
  const mat::MaterialPayloadHeader& h = view.header();
  require(h.switch_count == 2U && h.scalar_count == 2U && h.vector_count == 2U &&
              h.texture_count == 2U,
          "every record kind's count");
  for (std::uint32_t i = 0; i < 2; ++i) {
    const mat::SwitchRecord sw = view.switch_record(i);
    require(view.string(sw.name_offset, sw.name_length) == m.switches[i].name &&
                (sw.value == 1U) == m.switches[i].value,
            i, "switch in order");
    const mat::ScalarRecord sc = view.scalar_record(i);
    require(view.string(sc.name_offset, sc.name_length) == m.scalars[i].name &&
                sc.value == m.scalars[i].value,
            i, "scalar in order");
    const mat::VectorRecord ve = view.vector_record(i);
    require(view.string(ve.name_offset, ve.name_length) == m.vectors[i].name &&
                ve.value == m.vectors[i].value,
            i, "vector in order");
    const mat::TextureRecord te = view.texture_record(i);
    require(view.string(te.name_offset, te.name_length) == m.textures[i].name &&
                view.string(te.id_offset, te.id_length) == m.textures[i].id,
            i, "texture in order");
  }
  const std::array<Section, 6> sections{{
      {0, sizeof(mat::MaterialPayloadHeader)},
      {h.switches_offset, h.switch_count * sizeof(mat::SwitchRecord)},
      {h.scalars_offset, h.scalar_count * sizeof(mat::ScalarRecord)},
      {h.vectors_offset, h.vector_count * sizeof(mat::VectorRecord)},
      {h.textures_offset, h.texture_count * sizeof(mat::TextureRecord)},
      {h.strings_offset, h.string_bytes},
  }};
  const Padding padding = padding_of(payload, sections);
  require(padding.count > 0U && padding.zero, "the padding between sections is zero");
  cc::EncodeFailure again;
  require(cc::encode_material_asset(m, again) == payload, "equal data, equal bytes");
}

cc::SkeletonAssetData skeleton_data() {
  cc::SkeletonAssetData s;
  const std::array<std::array<float, 4>, 3> rotations{
      {{0.0F, 0.0F, 0.0F, 1.0F}, {0.5F, 0.5F, 0.5F, 0.5F}, {0.0F, 0.6F, 0.0F, 0.8F}}};
  for (std::uint32_t k = 0; k < 3; ++k) {
    cc::BoneData b;
    b.name = k == 0U ? "N_ALL" : (k == 1U ? "Waist_direction" : "HipsBone");
    b.parent = static_cast<std::int32_t>(k) - 1;
    const auto f = static_cast<float>(k);
    b.local_rest = {rotations[k], {f, 1.0F, 2.0F}, {1.0F, 1.0F, 1.0F}};
    b.inverse_bind = {1.0F, 0.25F * f, 0.0F, -f, 0.0F, 2.0F, 0.0F, -3.0F, 0.0F, 0.0F, 1.0F, -4.0F};
    s.bones.push_back(b);
  }
  // Point 0 absent, point 1 carried by two bones.
  s.control_points = {{}, {true, {1, 2, 3, 4, 5, 6, 7, 8, 9}, {2, 0}, {0.75F, 0.25F}}};
  s.rig_id = "remaster.chara.pw0.rig";
  return s;
}

void skeleton_round_trip() {
  const cc::SkeletonAssetData s = skeleton_data();
  cc::EncodeFailure failure;
  const Bytes payload = cc::encode_skeleton_asset(s, failure);
  require(failure.ok() && !payload.empty(), "the skeleton encodes");
  a::SkeletonAssetView view;
  require(a::decode_skeleton_asset(payload, view).error == a::SkeletonAssetError::None, "decodes");
  require(view.bone_count() == 3U, "three bones");
  for (std::uint32_t k = 0; k < 3; ++k) {
    const a::BoneRecord b = view.bone(k);
    const cc::BoneData& src = s.bones[k];
    require(view.name(k) == src.name && b.parent == src.parent, k, "bone fields");
    require(b.local_rest.rotation == src.local_rest.rotation &&
                b.local_rest.translation == src.local_rest.translation &&
                b.local_rest.scale == src.local_rest.scale && b.inverse_bind == src.inverse_bind,
            k, "local rest and inverse bind as given");
  }
  require(view.rig_id() == s.rig_id && view.control_point_count() == 2U &&
              view.control_point(0).present == 0U,
          "the rig id; an absent control point");
  const a::ControlPointRecord point = view.control_point(1);
  require(point.present == 1U && point.points == s.control_points[1].points &&
              point.influence_count == 2U &&
              view.control_point_influence(point.first_influence + 1U).bone == 0U &&
              view.control_point_influence(point.first_influence + 1U).weight == 0.25F,
          "a present control point's points and influences as given");
  const a::SkeletonPayloadHeader& h = view.header();
  const std::array<Section, 5> sections{{
      {0, sizeof(a::SkeletonPayloadHeader)},
      {h.bones_offset, h.bone_count * sizeof(a::BoneRecord)},
      {h.control_points_offset, h.control_point_count * sizeof(a::ControlPointRecord)},
      {h.control_point_influences_offset,
       h.control_point_influence_count * sizeof(a::ControlPointInfluenceRecord)},
      {h.strings_offset, h.string_bytes},
  }};
  const Padding padding = padding_of(payload, sections);
  require(padding.count > 0U && padding.zero, "the padding between sections is zero");
  cc::EncodeFailure again;
  require(cc::encode_skeleton_asset(s, again) == payload, "equal data, equal bytes");
}

template <class T> Bytes bytes_of(const std::vector<T>& values) {
  const std::span<const std::byte> view = std::as_bytes(std::span(values));
  return {view.begin(), view.end()};
}
// The two records' bytes are equal: what was encoded is what decodes.
template <class T> bool same_record(const T& x, const T& y) {
  return std::bit_cast<std::array<std::byte, sizeof(T)>>(x) ==
         std::bit_cast<std::array<std::byte, sizeof(T)>>(y);
}

// Three bones; track 0 on bone 2 with Half4 rotation keys and Float3
// translation keys, track 1 on bone 0 all constant; one weight track with
// keys and one constant; two events; looping with both blend times.
cc::ClipAssetData clip_data() {
  cc::ClipAssetData c;
  c.bone_count = 3;
  c.skeleton_names_hash = 0x0123456789ABCDEFULL;
  c.end = 30.0F;
  c.rate = 60.0F;
  c.loops = true;
  c.blend_in_seconds = 0.25F;
  c.blend_out_seconds = 0.5F;
  cc::ClipTrackData keyed;
  keyed.bone = 2;
  keyed.rotation = {a::ClipKeyEncoding::Half4, {}, {0.0F, 10.0F, 30.0F}, counting(24, 1)};
  keyed.translation = {a::ClipKeyEncoding::Float3,
                       {},
                       {0.0F, 30.0F},
                       bytes_of(std::vector<float>{0.0F, 1.0F, 2.0F, 3.0F, 4.0F, 5.0F})};
  keyed.scale = {a::ClipKeyEncoding::Float3, {1.0F, 1.0F, 1.0F, 0.0F}, {}, {}};
  cc::ClipTrackData still;
  still.bone = 0;
  still.rotation = {a::ClipKeyEncoding::Float4, {0.0F, 0.0F, 0.0F, 1.0F}, {}, {}};
  still.translation = {a::ClipKeyEncoding::Float3, {0.5F, 0.0F, 0.0F, 0.0F}, {}, {}};
  still.scale = {a::ClipKeyEncoding::Float3, {1.0F, 1.0F, 1.0F, 0.0F}, {}, {}};
  c.tracks = {keyed, still};
  c.weight_tracks = {
      {"smile",
       {a::ClipKeyEncoding::Float1, {}, {0.0F, 15.0F}, bytes_of(std::vector<float>{0.0F, 1.0F})}},
      {"blink", {a::ClipKeyEncoding::Float1, {0.75F, 0.0F, 0.0F, 0.0F}, {}, {}}}};
  c.events = {a::ClipEventRecord{0, 3, -1, 1, {7, 0, 0, 0, 0}, 0},
              a::ClipEventRecord{3, 12, 20, 2, {11000002, 5, 0, 0, 0}, 0}};
  return c;
}

void require_channel(const a::ClipAssetView& view, const a::ClipChannelRecord& record,
                     const cc::ClipChannelData& data, std::string_view what) {
  if (data.times.empty()) {
    require(record.key_count == 0U && record.constant == data.constant, what);
    return;
  }
  require(record.key_count == data.times.size() &&
              record.encoding == static_cast<std::uint32_t>(data.encoding) &&
              same(view.key_times(record), std::as_bytes(std::span(data.times))) &&
              same(view.key_values(record), data.values),
          what);
}

void clip_round_trip() {
  const cc::ClipAssetData c = clip_data();
  cc::EncodeFailure failure;
  const Bytes payload = cc::encode_clip_asset(c, failure);
  require(failure.ok() && !payload.empty(), "the clip encodes");
  a::ClipAssetView view;
  require(a::decode_clip_asset(payload, view).error == a::ClipAssetError::None, "decodes");
  const a::ClipPayloadHeader& h = view.header();
  require(h.bone_count == 3U && h.end == 30.0F && h.rate == 60.0F && view.has_loop() &&
              view.loops() &&
              h.interpolation == static_cast<std::uint32_t>(a::ClipInterpolation::Linear) &&
              (h.flags & a::kClipHasBlendIn) != 0U && h.blend_in_seconds == 0.25F &&
              (h.flags & a::kClipHasBlendOut) != 0U && h.blend_out_seconds == 0.5F &&
              h.skeleton_names_hash_low == 0x89ABCDEFU && h.skeleton_names_hash_high == 0x01234567U,
          "header fields, the loop flag, both blend times and the names hash");
  require(view.track_count() == 2U && view.weight_track_count() == 2U && view.event_count() == 2U,
          "table counts");
  for (std::uint32_t t = 0; t < 2U; ++t) {
    const a::ClipTrackRecord track = view.track(t);
    require(track.bone == c.tracks[t].bone, t, "track bone");
    require_channel(view, track.rotation, c.tracks[t].rotation, "rotation keys or constant");
    require_channel(view, track.translation, c.tracks[t].translation,
                    "translation keys or constant");
    require_channel(view, track.scale, c.tracks[t].scale, "scale keys or constant");
  }
  for (std::uint32_t w = 0; w < 2U; ++w) {
    require(view.weight_track_name(w) == c.weight_tracks[w].name, w, "weight track name");
    require_channel(view, view.weight_track(w).channel, c.weight_tracks[w].channel,
                    "weight track keys or constant");
  }
  for (std::uint32_t e = 0; e < 2U; ++e) {
    require(same_record(view.event(e), c.events[e]), e, "event");
  }
  cc::EncodeFailure again;
  require(cc::encode_clip_asset(clip_data(), again) == payload, "equal data, equal bytes");

  // The loop as known true (above), known false and not known; and the
  // decoder's rule 2: kClipLoops without kClipLoopKnown is FieldInvalid.
  for (const std::optional<bool> loops : {std::optional<bool>{false}, std::optional<bool>{}}) {
    cc::ClipAssetData variant = clip_data();
    variant.loops = loops;
    cc::EncodeFailure encoded;
    const Bytes bytes = cc::encode_clip_asset(variant, encoded);
    a::ClipAssetView decoded;
    require(encoded.ok() && a::decode_clip_asset(bytes, decoded).error == a::ClipAssetError::None &&
                decoded.has_loop() == loops.has_value() && !decoded.loops(),
            "a clip that does not loop, and one whose loop is not known");
  }
  Bytes unknown_but_loops = payload;
  a::ClipPayloadHeader patched = view.header();
  patched.flags &= ~a::kClipLoopKnown;
  std::memcpy(unknown_but_loops.data(), &patched, sizeof(patched));
  a::ClipAssetView refused;
  require(a::decode_clip_asset(unknown_but_loops, refused).error == a::ClipAssetError::FieldInvalid,
          "kClipLoops without kClipLoopKnown is FieldInvalid");
}

void clip_set_round_trip() {
  cc::ClipSetData set;
  set.minimum = -180.0F;
  set.maximum = 180.0F;
  set.wrap = true;
  set.samples = {{"model.pw0.motion.compress.pw0_shoot_walk_ba_l", -180.0F},
                 {"model.pw0.motion.compress.pw0_shoot_walk_fr_l", 0.0F},
                 {"model.pw0.motion.compress.pw0_shoot_walk_ba_l", 180.0F}};
  cc::EncodeFailure failure;
  const Bytes payload = cc::encode_clip_set_asset(set, failure);
  require(failure.ok() && !payload.empty(), "the clip set encodes");
  a::ClipSetAssetView view;
  require(a::decode_clip_set_asset(payload, view).error == a::ClipSetAssetError::None, "decodes");
  require(view.header().axis_count == 1U && view.header().axis.minimum == -180.0F &&
              view.header().axis.maximum == 180.0F && view.header().axis.wrap == 1U &&
              view.sample_count() == 3U && view.header().segment_count == 2U,
          "the axis and the counts");
  for (std::uint32_t i = 0; i < 3U; ++i) {
    require(view.clip_id(i) == set.samples[i].clip_id &&
                view.sample(i).coordinate == set.samples[i].coordinate,
            i, "sample");
  }
  for (std::uint32_t i = 0; i < 2U; ++i) {
    require(view.segment(i).first == i && view.segment(i).second == i + 1U, i,
            "segment i joins samples i and i + 1");
  }
}

// Base, override and additive layers with one mask of a Bone and a Branch
// entry; one root; one aim of two turned bones; a face slot on the face
// layer and an empty one; pitch limits.
cc::RigData rig_data() {
  cc::RigData r;
  r.layers = {{"base", a::LayerKind::Base, a::kNoMask},
              {"upper", a::LayerKind::Override, 0, 1},
              {"face", a::LayerKind::Additive, a::kNoMask}};
  r.groups = {"empty", "arms"};
  r.masks = {{{a::MaskEntryKind::Branch, "Spine", 2.0F}, {a::MaskEntryKind::Bone, "Head", 0.5F}}};
  r.roots = {{6}};
  r.aims = {{"look", "Head", {0.0F, 0.0F, 1.0F}, 0.25F, 0.0F, {{"Spine", 0.4F}, {"Neck", 0.6F}}}};
  r.face_slots = {{"blink", 2}, {}};
  r.pitch_limits_degrees = std::array<float, 4>{65.0F, -90.0F, 90.0F, -45.0F};
  r.pitch_no_clamp_degrees = 89.9F;
  return r;
}

void rig_round_trip() {
  const cc::RigData r = rig_data();
  cc::EncodeFailure failure;
  const Bytes payload = cc::encode_rig_asset(r, failure);
  require(failure.ok() && !payload.empty(), "the rig encodes");
  a::RigAssetView view;
  require(a::decode_rig_asset(payload, view).error == a::RigAssetError::None, "decodes");
  require(view.layer_count() == 3U && view.mask_count() == 1U && view.header().root_count == 1U &&
              view.aim_count() == 1U,
          "the counts");
  for (std::uint32_t l = 0; l < 3U; ++l) {
    require(view.text(view.layer(l).name) == r.layers[l].name &&
                view.layer(l).kind == static_cast<std::uint32_t>(r.layers[l].kind) &&
                view.layer(l).mask == r.layers[l].mask && view.layer(l).group == r.layers[l].group,
            l, "layer name, kind, mask and group");
  }
  require(view.group_count() == 2U && view.text(view.group(0).name) == "empty" &&
              view.text(view.group(1).name) == "arms",
          "the groups' names in order");
  const a::RigMaskRecord mask = view.mask(0);
  require(mask.entry_count == 2U, "the mask's entries");
  for (std::uint32_t e = 0; e < 2U; ++e) {
    const a::RigMaskEntryRecord entry = view.mask_entry(mask.first_entry + e);
    require(view.text(entry.bone) == r.masks[0][e].bone &&
                entry.kind == static_cast<std::uint32_t>(r.masks[0][e].kind) &&
                entry.value == r.masks[0][e].value,
            e, "mask entry bone, kind and value");
  }
  require(same_record(view.root(0), r.roots[0]), "the root record as given");
  const a::RigAimRecord aim = view.aim(0);
  require(view.text(aim.name) == "look" && view.text(aim.end_bone) == "Head" &&
              aim.turn_count == 2U && aim.blend_seconds == 0.25F &&
              view.text(view.aim_turn(aim.first_turn + 1U).bone) == "Neck" &&
              view.aim_turn(aim.first_turn + 1U).share == 0.6F,
          "the aim, its end bone and its turns");
  // (rig_asset.hpp, 7, 8; bound_rig.hpp, 5, 9e): binding carries slots and limits; each decoder
  // refuses a slot on layer 1 (not Additive) and flag bit 2 (header byte 72), one row each.
  cc::RigData fixture_rig = bw::testing::player::detail::rig();
  fixture_rig.face_slots = r.face_slots, fixture_rig.pitch_limits_degrees = r.pitch_limits_degrees;
  a::BoundRig bound;
  const a::BoundRigView bv = bw::testing::player::detail::bound(
      fixture_rig, bw::testing::player::fixture().skeleton, bound);
  require(bv.face_slot(0).layer == 2U &&
              bv.pitch_limits().value_or(a::PitchLimits{}).degrees[1] == -90.0F,
          "bound");
  for (const auto& [bytes, at, rig, bound_error] :
       std::array<std::tuple<Bytes, std::size_t, a::RigAssetError, a::BoundRigError>, 4>{
           {{payload, view.header().face_slots_offset + 8, a::RigAssetError::FaceSlotInvalid, {}},
            {payload, 72, a::RigAssetError::FlagsInvalid, {}},
            {bound.bytes, bv.header().face_slots_offset + 8, {}, a::BoundRigError::FaceSlotInvalid},
            {bound.bytes, 72, {}, a::BoundRigError::FlagsInvalid}}}) {
    Bytes mutated = bytes;
    mutated.at(at) = std::byte{at == 72 ? std::uint8_t{3} : std::uint8_t{1}};
    a::BoundRigView bound_view;
    require(rig != a::RigAssetError::None
                ? a::decode_rig_asset(mutated, view).error == rig
                : a::decode_bound_rig(mutated, bound_view).error == bound_error,
            at, "FaceSlotInvalid and FlagsInvalid, each decoder");
  }
}

// (asset_data.hpp, encode_mesh_asset, encode_morph_targets,
// encode_texture_asset, encode_material_asset, encode_skeleton_asset: the
// round trip, the zero padding between sections, equal data giving equal
// bytes, and the refusal with the decoder's error, index and material
// table; each layout header's decode_*; encode_clip_asset,
// encode_clip_set_asset, encode_rig_asset and clip_asset.hpp,
// clip_set_asset.hpp and rig_asset.hpp: the round trip, and the refusal of
// what a sampler's reads rest on: keys out of the key block, key times out
// of order, a track on a bone past the skeleton)
void round_trips() {
  mesh_round_trip();
  morph_round_trip();
  texture_round_trip();
  material_round_trip();
  skeleton_round_trip();
  clip_round_trip();
  clip_set_round_trip();
  rig_round_trip();

  // An encoder refuses what its decoder would refuse, naming the decoder's
  // error and index (and, for a material, the table), and returns no bytes.
  struct Refusal {
    std::string_view name;
    Bytes bytes;
    cc::EncodeFailure failure;
    std::uint32_t error;
    std::uint32_t index;
    std::uint32_t table;
  };
  std::vector<Refusal> refusals;
  // A row whose header names no index for its error checks the error alone.
  constexpr std::uint32_t kAnyIndex = std::numeric_limits<std::uint32_t>::max();
  {
    cc::MeshAssetData m = mesh_data();
    m.draws[1].material = 2;
    Refusal x{"mesh draw material",
              {},
              {},
              static_cast<std::uint32_t>(g::MeshAssetError::MaterialOutOfRange),
              1,
              0};
    x.bytes = cc::encode_mesh_asset(m, x.failure);
    refusals.push_back(x);
  }
  {
    // Group 1 made one-stream; the layout has no place for stream 1 bytes.
    cc::MeshAssetData m = mesh_data();
    m.groups[1].layout.stream_count = 1;
    Refusal x{"one-stream group with stream 1 bytes",
              {},
              {},
              static_cast<std::uint32_t>(g::MeshAssetError::StreamSizeMismatch),
              1,
              0};
    x.bytes = cc::encode_mesh_asset(m, x.failure);
    refusals.push_back(x);
  }
  {
    cc::MorphTargetsData set{0, 4, {{"smile", counting(96, 1)}, {"blink", counting(88, 1)}}};
    Refusal x{"morph delta bytes",
              {},
              {},
              static_cast<std::uint32_t>(g::MorphTargetsError::DeltaSizeMismatch),
              1,
              0};
    x.bytes = cc::encode_morph_targets(set, x.failure);
    refusals.push_back(x);
  }
  {
    cc::TextureAssetData t = cube_data();
    t.mip_levels = 2;
    Refusal x{"texture mip count",
              {},
              {},
              static_cast<std::uint32_t>(r::TextureAssetError::MipCountInvalid),
              0,
              0};
    x.bytes = cc::encode_texture_asset(t, x.failure);
    refusals.push_back(x);
  }
  {
    // material_asset.hpp numbers the tables 0 switches, 1 scalars.
    cc::MaterialAssetData m = material_data();
    m.switches[1].name = m.switches[0].name;
    Refusal x{"material duplicate switch name",
              {},
              {},
              static_cast<std::uint32_t>(mat::MaterialAssetError::NameDuplicate),
              1,
              0};
    x.bytes = cc::encode_material_asset(m, x.failure);
    refusals.push_back(x);
  }
  {
    cc::MaterialAssetData m = material_data();
    m.scalars[1].name = m.scalars[0].name;
    Refusal x{"material duplicate scalar name",
              {},
              {},
              static_cast<std::uint32_t>(mat::MaterialAssetError::NameDuplicate),
              1,
              1};
    x.bytes = cc::encode_material_asset(m, x.failure);
    refusals.push_back(x);
  }
  {
    cc::SkeletonAssetData s = skeleton_data();
    s.bones[2].parent = -1;
    Refusal x{"skeleton roots",
              {},
              {},
              static_cast<std::uint32_t>(a::SkeletonAssetError::RootCountInvalid),
              0,
              0};
    x.bytes = cc::encode_skeleton_asset(s, x.failure);
    refusals.push_back(x);
  }
  {
    cc::ClipAssetData c = clip_data();
    c.tracks[0].translation.values.resize(12);
    Refusal x{"clip keys short of their count",
              {},
              {},
              static_cast<std::uint32_t>(a::ClipAssetError::KeysOutOfBounds),
              0,
              0};
    x.bytes = cc::encode_clip_asset(c, x.failure);
    refusals.push_back(x);
  }
  {
    cc::ClipAssetData c = clip_data();
    c.tracks[0].rotation.times = {0.0F, 20.0F, 10.0F};
    Refusal x{"clip key times out of order",
              {},
              {},
              static_cast<std::uint32_t>(a::ClipAssetError::KeyTimesInvalid),
              0,
              0};
    x.bytes = cc::encode_clip_asset(c, x.failure);
    refusals.push_back(x);
  }
  {
    cc::ClipAssetData c = clip_data();
    c.tracks[1].bone = 3;
    Refusal x{"clip track on a bone past the skeleton",
              {},
              {},
              static_cast<std::uint32_t>(a::ClipAssetError::TrackBoneInvalid),
              1,
              0};
    x.bytes = cc::encode_clip_asset(c, x.failure);
    refusals.push_back(x);
  }
  {
    cc::RigData r = rig_data();
    r.groups[0] = r.groups[1];
    Refusal x{"rig group names not unique",
              {},
              {},
              static_cast<std::uint32_t>(a::RigAssetError::GroupInvalid),
              kAnyIndex,
              0};
    x.bytes = cc::encode_rig_asset(r, x.failure);
    refusals.push_back(x);
  }
  {
    cc::RigData r = rig_data();
    r.layers[0].group = 1;
    Refusal x{"rig base layer in a group",
              {},
              {},
              static_cast<std::uint32_t>(a::RigAssetError::LayerInvalid),
              0,
              0};
    x.bytes = cc::encode_rig_asset(r, x.failure);
    refusals.push_back(x);
  }
  for (std::size_t i = 0; i < refusals.size(); ++i) {
    const Refusal& x = refusals[i];
    require(x.bytes.empty() && x.failure.error == x.error &&
                (x.index == kAnyIndex || x.failure.index == x.index) && x.failure.table == x.table,
            i, x.name);
  }
}

constexpr std::array<bw::testing::Scenario<void>, 1> kScenarios{{
    {"round_trips", round_trips},
}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

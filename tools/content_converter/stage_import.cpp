// The exported stages to cooked data (bw/content_converter/stage_import.hpp).
#include "bw/content_converter/stage_import.hpp"

#include "bw/animation/skeleton_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/stage_asset.hpp"
#include "bw/content_converter/character_import.hpp"
#include "bw/content_converter/clusters.hpp"
#include "bw/content_converter/source_bases.hpp"
#include "bw/content_converter/texture_reader.hpp"
#include "bw/math/frame/basis.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/postprocess/grade.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/texture_asset.hpp"
#include "character_import_parsers.hpp"
#include "half_float.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bw::content_converter {
namespace {

namespace g = geometry;
using parsers::JsonDocument;
using parsers::JsonValue;

constexpr std::uint32_t kMaxDrawVertices = 65536;

StageImportFailure fail(StageImportError error, std::string where) {
  return StageImportFailure{error, std::move(where)};
}

std::optional<std::array<float, 4>> four_floats(const JsonValue& list) {
  if (list.array_size() != 4U) {
    return std::nullopt;
  }
  std::array<float, 4> out{};
  for (std::size_t i = 0; i < 4U; ++i) {
    const std::optional<double> v = list.element(i).as_number();
    if (!v) {
      return std::nullopt;
    }
    out.at(i) = static_cast<float>(*v);
  }
  return out;
}

std::optional<std::array<float, 3>> three_floats(const JsonValue& list) {
  if (list.array_size() != 3U) {
    return std::nullopt;
  }
  std::array<float, 3> out{};
  for (std::size_t i = 0; i < 3U; ++i) {
    const std::optional<double> v = list.element(i).as_number();
    if (!v) {
      return std::nullopt;
    }
    out.at(i) = static_cast<float>(*v);
  }
  return out;
}

std::string string_of(const JsonValue& value) {
  const std::optional<std::string_view> s = value.as_string();
  return s ? std::string(*s) : std::string();
}

std::int16_t snorm16(float v) {
  const float clamped = std::clamp(v, -1.0F, 1.0F);
  return static_cast<std::int16_t>(std::lround(clamped * 32767.0F));
}

std::uint8_t unorm8(float v) {
  return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0F, 1.0F) * 255.0F));
}

template <class T> void put(std::byte* at, const T& value) { std::memcpy(at, &value, sizeof(T)); }

math::Vector3f to_engine(const math::AxisBasis& basis, const std::array<float, 3>& v) {
  return math::to_engine_point(basis, math::Vector3f{v[0], v[1], v[2]});
}

// The texture coordinate sets of the mesh's sidecar by meaning.
struct UvChannels {
  std::vector<std::uint32_t> stored{};
  std::optional<std::uint32_t> tangent_xy{};
  std::optional<std::uint32_t> tangent_zw{};
  std::optional<std::uint32_t> normal_xy{};
  std::optional<std::uint32_t> normal_z0{};
  std::optional<std::uint32_t> color1_rg{};
  std::optional<std::uint32_t> color1_ba{};
  std::optional<std::uint32_t> color2_rg{};
  std::optional<std::uint32_t> color2_ba{};
};

std::optional<std::string> read_uv_channels(const JsonValue& list, UvChannels& out) {
  if (!list.is_array()) {
    return "uv_channels";
  }
  for (std::size_t i = 0; i < list.array_size(); ++i) {
    const JsonValue entry = list.element(i);
    const std::optional<std::string_view> source = entry.member("source").as_string();
    const std::optional<std::uint64_t> set = entry.member("texcoord").as_uint();
    std::string where = "uv_channels." + std::to_string(i);
    if (!source || !set || *set >= parsers::kMaxStaticTexCoordSets) {
      return where;
    }
    const auto index = static_cast<std::uint32_t>(*set);
    const std::array<std::pair<std::string_view, std::optional<std::uint32_t>*>, 8> pairs{{
        {"TANGENT.xy", &out.tangent_xy},
        {"TANGENT.zw", &out.tangent_zw},
        {"NORMAL.xy", &out.normal_xy},
        {"NORMAL.z0", &out.normal_z0},
        {"COLOR1.rg", &out.color1_rg},
        {"COLOR1.ba", &out.color1_ba},
        {"COLOR2.rg", &out.color2_rg},
        {"COLOR2.ba", &out.color2_ba},
    }};
    bool known = false;
    for (const auto& [name, slot] : pairs) {
      if (*source == name) {
        if (slot->has_value()) {
          return where;
        }
        *slot = index;
        known = true;
      }
    }
    if (*source == "NONE") {
      known = true;
    } else if (source->starts_with("TEXCOORD") && source->size() == 9U && (*source)[8] >= '1' &&
               (*source)[8] <= '4') {
      out.stored.push_back(index);
      known = true;
    }
    if (!known) {
      return where + ".source";
    }
  }
  const auto whole = [](const std::optional<std::uint32_t>& a,
                        const std::optional<std::uint32_t>& b) {
    return a.has_value() == b.has_value();
  };
  if (!whole(out.tangent_xy, out.tangent_zw) || !whole(out.normal_xy, out.normal_z0) ||
      !whole(out.color1_rg, out.color1_ba) || !whole(out.color2_rg, out.color2_ba) ||
      out.stored.size() > 4U) {
    return "uv_channels";
  }
  return std::nullopt;
}

// The vertex layout of contract 1, one stream.
struct StageLayout {
  g::VertexStreamLayout layout{};
  std::uint32_t position{};
  std::uint32_t normal{};
  std::optional<std::uint32_t> tangent{};
  std::vector<std::uint32_t> texcoords{};
  std::uint32_t color0{};
  std::optional<std::uint32_t> color1{};
  std::optional<std::uint32_t> color2{};
};

StageLayout make_layout(const UvChannels& uv, bool color2_in_color0) {
  StageLayout out;
  std::uint8_t a = 0;
  std::uint32_t offset = 0;
  const auto add = [&](g::VertexAttribute attribute, g::VertexElementType type) {
    out.layout.attributes.at(a++) = {attribute, type, 0, offset};
    const std::uint32_t at = offset;
    offset += g::element_bytes(type);
    return at;
  };
  out.position = add(g::VertexAttribute::Position, g::VertexElementType::Float3);
  out.normal = add(g::VertexAttribute::Normal, g::VertexElementType::Short4Norm);
  if (uv.tangent_xy) {
    out.tangent = add(g::VertexAttribute::Tangent, g::VertexElementType::Short4Norm);
  }
  constexpr std::array<g::VertexAttribute, 4> kTexCoords{
      g::VertexAttribute::TexCoord0, g::VertexAttribute::TexCoord1, g::VertexAttribute::TexCoord2,
      g::VertexAttribute::TexCoord3};
  for (std::size_t k = 0; k < uv.stored.size(); ++k) {
    out.texcoords.push_back(add(kTexCoords.at(k), g::VertexElementType::Half2));
  }
  out.color0 = add(g::VertexAttribute::Color0, g::VertexElementType::UByte4Norm);
  if (uv.color1_rg) {
    out.color1 = add(g::VertexAttribute::Color1, g::VertexElementType::UByte4Norm);
  }
  if (uv.color2_rg || color2_in_color0) {
    out.color2 = add(g::VertexAttribute::Color2, g::VertexElementType::UByte4Norm);
  }
  out.layout.attribute_count = a;
  out.layout.stream_count = 1;
  out.layout.streams[0].stride = offset;
  return out;
}

// A carried colour: its offset in the vertex and its two sets.
struct CarriedColour {
  std::optional<std::uint32_t> offset{};
  std::optional<std::uint32_t> rg{};
  std::optional<std::uint32_t> ba{};
};

// One primitive's GLB values, read whole.
struct PrimitiveValues {
  std::vector<std::uint32_t> indices{};
  std::vector<std::array<float, 3>> positions{};
  std::vector<std::array<float, 3>> normals{};
  std::vector<std::array<std::uint32_t, 4>> colors{};
  // Whether the GLB primitive stores COLOR_0 (colors is 255 when not).
  bool stored_color{};
  std::vector<std::vector<std::array<float, 2>>> sets{};
};

std::optional<std::string> read_primitive(const parsers::GltfModel& model, std::size_t p,
                                          PrimitiveValues& out) {
  out.indices.clear();
  out.positions.clear();
  out.normals.clear();
  out.colors.clear();
  out.sets.clear();
  const std::string where = "primitive " + std::to_string(p);
  if (!model.primitive_is_triangles(p) || !model.read_indices(p, out.indices) ||
      out.indices.size() % 3U != 0U || out.indices.empty()) {
    return where + " indices";
  }
  if (const std::optional<std::string> unknown = model.primitive_unknown_attribute(p)) {
    return where + " attribute " + *unknown;
  }
  if (!model.read_floats(p, parsers::Attribute::Position, out.positions)) {
    return where + " POSITION";
  }
  if (model.has_attribute(p, parsers::Attribute::Normal) &&
      (!model.read_floats(p, parsers::Attribute::Normal, out.normals) ||
       out.normals.size() != out.positions.size())) {
    return where + " NORMAL";
  }
  out.stored_color = model.has_attribute(p, parsers::Attribute::Color0);
  if (!out.stored_color) {
    // The export's rule: a draw with no stored colour carries 255.
    out.colors.assign(out.positions.size(), {255U, 255U, 255U, 255U});
  } else if (!model.read_colors(p, out.colors) || out.colors.size() != out.positions.size()) {
    return where + " COLOR_0";
  }
  out.sets.assign(parsers::kMaxStaticTexCoordSets, {});
  for (std::uint32_t set = 0; set < parsers::kMaxStaticTexCoordSets; ++set) {
    if (model.has_texcoord(p, set) && (!model.read_texcoord(p, set, out.sets.at(set)) ||
                                       out.sets.at(set).size() != out.positions.size())) {
      return where + " TEXCOORD_" + std::to_string(set);
    }
  }
  for (const std::uint32_t index : out.indices) {
    if (index >= out.positions.size()) {
      return where + " index";
    }
  }
  return std::nullopt;
}

} // namespace

std::string_view stage_import_error_name(StageImportError error) noexcept {
  constexpr std::array<std::string_view, 14> kNames{"None",
                                                    "GlbInvalid",
                                                    "JsonInvalid",
                                                    "RecordInvalid",
                                                    "PrimitiveMismatch",
                                                    "AttributeInvalid",
                                                    "CarriedNormalMissing",
                                                    "VertexRangeTooLarge",
                                                    "ClusterFailed",
                                                    "CubeInvalid",
                                                    "CubeMissing",
                                                    "InstancesMismatch",
                                                    "MeshEncodeFailed",
                                                    "TextureInvalid"};
  const auto index = static_cast<std::size_t>(error);
  return index < kNames.size() ? kNames.at(index) : std::string_view("Unknown");
}

StageImportFailure import_stage_mesh(const StageMeshFiles& files, StageMeshImport& out) {
  out = StageMeshImport{};
  const std::span<const std::byte> glb = files.glb;
  const std::span<const std::byte> sidecar = files.sidecar;
  parsers::GltfModel model;
  if (model.load_static(glb) != parsers::GltfLoad::Ok) {
    return fail(StageImportError::GlbInvalid, model.detail());
  }
  const JsonDocument document(sidecar);
  if (!document.ok()) {
    return fail(StageImportError::JsonInvalid, "sidecar");
  }
  const JsonValue root = document.root();
  if (root.member("schema").as_string() != std::optional<std::string_view>{"stages.mesh/1"}) {
    return fail(StageImportError::RecordInvalid, "schema");
  }
  const JsonValue records = root.member("primitives");
  if (records.array_size() != model.primitive_count() || model.primitive_count() == 0U) {
    return fail(StageImportError::PrimitiveMismatch, "primitives");
  }
  UvChannels uv;
  if (const std::optional<std::string> bad = read_uv_channels(root.member("uv_channels"), uv)) {
    return fail(StageImportError::RecordInvalid, *bad);
  }
  // Contract 1: the stored element the GLB COLOR_0 holds. A mesh whose
  // COLOR_0 holds COLOR2 carries no COLOR2 pair as well.
  const JsonValue colour_source = root.member("colour_0");
  const std::optional<std::string_view> colour_element =
      colour_source.is_null() ? std::optional<std::string_view>{"COLOR0"}
                              : colour_source.member("source").as_string();
  if (!colour_element ||
      (*colour_element != "COLOR0" && *colour_element != "COLOR1" && *colour_element != "COLOR2")) {
    return fail(StageImportError::RecordInvalid, "colour_0.source");
  }
  const bool color2_in_color0 = *colour_element == "COLOR2";
  if (color2_in_color0 && uv.color2_rg) {
    return fail(StageImportError::RecordInvalid, "colour_0.source");
  }
  // Omitted: a mesh whose COLOR_0 holds COLOR1 gets no Color1 from it; no
  // shader reads Color1.
  const StageLayout layout = make_layout(uv, color2_in_color0);
  const std::uint32_t stride = layout.layout.streams[0].stride;

  StageMeshImport built;
  MeshGroupData group;
  group.layout = layout.layout;
  std::vector<std::byte> vertex(stride);
  PrimitiveValues values;
  std::unordered_map<std::string, std::uint32_t> welded;
  for (std::size_t p = 0; p < model.primitive_count(); ++p) {
    const std::string where = "primitive " + std::to_string(p);
    const std::string material = string_of(records.element(p).member("material"));
    if (material.empty()) {
      return fail(StageImportError::RecordInvalid, "primitives." + std::to_string(p) + ".material");
    }
    if (const std::optional<std::string> bad = read_primitive(model, p, values)) {
      return fail(StageImportError::AttributeInvalid, *bad);
    }
    const bool carried_normal = values.normals.empty();
    if (carried_normal) {
      if (!uv.normal_xy || values.sets.at(*uv.normal_xy).empty() ||
          values.sets.at(*uv.normal_z0).empty()) {
        return fail(StageImportError::CarriedNormalMissing, where);
      }
      ++built.carried_normal_primitives;
    }
    for (const std::uint32_t set : uv.stored) {
      if (values.sets.at(set).empty()) {
        return fail(StageImportError::AttributeInvalid, where + " TEXCOORD_" + std::to_string(set));
      }
    }
    for (const std::optional<std::uint32_t>& carried :
         {uv.tangent_xy, uv.tangent_zw, uv.color1_rg, uv.color1_ba, uv.color2_rg, uv.color2_ba}) {
      if (carried && values.sets.at(*carried).empty()) {
        return fail(StageImportError::AttributeInvalid,
                    where + " TEXCOORD_" + std::to_string(*carried));
      }
    }
    // The draw's material: its (id, tangents) pair in first-use order.
    const bool tangents = layout.tangent.has_value();
    std::uint32_t local = 0;
    for (; local < built.materials.size(); ++local) {
      if (built.materials[local] == material && built.material_tangents[local] == tangents) {
        break;
      }
    }
    if (local == built.materials.size()) {
      built.materials.push_back(material);
      built.material_tangents.push_back(tangents);
    }
    const auto record = files.materials.records.find(material);
    if (record == files.materials.records.end()) {
      return fail(StageImportError::RecordInvalid, "primitives." + std::to_string(p) + ".material");
    }
    // Contract 1: a draw whose material has the vertex illumination feature
    // stores a COLOR2 element, and the mesh carries it.
    if (stage_material_features(record->second).vertex_illumination) {
      const JsonValue present = records.element(p).member("elements_present");
      bool stored = false;
      for (std::size_t e = 0; e < present.array_size(); ++e) {
        stored =
            stored || present.element(e).as_string() == std::optional<std::string_view>{"COLOR2"};
      }
      if (!stored || !layout.color2 || (color2_in_color0 && !values.stored_color)) {
        return fail(StageImportError::AttributeInvalid, where + " COLOR2");
      }
    }
    // Contract 1: the primitive's alpha test is its material record's.
    const JsonValue primitive_test = records.element(p).member("alpha_test").member("enabled");
    const std::optional<bool> primitive_enabled =
        primitive_test.is_null() ? std::nullopt : primitive_test.as_bool();
    if ((primitive_test.is_null() != !record->second.alpha_test.has_value()) ||
        (!primitive_test.is_null() &&
         (!primitive_enabled || *primitive_enabled != *record->second.alpha_test))) {
      return fail(StageImportError::RecordInvalid,
                  "primitives." + std::to_string(p) + ".alpha_test");
    }
    // Each GLB vertex encoded once, then welded by its bytes.
    const std::size_t count = values.positions.size();
    std::vector<std::uint32_t> remap(count);
    welded.clear();
    const auto base_vertex = group.vertex_count;
    std::uint32_t unique = 0;
    for (std::size_t v = 0; v < count; ++v) {
      std::fill(vertex.begin(), vertex.end(), std::byte{0});
      const math::Vector3f position = to_engine(kExportBasis, values.positions[v]);
      put(vertex.data() + layout.position,
          std::array<float, 3>{position.x, position.y, position.z});
      math::Vector3f normal{};
      if (carried_normal) {
        const auto& xy = values.sets.at(*uv.normal_xy)[v];
        const auto& z0 = values.sets.at(*uv.normal_z0)[v];
        normal = to_engine(kOriginalBasis, {xy[0], xy[1], z0[0]});
      } else {
        normal = to_engine(kExportBasis, values.normals[v]);
      }
      put(vertex.data() + layout.normal,
          std::array<std::int16_t, 4>{snorm16(normal.x), snorm16(normal.y), snorm16(normal.z), 0});
      if (layout.tangent) {
        const auto& xy = values.sets.at(*uv.tangent_xy)[v];
        const auto& zw = values.sets.at(*uv.tangent_zw)[v];
        const math::Vector3f t = to_engine(kOriginalBasis, {xy[0], xy[1], zw[0]});
        put(vertex.data() + *layout.tangent,
            std::array<std::int16_t, 4>{snorm16(t.x), snorm16(t.y), snorm16(t.z), snorm16(zw[1])});
      }
      for (std::size_t k = 0; k < uv.stored.size(); ++k) {
        const auto& t = values.sets.at(uv.stored[k])[v];
        put(vertex.data() + layout.texcoords[k],
            std::array<std::uint16_t, 2>{half::from_float(t[0]), half::from_float(t[1])});
      }
      // Color0: the GLB COLOR_0 bytes exactly as stored.
      const auto& c = values.colors[v];
      const std::array<std::uint8_t, 4> stored{
          static_cast<std::uint8_t>(c[0]), static_cast<std::uint8_t>(c[1]),
          static_cast<std::uint8_t>(c[2]), static_cast<std::uint8_t>(c[3])};
      put(vertex.data() + layout.color0, stored);
      // Color2 from COLOR_0 when that is the element it holds; zero bytes
      // (no light) for a draw that stores none.
      if (color2_in_color0) {
        put(vertex.data() + *layout.color2,
            values.stored_color ? stored : std::array<std::uint8_t, 4>{});
      }
      for (const CarriedColour& colour :
           {CarriedColour{layout.color1, uv.color1_rg, uv.color1_ba},
            CarriedColour{layout.color2, uv.color2_rg, uv.color2_ba}}) {
        if (colour.offset && colour.rg) {
          const auto& a = values.sets.at(*colour.rg)[v];
          const auto& b = values.sets.at(*colour.ba)[v];
          put(vertex.data() + *colour.offset,
              std::array<std::uint8_t, 4>{unorm8(a[0]), unorm8(a[1]), unorm8(b[0]), unorm8(b[1])});
        }
      }
      std::string key(reinterpret_cast<const char*>(vertex.data()), vertex.size());
      const auto [it, inserted] = welded.emplace(std::move(key), unique);
      if (inserted) {
        group.stream0.insert(group.stream0.end(), vertex.begin(), vertex.end());
        ++unique;
      }
      remap[v] = it->second;
    }
    if (unique > kMaxDrawVertices) {
      return fail(StageImportError::VertexRangeTooLarge,
                  where + " " + std::to_string(unique) + " vertices");
    }
    built.welded_from += static_cast<std::uint32_t>(count);
    g::MeshDrawRecord draw{};
    draw.base_vertex = base_vertex;
    draw.min_index = 0;
    draw.vertex_count = unique;
    draw.first_index = static_cast<std::uint32_t>(group.indices.size());
    draw.index_count = static_cast<std::uint32_t>(values.indices.size());
    draw.material = local;
    draw.bone_map = g::kNoBoneMap;
    draw.visibility = 0;
    // Each triangle's second and third corners swapped (contract 1,
    // "Winding").
    for (std::size_t t = 0; t + 2U < values.indices.size(); t += 3U) {
      group.indices.push_back(static_cast<std::uint16_t>(remap[values.indices[t]]));
      group.indices.push_back(static_cast<std::uint16_t>(remap[values.indices[t + 2U]]));
      group.indices.push_back(static_cast<std::uint16_t>(remap[values.indices[t + 1U]]));
    }
    group.vertex_count += unique;
    built.mesh.draws.push_back(draw);
  }
  group.first_draw = 0;
  group.draw_count = static_cast<std::uint32_t>(built.mesh.draws.size());
  built.mesh.material_count = static_cast<std::uint32_t>(built.materials.size());
  // Bounds: the positions' box, its centre and the largest distance from it.
  std::array<float, 3> lo{std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                          std::numeric_limits<float>::max()};
  std::array<float, 3> hi{-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
                          -std::numeric_limits<float>::max()};
  for (std::uint32_t v = 0; v < group.vertex_count; ++v) {
    std::array<float, 3> p{};
    std::memcpy(p.data(), group.stream0.data() + (std::size_t{v} * stride) + layout.position, 12);
    for (std::size_t i = 0; i < 3U; ++i) {
      lo.at(i) = std::min(lo.at(i), p.at(i));
      hi.at(i) = std::max(hi.at(i), p.at(i));
    }
  }
  built.mesh.bounds_min = lo;
  built.mesh.bounds_max = hi;
  for (std::size_t i = 0; i < 3U; ++i) {
    built.mesh.center.at(i) =
        static_cast<float>((static_cast<double>(lo.at(i)) + static_cast<double>(hi.at(i))) / 2.0);
  }
  double radius = 0.0;
  for (std::uint32_t v = 0; v < group.vertex_count; ++v) {
    std::array<float, 3> p{};
    std::memcpy(p.data(), group.stream0.data() + (std::size_t{v} * stride) + layout.position, 12);
    double d2 = 0.0;
    for (std::size_t i = 0; i < 3U; ++i) {
      const double d = static_cast<double>(p.at(i)) - static_cast<double>(built.mesh.center.at(i));
      d2 += d * d;
    }
    radius = std::max(radius, std::sqrt(d2));
  }
  built.mesh.radius = static_cast<float>(radius);
  built.mesh.groups.push_back(std::move(group));
  if (const ClusterFailure clustered = build_clusters(built.mesh); !clustered.ok()) {
    return fail(StageImportError::ClusterFailed, "draw " + std::to_string(clustered.draw));
  }
  out = std::move(built);
  return {};
}

// The feature bits of the selector's first word, the export's
// materials.<id>.selector[0].
// Source: recovered original research, b8ec8c2,
// src/engine/render/materials/world_material.cpp:77-79,115-116
// (vertex colour 0x20 and vertex illumination 0x800 of the effective flags).
StageMaterialFeatures stage_material_features(const StageMaterialRecord& record) noexcept {
  constexpr std::uint32_t kVertexColor = 0x20U;
  constexpr std::uint32_t kVertexIllumination = 0x800U;
  const std::uint32_t flags = record.selector.empty() ? 0U : record.selector.front();
  return StageMaterialFeatures{.vertex_color = (flags & kVertexColor) != 0U,
                               .vertex_illumination = (flags & kVertexIllumination) != 0U};
}

std::string selector_key(const std::array<std::uint32_t, 2>& selector, std::uint32_t fog_mode) {
  constexpr std::array<std::uint32_t, 3> kFogBits{0U, 0x800000U, 0x1000000U};
  constexpr std::string_view kDigits = "0123456789abcdef";
  const std::uint32_t effective = std::get<0>(selector) | kFogBits.at(fog_mode);
  const std::uint32_t second = std::get<1>(selector);
  std::string text;
  // "%08x" of the effective first word.
  for (std::uint32_t d = 8; d > 0U; --d) {
    text += kDigits[(effective >> ((d - 1U) * 4U)) & 0xFU];
  }
  // "%x" of the second word's low byte.
  const std::uint32_t low = second & 0xFFU;
  if (low > 0xFU) {
    text += kDigits[low >> 4U];
  }
  text += kDigits[low & 0xFU];
  // "%02x" of its second byte.
  text += kDigits[(second >> 12U) & 0xFU];
  text += kDigits[(second >> 8U) & 0xFU];
  return text;
}

StageImportFailure read_stage_materials(std::span<const std::byte> json, StageMaterials& out) {
  out = StageMaterials{};
  const JsonDocument document(json);
  if (!document.ok()) {
    return fail(StageImportError::JsonInvalid, "materials");
  }
  const JsonValue root = document.root();
  if (root.member("schema").as_string() != std::optional<std::string_view>{"stages.materials/1"}) {
    return fail(StageImportError::RecordInvalid, "schema");
  }
  StageMaterials built;
  std::string bad;
  root.member("textures").for_each_member([&](std::string_view id, const JsonValue& v) {
    const std::string file = string_of(v.member("file"));
    if (file.empty() && bad.empty()) {
      bad = "textures." + std::string(id) + ".file";
    }
    built.textures.emplace(std::string(id), file);
  });
  root.member("cubes").for_each_member([&](std::string_view id, const JsonValue& v) {
    const std::string dir = string_of(v.member("dir"));
    if (dir.empty() && bad.empty()) {
      bad = "cubes." + std::string(id) + ".dir";
    }
    built.cubes.emplace(std::string(id), dir);
  });
  root.member("materials").for_each_member([&](std::string_view id, const JsonValue& v) {
    if (!bad.empty()) {
      return;
    }
    const std::string where = "materials." + std::string(id);
    StageMaterialRecord record;
    const std::optional<std::string_view> parent = v.member("parent").as_string();
    if (parent == std::optional<std::string_view>{"lit"}) {
      record.parent = StageMaterialParent::Lit;
    } else if (parent == std::optional<std::string_view>{"constant"}) {
      record.parent = StageMaterialParent::Constant;
    } else if (parent == std::optional<std::string_view>{"sky"}) {
      record.parent = StageMaterialParent::Sky;
    } else {
      bad = where + ".parent";
      return;
    }
    const JsonValue constants = v.member("constants");
    for (std::size_t k = 0; k < kMaterialConstantCount; ++k) {
      const std::optional<std::array<float, 4>> value =
          four_floats(constants.member(kMaterialConstantNames.at(k)).member("value"));
      if (!value) {
        bad = where + ".constants." + std::string(kMaterialConstantNames.at(k));
        return;
      }
      record.constants.at(k) = *value;
    }
    v.member("textures").for_each_member([&](std::string_view semantic, const JsonValue& t) {
      const std::string texture = string_of(t.member("texture"));
      const std::array<std::pair<std::string_view, std::string*>, 7> slots{{
          {"BTX0", &record.base_color},
          {"BTX1", &record.base_color_1},
          {"NMAP", &record.normal},
          {"AMOC", &record.occlusion_reflectance},
          {"LENV", &record.environment},
          {"BLDT", &record.blend_detail},
          {"LUMX", &record.luminance},
      }};
      bool known = false;
      for (const auto& [name, slot] : slots) {
        if (semantic == name) {
          *slot = texture;
          known = !texture.empty();
        }
      }
      if (!known && bad.empty()) {
        bad = where + ".textures." + std::string(semantic);
      }
    });
    const JsonValue states = v.member("render_states");
    for (std::size_t s = 0; s < states.array_size(); ++s) {
      if (states.element(s).member("state").as_string() ==
          std::optional<std::string_view>{"BTNO"}) {
        record.blended = true;
      } else if (bad.empty()) {
        bad = where + ".render_states." + std::to_string(s);
      }
    }
    // Contract 2: the record's alpha test.
    const JsonValue alpha_test = v.member("alpha_test");
    const JsonValue enabled = alpha_test.member("enabled");
    if (enabled.as_bool() == std::optional<bool>{true}) {
      const std::optional<std::uint64_t> reference = alpha_test.member("reference").as_uint();
      if (alpha_test.member("function").as_string() !=
              std::optional<std::string_view>{"GREATER_EQUAL"} ||
          !reference || *reference > 255U || record.blended) {
        bad = where + ".alpha_test";
        return;
      }
      record.alpha_test = true;
      record.alpha_reference = static_cast<std::uint32_t>(*reference);
    } else if (enabled.as_bool() == std::optional<bool>{false}) {
      record.alpha_test = false;
    } else if (enabled.is_null()) {
      record.alpha_test = std::nullopt;
    } else {
      bad = where + ".alpha_test";
      return;
    }
    const JsonValue selector = v.member("selector");
    for (std::size_t s = 0; s < selector.array_size(); ++s) {
      const std::string word = string_of(selector.element(s));
      std::uint32_t value = 0;
      if (word.size() != 10U || !word.starts_with("0x")) {
        bad = where + ".selector";
        return;
      }
      for (std::size_t c = 2; c < word.size(); ++c) {
        const char ch = word[c];
        const int digit = ch >= '0' && ch <= '9'   ? ch - '0'
                          : ch >= 'a' && ch <= 'f' ? ch - 'a' + 10
                                                   : -1;
        if (digit < 0) {
          bad = where + ".selector";
          return;
        }
        value = (value << 4U) | static_cast<std::uint32_t>(digit);
      }
      record.selector.push_back(value);
    }
    // Contract 2c: the drawn variant's key is the selector's own and the
    // embedded registry holds it.
    const JsonValue resolution = v.member("selector_resolution");
    const JsonValue drawn = resolution.member("disabled_variants").member(kDrawnSelectorVariant);
    const std::optional<std::uint64_t> fog = resolution.member("fog_mode").as_uint();
    const std::optional<std::string_view> key = drawn.member("key").as_string();
    if (record.selector.size() != 2U || !fog || *fog > 2U || !key) {
      bad = where + ".selector_resolution";
      return;
    }
    if (drawn.member("in_embedded_registry").as_bool() != std::optional<bool>{true} ||
        *key != selector_key({record.selector[0], record.selector[1]},
                             static_cast<std::uint32_t>(*fog))) {
      bad = where + ".selector_resolution " + std::string(kDrawnSelectorVariant) + " key " +
            std::string(*key);
      return;
    }
    for (const auto& [texture, role] :
         {std::pair<const std::string*, StageTextureRole>{&record.base_color,
                                                          StageTextureRole::Color},
          {&record.base_color_1, StageTextureRole::Color},
          {&record.normal, StageTextureRole::Normal},
          {&record.occlusion_reflectance, StageTextureRole::Packed}}) {
      if (!texture->empty()) {
        built.roles[*texture].insert(role);
      }
    }
    built.records.emplace(std::string(id), std::move(record));
  });
  if (!bad.empty()) {
    return fail(StageImportError::RecordInvalid, bad);
  }
  out = std::move(built);
  return {};
}

std::string stage_texture_id(const StageMaterials& materials, const std::string& texture,
                             StageTextureRole role) {
  const auto found = materials.roles.find(texture);
  if (found == materials.roles.end() || found->second.empty() || *found->second.begin() == role) {
    return texture;
  }
  constexpr std::array<std::string_view, 3> kSuffixes{".color", ".normal", ".packed"};
  return texture + std::string(kSuffixes.at(static_cast<std::size_t>(role)));
}

StageMaterialMapping map_stage_material(const StageMaterialRecord& record,
                                        const StageMaterials& materials, bool tangents) {
  StageMaterialMapping result;
  for (const std::string* texture :
       {&record.base_color, &record.base_color_1, &record.normal, &record.occlusion_reflectance}) {
    if (!texture->empty() && !materials.textures.contains(*texture)) {
      result.failure = fail(StageImportError::RecordInvalid, "texture " + *texture);
      return result;
    }
  }
  if (!record.environment.empty() && !materials.cubes.contains(record.environment)) {
    result.failure = fail(StageImportError::CubeMissing, "LENV " + record.environment);
    return result;
  }
  const auto texture_id = [&](const std::string& texture, StageTextureRole role) {
    return texture.empty() ? std::string() : stage_texture_id(materials, texture, role);
  };
  ExportedMaterial material;
  material.constants = record.constants;
  material.base_color = texture_id(record.base_color, StageTextureRole::Color);
  material.base_color_1 = texture_id(record.base_color_1, StageTextureRole::Color);
  material.occlusion_reflectance =
      texture_id(record.occlusion_reflectance, StageTextureRole::Packed);
  material.normal = tangents ? texture_id(record.normal, StageTextureRole::Normal) : std::string();
  material.environment = record.environment;
  // Contract 3: the vertex colour feature is the selector's, whatever the
  // record's blend or alpha test.
  const StageMaterialFeatures features = stage_material_features(record);
  material.vertex_color = features.vertex_color;
  // Contract 3: the vertex illumination feature is the precomputed diffuse
  // light its draws carry in Color2 (contract 1).
  material.vertex_light = features.vertex_illumination;
  material.alpha = record.blended                                   ? ExportedAlphaMode::Blend
                   : record.alpha_test == std::optional<bool>{true} ? ExportedAlphaMode::Cutout
                                                                    : ExportedAlphaMode::Opaque;
  // Contract 3: the test's 8-bit reference as a share of 255.
  material.alpha_reference = record.alpha_reference;
  material.alpha_of = 255U;
  result.mapping = map_material(material);
  if (!result.mapping.ok()) {
    return result;
  }
  // A record with no highlight (SPCC n or k not above 0) reflects nothing:
  // its reflectance curve is written as zero at both ends, right after the
  // roughness, where a highlight's curve stands (material_mapping.hpp).
  constexpr std::size_t kSpcc = 7;
  static_assert(kMaterialConstantNames[kSpcc] == "SPCC");
  if (!(record.constants[kSpcc][0] > 0.0F && record.constants[kSpcc][1] > 0.0F)) {
    std::vector<NamedScalar>& scalars = result.mapping.asset.scalars;
    const auto roughness = std::find_if(scalars.begin(), scalars.end(), [](const NamedScalar& v) {
      return v.name == bw::materials::kRoughness;
    });
    if (roughness != scalars.end()) {
      scalars.insert(std::next(roughness),
                     {NamedScalar{std::string(bw::materials::kReflectance), 0.0F},
                      NamedScalar{std::string(bw::materials::kGrazingReflectance), 0.0F}});
    }
  }
  std::vector<UnmappedField>& unmapped = result.mapping.unmapped;
  constexpr std::array<std::string_view, 3> kParents{"lit", "constant", "sky"};
  unmapped.push_back({"parent", std::string(kParents.at(static_cast<std::size_t>(record.parent)))});
  for (std::size_t k = 0; k < record.selector.size(); ++k) {
    constexpr std::string_view kDigits = "0123456789abcdef";
    std::string text = "0x";
    for (int shift = 28; shift >= 0; shift -= 4) {
      text += kDigits[(record.selector[k] >> static_cast<std::uint32_t>(shift)) & 0xFU];
    }
    unmapped.push_back({"selector." + std::to_string(k), text});
  }
  for (const auto& [name, value] :
       {std::pair<std::string_view, const std::string*>{"BLDT", &record.blend_detail},
        {"LUMX", &record.luminance}}) {
    if (!value->empty()) {
      unmapped.push_back({std::string(name), *value});
    }
  }
  if (!tangents && !record.normal.empty()) {
    unmapped.push_back({"normal_map_dropped", record.normal});
  }
  return result;
}

StageImportFailure import_stage_hdr_texture(std::span<const std::byte> dds, TextureAssetData& out) {
  out = TextureAssetData{};
  constexpr std::size_t kHeader = 4U + 124U + 20U;
  const auto u32_at = [&dds](std::size_t at) {
    std::uint32_t v = 0;
    std::memcpy(&v, dds.data() + at, 4);
    return v;
  };
  if (dds.size() < kHeader || u32_at(0) != 0x20534444U || u32_at(4) != 124U ||
      u32_at(84) != 0x30315844U) {
    return fail(StageImportError::TextureInvalid, "header");
  }
  const std::uint32_t height = u32_at(12);
  const std::uint32_t width = u32_at(16);
  constexpr std::uint32_t kDxgiR16G16B16A16Float = 10;
  constexpr std::uint32_t kDimensionTexture2D = 3;
  if (u32_at(128) != kDxgiR16G16B16A16Float || u32_at(132) != kDimensionTexture2D ||
      u32_at(140) != 1U || width == 0U || height == 0U || width > rendering::kMaxTextureExtent ||
      height > rendering::kMaxTextureExtent) {
    return fail(StageImportError::TextureInvalid, "format");
  }
  const std::size_t level0 = std::size_t{width} * height * 8U;
  if (dds.size() < kHeader + level0) {
    return fail(StageImportError::TextureInvalid, "size");
  }
  WorkingImage base;
  base.width = width;
  base.height = height;
  base.texels.resize(std::size_t{width} * height * 4U);
  for (std::size_t i = 0; i < base.texels.size(); ++i) {
    std::uint16_t h = 0;
    std::memcpy(&h, dds.data() + kHeader + (i * 2U), 2);
    base.texels[i] = half::to_float(h);
  }
  const std::vector<WorkingImage> chain = working_mips(std::move(base));
  TextureAssetData built;
  built.width = width;
  built.height = height;
  built.faces = 1;
  built.format = rendering::TextureFormat::R16G16B16A16Float;
  built.dimension = rendering::TextureAssetDimension::Texture2D;
  built.mip_levels = static_cast<std::uint32_t>(chain.size());
  const rhi::Format format = rendering::to_rhi_format(built.format);
  for (const WorkingImage& level : chain) {
    SubresourceData sub;
    sub.row_pitch = rhi::row_bytes(format, level.width);
    sub.bytes = half_texels(level);
    built.subresources.push_back(std::move(sub));
  }
  // Level 0 is the file's halves bit for bit.
  if (std::memcmp(built.subresources[0].bytes.data(), dds.data() + kHeader, level0) != 0) {
    return fail(StageImportError::TextureInvalid, "level 0 does not round-trip");
  }
  out = std::move(built);
  return {};
}

namespace {

// The standard cube convention: the direction through the centre of
// texel (column, row) of a face of edge `edge`, and the face, column and
// row a direction selects.
struct CubeTexel {
  std::uint32_t face{};
  std::uint32_t column{};
  std::uint32_t row{};
};

std::array<double, 3> texel_direction(const CubeTexel& texel, std::uint32_t edge) {
  const double sc = ((2.0 * (texel.column + 0.5)) / edge) - 1.0;
  const double tc = ((2.0 * (texel.row + 0.5)) / edge) - 1.0;
  switch (texel.face) {
  case 0:
    return {1.0, -tc, -sc};
  case 1:
    return {-1.0, -tc, sc};
  case 2:
    return {sc, 1.0, tc};
  case 3:
    return {sc, -1.0, -tc};
  case 4:
    return {sc, -tc, 1.0};
  default:
    return {-sc, -tc, -1.0};
  }
}

CubeTexel select_texel(const std::array<double, 3>& d, std::uint32_t edge) {
  const std::array<double, 3> a{std::abs(d[0]), std::abs(d[1]), std::abs(d[2])};
  std::uint32_t face = 0;
  double sc = 0.0;
  double tc = 0.0;
  double ma = 0.0;
  if (a[0] >= a[1] && a[0] >= a[2]) {
    ma = a[0];
    face = d[0] > 0.0 ? 0U : 1U;
    sc = d[0] > 0.0 ? -d[2] : d[2];
    tc = -d[1];
  } else if (a[1] >= a[2]) {
    ma = a[1];
    face = d[1] > 0.0 ? 2U : 3U;
    sc = d[0];
    tc = d[1] > 0.0 ? d[2] : -d[2];
  } else {
    ma = a[2];
    face = d[2] > 0.0 ? 4U : 5U;
    sc = d[2] > 0.0 ? d[0] : -d[0];
    tc = -d[1];
  }
  const auto index = [edge](double c) {
    const double u = ((c + 1.0) / 2.0) * edge;
    return static_cast<std::uint32_t>(std::clamp(std::floor(u), 0.0, edge - 1.0));
  };
  return {face, index(sc / ma), index(tc / ma)};
}

} // namespace

StageImportFailure import_stage_cube(const std::array<std::span<const std::byte>, 6>& faces,
                                     std::uint32_t edge, TextureAssetData& out) {
  out = TextureAssetData{};
  constexpr std::uint32_t kTexelBytes = 8;
  if (edge == 0U || (edge & (edge - 1U)) != 0U || edge > rendering::kMaxTextureExtent) {
    return fail(StageImportError::CubeInvalid, "edge");
  }
  for (std::size_t f = 0; f < faces.size(); ++f) {
    if (faces.at(f).size() != std::size_t{edge} * edge * kTexelBytes) {
      return fail(StageImportError::CubeInvalid, "face " + std::to_string(f));
    }
  }
  TextureAssetData built;
  built.width = edge;
  built.height = edge;
  built.faces = 6;
  built.format = rendering::TextureFormat::R16G16B16A16Float;
  built.dimension = rendering::TextureAssetDimension::Cube;
  built.flags = 0U;
  built.mip_levels = rendering::full_mip_count({edge, edge});
  const rhi::Format format = rendering::to_rhi_format(built.format);
  for (std::uint32_t face = 0; face < 6U; ++face) {
    // Level 0: each engine texel copies the export texel of the same
    // direction.
    std::vector<std::byte> level(std::size_t{edge} * edge * kTexelBytes);
    for (std::uint32_t row = 0; row < edge; ++row) {
      for (std::uint32_t column = 0; column < edge; ++column) {
        const std::array<double, 3> engine = texel_direction({face, column, row}, edge);
        std::array<double, 3> exported{};
        for (std::size_t i = 0; i < 3U; ++i) {
          exported.at(kExportBasis.from.at(i)) = kExportBasis.sign.at(i) * engine.at(i);
        }
        const CubeTexel from = select_texel(exported, edge);
        std::memcpy(level.data() + ((std::size_t{row} * edge + column) * kTexelBytes),
                    faces.at(from.face).data() +
                        ((std::size_t{from.row} * edge + from.column) * kTexelBytes),
                    kTexelBytes);
      }
    }
    std::uint32_t size = edge;
    for (std::uint32_t mip = 0; mip < built.mip_levels; ++mip) {
      SubresourceData sub;
      sub.row_pitch = rhi::row_bytes(format, size);
      sub.bytes = level;
      built.subresources.push_back(std::move(sub));
      if (size == 1U) {
        break;
      }
      const std::uint32_t half_size = size / 2U;
      std::vector<std::byte> next(std::size_t{half_size} * half_size * kTexelBytes);
      for (std::uint32_t row = 0; row < half_size; ++row) {
        for (std::uint32_t column = 0; column < half_size; ++column) {
          for (std::uint32_t c = 0; c < 4U; ++c) {
            float sum = 0.0F;
            for (std::uint32_t dy = 0; dy < 2U; ++dy) {
              for (std::uint32_t dx = 0; dx < 2U; ++dx) {
                std::uint16_t h = 0;
                const std::size_t texel =
                    (std::size_t{(row * 2U) + dy} * size) + (std::size_t{column} * 2U) + dx;
                std::memcpy(&h, level.data() + (texel * kTexelBytes) + (std::size_t{c} * 2U), 2);
                sum += half::to_float(h);
              }
            }
            const std::uint16_t mean = half::from_float(sum / 4.0F);
            const std::size_t texel = (std::size_t{row} * half_size) + column;
            std::memcpy(next.data() + (texel * kTexelBytes) + (std::size_t{c} * 2U), &mean, 2);
          }
        }
      }
      level = std::move(next);
      size = half_size;
    }
  }
  out = std::move(built);
  return {};
}

namespace {

// The column-vector matrix of a glTF node's translation, rotation and
// scale, in double, as the engine's row-vector transform after
// kExportBasis.
std::array<float, content::kStageTransformFloats>
engine_transform(const parsers::NodeTransform& node) {
  const double x = node.rotation[0];
  const double y = node.rotation[1];
  const double z = node.rotation[2];
  const double w = node.rotation[3];
  // Column-vector rotation matrix of the unit quaternion (x, y, z, w).
  const std::array<std::array<double, 3>, 3> r{{
      {1.0 - (2.0 * (y * y + z * z)), 2.0 * (x * y - z * w), 2.0 * (x * z + y * w)},
      {2.0 * (x * y + z * w), 1.0 - (2.0 * (x * x + z * z)), 2.0 * (y * z - x * w)},
      {2.0 * (x * z - y * w), 2.0 * (y * z + x * w), 1.0 - (2.0 * (x * x + y * y))},
  }};
  // Column-vector M = R S; the row-vector form is its transpose, with the
  // translation as row 3.
  std::array<std::array<double, 3>, 4> row{};
  for (std::size_t i = 0; i < 3U; ++i) {
    for (std::size_t j = 0; j < 3U; ++j) {
      row.at(i).at(j) = r.at(j).at(i) * static_cast<double>(node.scale.at(i));
    }
    row.at(3).at(i) = node.translation.at(i);
  }
  std::array<float, content::kStageTransformFloats> out{};
  const math::AxisBasis& b = kExportBasis;
  for (std::size_t i = 0; i < 3U; ++i) {
    for (std::size_t j = 0; j < 3U; ++j) {
      out.at((i * 3U) + j) =
          static_cast<float>(b.sign.at(i) * b.sign.at(j) * row.at(b.from.at(i)).at(b.from.at(j)));
    }
    out.at(9U + i) = static_cast<float>(b.sign.at(i) * row.at(3).at(b.from.at(i)));
  }
  return out;
}

// The sky's rotation about the original's up axis by `yaw` degrees
// (D3DXMatrixRotationY: x' = x cos + z sin... in its row-vector form) and
// its height along that axis, as the engine's row-vector transform after
// kOriginalBasis.
struct SkyPlacement {
  double yaw_degrees{};
  double height{};
};

std::array<float, content::kStageTransformFloats> sky_transform(const SkyPlacement& placement) {
  constexpr double kPi = 3.14159265358979323846;
  const double a = placement.yaw_degrees * kPi / 180.0;
  const double height = placement.height;
  const double c = std::cos(a);
  const double s = std::sin(a);
  // D3DXMatrixRotationY, row-vector: rows (c, 0, -s), (0, 1, 0), (s, 0, c);
  // the translation row (0, height, 0).
  const std::array<std::array<double, 3>, 4> row{{
      {c, 0.0, -s},
      {0.0, 1.0, 0.0},
      {s, 0.0, c},
      {0.0, height, 0.0},
  }};
  std::array<float, content::kStageTransformFloats> out{};
  const math::AxisBasis& b = kOriginalBasis;
  for (std::size_t i = 0; i < 3U; ++i) {
    for (std::size_t j = 0; j < 3U; ++j) {
      out.at((i * 3U) + j) =
          static_cast<float>(b.sign.at(i) * b.sign.at(j) * row.at(b.from.at(i)).at(b.from.at(j)));
    }
    out.at(9U + i) = static_cast<float>(b.sign.at(i) * row.at(3).at(b.from.at(i)));
  }
  return out;
}

std::optional<content::StageInstanceKind> instance_kind(std::string_view kind) {
  if (kind == "terrain") {
    return content::StageInstanceKind::Terrain;
  }
  if (kind == "part") {
    return content::StageInstanceKind::Part;
  }
  if (kind == "blend") {
    return content::StageInstanceKind::Blend;
  }
  if (kind == "baked") {
    return content::StageInstanceKind::Baked;
  }
  return std::nullopt;
}

// Contract 5g: each published hit definition of one resident model, in hit
// order: chit and ehit appended to the package's resident collisions with
// their sources, phit counted. The failing field, or empty.
std::string read_resident_hits(const JsonValue& model, const std::string& where,
                               StagePackageData& package, StagePackageRead& result) {
  const JsonValue hits = model.member("hit");
  if (!hits.is_array()) {
    return where + ".hit";
  }
  for (std::size_t h = 0; h < hits.array_size(); ++h) {
    const JsonValue hit = hits.element(h);
    if (hit.member("published").is_null()) {
      continue; // The model publishes no definition of this kind.
    }
    std::string at = where + ".hit." + std::to_string(h);
    const std::optional<std::string_view> published = hit.member("published").as_string();
    const std::optional<std::string_view> kind = hit.member("kind").as_string();
    if (!published || !kind) {
      return at;
    }
    const content::AssetIdResult id = content::asset_id_from_qualified_name(*published);
    if (!id.ok()) {
      at += ".published";
      return at;
    }
    if (*kind == "phit") {
      result.unconverted_hits.emplace_back(id.id.view());
      continue;
    }
    const std::string container = string_of(hit.member("container"));
    const std::string record = string_of(hit.member("payload_record"));
    if ((*kind != "chit" && *kind != "ehit") || container.empty() || record.empty()) {
      return at;
    }
    package.resident_collisions.emplace_back(id.id.view());
    result.resident_hits.push_back({container, record, *kind == "chit"});
  }
  return {};
}

// Contract 5a: a track's keys, frames and values.
struct TrackKeys {
  std::vector<float> times{};
  std::vector<float> values{};
};

// A track linear between its keys and holding its end values outside them,
// at `t`.
float linear_at(const TrackKeys& track, float t) noexcept {
  const auto after = std::upper_bound(track.times.begin(), track.times.end(), t);
  if (after == track.times.begin()) {
    return track.values.front();
  }
  if (after == track.times.end()) {
    return track.values.back();
  }
  const auto k = static_cast<std::size_t>(after - track.times.begin());
  const float t0 = track.times[k - 1U];
  const float t1 = track.times[k];
  const float f = (t - t0) / (t1 - t0);
  return track.values[k - 1U] + ((track.values[k] - track.values[k - 1U]) * f);
}

// Contract 5a: the tracks summed in order at the union of their key times.
TrackKeys sum_tracks(std::span<const TrackKeys> tracks) {
  TrackKeys sum;
  for (const TrackKeys& track : tracks) {
    sum.times.insert(sum.times.end(), track.times.begin(), track.times.end());
  }
  std::sort(sum.times.begin(), sum.times.end());
  sum.times.erase(std::unique(sum.times.begin(), sum.times.end()), sum.times.end());
  sum.values.assign(sum.times.size(), 0.0F);
  for (const TrackKeys& track : tracks) {
    for (std::size_t k = 0; k < sum.times.size(); ++k) {
      sum.values[k] += linear_at(track, sum.times[k]);
    }
  }
  return sum;
}

// Contract 5h: a D3DX row-vector rotation about one axis, angle in radians.
using Rotation3 = std::array<std::array<double, 3>, 3>;
Rotation3 d3dx_rotation(std::size_t axis, double angle) {
  const double c = std::cos(angle);
  const double s = std::sin(angle);
  if (axis == 0) {
    return {{{1.0, 0.0, 0.0}, {0.0, c, s}, {0.0, -s, c}}};
  }
  if (axis == 1) {
    return {{{c, 0.0, -s}, {0.0, 1.0, 0.0}, {s, 0.0, c}}};
  }
  return {{{c, s, 0.0}, {-s, c, 0.0}, {0.0, 0.0, 1.0}}};
}

Rotation3 multiply(const Rotation3& a, const Rotation3& b) {
  Rotation3 out{};
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < 3; ++c) {
      out.at(r).at(c) = (a.at(r).at(0) * b.at(0).at(c)) + (a.at(r).at(1) * b.at(1).at(c)) +
                        (a.at(r).at(2) * b.at(2).at(c));
    }
  }
  return out;
}

// Contract 5h: a channel value of a FLAN block by channel index.
std::optional<float> channel_value(const JsonValue& block, std::size_t channel) {
  const JsonValue values = block.member("values");
  if (channel >= values.array_size() || values.element(channel).member("channel").as_uint() !=
                                            std::optional<std::uint64_t>{channel}) {
    return std::nullopt;
  }
  const std::optional<double> v = values.element(channel).member("value").as_number();
  return v ? std::optional<float>{static_cast<float>(*v)} : std::nullopt;
}

// Contract 5h: the environment set of one FLAN block; the failing field
// when a value is missing.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::optional<std::string> environment_of(const JsonValue& block, const JsonValue& cstm_fields,
                                          content::StageEnvironmentRecord& out) {
  std::array<float, 186> v{};
  for (std::size_t c = 0; c < v.size(); ++c) {
    const std::optional<float> value = channel_value(block, c);
    if (!value) {
      return "values." + std::to_string(c);
    }
    v.at(c) = *value;
  }
  std::optional<float> distance_end;
  for (std::size_t f = 0; f < cstm_fields.array_size(); ++f) {
    if (cstm_fields.element(f).member("offset").as_uint() == std::optional<std::uint64_t>{44U}) {
      const std::optional<double> end = cstm_fields.element(f).member("value").as_number();
      distance_end = end ? std::optional<float>{static_cast<float>(*end)} : std::nullopt;
    }
  }
  const std::optional<std::array<float, 3>> vector =
      three_floats(block.member("light_vector").member("export"));
  if (!vector || !distance_end) {
    return !vector ? std::string("light_vector.export") : std::string("cstm offset 44");
  }
  constexpr double kPi = 3.14159265358979323846;
  // The authored vector plus 0.001 on z, normalised and negated: the
  // direction the light travels, in the export basis.
  const std::array<double, 3> raised{(*vector)[0], (*vector)[1],
                                     static_cast<double>((*vector)[2]) + 0.001};
  const double length =
      std::sqrt((raised[0] * raised[0]) + (raised[1] * raised[1]) + (raised[2] * raised[2]));
  if (!(length > 0.0)) {
    return std::string("light_vector.export");
  }
  const math::Vector3f travel = to_engine(kExportBasis, {static_cast<float>(-raised[0] / length),
                                                         static_cast<float>(-raised[1] / length),
                                                         static_cast<float>(-raised[2] / length)});
  content::StageEnvironmentRecord e{};
  e.light_direction = {travel.x, travel.y, travel.z};
  e.camera_far = v[149];
  // The whole-scene filter scales every light the scene holds before the
  // exposure meter reads it: the light, the sky, the fog and the content
  // unit.
  for (std::size_t i = 0; i < 3; ++i) {
    const float filter = v[147] == 2.0F ? std::max(v.at(14 + i), 0.0F) : 1.0F;
    e.light_illuminance.at(i) = static_cast<float>(kPi * v.at(90 + i)) * filter;
    e.sky_luminance.at(i) = v.at(54 + i) * filter;
    e.fog_inscattering.at(i) = v.at(51 + i) * filter;
    e.content_luminance.at(i) = filter;
  }
  e.fog_density = v[31] > 0.5F ? v[33] : 0.0F;
  e.fog_start_distance = std::max(v[32], 0.0F);
  e.fog_cutoff_distance = *distance_end > e.fog_start_distance ? *distance_end : 0.0F;
  e.fog_max_opacity = 1.0F;
  // The exposure key against the meter's middle grey, and each luminance
  // limit as the EV100 whose range end is that average luminance
  // (exposure.hpp, average_luminance_at_ev100: middle grey times the
  // calibration times 2^ev).
  if (!(v[1] > 0.0F) || !(v[5] > 0.0F) || !(v[6] > 0.0F)) {
    return std::string("tone exposure key or luminance limits not above 0");
  }
  constexpr double kGreyAtEv0 =
      double{postprocess::kMiddleGrey} * double{postprocess::kExposureCalibration};
  e.exposure_compensation = static_cast<float>(std::log2(v[1] / postprocess::kMiddleGrey));
  e.exposure_min_ev100 = static_cast<float>(std::log2(v[5] / kGreyAtEv0));
  e.exposure_max_ev100 = static_cast<float>(std::log2(v[6] / kGreyAtEv0));
  // The output gamma against the display's decode.
  constexpr float kDisplayGamma = 2.2F;
  e.colour_gamma = v[2] / kDisplayGamma;
  e.bloom_intensity = v[7] > 0.5F ? postprocess::default_grade().bloom_intensity : 0.0F;
  out = e;
  return std::nullopt;
}

} // namespace

StagePackageRead read_stage_package(const StagePackageFiles& files,
                                    const StageMaterials& materials) {
  StagePackageRead result;
  const std::span<const std::byte> sidecar = files.sidecar;
  const std::span<const std::byte> instances_glb = files.instances;
  const auto invalid = [&](std::string where) {
    result = StagePackageRead{};
    result.failure = fail(StageImportError::RecordInvalid, std::move(where));
    return result;
  };
  const JsonDocument document(sidecar);
  if (!document.ok()) {
    result.failure = fail(StageImportError::JsonInvalid, "stage");
    return result;
  }
  const JsonValue root = document.root();
  if (root.member("schema").as_string() != std::optional<std::string_view>{"stages.stage/1"}) {
    return invalid("schema");
  }
  const std::string stage_namespace = string_of(root.member("namespace"));
  if (stage_namespace.empty()) {
    return invalid("namespace");
  }
  parsers::GltfModel glb;
  if (glb.load(instances_glb, false) != parsers::GltfLoad::Ok) {
    result.failure = fail(StageImportError::GlbInvalid, glb.detail());
    return result;
  }
  const std::vector<parsers::GltfModel::SceneNode> nodes = glb.scene_nodes();
  const JsonValue records = root.member("instances").member("nodes");
  if (records.array_size() != nodes.size()) {
    result.failure = fail(StageImportError::InstancesMismatch, "instances.nodes");
    return result;
  }
  StagePackageData& package = result.package;
  const auto mesh_index = [&package](const std::string& id) {
    const auto found = std::find(package.meshes.begin(), package.meshes.end(), id);
    if (found != package.meshes.end()) {
      return static_cast<std::uint32_t>(found - package.meshes.begin());
    }
    package.meshes.push_back(id);
    return static_cast<std::uint32_t>(package.meshes.size() - 1U);
  };
  for (std::size_t n = 0; n < nodes.size(); ++n) {
    const JsonValue record = records.element(n);
    const std::string where = "instances.nodes." + std::to_string(n);
    if (string_of(record.member("node")) != nodes[n].name || nodes[n].parent.has_value() ||
        nodes[n].matrix || nodes[n].content) {
      result = StagePackageRead{};
      result.failure = fail(StageImportError::InstancesMismatch, where);
      return result;
    }
    const std::string mesh = string_of(record.member("mesh"));
    const std::optional<content::StageInstanceKind> kind =
        instance_kind(string_of(record.member("kind")));
    if (mesh.empty() || !kind) {
      return invalid(where);
    }
    package.instances.push_back({mesh_index(mesh), *kind, engine_transform(nodes[n].rest)});
  }
  const JsonValue sky = root.member("sky");
  const std::string sky_state = string_of(sky.member("state"));
  if (sky_state == "sky") {
    const std::string mesh = string_of(sky.member("mesh"));
    std::optional<double> yaw = sky.member("yaw_degrees").as_number();
    std::optional<double> height = sky.member("height").as_number();
    const std::string owner = string_of(sky.member("namespace_of_container"));
    // An authored-default package (no customizer row) states neither: its
    // sky is placed at the identity and the package says so.
    if (sky.member("yaw_degrees").is_null() && sky.member("height").is_null()) {
      yaw = 0.0;
      height = 0.0;
      result.sky_placement_absent = true;
    }
    if (mesh.empty() || !yaw || !height || owner.empty()) {
      return invalid("sky");
    }
    if (std::find(package.meshes.begin(), package.meshes.end(), mesh) != package.meshes.end()) {
      return invalid("sky.mesh");
    }
    package.sky_state =
        owner == stage_namespace ? content::StageSkyState::Local : content::StageSkyState::Shared;
    package.sky_mesh = mesh_index(mesh);
    package.sky_transform = sky_transform({*yaw, *height});
  } else if (sky_state == "no sky") {
    package.sky_state = content::StageSkyState::None;
    package.sky_mesh = content::kNoStageMesh;
    package.sky_transform = sky_transform({0.0, 0.0});
  } else {
    return invalid("sky.state");
  }
  // Contract 5h: the STBL rows, each with its region, FLAN time and cube.
  struct Row {
    std::int64_t region{};
    double time{};
    StageCaptureData cube{};
    std::uint32_t block{};
  };
  const JsonValue areas = root.member("cubemap").member("areas");
  const JsonValue rows_json = root.member("environment").member("stbl").member("rows");
  std::optional<StageCaptureData> every_row;
  std::map<std::uint64_t, StageCaptureData> by_row;
  for (std::size_t a = 0; a < areas.array_size(); ++a) {
    const JsonValue area = areas.element(a);
    const std::string where = "cubemap.areas." + std::to_string(a);
    StageCaptureData data;
    const std::string state = string_of(area.member("state"));
    if (state == "cube") {
      data.state = content::StageCubeState::Cube;
      data.cube = string_of(area.member("cube"));
      if (!materials.cubes.contains(data.cube)) {
        result = StagePackageRead{};
        result.failure = fail(StageImportError::CubeMissing, where + " " + data.cube);
        return result;
      }
    } else if (state == "default black cube") {
      data.state = content::StageCubeState::Black;
      const std::optional<std::array<float, 4>> colour = four_floats(area.member("rgba"));
      if (!colour) {
        return invalid(where + ".rgba");
      }
      data.colour = *colour;
    } else {
      return invalid(where + ".state");
    }
    const std::optional<std::uint64_t> row = area.member("row").as_uint();
    if (row) {
      by_row[*row] = data;
    } else if (area.member("row").is_null() && !every_row) {
      every_row = data;
    } else {
      return invalid(where + ".row");
    }
  }
  std::vector<Row> rows;
  for (std::size_t r = 0; r < rows_json.array_size(); ++r) {
    const JsonValue row = rows_json.element(r);
    const std::optional<std::int64_t> region = row.member("region").as_int();
    const std::optional<double> time = row.member("flan_key").as_number();
    const auto cube = by_row.find(r);
    if (!region || !time || row.member("row").as_uint() != std::optional<std::uint64_t>{r} ||
        (cube == by_row.end() && !every_row)) {
      return invalid("environment.stbl.rows." + std::to_string(r));
    }
    rows.push_back(Row{*region, *time, cube == by_row.end() ? *every_row : cube->second, 0U});
  }
  // With no rows, the default takes the entry naming row 0, else the
  // entry with no row.
  if (rows.empty() && by_row.contains(0U)) {
    every_row = by_row.at(0U);
  }
  if (rows.empty() && !every_row) {
    return invalid("cubemap.areas");
  }
  // A region id's row: the id 0 for a negative one, then the first row
  // holding it, else row 0.
  const auto row_of = [&](std::int64_t region) -> std::size_t {
    const std::int64_t id = region < 0 ? 0 : region;
    for (std::size_t r = 0; r < rows.size(); ++r) {
      if (rows[r].region == id) {
        return r;
      }
    }
    return 0;
  };
  // The environment sets: each row's block, one set per block used.
  const JsonValue flan = root.member("environment").member("flan").member("decoded");
  const JsonValue blocks = flan.member("blocks");
  std::vector<std::uint32_t> set_of_block(blocks.array_size(), content::kNoStageEnvironment);
  if (blocks.array_size() > 0U && !rows.empty()) {
    const std::string version = string_of(flan.member("version"));
    if (version.size() < 3U || std::stoul(version, nullptr, 16) < 0x106U) {
      return invalid("environment.flan.decoded.version");
    }
    std::vector<double> keys;
    for (std::size_t b = 0; b < blocks.array_size(); ++b) {
      const std::optional<double> key = blocks.element(b).member("key").as_number();
      if (!key) {
        return invalid("environment.flan.decoded.blocks." + std::to_string(b) + ".key");
      }
      keys.push_back(*key);
    }
    const bool ordered = std::is_sorted(keys.begin(), keys.end());
    result.environment_keys_not_monotonic = !ordered;
    for (Row& row : rows) {
      std::size_t block = 0;
      if (ordered) {
        for (std::size_t b = 0; b < keys.size(); ++b) {
          if (keys[b] <= row.time) {
            block = b;
          }
        }
      } else {
        const auto exact = std::find(keys.begin(), keys.end(), row.time);
        block = exact == keys.end() ? 0U : static_cast<std::size_t>(exact - keys.begin());
      }
      if (set_of_block.at(block) == content::kNoStageEnvironment) {
        content::StageEnvironmentRecord set{};
        if (const std::optional<std::string> bad = environment_of(
                blocks.element(block),
                root.member("environment").member("cstm").member("decoded").member("fields"),
                set)) {
          return invalid("environment.flan.decoded.blocks." + std::to_string(block) + "." + *bad);
        }
        set.source_block = static_cast<std::uint32_t>(block);
        set_of_block.at(block) = static_cast<std::uint32_t>(package.environments.size());
        package.environments.push_back(set);
      }
      row.block = set_of_block.at(block);
    }
  }
  // Capture 0, then one per AREA record in authored order, each with the
  // region id it was selected by and that id's row.
  const auto capture_of_row = [&](std::size_t row, std::int32_t region) {
    StageCaptureData capture = rows.empty() ? *every_row : rows[row].cube;
    capture.environment = rows.empty() || package.environments.empty()
                              ? content::kNoStageEnvironment
                              : rows[row].block;
    capture.source_region = region;
    capture.source_row =
        rows.empty() ? content::kNoStageSourceRow : static_cast<std::uint32_t>(row);
    return capture;
  };
  package.captures.push_back(capture_of_row(row_of(-1), -1));
  const JsonValue area_records =
      root.member("environment").member("area").member("decoded").member("records");
  for (std::size_t r = 0; r < area_records.array_size(); ++r) {
    const std::string where = "environment.area.decoded.records." + std::to_string(r);
    const JsonValue raw = area_records.element(r).member("raw");
    const std::optional<std::array<float, 3>> centre = three_floats(raw.member("sphere_centre"));
    const std::optional<double> radius = raw.member("sphere_radius").as_number();
    const std::optional<std::array<float, 3>> half = three_floats(raw.member("half_extents"));
    const std::optional<std::array<float, 3>> angles = three_floats(raw.member("angles_radians"));
    const std::optional<std::array<float, 3>> translation = three_floats(raw.member("translation"));
    const std::optional<std::int64_t> region = raw.member("region_id").as_int();
    if (!centre || !radius || !half || !angles || !translation || !region ||
        *centre != *translation || rows.empty() ||
        *region < std::numeric_limits<std::int32_t>::min() ||
        *region > std::numeric_limits<std::int32_t>::max()) {
      return invalid(where);
    }
    const double diagonal =
        std::sqrt((double{(*half)[0]} * (*half)[0]) + (double{(*half)[1]} * (*half)[1]) +
                  (double{(*half)[2]} * (*half)[2]));
    const double smallest = std::min({(*half)[0], (*half)[1], (*half)[2]});
    StageCaptureData capture = capture_of_row(row_of(*region), static_cast<std::int32_t>(*region));
    const math::Vector3f at = to_engine(kOriginalBasis, *translation);
    if (*radius >= diagonal * (1.0 - 1e-6)) {
      capture.shape = content::StageCaptureShape::Box;
      const Rotation3 rotation =
          multiply(multiply(d3dx_rotation(0, (*angles)[0]), d3dx_rotation(1, (*angles)[1])),
                   d3dx_rotation(2, (*angles)[2]));
      for (std::size_t axis = 0; axis < 3; ++axis) {
        const math::Vector3f engine =
            to_engine(kOriginalBasis, {static_cast<float>(rotation.at(axis).at(0)),
                                       static_cast<float>(rotation.at(axis).at(1)),
                                       static_cast<float>(rotation.at(axis).at(2))});
        capture.transform.at(axis * 3) = engine.x;
        capture.transform.at((axis * 3) + 1) = engine.y;
        capture.transform.at((axis * 3) + 2) = engine.z;
      }
      capture.extent = *half;
    } else if (*radius <= smallest) {
      capture.shape = content::StageCaptureShape::Sphere;
      capture.transform = {1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F};
      capture.extent = {static_cast<float>(*radius), 0.0F, 0.0F};
    } else {
      return invalid(where + ": neither the sphere nor the box holds the other");
    }
    capture.transform.at(9) = at.x;
    capture.transform.at(10) = at.y;
    capture.transform.at(11) = at.z;
    package.captures.push_back(std::move(capture));
  }
  const JsonValue ids = root.member("collision").member("ids");
  for (std::size_t c = 0; c < ids.array_size(); ++c) {
    const std::string id = string_of(ids.element(c).member("collision_id"));
    const std::string container = string_of(ids.element(c).member("hit_container"));
    if (id.empty() || container.empty()) {
      return invalid("collision.ids." + std::to_string(c));
    }
    package.collisions.push_back(id);
    result.hit_containers.push_back(container);
  }
  const JsonValue preloads = root.member("dependencies").member("preload").member("meshes");
  if (!preloads.is_array()) {
    return invalid("dependencies.preload.meshes");
  }
  for (std::size_t p = 0; p < preloads.array_size(); ++p) {
    const std::string id = string_of(preloads.element(p));
    if (id.empty()) {
      return invalid("dependencies.preload.meshes." + std::to_string(p));
    }
    package.preloads.push_back(id);
  }
  // Contract 5c: the visibility class distances, as the sidecar states them.
  const JsonValue visibility = root.member("visibility");
  const std::optional<std::string_view> visibility_state = visibility.member("state").as_string();
  if (visibility_state == std::optional<std::string_view>{"stage row"}) {
    const std::optional<std::array<float, 3>> distances =
        three_floats(visibility.member("class_distances_m"));
    if (!distances ||
        !(distances->at(0) > 0.0F && distances->at(1) > 0.0F && distances->at(2) > 0.0F)) {
      return invalid("visibility.class_distances_m");
    }
    package.class_distances = true;
    package.distances = *distances;
  } else if (!visibility_state || !visibility_state->starts_with("not used")) {
    return invalid("visibility.state");
  }
  // Contract 5d: the stage number.
  const JsonValue preload = root.member("preload");
  const std::optional<std::uint32_t> number = stage_number_of(string_of(root.member("stage")));
  if (!number ||
      preload.member("stage_number").as_uint() != std::optional<std::uint64_t>{*number}) {
    return invalid("preload.stage_number");
  }
  package.stage_number = *number;
  // Contract 5e: the gimmicks.
  const JsonValue gms = preload.member("gm");
  if (!gms.is_array() || preload.member("instantiated").as_bool() != std::optional<bool>{false}) {
    return invalid("preload.gm");
  }
  for (std::size_t g = 0; g < gms.array_size(); ++g) {
    const std::string where = "preload.gm." + std::to_string(g);
    const JsonValue gm = gms.element(g);
    StageGimmickData gimmick;
    gimmick.name = string_of(gm.member("name"));
    const std::optional<std::uint64_t> slot = gm.member("gimmick_slot").as_uint();
    if (gimmick.name.empty() || !slot) {
      return invalid(where);
    }
    gimmick.slot = static_cast<std::uint32_t>(*slot);
    gimmick.first_collision = static_cast<std::uint32_t>(package.resident_collisions.size());
    if (const std::string bad = read_resident_hits(gm, where, package, result); !bad.empty()) {
      return invalid(bad);
    }
    gimmick.collision_count =
        static_cast<std::uint32_t>(package.resident_collisions.size()) - gimmick.first_collision;
    const JsonValue motion = gm.member("motion");
    StageGimmickMotion clips_read;
    std::map<std::string, std::uint32_t, std::less<>> joints;
    if (motion.is_object()) {
      const JsonValue names = motion.member("skeleton").member("names");
      for (std::size_t j = 0; j < names.array_size(); ++j) {
        joints.emplace(string_of(names.element(j)), static_cast<std::uint32_t>(j));
      }
      gimmick.skeleton = "model." + gimmick.name + ".skeleton";
      const JsonValue clips = motion.member("clips");
      for (std::size_t c = 0; c < clips.array_size(); ++c) {
        const JsonValue clip = clips.element(c);
        StageGimmickClip read;
        read.file = string_of(clip.member("file"));
        const std::string name = string_of(clip.member("clip"));
        const std::optional<std::uint64_t> frames = clip.member("frames").as_uint();
        const std::optional<double> rate = clip.member("rate").as_number();
        const std::string source = string_of(clip.member("source").member("container"));
        const std::string record = string_of(clip.member("source").member("record"));
        if (read.file.empty() || name.empty() || !frames || !rate || !(*rate > 0.0) ||
            source.empty() || record.empty()) {
          return invalid(where + ".motion.clips." + std::to_string(c));
        }
        const content::AssetIdResult id = content::asset_id_from_container_record(source, record);
        if (!id.ok()) {
          return invalid(where + ".motion.clips." + std::to_string(c));
        }
        read.id = std::string(id.id.view());
        read.name = name;
        read.frames = static_cast<std::uint32_t>(*frames);
        read.rate = static_cast<std::uint32_t>(std::lround(*rate));
        gimmick.clips.push_back(read.id);
        clips_read.clips.push_back(std::move(read));
      }
      clips_read.skeleton = gimmick.skeleton;
      clips_read.joints.reserve(names.array_size());
      for (std::size_t j = 0; j < names.array_size(); ++j) {
        clips_read.joints.push_back(string_of(names.element(j)));
      }
    }
    result.gimmick_motion.push_back(std::move(clips_read));
    // Each part mesh is a preload; with motion, rigid on its joint.
    const JsonValue parts = motion.is_object() ? motion.member("parts") : JsonValue{};
    const JsonValue meshes = gm.member("export_meshes");
    for (std::size_t m = 0; m < meshes.array_size(); ++m) {
      const std::string mesh = string_of(meshes.element(m));
      const auto at = std::find(package.preloads.begin(), package.preloads.end(), mesh);
      if (mesh.empty() || at == package.preloads.end()) {
        return invalid(where + ".export_meshes." + std::to_string(m));
      }
      std::uint32_t joint = 0;
      for (std::size_t p = 0; p < parts.array_size(); ++p) {
        const JsonValue part = parts.element(p);
        if (string_of(part.member("mesh")) != mesh) {
          continue;
        }
        if (part.member("kind").as_string() == std::optional<std::string_view>{"blend"} ||
            part.member("joint").is_null()) {
          joint = content::kStageGimmickBlendPart;
          continue;
        }
        const auto found = joints.find(string_of(part.member("joint")));
        if (found == joints.end()) {
          return invalid(where + ".motion.parts." + std::to_string(p));
        }
        joint = found->second;
      }
      gimmick.parts.emplace_back(static_cast<std::uint32_t>(at - package.preloads.begin()), joint);
    }
    package.gimmicks.push_back(std::move(gimmick));
  }
  // Contract 5g: the fixed models' hit definitions, resident.
  const JsonValue extras = preload.member("stage6_extra");
  if (!extras.is_array()) {
    return invalid("preload.stage6_extra");
  }
  for (std::size_t e = 0; e < extras.array_size(); ++e) {
    const std::string bad = read_resident_hits(
        extras.element(e), "preload.stage6_extra." + std::to_string(e), package, result);
    if (!bad.empty()) {
      return invalid(bad);
    }
  }
  // Contract 5: where the spawn comes from.
  const JsonValue locations = root.member("locations");
  const std::string spawn_source = string_of(locations.member("spawn").member("source"));
  package.spawn_state = spawn_source.starts_with("documented default")
                            ? content::StageSpawnState::Unscripted
                            : content::StageSpawnState::Script;
  const JsonValue spawn = root.member("locations").member("spawn");
  const std::optional<std::array<float, 3>> position = three_floats(spawn.member("position"));
  if (!position) {
    return invalid("locations.spawn.position");
  }
  const math::Vector3f spawn_engine = to_engine(kExportBasis, *position);
  package.spawn = {spawn_engine.x, spawn_engine.y, spawn_engine.z};
  const JsonValue facing = spawn.member("fourth_argument");
  if (facing.present()) {
    const std::optional<double> degrees = facing.as_number();
    if (!degrees) {
      return invalid("locations.spawn.fourth_argument");
    }
    package.spawn_facing_degrees = static_cast<float>(*degrees);
  }
  const JsonValue inspection = root.member("locations").member("inspection");
  const std::optional<std::array<float, 3>> eye = three_floats(inspection.member("position"));
  const std::optional<std::array<float, 3>> target = three_floats(inspection.member("look_at"));
  const std::optional<std::string_view> view_source = inspection.member("source").as_string();
  if (!eye || !target || !view_source) {
    return invalid("locations.inspection");
  }
  package.inspection_authored = !view_source->starts_with("documented default");
  if (package.inspection_authored) {
    const math::Vector3f eye_engine = to_engine(kExportBasis, *eye);
    const math::Vector3f target_engine = to_engine(kExportBasis, *target);
    package.inspection_eye = {eye_engine.x, eye_engine.y, eye_engine.z};
    package.inspection_target = {target_engine.x, target_engine.y, target_engine.z};
  }
  // Contract 5a: the material animation.
  const JsonValue animated = root.member("animated_material_bindings");
  if (!animated.is_array()) {
    return invalid("animated_material_bindings");
  }
  // Contract 5a: the published destination tables. Per model, each
  // destination slot's mapped source channels (attachment, ordinal), and
  // each attached clip's identity and channels.
  // (attachment index, channel ordinal).
  using SlotSource = std::pair<std::uint64_t, std::uint64_t>;
  struct ModelTable {
    JsonValue clips;
    std::map<std::uint64_t, std::vector<SlotSource>> slots;
    // Each channel name's count of source channels across the attached clips.
    std::map<std::string, std::uint32_t, std::less<>> same_name;
  };
  const JsonValue material_animation = root.member("material_animation");
  const JsonValue models = material_animation.member("models");
  if (!models.is_array()) {
    return invalid("material_animation.models");
  }
  std::map<std::string, ModelTable, std::less<>> tables;
  for (std::size_t m = 0; m < models.array_size(); ++m) {
    const std::string at_model = "material_animation.models." + std::to_string(m);
    const JsonValue model = models.element(m);
    ModelTable table{model.member("attached_clips"), {}, {}};
    for (std::size_t c = 0; c < table.clips.array_size(); ++c) {
      const JsonValue channels = table.clips.element(c).member("channels");
      for (std::size_t k = 0; k < channels.array_size(); ++k) {
        ++table.same_name[string_of(channels.element(k).member("name"))];
      }
    }
    const JsonValue slot_sources = model.member("slot_sources");
    for (std::size_t e = 0; e < slot_sources.array_size(); ++e) {
      const JsonValue entry = slot_sources.element(e);
      const std::optional<std::uint64_t> slot = entry.member("slot").as_uint();
      const JsonValue sources = entry.member("sources");
      if (!slot || !sources.is_array()) {
        return invalid(at_model + ".slot_sources." + std::to_string(e));
      }
      std::vector<SlotSource>& mapped = table.slots[*slot];
      for (std::size_t k = 0; k < sources.array_size(); ++k) {
        const std::optional<std::uint64_t> attachment =
            sources.element(k).member("attachment_index").as_uint();
        const std::optional<std::uint64_t> ordinal = sources.element(k).member("ordinal").as_uint();
        if (!attachment || !ordinal || *attachment >= table.clips.array_size() ||
            *ordinal >= table.clips.element(*attachment).member("channels").array_size()) {
          return invalid(at_model + ".slot_sources." + std::to_string(e) + ".sources." +
                         std::to_string(k));
        }
        mapped.push_back({*attachment, *ordinal});
      }
    }
    if (!tables.emplace(string_of(model.member("model")), std::move(table)).second) {
      return invalid(at_model + ".model");
    }
  }
  // The occurrences the export states: each binding's mapped sources.
  std::map<std::tuple<std::string, std::uint64_t, std::string>, std::vector<SlotSource>>
      occurrences;
  const JsonValue occurrence_list = material_animation.member("multiple_source_occurrences");
  for (std::size_t o = 0; o < occurrence_list.array_size(); ++o) {
    const JsonValue entry = occurrence_list.element(o);
    const std::optional<std::uint64_t> primitive = entry.member("primitive").as_uint();
    const JsonValue mapped = entry.member("mapped_sources");
    if (!primitive || !mapped.is_array()) {
      return invalid("material_animation.multiple_source_occurrences." + std::to_string(o));
    }
    std::vector<SlotSource> sources;
    sources.reserve(mapped.array_size());
    for (std::size_t k = 0; k < mapped.array_size(); ++k) {
      sources.push_back({mapped.element(k).member("attachment_index").as_uint().value_or(~0ULL),
                         mapped.element(k).member("ordinal").as_uint().value_or(~0ULL)});
    }
    occurrences[{string_of(entry.member("mesh")), *primitive,
                 string_of(entry.member("channel_name"))}] = std::move(sources);
  }
  std::uint32_t zero_slots = 0;
  std::uint32_t multiple = 0;
  for (std::size_t a = 0; a < animated.array_size(); ++a) {
    const std::string where = "animated_material_bindings." + std::to_string(a);
    const JsonValue record = animated.element(a);
    const std::string mesh = string_of(record.member("mesh"));
    const std::optional<std::uint64_t> primitive = record.member("primitive").as_uint();
    const JsonValue bindings = record.member("bindings");
    if (mesh.empty() || !primitive || bindings.array_size() != 1U) {
      return invalid(where);
    }
    const JsonValue binding = bindings.element(0);
    const std::string channel = string_of(binding.member("channel_name"));
    const std::optional<std::uint64_t> stage = binding.member("texture_stage").as_uint();
    const std::optional<std::uint64_t> slot = binding.member("anim_mat_entry").as_uint();
    if (channel.empty() || !stage || *stage > 1U || !slot) {
      return invalid(where + ".bindings.0");
    }
    const auto table = tables.find(mesh);
    if (table == tables.end()) {
      return invalid(where + ".mesh");
    }
    const auto named = table->second.same_name.find(channel);
    const std::uint32_t same_name = named == table->second.same_name.end() ? 0U : named->second;
    const auto slot_entry = table->second.slots.find(*slot);
    const std::vector<SlotSource> mapped =
        slot_entry == table->second.slots.end() ? std::vector<SlotSource>{} : slot_entry->second;
    if (same_name > 1U) {
      ++multiple;
      const auto stated = occurrences.find({mesh, *primitive, channel});
      if (stated == occurrences.end() || stated->second != mapped) {
        return invalid(where + ": mapped sources differ from material_animation's occurrence");
      }
    }
    // A slot no source channel maps to holds zero: the material's offset,
    // which is zero, is its constant value.
    if (mapped.empty()) {
      ++zero_slots;
      ++result.zeroed_bindings;
      if (same_name == 0U) {
        ++result.unbound_bindings;
      }
      continue;
    }
    if (mapped.size() > 1U) {
      ++result.summed_bindings;
    }
    const JsonValue attached = table->second.clips.element(mapped.front().first);
    const std::string container = string_of(attached.member("container"));
    const std::string clip_name = string_of(attached.member("clip"));
    const std::optional<double> rate = attached.member("rate").as_number();
    const std::optional<double> end = attached.member("end_frame").as_number();
    const content::AssetIdResult clip_id =
        content::asset_id_from_container_record(container, clip_name);
    if (!clip_id.ok() || !rate || !(*rate > 0.0) || !end || !(*end > 0.0)) {
      return invalid(where + ": attached clip");
    }
    // Each component's mapped channels, in attachment and channel order.
    std::array<std::vector<TrackKeys>, 2> components;
    for (const SlotSource& source : mapped) {
      const std::string at_track =
          where + ": source " + std::to_string(source.first) + "." + std::to_string(source.second);
      if (source.first != mapped.front().first) {
        return invalid(at_track + " (a slot fed by several clips has no single curve)");
      }
      const JsonValue values_of =
          table->second.clips.element(source.first).member("channels").element(source.second);
      const JsonValue times = values_of.member("components").member("times_frames");
      if (string_of(values_of.member("name")) != channel || times.array_size() == 0U) {
        return invalid(at_track);
      }
      for (std::uint32_t component = 0; component < 2U; ++component) {
        const std::string row = component == 0U ? "c0" : "c1";
        const JsonValue values = values_of.member("components").member(row);
        if (values.array_size() != times.array_size()) {
          std::string at_row = at_track;
          at_row += '.';
          at_row += row;
          return invalid(at_row);
        }
        TrackKeys keys;
        for (std::size_t k = 0; k < times.array_size(); ++k) {
          const std::optional<double> time = times.element(k).as_number();
          const std::optional<double> v = values.element(k).as_number();
          if (!time || !v || !std::isfinite(*v) || *time < 0.0 || *time > *end ||
              (!keys.times.empty() && static_cast<float>(*time) <= keys.times.back())) {
            return invalid(at_track + ".times_frames." + std::to_string(k));
          }
          keys.times.push_back(static_cast<float>(*time));
          keys.values.push_back(static_cast<float>(*v));
        }
        components.at(component).push_back(std::move(keys));
      }
    }
    const std::string id(clip_id.id.view());
    StageClipData& clip = result.clips[id];
    clip.rate = static_cast<float>(*rate);
    clip.end = static_cast<float>(*end);
    for (std::uint32_t component = 0; component < 2U; ++component) {
      const TrackKeys summed = sum_tracks(components.at(component));
      std::string name = id;
      name += '/';
      name += std::to_string(*slot);
      name += '.';
      name += channel;
      name += component == 0U ? ".c0" : ".c1";
      const std::pair<std::vector<float>, std::vector<float>> keys{summed.times, summed.values};
      const auto [at, added] = clip.tracks.emplace(name, keys);
      if (!added && at->second != keys) {
        return invalid(where + ".bindings.0");
      }
      result.bindings.push_back(StageTrackBinding{
          mesh, static_cast<std::uint32_t>(*primitive), name,
          "texcoord" + std::to_string(*stage) + "_offset_" + (component == 0U ? "u" : "v"), id});
    }
    if (std::find(package.clips.begin(), package.clips.end(), id) == package.clips.end()) {
      package.clips.push_back(id);
    }
  }
  // Contract 5a: every count the export states is met.
  const JsonValue counts = material_animation.member("counts");
  if (counts.member("bindings_to_a_slot_no_source_maps_to").as_uint() !=
          std::optional<std::uint64_t>{zero_slots} ||
      counts.member("multiple_source_occurrences").as_uint() !=
          std::optional<std::uint64_t>{multiple} ||
      occurrences.size() != multiple) {
    return invalid("material_animation.counts: zero slots " + std::to_string(zero_slots) +
                   ", multiple-source occurrences " + std::to_string(multiple));
  }
  return result;
}

StageImportFailure read_stage_volumes(std::span<const std::byte> mesh_sidecar,
                                      StageMeshVolumes& out) {
  out = StageMeshVolumes{};
  const JsonDocument document(mesh_sidecar);
  if (!document.ok()) {
    return fail(StageImportError::JsonInvalid, "mesh");
  }
  const JsonValue clip = document.root().member("volume_clip");
  if (!clip.present() || clip.is_null()) {
    return {};
  }
  StageMeshVolumes built;
  const JsonValue records = clip.member("records");
  for (std::size_t r = 0; r < records.array_size(); ++r) {
    const JsonValue record = records.element(r);
    const std::optional<std::uint64_t> id = record.member("id").as_uint();
    const std::optional<std::array<float, 3>> centre = three_floats(record.member("centre"));
    const std::optional<double> radius = record.member("radius").as_number();
    if (!id || *id > content::kStageVolumeIdMask || !centre || !radius) {
      return fail(StageImportError::RecordInvalid, "volume_clip.records." + std::to_string(r));
    }
    const math::Vector3f engine = to_engine(kExportBasis, *centre);
    content::StageVolumeRecord volume{};
    volume.id = static_cast<std::uint32_t>(*id);
    volume.radius = static_cast<float>(*radius);
    volume.centre = {engine.x, engine.y, engine.z};
    built.volumes.push_back(volume);
  }
  const JsonValue entries = clip.member("primitive_volumes");
  const std::size_t primitives = document.root().member("primitives").array_size();
  built.draw_words.assign(primitives, 0xFFFFFFFFU);
  for (std::size_t e = 0; e < entries.array_size(); ++e) {
    const JsonValue entry = entries.element(e);
    const std::optional<std::uint64_t> primitive = entry.member("primitive").as_uint();
    const std::optional<std::uint64_t> word = entry.member("dvol_id").as_uint();
    const bool named = word &&
                       (*word >> content::kStageVolumeIdBits) < content::kStageVisibilityClasses &&
                       std::any_of(
                           built.volumes.begin(), built.volumes.end(),
                           [&](const content::StageVolumeRecord& v) {
                             return v.id == (*word & content::kStageVolumeIdMask);
                           });
    if (!primitive || *primitive >= primitives || !named) {
      return fail(StageImportError::RecordInvalid,
                  "volume_clip.primitive_volumes." + std::to_string(e));
    }
    built.draw_words[*primitive] = static_cast<std::uint32_t>(*word);
  }
  for (std::size_t p = 0; p < primitives; ++p) {
    if (built.draw_words[p] == 0xFFFFFFFFU) {
      return fail(StageImportError::RecordInvalid, "volume_clip.primitive " + std::to_string(p));
    }
  }
  if (built.volumes.empty()) {
    built.draw_words.clear();
  }
  out = std::move(built);
  return {};
}

ClipAssetData stage_clip_asset(const StageClipData& clip) {
  ClipAssetData out;
  out.rate = clip.rate;
  out.end = clip.end;
  out.interpolation = animation::ClipInterpolation::Linear;
  out.loops = true;
  for (const auto& [name, keys] : clip.tracks) {
    ClipWeightTrackData track;
    track.name = name;
    track.channel.encoding = animation::ClipKeyEncoding::Float1;
    track.channel.times = keys.first;
    track.channel.values.resize(keys.second.size() * sizeof(float));
    std::memcpy(track.channel.values.data(), keys.second.data(), track.channel.values.size());
    out.weight_tracks.push_back(std::move(track));
  }
  return out;
}

namespace {

void pad16(std::vector<std::byte>& out) {
  out.resize((out.size() + 15U) & ~std::size_t{15U}, std::byte{0});
}

template <class T> void append(std::vector<std::byte>& out, const T& value) {
  const std::size_t at = out.size();
  out.resize(at + sizeof(T));
  std::memcpy(out.data() + at, &value, sizeof(T));
}

} // namespace

std::vector<std::byte> encode_stage_asset(const StagePackageData& data, EncodeFailure& failure) {
  failure = EncodeFailure{};
  std::string strings;
  const auto add_string = [&strings](std::string_view text) {
    const content::StageStringRecord record{static_cast<std::uint32_t>(strings.size()),
                                            static_cast<std::uint32_t>(text.size())};
    strings.append(text);
    return record;
  };
  std::vector<content::StageStringRecord> meshes;
  meshes.reserve(data.meshes.size());
  for (const std::string& id : data.meshes) {
    meshes.push_back(add_string(id));
  }
  std::vector<content::StageStringRecord> collisions;
  collisions.reserve(data.collisions.size());
  for (const std::string& id : data.collisions) {
    collisions.push_back(add_string(id));
  }
  std::vector<content::StageStringRecord> preloads;
  preloads.reserve(data.preloads.size());
  for (const std::string& id : data.preloads) {
    preloads.push_back(add_string(id));
  }
  std::vector<content::StageStringRecord> clips;
  clips.reserve(data.clips.size());
  for (const std::string& id : data.clips) {
    clips.push_back(add_string(id));
  }
  std::vector<content::StageGimmickRecord> gimmicks;
  std::vector<content::StageGimmickPartRecord> gimmick_parts;
  std::vector<content::StageStringRecord> gimmick_clips;
  for (const StageGimmickData& gimmick : data.gimmicks) {
    content::StageGimmickRecord record{};
    record.name = add_string(gimmick.name);
    record.first_collision = gimmick.first_collision;
    record.collision_count = gimmick.collision_count;
    if (!gimmick.skeleton.empty()) {
      record.skeleton = add_string(gimmick.skeleton);
    }
    record.slot = gimmick.slot;
    record.first_part = static_cast<std::uint32_t>(gimmick_parts.size());
    record.part_count = static_cast<std::uint32_t>(gimmick.parts.size());
    for (const auto& [preload, joint] : gimmick.parts) {
      gimmick_parts.push_back({preload, joint});
    }
    record.first_clip = static_cast<std::uint32_t>(gimmick_clips.size());
    record.clip_count = static_cast<std::uint32_t>(gimmick.clips.size());
    for (const std::string& clip : gimmick.clips) {
      gimmick_clips.push_back(add_string(clip));
    }
    gimmicks.push_back(record);
  }
  std::vector<content::StageStringRecord> resident_collisions;
  resident_collisions.reserve(data.resident_collisions.size());
  for (const std::string& id : data.resident_collisions) {
    resident_collisions.push_back(add_string(id));
  }
  std::vector<content::StageMeshVolumeRecord> mesh_volumes(data.meshes.size());
  std::vector<content::StageVolumeRecord> volumes;
  std::vector<std::uint32_t> draw_words;
  for (std::size_t m = 0; m < data.meshes.size() && m < data.mesh_volumes.size(); ++m) {
    const StageMeshVolumes& held = data.mesh_volumes[m];
    if (held.volumes.empty() || held.draw_words.empty()) {
      continue;
    }
    mesh_volumes[m] = {static_cast<std::uint32_t>(volumes.size()),
                       static_cast<std::uint32_t>(held.volumes.size()),
                       static_cast<std::uint32_t>(draw_words.size()),
                       static_cast<std::uint32_t>(held.draw_words.size())};
    volumes.insert(volumes.end(), held.volumes.begin(), held.volumes.end());
    draw_words.insert(draw_words.end(), held.draw_words.begin(), held.draw_words.end());
  }
  std::vector<content::StageCaptureRecord> captures;
  for (const StageCaptureData& capture : data.captures) {
    content::StageCaptureRecord record{};
    record.shape = static_cast<std::uint32_t>(capture.shape);
    record.cube_state = static_cast<std::uint32_t>(capture.state);
    if (capture.state == content::StageCubeState::Cube) {
      record.cube = add_string(capture.cube);
    }
    record.colour = capture.colour;
    record.environment = capture.environment;
    // The region id's two's-complement bits (stage_asset.hpp, rule 5).
    record.source_region = static_cast<std::uint32_t>(capture.source_region);
    record.source_row = capture.source_row;
    record.transform = capture.transform;
    record.extent = capture.extent;
    captures.push_back(record);
  }
  content::StagePayloadHeader header{};
  header.mesh_count = static_cast<std::uint32_t>(meshes.size());
  header.instance_count = static_cast<std::uint32_t>(data.instances.size());
  header.collision_count = static_cast<std::uint32_t>(collisions.size());
  header.preload_count = static_cast<std::uint32_t>(preloads.size());
  header.capture_count = static_cast<std::uint32_t>(captures.size());
  header.environment_count = static_cast<std::uint32_t>(data.environments.size());
  header.string_bytes = static_cast<std::uint32_t>(strings.size());
  header.sky_state = static_cast<std::uint32_t>(data.sky_state);
  header.sky_mesh = data.sky_mesh;
  header.sky_transform = data.sky_transform;
  header.class_distance_state = data.class_distances ? 1U : 0U;
  header.class_distances = data.class_distances ? data.distances : std::array<float, 3>{};
  header.spawn = data.spawn;
  header.spawn_facing_degrees = data.spawn_facing_degrees;
  header.inspection_state = data.inspection_authored ? 1U : 0U;
  header.inspection_eye = data.inspection_eye;
  header.inspection_target = data.inspection_target;
  header.volume_count = static_cast<std::uint32_t>(volumes.size());
  header.draw_volume_count = static_cast<std::uint32_t>(draw_words.size());
  header.clip_count = static_cast<std::uint32_t>(clips.size());
  header.stage_number = data.stage_number;
  header.spawn_state = static_cast<std::uint32_t>(data.spawn_state);
  header.gimmick_count = static_cast<std::uint32_t>(gimmicks.size());
  header.gimmick_part_count = static_cast<std::uint32_t>(gimmick_parts.size());
  header.gimmick_clip_count = static_cast<std::uint32_t>(gimmick_clips.size());
  header.resident_collision_count = static_cast<std::uint32_t>(resident_collisions.size());
  std::vector<std::byte> out(sizeof(content::StagePayloadHeader));
  pad16(out);
  header.meshes_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : meshes) {
    append(out, r);
  }
  pad16(out);
  header.instances_offset = static_cast<std::uint32_t>(out.size());
  for (const StageInstanceData& instance : data.instances) {
    content::StageInstanceRecord record{};
    record.mesh = instance.mesh;
    record.kind = static_cast<std::uint32_t>(instance.kind);
    record.transform = instance.transform;
    append(out, record);
  }
  pad16(out);
  header.collisions_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : collisions) {
    append(out, r);
  }
  pad16(out);
  header.preloads_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : preloads) {
    append(out, r);
  }
  pad16(out);
  header.captures_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : captures) {
    append(out, r);
  }
  pad16(out);
  header.environments_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : data.environments) {
    append(out, r);
  }
  pad16(out);
  header.mesh_volumes_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : mesh_volumes) {
    append(out, r);
  }
  pad16(out);
  header.volumes_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : volumes) {
    append(out, r);
  }
  pad16(out);
  header.draw_volumes_offset = static_cast<std::uint32_t>(out.size());
  for (const std::uint32_t w : draw_words) {
    append(out, w);
  }
  pad16(out);
  header.clips_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : clips) {
    append(out, r);
  }
  pad16(out);
  header.gimmicks_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : gimmicks) {
    append(out, r);
  }
  pad16(out);
  header.gimmick_parts_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : gimmick_parts) {
    append(out, r);
  }
  pad16(out);
  header.gimmick_clips_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : gimmick_clips) {
    append(out, r);
  }
  pad16(out);
  header.resident_collisions_offset = static_cast<std::uint32_t>(out.size());
  for (const auto& r : resident_collisions) {
    append(out, r);
  }
  pad16(out);
  header.strings_offset = static_cast<std::uint32_t>(out.size());
  const std::size_t at = out.size();
  out.resize(at + strings.size());
  if (!strings.empty()) {
    std::memcpy(out.data() + at, strings.data(), strings.size());
  }
  pad16(out);
  std::memcpy(out.data(), &header, sizeof(header));
  content::StagePayloadView view;
  const content::StagePayloadFailure decoded = content::decode_stage_payload(out, view);
  if (!decoded.ok()) {
    failure.error = static_cast<std::uint32_t>(decoded.error);
    failure.index = decoded.index;
    return {};
  }
  return out;
}

std::optional<std::uint32_t> stage_number_of(std::string_view name) noexcept {
  const auto digit = [](char c) { return c >= '0' && c <= '9'; };
  if (name.size() < 4U || !digit(name[2]) || !digit(name[3])) {
    return std::nullopt;
  }
  return (10U * static_cast<std::uint32_t>(name[2] - '0')) +
         static_cast<std::uint32_t>(name[3] - '0');
}

GimmickMotionImport import_gimmick_motion(const StageGimmickMotion& motion,
                                          std::span<const std::span<const std::byte>> clip_glbs) {
  GimmickMotionImport out;
  if (clip_glbs.size() != motion.clips.size() || clip_glbs.empty()) {
    out.failure = fail(StageImportError::RecordInvalid, "motion.clips");
    return out;
  }
  // The skeleton from the first file's joint nodes, in the names' order.
  parsers::GltfModel model;
  if (model.load(clip_glbs[0], false) != parsers::GltfLoad::Ok) {
    out.failure = fail(StageImportError::GlbInvalid, motion.clips[0].file + " " + model.detail());
    return out;
  }
  const std::vector<parsers::GltfModel::SceneNode> nodes = model.scene_nodes();
  // Each joint's node, and each node's joint.
  std::vector<std::size_t> node_of(motion.joints.size(), nodes.size());
  for (std::size_t j = 0; j < motion.joints.size(); ++j) {
    for (std::size_t n = 0; n < nodes.size(); ++n) {
      if (nodes[n].name == motion.joints[j] && !nodes[n].matrix) {
        node_of[j] = n;
      }
    }
    if (node_of[j] == nodes.size()) {
      out.failure =
          fail(StageImportError::GlbInvalid, motion.clips[0].file + " joint " + motion.joints[j]);
      return out;
    }
  }
  // Rest globals in the export basis, column vectors, rows of four, for
  // the inverse binds: the joints were bound at their rest.
  using Affine = std::array<double, 12>;
  const auto local_of = [](const parsers::NodeTransform& t) {
    const double x = t.rotation[0];
    const double y = t.rotation[1];
    const double z = t.rotation[2];
    const double w = t.rotation[3];
    const std::array<double, 9> r{1 - (2 * ((y * y) + (z * z))), 2 * ((x * y) - (z * w)),
                                  2 * ((x * z) + (y * w)),       2 * ((x * y) + (z * w)),
                                  1 - (2 * ((x * x) + (z * z))), 2 * ((y * z) - (x * w)),
                                  2 * ((x * z) - (y * w)),       2 * ((y * z) + (x * w)),
                                  1 - (2 * ((x * x) + (y * y)))};
    Affine m{};
    for (std::size_t row = 0; row < 3U; ++row) {
      for (std::size_t col = 0; col < 3U; ++col) {
        m.at((row * 4U) + col) = r.at((row * 3U) + col) * t.scale.at(col);
      }
      m.at((row * 4U) + 3U) = t.translation.at(row);
    }
    return m;
  };
  const auto compose = [](const Affine& parent, const Affine& child) {
    Affine m{};
    for (std::size_t row = 0; row < 3U; ++row) {
      for (std::size_t col = 0; col < 4U; ++col) {
        double v = col == 3U ? parent.at((row * 4U) + 3U) : 0.0;
        for (std::size_t k = 0; k < 3U; ++k) {
          v += parent.at((row * 4U) + k) * child.at((k * 4U) + col);
        }
        m.at((row * 4U) + col) = v;
      }
    }
    return m;
  };
  const auto inverse = [](const Affine& m, Affine& out_inverse) {
    const auto at = [&m](std::size_t row, std::size_t col) { return m.at((row * 4U) + col); };
    const double det = (at(0, 0) * ((at(1, 1) * at(2, 2)) - (at(1, 2) * at(2, 1)))) -
                       (at(0, 1) * ((at(1, 0) * at(2, 2)) - (at(1, 2) * at(2, 0)))) +
                       (at(0, 2) * ((at(1, 0) * at(2, 1)) - (at(1, 1) * at(2, 0))));
    if (!(std::abs(det) > 0.0) || !std::isfinite(det)) {
      return false;
    }
    std::array<double, 9> c{};
    for (std::size_t row = 0; row < 3U; ++row) {
      for (std::size_t col = 0; col < 3U; ++col) {
        const std::size_t r0 = (col + 1U) % 3U;
        const std::size_t r1 = (col + 2U) % 3U;
        const std::size_t c0 = (row + 1U) % 3U;
        const std::size_t c1 = (row + 2U) % 3U;
        c.at((row * 3U) + col) = ((at(r0, c0) * at(r1, c1)) - (at(r0, c1) * at(r1, c0))) / det;
      }
    }
    for (std::size_t row = 0; row < 3U; ++row) {
      double t = 0.0;
      for (std::size_t k = 0; k < 3U; ++k) {
        out_inverse.at((row * 4U) + k) = c.at((row * 3U) + k);
        t -= c.at((row * 3U) + k) * at(k, 3);
      }
      out_inverse.at((row * 4U) + 3U) = t;
    }
    return true;
  };
  std::vector<Affine> globals(motion.joints.size());
  std::uint32_t roots = 0;
  for (std::size_t j = 0; j < motion.joints.size(); ++j) {
    const parsers::GltfModel::SceneNode& node = nodes[node_of[j]];
    std::optional<std::size_t> parent;
    for (std::size_t k = 0; k < j; ++k) {
      if (node.parent == node_of[k]) {
        parent = k;
      }
    }
    BoneData bone;
    bone.name = motion.joints[j];
    bone.parent = parent ? static_cast<std::int32_t>(*parent) : animation::kNoParent;
    roots += parent ? 0U : 1U;
    globals[j] = parent ? compose(globals[*parent], local_of(node.rest)) : local_of(node.rest);
    const parsers::NodeTransform& rest = node.rest;
    const math::Quaternion4f q = math::to_engine_rotation(
        kExportBasis,
        math::Quaternion4f{rest.rotation[0], rest.rotation[1], rest.rotation[2], rest.rotation[3]});
    bone.local_rest.rotation = {q.x, q.y, q.z, q.w};
    const math::Vector3f t =
        math::to_engine_point(kExportBasis, math::Vector3f{rest.translation[0], rest.translation[1],
                                                           rest.translation[2]});
    bone.local_rest.translation = {t.x, t.y, t.z};
    const math::Vector3f sc = math::to_engine_scale(
        kExportBasis, math::Vector3f{rest.scale[0], rest.scale[1], rest.scale[2]});
    bone.local_rest.scale = {sc.x, sc.y, sc.z};
    Affine bind{};
    if (!inverse(globals[j], bind)) {
      out.failure =
          fail(StageImportError::GlbInvalid, motion.clips[0].file + " joint " + bone.name);
      return out;
    }
    // The transform changed as basis.hpp's contract 5 changes it.
    math::Matrix4f::Rows transposed{};
    for (std::size_t r = 0; r < 3U; ++r) {
      for (std::size_t c = 0; c < 4U; ++c) {
        transposed.at(c).at(r) = static_cast<float>(bind.at((r * 4U) + c));
      }
    }
    transposed.at(3).at(3) = 1.0F;
    const math::Matrix4f changed = math::to_engine_matrix(kExportBasis, math::Matrix4f{transposed});
    for (std::size_t r = 0; r < 3U; ++r) {
      for (std::size_t c = 0; c < 4U; ++c) {
        bone.inverse_bind.at((r * 4U) + c) = changed.m.at(c).at(r);
      }
    }
    out.skeleton.bones.push_back(std::move(bone));
  }
  if (roots != 1U) {
    out.failure = fail(StageImportError::GlbInvalid, motion.clips[0].file + " roots");
    return out;
  }
  for (std::size_t c = 0; c < motion.clips.size(); ++c) {
    const StageGimmickClip& clip = motion.clips[c];
    ClipTable table;
    table.rate = clip.rate;
    table.bones = motion.joints;
    table.animated = motion.joints;
    ExportedClip record;
    record.name = clip.name;
    record.file = clip.file;
    record.frames = clip.frames;
    record.loops = true;
    const ClipImport imported = import_clip(table, record, clip_glbs[c]);
    if (!imported.failure.ok()) {
      out.failure = fail(StageImportError::GlbInvalid, clip.file + ": " + imported.failure.where);
      return out;
    }
    out.clips.push_back(imported.clip);
  }
  return out;
}

} // namespace bw::content_converter

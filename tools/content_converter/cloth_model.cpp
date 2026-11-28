#include "cloth_model.hpp"

#include "bw/animation/pose.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/cloth_conversion.hpp"
#include "bw/content_converter/rig_text.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bytes.hpp"
#include "cloth_geometry.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of cloth_model.hpp.
//
// Readings of conversion.hpp's "Cloth and bodies" that the code encodes:
//   A vertex is one of a group's, numbered across the groups in group then
//   vertex order; its bones are its draw's bone map entries at its slots,
//   its weights the weight bytes over 255, its draw the first of the
//   group's draws whose indices name it. A triangle is three consecutive
//   indices of a draw's range, each plus the draw's base vertex. A
//   triangle belongs to the first garment, in statement order, one of whose
//   sway bones a vertex of it is on. A garment's surface and the body
//   surface hold the vertices their triangles name, in vertex order.
//   Several garments' sheets follow one another in statement order. A
//   garment's fixed vertices on W are judged by its own sway bones. A model
//   with no garment triangle returns before the bodies are fitted, so it
//   gets neither a cloth nor a bodies asset and no failure.
//   A vertex with no tangent passes a zero tangent to the binding.
//   Step 12's copy and the garment vertex it copies are compared by the
//   bits of their positions and by their weighted bones, each with its
//   weight, in bone order: the bones as each vertex's draw maps them, a
//   slot of weight 0 not counted. A copy is of a vertex a garment triangle
//   names, never of another copy.
//   A reference bone that cannot be found (no weight above 0) fails the
//   model as ClothNoReferenceBone; the sheet's weights never reach it.
namespace bw::content_converter {

namespace {

using geometry::VertexAttribute;
using geometry::VertexElementType;

struct Attribute {
  std::vector<std::byte>* stream{};
  std::uint32_t stride{};
  std::uint32_t offset{};
  VertexElementType type{VertexElementType::Float3};
};

std::optional<Attribute> attribute(MeshGroupData& g, VertexAttribute which) {
  for (std::uint8_t a = 0; a < g.layout.attribute_count; ++a) {
    const geometry::VertexAttributeDescription& d = g.layout.attributes[a];
    if (d.attribute == which) {
      return Attribute{d.stream == 0 ? &g.stream0 : &g.stream1, g.layout.streams[d.stream].stride,
                       d.offset, d.type};
    }
  }
  return std::nullopt;
}

// The span<const bool> the rule functions take, from a vector<bool>.
class Flags {
public:
  explicit Flags(const std::vector<bool>& flags)
      : data_(std::make_unique<bool[]>(flags.size())), size_(flags.size()) {
    for (std::size_t k = 0; k < size_; ++k) {
      data_[k] = flags[k];
    }
  }
  [[nodiscard]] std::span<const bool> view() const noexcept { return {data_.get(), size_}; }

private:
  std::unique_ptr<bool[]> data_;
  std::size_t size_;
};

std::size_t at(const Attribute& a, std::uint32_t v) {
  return (std::size_t{v} * a.stride) + a.offset;
}

// A three-component attribute as floats; no value for a type that does not
// hold three.
std::optional<std::array<float, 3>> read3(const Attribute& a, std::uint32_t v) {
  const std::span<const std::byte> s(*a.stream);
  const std::size_t o = at(a, v);
  if (a.type == VertexElementType::Float3) {
    return std::array<float, 3>{bytes::f32(s, o), bytes::f32(s, o + 4U), bytes::f32(s, o + 8U)};
  }
  if (a.type == VertexElementType::Short4Norm) {
    std::array<float, 3> out{};
    for (std::size_t k = 0; k < 3U; ++k) {
      const auto c = static_cast<std::int16_t>(bytes::u16(s, o + (2U * k)));
      out[k] = std::max(-1.0F, static_cast<float>(c) / 32767.0F);
    }
    return out;
  }
  return std::nullopt;
}

struct Vertex {
  std::uint32_t group{};
  std::uint32_t local{};
  // The first of the group's draws whose indices name it, then the others.
  std::vector<std::uint32_t> draws{};
  std::array<float, 3> position{};
  std::array<float, 3> normal{};
  std::array<float, 3> tangent{};
  SurfaceWeights weights{};
  // A bone slot past its draw's bone map, or a draw naming no bone map.
  bool slot_invalid{};
};

struct ModelGeometry {
  std::vector<Vertex> vertices{};
  std::vector<std::array<std::uint32_t, 3>> triangles{};
  // One a triangle: the draw it comes from.
  std::vector<std::uint32_t> triangle_draws{};
  // Per group: empty, or why its attributes cannot feed the rules.
  std::vector<std::string> group_invalid{};
  std::string failure{};
};

std::string input_invalid(const std::string& reason) {
  return "cloth: ClothInputInvalid " + reason;
}

ModelGeometry model_geometry(MeshAssetData& mesh) {
  ModelGeometry out;
  out.group_invalid.resize(mesh.groups.size());
  for (std::uint32_t g = 0; g < mesh.groups.size(); ++g) {
    MeshGroupData& group = mesh.groups[g];
    const std::optional<Attribute> position = attribute(group, VertexAttribute::Position);
    const std::optional<Attribute> normal = attribute(group, VertexAttribute::Normal);
    const std::optional<Attribute> tangent = attribute(group, VertexAttribute::Tangent);
    const std::optional<Attribute> slots = attribute(group, VertexAttribute::BoneSlots);
    const std::optional<Attribute> weights = attribute(group, VertexAttribute::BoneWeights);
    const auto base = static_cast<std::uint32_t>(out.vertices.size());
    out.vertices.resize(out.vertices.size() + group.vertex_count);
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      const geometry::MeshDrawRecord& draw = mesh.draws[d];
      if (std::uint64_t{draw.first_index} + draw.index_count > group.indices.size()) {
        out.failure = input_invalid("draw " + std::to_string(d) + "'s indices run past group " +
                                    std::to_string(g) + "'s");
        return out;
      }
      for (std::uint64_t i = draw.first_index;
           i + 2U < std::uint64_t{draw.first_index} + draw.index_count; i += 3U) {
        std::array<std::uint32_t, 3> t{};
        for (std::size_t k = 0; k < 3U; ++k) {
          const std::uint64_t v = std::uint64_t{draw.base_vertex} + group.indices[i + k];
          if (v >= group.vertex_count) {
            out.failure = input_invalid("a triangle of draw " + std::to_string(d) +
                                        " names a vertex past group " + std::to_string(g));
            return out;
          }
          std::vector<std::uint32_t>& named = out.vertices[base + v].draws;
          if (std::find(named.begin(), named.end(), d) == named.end()) {
            named.push_back(d);
          }
          t[k] = base + static_cast<std::uint32_t>(v);
        }
        out.triangles.push_back(t);
        out.triangle_draws.push_back(d);
      }
    }
    std::string& invalid = out.group_invalid[g];
    if (!position || !normal) {
      invalid = "group " + std::to_string(g) + " has no Position or Normal attribute";
    } else if (!slots || !weights || slots->type != VertexElementType::UByte4 ||
               weights->type != VertexElementType::UByte4Norm) {
      invalid = "group " + std::to_string(g) +
                " has no BoneSlots or BoneWeights of the types the conversion reads";
    }
    for (std::uint32_t v = 0; v < group.vertex_count; ++v) {
      Vertex& vertex = out.vertices[base + v];
      vertex.group = g;
      vertex.local = v;
      if (!invalid.empty()) {
        continue;
      }
      const std::optional<std::array<float, 3>> p = read3(*position, v);
      const std::optional<std::array<float, 3>> n = read3(*normal, v);
      if (!p || !n) {
        invalid = "group " + std::to_string(g) +
                  " has a position or normal type the conversion does not read";
        continue;
      }
      vertex.position = *p;
      vertex.normal = cloth_detail::to_f3(cloth_detail::unit(cloth_detail::to_d3(*n)));
      if (tangent) {
        if (const std::optional<std::array<float, 3>> t = read3(*tangent, v)) {
          vertex.tangent = cloth_detail::to_f3(cloth_detail::unit(cloth_detail::to_d3(*t)));
        }
      }
      if (vertex.draws.empty()) {
        continue; // No triangle names it.
      }
      const std::uint32_t map = mesh.draws[vertex.draws.front()].bone_map;
      for (std::size_t k = 0; k < 4U; ++k) {
        const std::uint32_t slot = bytes::u8(*slots->stream, at(*slots, v) + k);
        const std::uint32_t byte = bytes::u8(*weights->stream, at(*weights, v) + k);
        if (byte == 0U) {
          continue;
        }
        if (map >= mesh.bone_maps.size() || slot >= mesh.bone_maps[map].size()) {
          vertex.slot_invalid = true;
          continue;
        }
        vertex.weights.bones[k] = mesh.bone_maps[map][slot];
        vertex.weights.weights[k] = static_cast<float>(byte) / 255.0F;
      }
    }
  }
  return out;
}

// conversion.hpp's ClothInputInvalid over the model's triangles: a slot past
// its draw's bone map or a bone past the skeleton on any vertex a triangle
// names, and a group with unreadable attributes holding a garment or body
// triangle. Empty when the input holds.
std::string input_failure(const ModelGeometry& model, std::size_t bone_count,
                          std::span<const std::array<std::uint32_t, 3>> used) {
  for (const std::array<std::uint32_t, 3>& t : model.triangles) {
    for (const std::uint32_t v : t) {
      const Vertex& vertex = model.vertices[v];
      if (vertex.slot_invalid) {
        return input_invalid("a bone slot of vertex " + std::to_string(vertex.local) +
                             " of group " + std::to_string(vertex.group) +
                             " is past its draw's bone map");
      }
      for (std::size_t k = 0; k < vertex.weights.bones.size(); ++k) {
        if (vertex.weights.weights[k] > 0.0F && vertex.weights.bones[k] >= bone_count) {
          return input_invalid("bone " + std::to_string(vertex.weights.bones[k]) + " of vertex " +
                               std::to_string(vertex.local) + " of group " +
                               std::to_string(vertex.group) + " is past the skeleton");
        }
      }
    }
  }
  for (const std::array<std::uint32_t, 3>& t : used) {
    const std::string& invalid = model.group_invalid[model.vertices[t[0]].group];
    if (!invalid.empty()) {
      return input_invalid(invalid);
    }
  }
  return {};
}

// Whether each bone's bind transform has a three-by-three part of
// determinant other than 0; the first bone that does not, or none.
std::optional<std::size_t> singular_bind(std::span<const float> bind, std::size_t bones) {
  for (std::size_t b = 0; b < bones; ++b) {
    const std::span<const float> m = bind.subspan(b * kClothTransformFloats, kClothTransformFloats);
    const auto at = [&](std::size_t r, std::size_t c) {
      return static_cast<double>(m[(r * 4U) + c]);
    };
    const double det = (at(0, 0) * ((at(1, 1) * at(2, 2)) - (at(1, 2) * at(2, 1)))) -
                       (at(0, 1) * ((at(1, 0) * at(2, 2)) - (at(1, 2) * at(2, 0)))) +
                       (at(0, 2) * ((at(1, 0) * at(2, 1)) - (at(1, 1) * at(2, 0))));
    if (det == 0.0) {
      return b;
    }
  }
  return std::nullopt;
}

bool on_any(const SurfaceWeights& w, const std::vector<bool>& flags) {
  for (std::size_t k = 0; k < w.bones.size(); ++k) {
    if (w.weights[k] > 0.0F && w.bones[k] < flags.size() && flags[w.bones[k]]) {
      return true;
    }
  }
  return false;
}

// The surface of `triangles` over the model's vertices; `used` receives
// the model vertex of each surface vertex.
Surface surface_of(const ModelGeometry& model,
                   const std::vector<std::array<std::uint32_t, 3>>& triangles,
                   std::vector<std::uint32_t>& used) {
  std::set<std::uint32_t> named;
  for (const std::array<std::uint32_t, 3>& t : triangles) {
    named.insert(t.begin(), t.end());
  }
  used.assign(named.begin(), named.end());
  std::vector<std::uint32_t> local(model.vertices.size(), 0);
  Surface s;
  for (std::uint32_t i = 0; i < used.size(); ++i) {
    const Vertex& v = model.vertices[used[i]];
    local[used[i]] = i;
    s.positions.push_back(v.position);
    s.normals.push_back(v.normal);
    s.weights.push_back(v.weights);
  }
  for (const std::array<std::uint32_t, 3>& t : triangles) {
    s.triangles.push_back({local[t[0]], local[t[1]], local[t[2]]});
  }
  return s;
}

// A vertex's place and weights as step 12 compares them: the bits of its
// position, -0 taken as 0 so positions equal as numbers are one, and its
// weighted bones with their weights in bone order.
struct PlaceKey {
  std::array<std::uint32_t, 3> position{};
  std::vector<std::pair<std::uint32_t, float>> weights{};
  auto operator<=>(const PlaceKey&) const = default;
};

PlaceKey place_key(const Vertex& v) {
  PlaceKey key;
  for (std::size_t k = 0; k < 3U; ++k) {
    key.position[k] = v.position[k] == 0.0F ? 0U : std::bit_cast<std::uint32_t>(v.position[k]);
  }
  for (std::size_t k = 0; k < v.weights.bones.size(); ++k) {
    if (v.weights.weights[k] > 0.0F) {
      key.weights.emplace_back(v.weights.bones[k], v.weights.weights[k]);
    }
  }
  std::sort(key.weights.begin(), key.weights.end());
  return key;
}

// Step 12's copies: the vertices outside `garment` (the vertices the
// garment triangles name, sorted) that a triangle of a draw `garment_draws`
// marks names and that share the place and weights of one in `garment`, in
// vertex order.
std::vector<std::uint32_t> garment_copies(const ModelGeometry& model,
                                          const std::vector<std::uint32_t>& garment,
                                          const std::vector<bool>& garment_draws) {
  std::set<PlaceKey> originals;
  for (const std::uint32_t v : garment) {
    originals.insert(place_key(model.vertices[v]));
  }
  std::vector<std::uint32_t> copies;
  for (std::uint32_t v = 0; v < model.vertices.size(); ++v) {
    const Vertex& vertex = model.vertices[v];
    const bool in_garment_draw = std::any_of(vertex.draws.begin(), vertex.draws.end(),
                                             [&](std::uint32_t d) { return garment_draws[d]; });
    if (in_garment_draw && !std::binary_search(garment.begin(), garment.end(), v) &&
        originals.contains(place_key(vertex))) {
      copies.push_back(v);
    }
  }
  return copies;
}

void append(Surface& to, const Surface& from) {
  const auto base = static_cast<std::uint32_t>(to.positions.size());
  to.positions.insert(to.positions.end(), from.positions.begin(), from.positions.end());
  to.normals.insert(to.normals.end(), from.normals.begin(), from.normals.end());
  to.weights.insert(to.weights.end(), from.weights.begin(), from.weights.end());
  for (const std::array<std::uint32_t, 3>& t : from.triangles) {
    to.triangles.push_back({base + t[0], base + t[1], base + t[2]});
  }
}

std::string piece_text(std::string_view name, std::uint32_t index, std::string_view what) {
  return "cloth: " + std::string(name) + " " + std::string(what) + " " + std::to_string(index);
}

// The constants cloth_asset.hpp's layout gives beside each field; the
// garment's (gravity, damping, the linear velocity scale and its noise) are
// set from the description (cloth_conversion.hpp, rule 15).
cloth::ClothConstantsRecord default_constants() {
  cloth::ClothConstantsRecord c{};
  c.density = 0.35F;
  c.min_particle_mass = 0.0001F;
  c.edge_stiffness = 1.0F;
  c.bending_stiffness = 1.0F;
  c.area_stiffness = 1.0F;
  c.buckling_ratio = 0.5F;
  c.buckling_stiffness = 0.9F;
  c.tether_stiffness = 1.0F;
  c.tether_scale = 1.0F;
  c.collision_thickness = 0.01F;
  c.friction = 0.8F;
  c.drag = 0.035F;
  c.lift = 0.035F;
  c.air_density = 1.225F;
  c.angular_velocity_scale = 0.75F;
  c.iterations = 1;
  c.max_iterations = 6;
  c.substeps = 1;
  return c;
}

} // namespace

ModelCloth convert_model_cloth(const RigDescription& description, float body_min_size,
                               const SkeletonAssetData& skeleton, std::string_view mesh_id,
                               MeshAssetData& mesh) {
  ModelCloth out;
  // The skeleton: parents, names and bind transforms in model space.
  SkeletonAssetData bound = skeleton;
  bound.bind_block = animation::BindBlock::B;
  EncodeFailure encode{};
  const std::vector<std::byte> skeleton_bytes = encode_skeleton_asset(bound, encode);
  animation::SkeletonAssetView view;
  animation::Skeleton built;
  if (!encode.ok() ||
      animation::decode_skeleton_asset(skeleton_bytes, view).error !=
          animation::SkeletonAssetError::None ||
      !animation::make_skeleton(view, built).ok()) {
    out.failure = input_invalid("the skeleton gives no bind pose");
    return out;
  }
  const std::size_t bone_count = built.parents.size();
  if (const std::optional<std::size_t> singular = singular_bind(built.bind, bone_count)) {
    out.failure = input_invalid("the bind transform of bone " + std::to_string(*singular) +
                                " is not invertible");
    return out;
  }
  std::vector<std::vector<bool>> sway(description.garments.size(),
                                      std::vector<bool>(bone_count, false));
  std::vector<bool> chain(bone_count, false);
  for (std::size_t b = 0; b < bone_count; ++b) {
    for (std::size_t g = 0; g < description.garments.size(); ++g) {
      for (const std::string& prefix : description.garments[g].prefixes) {
        if (built.names[b].starts_with(prefix)) {
          sway[g][b] = true;
        }
      }
    }
    for (const RigTextChain& c : description.chains) {
      for (const RigTextNode& node : c.nodes) {
        chain[b] = chain[b] || (!node.bone.empty() && node.bone == built.names[b]);
      }
    }
  }

  MeshAssetData written = mesh;
  ModelGeometry model = model_geometry(written);
  if (!model.failure.empty()) {
    out.failure = model.failure;
    return out;
  }

  // 1. Garments and the body surface.
  std::vector<std::vector<std::array<std::uint32_t, 3>>> garment_triangles(
      description.garments.size());
  std::vector<std::array<std::uint32_t, 3>> body_triangles;
  std::vector<std::uint32_t> body_draws;
  std::vector<bool> garment_draws(written.draws.size(), false);
  for (std::size_t ti = 0; ti < model.triangles.size(); ++ti) {
    const std::array<std::uint32_t, 3>& t = model.triangles[ti];
    bool claimed = false;
    for (std::size_t g = 0; g < description.garments.size() && !claimed; ++g) {
      if (std::any_of(t.begin(), t.end(), [&](std::uint32_t v) {
            return on_any(model.vertices[v].weights, sway[g]);
          })) {
        garment_triangles[g].push_back(t);
        garment_draws[model.triangle_draws[ti]] = true;
        claimed = true;
      }
    }
    if (!claimed && std::none_of(t.begin(), t.end(), [&](std::uint32_t v) {
          return on_any(model.vertices[v].weights, chain);
        })) {
      body_triangles.push_back(t);
      body_draws.push_back(model.triangle_draws[ti]);
    }
  }
  const bool any_garment = std::any_of(garment_triangles.begin(), garment_triangles.end(),
                                       [](const auto& list) { return !list.empty(); });
  if (!any_garment) {
    return out;
  }
  std::vector<std::array<std::uint32_t, 3>> used_triangles = body_triangles;
  for (const auto& list : garment_triangles) {
    used_triangles.insert(used_triangles.end(), list.begin(), list.end());
  }
  if (std::string failure = input_failure(model, bone_count, used_triangles); !failure.empty()) {
    out.failure = std::move(failure);
    return out;
  }
  std::vector<std::uint32_t> body_vertices;
  const Surface body = surface_of(model, body_triangles, body_vertices);

  // 2 to 6. Per garment: one layer and the weld (W), the fixed vertices
  // and L on W, and the simulation sheet; the sheets in statement order are
  // the model's one particle set.
  Surface sheet;
  std::vector<bool> fixed;
  std::vector<std::uint32_t> rendered_vertices;
  struct Range {
    std::size_t first;
    std::size_t count;
    float cone;
  };
  std::vector<Range> ranges;
  std::vector<SimulationSheet> garment_sheets;
  for (std::size_t g = 0; g < description.garments.size(); ++g) {
    if (garment_triangles[g].empty()) {
      continue;
    }
    std::vector<std::uint32_t> used;
    const Surface garment = surface_of(model, garment_triangles[g], used);
    rendered_vertices.insert(rendered_vertices.end(), used.begin(), used.end());
    const Surface w =
        weld_sheet(one_layer(garment, BodyAxis{{0.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}}));
    const std::vector<bool> w_fixed = fixed_vertices(w, Flags(sway[g]).view());
    const std::vector<float> distances = distances_from_fixed(w, Flags(w_fixed).view());
    SimulationSheet sampled;
    if (const ClothConversionFailure f = simulation_sheet(w, distances, sampled); !f.ok()) {
      out.failure = "cloth: SheetEmpty garment " + description.garments[g].name;
      return out;
    }
    ranges.push_back({sheet.positions.size(), sampled.surface.positions.size(),
                      description.garments[g].cone_degrees});
    append(sheet, sampled.surface);
    fixed.insert(fixed.end(), sampled.fixed.begin(), sampled.fixed.end());
    garment_sheets.push_back(std::move(sampled));
  }
  std::sort(rendered_vertices.begin(), rendered_vertices.end());
  rendered_vertices.erase(std::unique(rendered_vertices.begin(), rendered_vertices.end()),
                          rendered_vertices.end());
  if (sheet.positions.size() > cloth::kMaxClothParticles) {
    out.failure = "cloth: ClothTooManyParticles " + std::to_string(sheet.positions.size());
    return out;
  }

  // 7. Weights: the fixed particles keep the weights rule 12 gave them.
  const Flags fixed_flags(fixed);
  std::vector<SurfaceWeights> weights;
  if (const ClothConversionFailure f = sheet_weights(sheet, fixed_flags.view(), body, weights);
      !f.ok()) {
    out.failure = f.error == ClothConversionError::WeightsUnsolved
                      ? piece_text("WeightsUnsolved", f.index, "particle")
                      : piece_text("PieceUnmatched", f.index, "piece");
    return out;
  }
  // 8. The kinematic set is the fixed particles; max distances, each
  // garment's sheet by its cone, along that sheet.
  std::vector<float> max_distance(sheet.positions.size(), 0.0F);
  for (std::size_t r = 0; r < ranges.size(); ++r) {
    const Flags part(garment_sheets[r].fixed);
    std::vector<float> distances;
    if (const ClothConversionFailure f =
            max_distances(garment_sheets[r].surface, part.view(), ranges[r].cone, distances);
        !f.ok()) {
      out.failure = piece_text("PieceNotFixed",
                               static_cast<std::uint32_t>(ranges[r].first + f.index), "piece");
      return out;
    }
    std::copy(distances.begin(), distances.end(),
              max_distance.begin() + static_cast<std::ptrdiff_t>(ranges[r].first));
  }

  // 9. Backstops against the body surface and the bodies as fitted.
  std::vector<cloth::BodyRecord> fitted;
  if (!fit_bodies(built.parents, built.bind, body, body_min_size, fitted).ok()) {
    out.failure = "cloth: NoBody";
    return out;
  }
  std::vector<BindCapsule> capsules;
  capsules.reserve(fitted.size());
  for (const cloth::BodyRecord& b : fitted) {
    capsules.push_back(cloth_detail::body_at_bind(b, built.bind));
  }
  const std::vector<Backstop> stops = backstops(sheet, body, capsules);
  // 10. Tethers. 11. Reference bone.
  const std::vector<cloth::ClothTetherRecord> ties = tethers(sheet, fixed_flags.view());
  const std::optional<std::uint32_t> reference = reference_bone(built.parents, weights);
  if (!reference) {
    out.failure = "cloth: ClothNoReferenceBone";
    return out;
  }

  // 12. The rendered vertices, both layers, and each copy of one.
  const std::vector<std::uint32_t> copies = garment_copies(model, rendered_vertices, garment_draws);
  rendered_vertices.insert(rendered_vertices.end(), copies.begin(), copies.end());
  std::vector<RenderedVertex> rendered;
  rendered.reserve(rendered_vertices.size());
  for (const std::uint32_t v : rendered_vertices) {
    const Vertex& vertex = model.vertices[v];
    rendered.push_back({vertex.position, vertex.normal, vertex.tangent});
  }
  const std::vector<RenderedBinding> bindings = render_binding(rendered, sheet, fixed_flags.view());
  // The vertices' bone weights and the draws' bone maps stay as the mesh
  // states them (rule 9a); only the binding records are written.
  for (std::size_t r = 0; r < rendered_vertices.size(); ++r) {
    const Vertex& vertex = model.vertices[rendered_vertices[r]];
    MeshGroupData& group = written.groups[vertex.group];
    if (group.cloth_binding.empty()) {
      geometry::MeshClothBindingRecord skinned{};
      skinned.blend = 1.0F;
      group.cloth_binding.assign(group.vertex_count, skinned);
    }
    group.cloth_binding[vertex.local] = bindings[r].binding;
  }
  written.cloth_id = std::string(mesh_id) + ".cloth";

  // 13. Bodies: under the garment, then those in its reach.
  BodiesAssetData kept;
  const std::vector<cloth::BodyRecord> under =
      fit_under_garment(fitted, built.parents, built.bind, body, sheet, fixed_flags.view(),
                        default_constants().collision_thickness);
  if (!bodies_in_reach(under, built.bind, sheet, max_distance, kept.bodies).ok()) {
    out.failure = "cloth: NoBody";
    return out;
  }

  // 14. The collider and each particle's collision thickness. Rule 16's
  // precondition: every body vertex's weights sum to 1.
  for (std::size_t v = 0; v < body.weights.size(); ++v) {
    float sum = 0.0F;
    for (const float w : body.weights[v].weights) {
      sum += w;
    }
    if (!(std::fabs(sum - 1.0F) <= 0.0001F)) {
      out.failure = input_invalid("a body vertex's weights sum to " + std::to_string(sum));
      return out;
    }
  }
  ColliderSurface collider;
  body_collider(body, body_draws, built.parents, built.bind, sheet, max_distance,
                default_constants().collision_thickness, collider);
  const std::vector<float> thickness =
      collision_thicknesses(sheet, collider, default_constants().collision_thickness);
  kept.collider_vertices = collider.vertices;
  kept.collider_triangles = collider.triangles;

  // The cloth asset.
  ClothAssetData cloth;
  cloth.constants = default_constants();
  const RigTextGarment& g = description.garments.front();
  const GarmentConstants garment =
      garment_constants({g.gravity, g.damping, g.world_damping, g.world_damping_noise_slope,
                         g.world_damping_noise_offset});
  cloth.constants.gravity = garment.gravity;
  cloth.constants.damping = garment.damping;
  cloth.constants.linear_velocity_scale = garment.linear_velocity_scale;
  cloth.constants.linear_velocity_noise_slope = garment.linear_velocity_noise_slope;
  cloth.constants.linear_velocity_noise_offset = garment.linear_velocity_noise_offset;
  cloth.constants.reference_bone = *reference;
  cloth.constants.wind = {description.cloth_wind[0], description.cloth_wind[1],
                          -description.cloth_wind[2]};
  for (std::size_t v = 0; v < sheet.positions.size(); ++v) {
    cloth::ClothParticleRecord p{};
    p.bind_position = sheet.positions[v];
    p.bind_normal = sheet.normals[v];
    p.max_distance = max_distance[v];
    p.collision_thickness = thickness[v];
    p.backstop_distance = stops[v].distance;
    p.backstop_radius = stops[v].radius;
    p.bones = weights[v].bones;
    p.weights = weights[v].weights;
    cloth.particles.push_back(p);
  }
  for (const std::array<std::uint32_t, 3>& t : sheet.triangles) {
    cloth.triangles.push_back({t});
  }
  cloth.tethers = ties;
  cloth.bodies_id = std::string(mesh_id) + ".bodies";
  out.cloth = std::move(cloth);
  out.bodies = std::move(kept);
  mesh = std::move(written);
  return out;
}

} // namespace bw::content_converter

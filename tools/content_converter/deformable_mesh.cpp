#include "deformable_mesh.hpp"

#include "bw/content_converter/asset_data.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bytes.hpp"
#include "half_float.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

// Responsibility: the out-of-line part of deformable_mesh.hpp.
//
// Readings of the two rules that the code encodes:
//   Normal delta. A triangle is three consecutive indices of a draw of the
//   group, each plus the draw's base vertex. "At the same rest position"
//   is equality of the three stored floats, with -0 equal to +0. A
//   triangle counts once for each distinct position its corners have, so
//   a triangle with two corners at one position adds its normal there
//   once. A triangle whose cross product has zero or non-finite length
//   adds nothing; a sum of zero length gives the normal zero. Arithmetic is
//   in double over the floats the halves decode to, in draw then triangle
//   order; the delta is rounded to the nearest half, ties to even, and the
//   fourth half is 0.0. A vertex outside every triangle has a zero delta
//   even when another vertex at its position is used.
//   Stream split. Attribute entries keep their place in the layout's
//   table; only their stream and offset change. Stream 0 is packed
//   Position, Normal, Tangent from offset 0, stream 1 the others in table
//   order from offset 0, each stride the sum of its elements' sizes.
//   Bone weights. The rule reads a BoneWeights attribute of four bytes
//   (UByte4 or UByte4Norm) wherever the layout places it; the largest is
//   taken among the rescaled bytes, the first of equals.
namespace bw::content_converter {

namespace {

using geometry::VertexAttribute;
using geometry::VertexElementType;

struct Vec3 {
  double x{};
  double y{};
  double z{};
};

Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 cross(const Vec3& a, const Vec3& b) {
  return {(a.y * b.z) - (a.z * b.y), (a.z * b.x) - (a.x * b.z), (a.x * b.y) - (a.y * b.x)};
}

// The unit vector along `v`, or zero when its length is zero or not finite.
Vec3 unit(const Vec3& v) {
  const double length = std::sqrt((v.x * v.x) + (v.y * v.y) + (v.z * v.z));
  if (!(length > 0.0) || !std::isfinite(length)) {
    return {};
  }
  return {v.x / length, v.y / length, v.z / length};
}

std::optional<geometry::VertexAttributeDescription> find_attribute(const MeshGroupData& group,
                                                                   VertexAttribute attribute) {
  for (std::uint8_t a = 0; a < group.layout.attribute_count; ++a) {
    if (group.layout.attributes[a].attribute == attribute) {
      return group.layout.attributes[a];
    }
  }
  return std::nullopt;
}

bool is_deformable(const MeshGroupData& group) {
  return group.morph_set != geometry::kNoMorphSet ||
         find_attribute(group, VertexAttribute::BoneSlots).has_value();
}

// The normal of every vertex from `positions` over the group's triangles,
// by position class: the normalized sum of the unit normals of the
// triangles touching the class.
std::vector<Vec3> vertex_normals(const std::vector<std::array<std::uint32_t, 3>>& triangles,
                                 const std::vector<std::uint32_t>& class_of,
                                 std::uint32_t class_count, const std::vector<Vec3>& positions) {
  std::vector<Vec3> sums(class_count);
  for (const std::array<std::uint32_t, 3>& t : triangles) {
    const Vec3 n =
        unit(cross(positions[t[1]] - positions[t[0]], positions[t[2]] - positions[t[0]]));
    const std::array<std::uint32_t, 3> c{class_of[t[0]], class_of[t[1]], class_of[t[2]]};
    sums[c[0]] = sums[c[0]] + n;
    if (c[1] != c[0]) {
      sums[c[1]] = sums[c[1]] + n;
    }
    if (c[2] != c[0] && c[2] != c[1]) {
      sums[c[2]] = sums[c[2]] + n;
    }
  }
  std::vector<Vec3> normals(class_of.size());
  for (std::size_t v = 0; v < class_of.size(); ++v) {
    normals[v] = unit(sums[class_of[v]]);
  }
  return normals;
}

void write_half(std::vector<std::byte>& bytes, std::size_t at, double value) {
  const std::uint16_t bits = half::from_float(static_cast<float>(value));
  bytes[at] = static_cast<std::byte>(bits & 0xFFU);
  bytes[at + 1U] = static_cast<std::byte>(bits >> 8U);
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Developer/SkeletalMeshUtilitiesCommon/Private/LODUtilities.cpp:3118-3158
void write_morph_normal_deltas(const MeshAssetData& mesh,
                               std::vector<MorphTargetsData>& morph_sets) {
  for (MorphTargetsData& set : morph_sets) {
    if (set.group >= mesh.groups.size()) {
      continue;
    }
    const MeshGroupData& group = mesh.groups[set.group];
    const std::optional<geometry::VertexAttributeDescription> position =
        find_attribute(group, VertexAttribute::Position);
    if (!position || position->type != VertexElementType::Float3 ||
        set.vertex_count != group.vertex_count) {
      continue;
    }
    const std::uint32_t vertices = group.vertex_count;
    const std::span<const std::byte> stream = position->stream == 0 ? group.stream0 : group.stream1;
    const std::size_t stride = group.layout.streams[position->stream].stride;
    std::vector<Vec3> rest(vertices);
    std::map<std::array<std::uint32_t, 3>, std::uint32_t> classes;
    std::vector<std::uint32_t> class_of(vertices);
    for (std::uint32_t v = 0; v < vertices; ++v) {
      const std::size_t at = (v * stride) + position->offset;
      const std::array<float, 3> p{bytes::f32(stream, at) + 0.0F,
                                   bytes::f32(stream, at + 4U) + 0.0F,
                                   bytes::f32(stream, at + 8U) + 0.0F};
      rest[v] = {p[0], p[1], p[2]};
      const std::array<std::uint32_t, 3> key{std::bit_cast<std::uint32_t>(p[0]),
                                             std::bit_cast<std::uint32_t>(p[1]),
                                             std::bit_cast<std::uint32_t>(p[2])};
      class_of[v] = classes.emplace(key, static_cast<std::uint32_t>(classes.size())).first->second;
    }
    std::vector<std::array<std::uint32_t, 3>> triangles;
    std::vector<bool> used(vertices, false);
    for (std::uint32_t d = group.first_draw;
         d < group.first_draw + group.draw_count && d < mesh.draws.size(); ++d) {
      const geometry::MeshDrawRecord& draw = mesh.draws[d];
      for (std::uint64_t i = draw.first_index;
           i + 2U < std::uint64_t{draw.first_index} + draw.index_count &&
           i + 2U < group.indices.size();
           i += 3U) {
        const std::array<std::uint32_t, 3> t{draw.base_vertex + group.indices[i],
                                             draw.base_vertex + group.indices[i + 1U],
                                             draw.base_vertex + group.indices[i + 2U]};
        if (t[0] >= vertices || t[1] >= vertices || t[2] >= vertices) {
          continue;
        }
        triangles.push_back(t);
        used[t[0]] = used[t[1]] = used[t[2]] = true;
      }
    }
    const auto class_count = static_cast<std::uint32_t>(classes.size());
    const std::vector<Vec3> rest_normals = vertex_normals(triangles, class_of, class_count, rest);
    for (MorphTargetData& target : set.targets) {
      if (target.deltas.size() != std::size_t{vertices} * geometry::kMorphDeltaBytes) {
        continue;
      }
      std::vector<Vec3> shaped(vertices);
      for (std::uint32_t v = 0; v < vertices; ++v) {
        const std::size_t at = std::size_t{v} * geometry::kMorphDeltaBytes;
        const Vec3 delta{
            half::to_float(static_cast<std::uint16_t>(bytes::u16(target.deltas, at))),
            half::to_float(static_cast<std::uint16_t>(bytes::u16(target.deltas, at + 2U))),
            half::to_float(static_cast<std::uint16_t>(bytes::u16(target.deltas, at + 4U)))};
        shaped[v] = rest[v] + delta;
      }
      const std::vector<Vec3> shaped_normals =
          vertex_normals(triangles, class_of, class_count, shaped);
      for (std::uint32_t v = 0; v < vertices; ++v) {
        const std::size_t at = (std::size_t{v} * geometry::kMorphDeltaBytes) + 8U;
        const Vec3 delta = used[v] ? shaped_normals[v] - rest_normals[v] : Vec3{};
        write_half(target.deltas, at, delta.x);
        write_half(target.deltas, at + 2U, delta.y);
        write_half(target.deltas, at + 4U, delta.z);
        write_half(target.deltas, at + 6U, 0.0);
      }
    }
  }
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/GPUSkinCache.cpp:296-358
void split_deformable_streams(MeshAssetData& mesh) {
  for (MeshGroupData& group : mesh.groups) {
    if (!is_deformable(group)) {
      continue;
    }
    geometry::VertexStreamLayout layout = group.layout;
    const auto moving = [](VertexAttribute a) {
      return a == VertexAttribute::Position || a == VertexAttribute::Normal ||
             a == VertexAttribute::Tangent;
    };
    std::array<std::uint32_t, 2> stride{};
    for (const VertexAttribute first :
         {VertexAttribute::Position, VertexAttribute::Normal, VertexAttribute::Tangent}) {
      for (std::uint8_t a = 0; a < layout.attribute_count; ++a) {
        if (layout.attributes[a].attribute == first) {
          layout.attributes[a].stream = 0;
          layout.attributes[a].offset = stride[0];
          stride[0] += geometry::element_bytes(layout.attributes[a].type);
        }
      }
    }
    for (std::uint8_t a = 0; a < layout.attribute_count; ++a) {
      if (!moving(layout.attributes[a].attribute)) {
        layout.attributes[a].stream = 1;
        layout.attributes[a].offset = stride[1];
        stride[1] += geometry::element_bytes(layout.attributes[a].type);
      }
    }
    layout.stream_count = 2;
    layout.streams[0].stride = stride[0];
    layout.streams[1].stride = stride[1];
    const std::array<std::vector<std::byte>*, 2> old_streams{&group.stream0, &group.stream1};
    std::array<std::vector<std::byte>, 2> streams{
        std::vector<std::byte>(std::size_t{group.vertex_count} * stride[0]),
        std::vector<std::byte>(std::size_t{group.vertex_count} * stride[1])};
    for (std::uint8_t a = 0; a < layout.attribute_count; ++a) {
      const geometry::VertexAttributeDescription& from = group.layout.attributes[a];
      const geometry::VertexAttributeDescription& to = layout.attributes[a];
      const std::vector<std::byte>& source = *old_streams[from.stream];
      const std::size_t from_stride = group.layout.streams[from.stream].stride;
      const std::size_t bytes = geometry::element_bytes(from.type);
      for (std::size_t v = 0; v < group.vertex_count; ++v) {
        std::copy_n(source.begin() + static_cast<std::ptrdiff_t>((v * from_stride) + from.offset),
                    bytes,
                    streams[to.stream].begin() +
                        static_cast<std::ptrdiff_t>((v * stride[to.stream]) + to.offset));
      }
    }
    group.layout = layout;
    group.stream0 = std::move(streams[0]);
    group.stream1 = std::move(streams[1]);
  }
}

// Source: glTF 2.0 specification, 2021, section 3.7.3.3 "Skinned Mesh Attributes"
void rescale_bone_weights(MeshAssetData& mesh) {
  for (MeshGroupData& group : mesh.groups) {
    const std::optional<geometry::VertexAttributeDescription> weights =
        find_attribute(group, VertexAttribute::BoneWeights);
    if (!weights || (weights->type != VertexElementType::UByte4 &&
                     weights->type != VertexElementType::UByte4Norm)) {
      continue;
    }
    std::vector<std::byte>& stream = weights->stream == 0 ? group.stream0 : group.stream1;
    const std::size_t stride = group.layout.streams[weights->stream].stride;
    for (std::size_t v = 0; v < group.vertex_count; ++v) {
      const std::size_t at = (v * stride) + weights->offset;
      std::array<std::uint32_t, 4> w{};
      std::uint32_t sum = 0;
      for (std::size_t k = 0; k < 4U; ++k) {
        w[k] = std::to_integer<std::uint32_t>(stream[at + k]);
        sum += w[k];
      }
      if (sum == 0U || sum == 255U) {
        continue;
      }
      std::uint32_t total = 0;
      std::size_t largest = 0;
      for (std::size_t k = 0; k < 4U; ++k) {
        w[k] = w[k] * 255U / sum;
        total += w[k];
        largest = w[k] > w[largest] ? k : largest;
      }
      w[largest] += 255U - total;
      for (std::size_t k = 0; k < 4U; ++k) {
        stream[at + k] = static_cast<std::byte>(w[k]);
      }
    }
  }
}

} // namespace bw::content_converter

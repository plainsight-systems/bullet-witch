// The files of an Export command (export.hpp; bw/character_viewer/
// script.hpp, contract 6). Each file is built in memory and written whole,
// so a failure names the file and the OS's text. Floats are written as the
// shortest decimal that reads back as the same float (to_chars, locale
// independent), so the text loses nothing of the bytes read back.
#include "export.hpp"

#include "bw/animation/player.hpp"
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/cloth/simulation.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/skinned_instances.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/model_scene.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace bw::character_viewer {
namespace {

using geometry::VertexAttribute;
using geometry::VertexElementType;

constexpr std::uint32_t kNoVertex = 0xFFFFFFFFU;

void put_float(std::string& out, float value) {
  std::array<char, 32> buffer{};
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  // 32 characters hold the shortest form of any float.
  out.append(buffer.data(), error == std::errc{} ? end : buffer.data());
}

void put_floats(std::string& out, std::span<const float> values) {
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i != 0U) {
      out += ' ';
    }
    put_float(out, values[i]);
  }
}

// A JSON array of the floats.
void put_float_array(std::string& out, std::span<const float> values) {
  out += '[';
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i != 0U) {
      out += ',';
    }
    put_float(out, values[i]);
  }
  out += ']';
}

// IEEE binary16 to binary32; every half is a float.
float half_to_float(std::uint16_t h) {
  const std::uint32_t sign = (static_cast<std::uint32_t>(h) & 0x8000U) << 16U;
  const std::uint32_t exponent = (static_cast<std::uint32_t>(h) >> 10U) & 0x1FU;
  std::uint32_t mantissa = static_cast<std::uint32_t>(h) & 0x3FFU;
  if (exponent == 0U) {
    if (mantissa == 0U) {
      return std::bit_cast<float>(sign);
    }
    std::uint32_t shift = 0;
    while ((mantissa & 0x400U) == 0U) {
      mantissa <<= 1U;
      ++shift;
    }
    mantissa &= 0x3FFU;
    return std::bit_cast<float>(sign | ((113U - shift) << 23U) | (mantissa << 13U));
  }
  if (exponent == 0x1FU) {
    return std::bit_cast<float>(sign | 0x7F800000U | (mantissa << 13U));
  }
  return std::bit_cast<float>(sign | ((exponent + 112U) << 23U) | (mantissa << 13U));
}

// One element at `at` by its type (vertex_streams.hpp, element types);
// unused components are 0. A short4n component is its value over 32767,
// clamped at -1.
std::array<float, 4> decode_element(VertexElementType type, const std::byte* at) {
  std::array<float, 4> value{};
  switch (type) {
  case VertexElementType::Float3:
    std::memcpy(value.data(), at, 12);
    break;
  case VertexElementType::Short4Norm: {
    std::array<std::int16_t, 4> stored{};
    std::memcpy(stored.data(), at, 8);
    for (std::size_t k = 0; k < 4; ++k) {
      value.at(k) = std::max(static_cast<float>(stored.at(k)) / 32767.0F, -1.0F);
    }
    break;
  }
  case VertexElementType::Half2: {
    std::array<std::uint16_t, 2> stored{};
    std::memcpy(stored.data(), at, 4);
    value[0] = half_to_float(stored[0]);
    value[1] = half_to_float(stored[1]);
    break;
  }
  case VertexElementType::UByte4:
  case VertexElementType::UByte4Norm: {
    std::array<std::uint8_t, 4> stored{};
    std::memcpy(stored.data(), at, 4);
    const float scale = type == VertexElementType::UByte4Norm ? 1.0F / 255.0F : 1.0F;
    for (std::size_t k = 0; k < 4; ++k) {
      value.at(k) = static_cast<float>(stored.at(k)) * scale;
    }
    break;
  }
  }
  return value;
}

std::optional<geometry::VertexAttributeDescription>
find_attribute(const geometry::VertexStreamLayout& layout, VertexAttribute attribute) {
  for (std::size_t i = 0; i < layout.attribute_count; ++i) {
    if (layout.attributes.at(i).attribute == attribute) {
      return layout.attributes.at(i);
    }
  }
  return std::nullopt;
}

ExportFailure failed(std::string step, std::string detail) {
  return ExportFailure{std::move(step), std::move(detail)};
}

ExportFailure write_file(const std::filesystem::path& path, const std::string& text) {
  errno = 0;
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (file) {
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.close();
  }
  if (!file) {
    const int error = errno;
    return failed("writing " + path.string(),
                  error != 0 ? std::strerror(error) : "the stream reported an error");
  }
  return {};
}

// One group's stream bytes for position and normal: the copy's range when
// the group has a copy, else the cooked stream the attribute names.
struct GroupSource {
  std::span<const std::byte> position_stream{};
  std::span<const std::byte> normal_stream{};
  std::uint32_t position_stride{};
  std::uint32_t normal_stride{};
};

// The skeleton bone a draw is bound to whole: its clusters' bone, which
// every cluster of the draw holds alike; none when its first cluster holds
// kNoClusterBone or the draw has no cluster.
std::optional<std::uint32_t> draw_bone(const geometry::MeshAssetView& mesh, std::uint32_t draw) {
  for (std::uint32_t c = 0; c < mesh.cluster_count(); ++c) {
    const geometry::MeshClusterRecord cluster = mesh.cluster(c);
    if (cluster.draw == draw) {
      return cluster.bone == geometry::kNoClusterBone ? std::nullopt
                                                      : std::optional<std::uint32_t>(cluster.bone);
    }
  }
  return std::nullopt;
}

// drawn.obj (contract 6): one object per draw of copy 0, in draw order.
ExportFailure write_drawn(const std::filesystem::path& directory,
                          const rendering::ModelScene& scene, std::span<const std::byte> copy,
                          ExportCounts& counts) {
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  const bool fed = scene.has_feed && !scene.feed_ids.empty();
  std::string out = "# character_viewer export: the draws of copy 0 as the frame drew them\n";
  std::uint64_t written_vertices = 0;
  std::uint64_t written_coordinates = 0;
  std::vector<std::uint32_t> remap;
  std::vector<std::uint32_t> order;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const geometry::MeshGroupRecord group = mesh.group(g);
    const geometry::VertexStreamLayout layout = mesh.layout(group);
    const std::optional<geometry::VertexAttributeDescription> position =
        find_attribute(layout, VertexAttribute::Position);
    const std::optional<geometry::VertexAttributeDescription> normal =
        find_attribute(layout, VertexAttribute::Normal);
    const std::optional<geometry::VertexAttributeDescription> texcoord =
        find_attribute(layout, VertexAttribute::TexCoord0);
    if (!position.has_value() || !normal.has_value()) {
      return failed("reading group " + std::to_string(g),
                    "the group's layout has no position or no normal");
    }
    GroupSource source{};
    source.position_stream = mesh.stream_bytes(group, position->stream);
    source.normal_stream = mesh.stream_bytes(group, normal->stream);
    source.position_stride = layout.streams.at(position->stream).stride;
    source.normal_stride = layout.streams.at(normal->stream).stride;
    const geometry::CopyRange range =
        fed ? geometry::copy_range(scene.feed, scene.feed_ids[0], g) : geometry::CopyRange{};
    if (range.buffer != nullptr) {
      // The copy holds stream 0 in its own layout (skinned_instances.hpp,
      // contract 5); position and normal are in stream 0 of a group with one.
      if (range.offset + range.size > copy.size() ||
          range.size != std::uint64_t{group.vertex_count} * group.stride0) {
        return failed("reading group " + std::to_string(g) + "'s copy",
                      "the range " + std::to_string(range.offset) + "+" +
                          std::to_string(range.size) + " does not fit the " +
                          std::to_string(copy.size()) + " bytes read back");
      }
      const std::span<const std::byte> bytes = copy.subspan(range.offset, range.size);
      source.position_stream = bytes;
      source.normal_stream = bytes;
      source.position_stride = group.stride0;
      source.normal_stride = group.stride0;
    }
    const std::span<const std::byte> indices = mesh.index_bytes(group);
    const std::span<const std::byte> texcoord_stream =
        texcoord.has_value() ? mesh.stream_bytes(group, texcoord->stream)
                             : std::span<const std::byte>{};
    const std::uint32_t texcoord_stride =
        texcoord.has_value() ? layout.streams.at(texcoord->stream).stride : 0U;
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      const geometry::MeshDrawRecord draw = mesh.draw(d);
      const std::uint32_t first = draw.base_vertex + draw.min_index;
      remap.assign(draw.vertex_count, kNoVertex);
      order.clear();
      std::vector<std::uint32_t> faces;
      faces.reserve(draw.index_count);
      for (std::uint32_t i = 0; i < draw.index_count; ++i) {
        std::uint16_t index = 0;
        std::memcpy(&index, indices.data() + (std::size_t{draw.first_index + i} * 2U), 2);
        const std::uint32_t vertex = draw.base_vertex + index;
        if (vertex < first || vertex - first >= draw.vertex_count) {
          return failed("reading draw " + std::to_string(d),
                        "index " + std::to_string(draw.first_index + i) + " names vertex " +
                            std::to_string(vertex) + " outside the draw's range");
        }
        std::uint32_t& local = remap[vertex - first];
        if (local == kNoVertex) {
          local = static_cast<std::uint32_t>(order.size());
          order.push_back(vertex);
        }
        faces.push_back(local);
      }
      out += "o draw_" + std::to_string(d) + "_m" + std::to_string(draw.material) + "_v" +
             std::to_string(draw.visibility);
      // A draw bound whole to one bone: the frame moves it by that bone after
      // the deformation output, so its name carries the bone.
      if (const std::optional<std::uint32_t> bone = draw_bone(mesh, d)) {
        out += "_b" + std::to_string(*bone);
      }
      out += '\n';
      for (const std::uint32_t vertex : order) {
        const std::array<float, 4> p = decode_element(
            position->type, source.position_stream.data() +
                                (std::size_t{vertex} * source.position_stride) + position->offset);
        out += "v ";
        put_floats(out, std::span(p).first(3));
        out += '\n';
      }
      for (const std::uint32_t vertex : order) {
        const std::array<float, 4> n = decode_element(
            normal->type, source.normal_stream.data() +
                              (std::size_t{vertex} * source.normal_stride) + normal->offset);
        out += "vn ";
        put_floats(out, std::span(n).first(3));
        out += '\n';
      }
      if (texcoord.has_value()) {
        for (const std::uint32_t vertex : order) {
          std::array<float, 4> t = decode_element(
              texcoord->type,
              texcoord_stream.data() + (std::size_t{vertex} * texcoord_stride) + texcoord->offset);
          if (!std::isfinite(t[0]) || !std::isfinite(t[1])) {
            t = {};
          }
          out += "vt ";
          put_floats(out, std::span(t).first(2));
          out += '\n';
        }
      }
      // OBJ indices are 1-based and count over the whole file.
      for (std::size_t f = 0; f + 2U < faces.size(); f += 3U) {
        out += 'f';
        for (std::size_t k = 0; k < 3; ++k) {
          const std::uint64_t v = written_vertices + faces[f + k] + 1U;
          out += ' ' + std::to_string(v) + '/';
          if (texcoord.has_value()) {
            out += std::to_string(written_coordinates + faces[f + k] + 1U);
          }
          out += '/' + std::to_string(v);
        }
        out += '\n';
      }
      written_vertices += order.size();
      if (texcoord.has_value()) {
        written_coordinates += order.size();
      }
      ++counts.draws;
    }
  }
  counts.vertices = written_vertices;
  return write_file(directory / "drawn.obj", out);
}

// sheet.obj: the particles of the cloth's last step and its triangles.
ExportFailure write_sheet(const std::filesystem::path& directory,
                          const rendering::ModelScene& scene) {
  const cloth::ClothAssetView& asset = scene.model.cloth;
  const std::span<const float> particles = scene.cloth_particles;
  std::string out = "o sheet\n";
  for (std::uint32_t p = 0; p < asset.particle_count(); ++p) {
    const std::span<const float> particle =
        particles.subspan(std::size_t{p} * cloth::kParticleOutputFloats);
    out += "v ";
    put_floats(out, particle.first(3));
    out += "\nvn ";
    put_floats(out, particle.subspan(3, 3));
    out += '\n';
  }
  for (std::uint32_t t = 0; t < asset.triangle_count(); ++t) {
    const cloth::ClothTriangleRecord triangle = asset.triangle(t);
    out += 'f';
    for (const std::uint32_t p : triangle.particles) {
      out += ' ' + std::to_string(p + 1U) + "//" + std::to_string(p + 1U);
    }
    out += '\n';
  }
  return write_file(directory / "sheet.obj", out);
}

// collider.obj: the collider at the bind pose.
ExportFailure write_collider(const std::filesystem::path& directory,
                             const cloth::BodiesAssetView& bodies) {
  std::string out = "o collider\n";
  for (std::uint32_t v = 0; v < bodies.collider_vertex_count(); ++v) {
    out += "v ";
    put_floats(out, bodies.collider_vertex(v).bind_position);
    out += '\n';
  }
  for (std::uint32_t t = 0; t < bodies.collider_triangle_count(); ++t) {
    out += 'f';
    for (const std::uint32_t v : bodies.collider_triangle(t).vertices) {
      out += ' ' + std::to_string(v + 1U);
    }
    out += '\n';
  }
  return write_file(directory / "collider.obj", out);
}

// One physics.json member of per-bone matrices: `name`, then each bone's
// twelve floats of `transforms`.
void put_bone_matrices(std::string& out, std::string_view name, std::span<const float> transforms) {
  out += '"';
  out += name;
  out += "\":[";
  for (std::size_t bone = 0; bone * cloth::kTransformFloats < transforms.size(); ++bone) {
    out += bone == 0U ? "\n" : ",\n";
    put_float_array(out,
                    transforms.subspan(bone * cloth::kTransformFloats, cloth::kTransformFloats));
  }
  out += ']';
}

// physics.json's `pose` and `skinning` members and the closing brace: per
// skeleton bone its model-space matrix as the player published it for this
// frame, and the palette the frame skinned with, the one the scene gave its
// feed (that matrix times the bone's inverse bind).
void put_pose(std::string& out, const rendering::ModelScene& scene) {
  const animation::Publication published = scene.player.publication();
  put_bone_matrices(out, "pose", published.model);
  out += ",\n";
  put_bone_matrices(out, "skinning", published.skinning);
  out += "\n}\n";
}

// physics.json: the particles' limits, the capsules in their bones' space,
// the collider's influences, the pose this frame's cloth step read and the
// palette the frame skinned with.
ExportFailure write_physics(const std::filesystem::path& directory,
                            const rendering::ModelScene& scene) {
  const cloth::ClothAssetView& asset = scene.model.cloth;
  const cloth::BodiesAssetView& bodies = scene.bodies;
  std::string out = "{\n\"particles\":[";
  for (std::uint32_t p = 0; p < asset.particle_count(); ++p) {
    const cloth::ClothParticleRecord particle = asset.particle(p);
    out += p == 0U ? "\n" : ",\n";
    out += "{\"fixed\":";
    out += cloth::is_kinematic(particle.max_distance) ? "true" : "false";
    out += ",\"max_distance\":";
    put_float(out, particle.max_distance);
    out += ",\"collision_thickness\":";
    put_float(out, particle.collision_thickness);
    out += '}';
  }
  out += "],\n\"capsules\":[";
  for (std::uint32_t b = 0; b < bodies.body_count(); ++b) {
    const cloth::BodyRecord body = bodies.body(b);
    out += b == 0U ? "\n" : ",\n";
    out += "{\"bone\":" + std::to_string(body.bone) + ",\"center\":";
    put_float_array(out, body.centre);
    out += ",\"axis\":";
    put_float_array(out, body.axis);
    out += ",\"radius\":";
    put_float(out, body.radius);
    out += ",\"length\":";
    put_float(out, body.length);
    out += '}';
  }
  out += "],\n\"collider\":[";
  for (std::uint32_t v = 0; v < bodies.collider_vertex_count(); ++v) {
    const cloth::ColliderVertexRecord vertex = bodies.collider_vertex(v);
    out += v == 0U ? "\n" : ",\n";
    std::string bones;
    std::vector<float> weights;
    for (std::size_t k = 0; k < vertex.bones.size(); ++k) {
      if (vertex.weights.at(k) > 0.0F) {
        bones += (bones.empty() ? "" : ",") + std::to_string(vertex.bones.at(k));
        weights.push_back(vertex.weights.at(k));
      }
    }
    out += "{\"bones\":[" + bones + "],\"weights\":";
    put_float_array(out, weights);
    out += '}';
  }
  out += "],\n";
  put_pose(out, scene);
  return write_file(directory / "physics.json", out);
}

// physics.json of a model with no cloth: the pose and the palette alone.
ExportFailure write_pose(const std::filesystem::path& directory,
                         const rendering::ModelScene& scene) {
  std::string out = "{\n";
  put_pose(out, scene);
  return write_file(directory / "physics.json", out);
}

} // namespace

ExportFailure write_export(const std::filesystem::path& directory,
                           const rendering::ModelScene& scene, std::span<const std::byte> copy,
                           ExportCounts& counts) {
  counts = ExportCounts{};
  std::error_code made;
  std::filesystem::create_directories(directory, made);
  if (made) {
    return failed("making the directory " + directory.string(), made.message());
  }
  ExportFailure failure = write_drawn(directory, scene, copy, counts);
  if (!failure.ok()) {
    return failure;
  }
  const bool sheet = scene.has_cloth;
  const bool collider = sheet && scene.bodies.collider_vertex_count() > 0U;
  // A file of an earlier export that this one does not write goes, so DIR
  // never holds another model's geometry.
  for (const auto& [name, written] : {std::pair<const char*, bool>{"sheet.obj", sheet},
                                      std::pair<const char*, bool>{"collider.obj", collider}}) {
    if (written) {
      continue;
    }
    std::error_code removed;
    std::filesystem::remove(directory / name, removed);
    if (removed) {
      return failed("removing " + (directory / name).string(), removed.message());
    }
  }
  if (!sheet) {
    return write_pose(directory, scene);
  }
  counts.particles = scene.model.cloth.particle_count();
  failure = write_sheet(directory, scene);
  if (failure.ok() && collider) {
    failure = write_collider(directory, scene.bodies);
  }
  if (failure.ok()) {
    failure = write_physics(directory, scene);
  }
  return failure;
}

} // namespace bw::character_viewer

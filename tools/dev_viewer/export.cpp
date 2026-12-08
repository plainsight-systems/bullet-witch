// The files of an Export command (export.hpp; bw/dev_viewer/
// script.hpp, contract 6). Each file is built in memory and written whole,
// so a failure names the file and the OS's text. Floats are written as the
// shortest decimal that reads back as the same float (to_chars, locale
// independent), so the text loses nothing of the bytes read back.
#include "export.hpp"

#include "bw/animation/player.hpp"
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

namespace bw::dev_viewer {
namespace {

using geometry::VertexAttribute;
using geometry::VertexElementType;

constexpr std::uint32_t kNoVertex = 0xFFFFFFFFU;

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
  case VertexElementType::UShort4Norm: {
    std::array<std::uint16_t, 4> stored{};
    std::memcpy(stored.data(), at, 8);
    for (std::size_t k = 0; k < 4; ++k) {
      value.at(k) = static_cast<float>(stored.at(k)) / 65535.0F;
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

// Group g's position and normal bytes for copy 0: the copy's range when
// the group has a copy, else the cooked streams.
ExportFailure group_source(const rendering::ModelScene& scene, std::span<const std::byte> copy,
                           std::uint32_t g, const geometry::VertexAttributeDescription& position,
                           const geometry::VertexAttributeDescription& normal,
                           GroupSource& source) {
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  const geometry::MeshGroupRecord group = mesh.group(g);
  const geometry::VertexStreamLayout layout = mesh.layout(group);
  source.position_stream = mesh.stream_bytes(group, position.stream);
  source.normal_stream = mesh.stream_bytes(group, normal.stream);
  source.position_stride = layout.streams.at(position.stream).stride;
  source.normal_stride = layout.streams.at(normal.stream).stride;
  const bool fed = scene.has_feed && !scene.feed_ids.empty();
  const geometry::CopyRange range =
      fed ? geometry::copy_range(scene.feed, scene.feed_ids[0], g) : geometry::CopyRange{};
  if (range.buffer != nullptr) {
    // The copy holds stream 0 in its own layout (skinned_instances.hpp,
    // contract 5); position and normal are in stream 0 of a group with one.
    if (range.offset + range.size > copy.size() ||
        range.size != std::uint64_t{group.vertex_count} * group.stride0) {
      return failed("reading group " + std::to_string(g) + "'s copy",
                    "the range " + std::to_string(range.offset) + "+" + std::to_string(range.size) +
                        " does not fit the " + std::to_string(copy.size()) + " bytes read back");
    }
    const std::span<const std::byte> bytes = copy.subspan(range.offset, range.size);
    source.position_stream = bytes;
    source.normal_stream = bytes;
    source.position_stride = group.stride0;
    source.normal_stride = group.stride0;
  }
  return {};
}

// drawn.obj (contract 6): one object per draw of copy 0, in draw order.
ExportFailure write_drawn(const std::filesystem::path& directory,
                          const rendering::ModelScene& scene, std::span<const std::byte> copy,
                          ExportCounts& counts) {
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  std::string out = "# dev_viewer export: the draws of copy 0 as the frame drew them\n";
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
    ExportFailure sourced = group_source(scene, copy, g, *position, *normal, source);
    if (!sourced.ok()) {
      return sourced;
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

// One physics.json member of per-bone matrices: `name`, then each bone's
// twelve floats of `transforms`.
void put_bone_matrices(std::string& out, std::string_view name, std::span<const float> transforms) {
  out += '"';
  out += name;
  out += "\":[";
  for (std::size_t bone = 0; bone * animation::kTransformFloats < transforms.size(); ++bone) {
    out += bone == 0U ? "\n" : ",\n";
    put_float_array(
        out, transforms.subspan(bone * animation::kTransformFloats, animation::kTransformFloats));
  }
  out += ']';
}

// physics.json's `bones`, `pose` and `skinning` members and the closing
// brace: the skeleton's bone names, then per skeleton bone its model-space matrix as the player
// published it for this frame, and the palette the frame skinned with, the one the scene gave its
// feed (that matrix times the bone's inverse bind).
void put_pose(std::string& out, const rendering::ModelScene& scene) {
  const animation::Publication published = scene.player.publication();
  out += "\"bones\":[";
  for (std::size_t bone = 0; bone < scene.skeleton.names.size(); ++bone) {
    out += bone == 0U ? "\"" : ",\"";
    out += scene.skeleton.names[bone];
    out += '"';
  }
  out += "],\n";
  put_bone_matrices(out, "pose", published.model);
  out += ",\n";
  put_bone_matrices(out, "skinning", published.skinning);
  const PublishedTracks tracks = published_tracks(scene);
  out += ",\n\"morph_weights\":";
  put_tracks(out, tracks.morph);
  out += ",\n\"material_values\":";
  put_tracks(out, tracks.material);
  out += ",\n\"unbound_tracks\":";
  put_tracks(out, tracks.unbound);
  out += "\n}\n";
}

// physics.json: the pose and the palette.
ExportFailure write_pose(const std::filesystem::path& directory,
                         const rendering::ModelScene& scene) {
  // The pose is the player's publication; a model with no player has none.
  if (!scene.has_player) {
    return failed("writing physics.json's pose", "the model has no player");
  }
  std::string out = "{\n";
  put_pose(out, scene);
  return write_file(directory / "physics.json", out);
}

} // namespace

void put_float(std::string& out, float value) {
  std::array<char, 32> buffer{};
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  // 32 characters hold the shortest form of any float.
  out.append(buffer.data(), error == std::errc{} ? end : buffer.data());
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

PublishedTracks published_tracks(const rendering::ModelScene& scene) {
  PublishedTracks tracks;
  if (!scene.has_player) {
    return tracks;
  }
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  const animation::Publication published = scene.player.publication();
  for (std::size_t t = 0; t < published.track_names.size(); ++t) {
    const PublishedTrack track{published.track_names[t], published.track_values[t]};
    bool morph = false;
    for (const rendering::ModelMorphSet& set : scene.model.morph_sets) {
      for (std::uint32_t k = 0; !morph && k < set.view.target_count(); ++k) {
        morph = set.view.name(k) == track.name;
      }
    }
    bool material = false;
    for (std::uint32_t b = 0; !material && b < mesh.track_binding_count(); ++b) {
      material = mesh.track_binding_track(b) == track.name;
    }
    if (morph) {
      tracks.morph.push_back(track);
    }
    if (material) {
      tracks.material.push_back(track);
    }
    if (!morph && !material) {
      tracks.unbound.push_back(track);
    }
  }
  return tracks;
}

void put_tracks(std::string& out, std::span<const PublishedTrack> tracks) {
  out += '{';
  for (std::size_t t = 0; t < tracks.size(); ++t) {
    out += t == 0U ? "\"" : ",\"";
    out += tracks[t].name;
    out += "\":";
    put_float(out, tracks[t].value);
  }
  out += '}';
}

ExportFailure drawn_position(const rendering::ModelScene& scene, std::span<const std::byte> copy,
                             std::uint32_t draw, std::uint32_t vertex, std::array<float, 3>& out) {
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const geometry::MeshGroupRecord group = mesh.group(g);
    if (draw < group.first_draw || draw >= group.first_draw + group.draw_count) {
      continue;
    }
    const geometry::MeshDrawRecord record = mesh.draw(draw);
    const geometry::VertexStreamLayout layout = mesh.layout(group);
    const std::optional<geometry::VertexAttributeDescription> position =
        find_attribute(layout, VertexAttribute::Position);
    const std::optional<geometry::VertexAttributeDescription> normal =
        find_attribute(layout, VertexAttribute::Normal);
    if (!position.has_value() || !normal.has_value() || vertex >= record.vertex_count) {
      return failed("reading draw " + std::to_string(draw) + " vertex " + std::to_string(vertex),
                    "the group has no position or normal, or the draw has no such vertex");
    }
    GroupSource source{};
    ExportFailure sourced = group_source(scene, copy, g, *position, *normal, source);
    if (!sourced.ok()) {
      return sourced;
    }
    const std::size_t at = std::size_t{record.base_vertex + record.min_index + vertex};
    const std::array<float, 4> p =
        decode_element(position->type, source.position_stream.data() +
                                           (at * source.position_stride) + position->offset);
    out = {p[0], p[1], p[2]};
    return {};
  }
  return failed("reading draw " + std::to_string(draw), "the mesh has no such draw");
}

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
  return write_pose(directory, scene);
}

} // namespace bw::dev_viewer

// The development trace (trace.hpp; bw/dev_viewer/script.hpp,
// contract 7). A float is written as its exact value, the shortest decimal
// that reads back as that value in double precision, since the trace's
// reader computes in double: the shortest decimal that reads back as the
// float alone can be a float ulp's fraction away from it as a double. A
// local matrix is computed in double from the two float model matrices
// the player published and written as floats.
#include "trace.hpp"

#include "export.hpp"

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/sampling.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"

#include <algorithm>
#include <array>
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

constexpr std::size_t kRowFloats = 4;

// A JSON string: quotes, backslashes and control characters escaped.
void put_string(std::string& out, std::string_view text) {
  out += '"';
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (static_cast<unsigned char>(c) < 0x20U) {
      constexpr std::string_view kHex = "0123456789abcdef";
      const auto code = static_cast<unsigned char>(c);
      out += "\\u00";
      out += kHex[code >> 4U];
      out += kHex[code & 0xFU];
    } else {
      out += c;
    }
  }
  out += '"';
}

void put_double(std::string& out, double value) {
  std::array<char, 32> buffer{};
  const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  // 32 characters hold the shortest form of any double.
  out.append(buffer.data(), error == std::errc{} ? end : buffer.data());
}

void put_exact(std::string& out, float value) { put_double(out, static_cast<double>(value)); }

void put_floats(std::string& out, std::span<const float> values) {
  out += '[';
  for (std::size_t i = 0; i < values.size(); ++i) {
    if (i != 0U) {
      out += ',';
    }
    put_exact(out, values[i]);
  }
  out += ']';
}

// `{"name":value,...}`, each value exact.
// Every source each layer holds (bw/animation/layers.hpp, contract 8), the
// ones a FAC event started among them: its asset id, layer, time, weight in
// the stack, whether it is leaving on its own, and its clip's weight tracks
// at its time; a source the scene does not hold is named by its index.
void put_sources(std::string& out, const rendering::ModelScene& scene) {
  bool first = true;
  for (std::uint32_t layer = 0; layer < scene.bound_rig.view.layer_count(); ++layer) {
    for (std::uint32_t k = 0; k < scene.player.live_source_count(layer); ++k) {
      const animation::LiveSource live = scene.player.live_source(layer, k);
      const auto held = std::find_if(scene.sources.begin(), scene.sources.end(),
                                     [&live](const auto& s) { return s->source == live.source; });
      out += first ? "{\"id\":" : ",{\"id\":";
      first = false;
      put_string(out, held == scene.sources.end() ? "source " + std::to_string(live.source.index)
                                                  : std::string((*held)->id.view()));
      out += ",\"layer\":";
      put_string(out, scene.bound_rig.view.layer_name(layer));
      out += ",\"seconds\":";
      put_exact(out, live.seconds);
      out += ",\"weight\":";
      put_exact(out, live.weight);
      out += live.leaving ? ",\"leaving\":true,\"tracks\":{" : ",\"leaving\":false,\"tracks\":{";
      if (held != scene.sources.end()) {
        const animation::ClipAssetView& clip = (*held)->clip;
        for (std::uint32_t w = 0; w < clip.weight_track_count(); ++w) {
          out += w == 0U ? "" : ",";
          put_string(out, clip.weight_track_name(w));
          out += ':';
          put_exact(out, animation::sample_weight_track(clip, clip.weight_track(w),
                                                        live.seconds * clip.header().rate));
        }
      }
      out += "}}";
    }
  }
}

void put_exact_tracks(std::string& out, std::span<const PublishedTrack> tracks) {
  out += '{';
  for (std::size_t t = 0; t < tracks.size(); ++t) {
    out += t == 0U ? "" : ",";
    put_string(out, tracks[t].name);
    out += ':';
    put_exact(out, tracks[t].value);
  }
  out += '}';
}

// Bone b's model matrix: twelve floats, three rows of a matrix that takes
// a column vector (bw/animation/pose.hpp).
std::span<const float> bone_rows(std::span<const float> transforms, std::uint32_t bone) {
  return transforms.subspan(std::size_t{bone} * animation::kTransformFloats,
                            animation::kTransformFloats);
}

// rows times (p, w).
std::array<float, 3> transform(std::span<const float> rows, const std::array<float, 3>& p,
                               float w) {
  std::array<float, 3> out{};
  for (std::size_t r = 0; r < 3; ++r) {
    const std::span<const float> row = rows.subspan(r * kRowFloats, kRowFloats);
    out.at(r) = (row[0] * p[0]) + (row[1] * p[1]) + (row[2] * p[2]) + (row[3] * w);
  }
  return out;
}

// inverse(parent) * child for two affine matrices of three rows, in double.
std::array<float, 12> local_matrix(std::span<const float> parent, std::span<const float> child) {
  const auto at = [](std::span<const float> m, std::size_t r, std::size_t c) {
    return static_cast<double>(m[(r * kRowFloats) + c]);
  };
  std::array<std::array<double, 3>, 3> a{};
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < 3; ++c) {
      a.at(r).at(c) = at(parent, r, c);
    }
  }
  const double det = (a[0][0] * ((a[1][1] * a[2][2]) - (a[1][2] * a[2][1]))) -
                     (a[0][1] * ((a[1][0] * a[2][2]) - (a[1][2] * a[2][0]))) +
                     (a[0][2] * ((a[1][0] * a[2][1]) - (a[1][1] * a[2][0])));
  std::array<std::array<double, 3>, 3> inv{};
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < 3; ++c) {
      // The cofactor of (c, r) over the determinant.
      const std::size_t r0 = (c + 1U) % 3U;
      const std::size_t r1 = (c + 2U) % 3U;
      const std::size_t c0 = (r + 1U) % 3U;
      const std::size_t c1 = (r + 2U) % 3U;
      inv.at(r).at(c) =
          ((a.at(r0).at(c0) * a.at(r1).at(c1)) - (a.at(r0).at(c1) * a.at(r1).at(c0))) / det;
    }
  }
  std::array<float, 12> out{};
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < kRowFloats; ++c) {
      double value = 0.0;
      for (std::size_t k = 0; k < 3; ++k) {
        value += inv.at(r).at(k) * (at(child, k, c) - (c == 3U ? at(parent, k, 3) : 0.0));
      }
      out.at((r * kRowFloats) + c) = static_cast<float>(value);
    }
  }
  return out;
}

// The draw's vertices contract 7 probes: per target of its group's morph
// set, the vertex it moves furthest, once each, ascending.
std::vector<std::uint32_t> probe_vertices(const rendering::ModelScene& scene, std::uint32_t draw) {
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  std::vector<std::uint32_t> found;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const geometry::MeshGroupRecord group = mesh.group(g);
    if (draw < group.first_draw || draw >= group.first_draw + group.draw_count ||
        group.morph_set == geometry::kNoMorphSet ||
        group.morph_set >= scene.model.morph_sets.size()) {
      continue;
    }
    const geometry::MeshDrawRecord record = mesh.draw(draw);
    const geometry::MorphTargetsView& set = scene.model.morph_sets[group.morph_set].view;
    for (std::uint32_t t = 0; t < set.target_count(); ++t) {
      const std::span<const std::byte> deltas = set.deltas(t);
      float furthest = 0.0F;
      std::optional<std::uint32_t> vertex;
      for (std::uint32_t v = 0; v < record.vertex_count; ++v) {
        const std::size_t at =
            std::size_t{record.base_vertex + record.min_index + v} * geometry::kMorphDeltaBytes;
        // The position delta: the vertex's first three floats.
        std::array<float, 3> delta{};
        std::memcpy(delta.data(), deltas.data() + at, sizeof(delta));
        float length = 0.0F;
        for (const float d : delta) {
          length += d * d;
        }
        if (length > furthest) {
          furthest = length;
          vertex = v;
        }
      }
      if (vertex.has_value()) {
        found.push_back(*vertex);
      }
    }
  }
  std::sort(found.begin(), found.end());
  found.erase(std::unique(found.begin(), found.end()), found.end());
  return found;
}

// The mesh id's second word in capitals: model.pw0.mesh is PW0.
std::string asset_name(std::string_view mesh_id) {
  const std::size_t first = mesh_id.find('.');
  const std::size_t second = mesh_id.find('.', first + 1U);
  std::string name(mesh_id.substr(first + 1U, second - first - 1U));
  for (char& c : name) {
    if (c >= 'a' && c <= 'z') {
      c = static_cast<char>(c - 'a' + 'A');
    }
  }
  return name;
}

const char* state_name(FaceState state) {
  switch (state) {
  case FaceState::Neutral:
    return "neutral";
  case FaceState::Active:
    return "active";
  case FaceState::Return:
    return "return";
  }
  return "neutral";
}

// Each bone's local matrix by name, from the published model matrices.
std::string local_pose(const rendering::ModelScene& scene) {
  const std::span<const float> model = scene.player.publication().model;
  std::string out = "{";
  for (std::uint32_t b = 0; b < scene.skeleton.bone_count(); ++b) {
    if (b != 0U) {
      out += ',';
    }
    put_string(out, scene.skeleton.names[b]);
    out += ':';
    const std::int32_t parent = scene.skeleton.parents[b];
    if (parent < 0) {
      put_floats(out, bone_rows(model, b));
    } else {
      put_floats(out, local_matrix(bone_rows(model, static_cast<std::uint32_t>(parent)),
                                   bone_rows(model, b)));
    }
  }
  out += '}';
  return out;
}

} // namespace

void TraceWriter::warn(std::string text) { warnings_.push_back(std::move(text)); }

std::string TraceWriter::add_sample(const TraceRequest& request, const rendering::ModelScene& scene,
                                    const TraceFrame& frame) {
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  if (frame.screenshot.empty()) {
    return "the sample's frame has no dump";
  }
  const std::filesystem::path screenshot(frame.screenshot);
  if (screenshot.is_absolute() || std::find(screenshot.begin(), screenshot.end(),
                                            std::filesystem::path("..")) != screenshot.end()) {
    return "the sample's screenshot " + frame.screenshot + " is absolute or climbs with ..";
  }
  if (request.draw >= mesh.draw_count()) {
    return "the mesh has no draw " + std::to_string(request.draw);
  }
  if (!scene.has_player) {
    return "the asset has no player";
  }
  const animation::Publication published = scene.player.publication();
  const std::vector<std::uint32_t> vertices = probe_vertices(scene, request.draw);
  if (vertices.empty()) {
    warn("draw " + std::to_string(request.draw) + " has no morph set vertex to probe");
  }
  const std::optional<std::uint32_t> bone = draw_bone(mesh, request.draw);
  std::string out = "{\"asset\":";
  put_string(out, asset_name(frame.mesh_id));
  out += ",\"tick\":" + std::to_string(frame.tick) + ",\"time_seconds\":";
  put_double(out, static_cast<double>(frame.tick) * frame.step);
  out += ",\"draw\":" + std::to_string(request.exported_draw) +
         ",\"cooked_draw\":" + std::to_string(request.draw) + ",\"vertex_indices\":[";
  for (std::size_t i = 0; i < vertices.size(); ++i) {
    out += (i == 0U ? "" : ",") + std::to_string(vertices[i]);
  }
  out += "],\"final_vertices\":[";
  for (std::size_t i = 0; i < vertices.size(); ++i) {
    std::array<float, 3> p{};
    const ExportFailure read = drawn_position(scene, frame.copy, request.draw, vertices[i], p);
    if (!read.ok()) {
      return read.step + ": " + read.detail;
    }
    // A draw bound whole to one bone is moved by it after the copy, as
    // the frame draws it (script.hpp, contract 6).
    if (bone.has_value()) {
      p = transform(bone_rows(published.skinning, *bone), p, 1.0F);
    }
    out += i == 0U ? "" : ",";
    put_floats(out, p);
  }
  out += "],\"bone_model_matrices\":[";
  for (std::uint32_t b = 0; b < scene.skeleton.bone_count(); ++b) {
    const std::span<const float> rows = bone_rows(published.model, b);
    out += b == 0U ? "[" : ",[";
    for (std::size_t r = 0; r < 3; ++r) {
      put_floats(out, rows.subspan(r * kRowFloats, kRowFloats));
      out += ',';
    }
    out += "[0,0,0,1]]";
  }
  const PublishedTracks tracks = published_tracks(scene);
  for (const PublishedTrack& track : tracks.unbound) {
    warn("the track " + std::string(track.name) + " binds to no morph target or material");
  }
  out += "],\"morph_weights\":";
  put_exact_tracks(out, tracks.morph);
  out += ",\"material_values\":";
  put_exact_tracks(out, tracks.material);
  out += ",\"clips\":[";
  for (std::size_t i = 0; i < frame.clips.size(); ++i) {
    out += i == 0U ? "" : ",";
    put_string(out, frame.clips[i]);
  }
  out += "],\"sources\":[";
  put_sources(out, scene);
  out += "],\"screenshot\":";
  put_string(out, screenshot.generic_string());
  if (request.face) {
    out += ",\"face_pool\":" + std::to_string(request.face_pool) + ",\"state\":";
    put_string(out, state_name(request.state));
  }
  out += '}';
  samples_.push_back(std::move(out));
  return {};
}

std::string TraceWriter::mark_aim(TraceMark mark, std::string_view aim,
                                  const rendering::ModelScene& scene,
                                  const std::array<float, 3>& point) {
  if (!scene.has_player) {
    return "the asset has no player";
  }
  const std::optional<std::uint32_t> index = scene.bound_rig.view.find_aim(aim);
  if (!index.has_value()) {
    return "the rig names no aim " + std::string(aim);
  }
  if (!aim_name_.empty() && aim_name_ != aim) {
    return "a second aim " + std::string(aim) + " is marked after " + aim_name_;
  }
  std::string& half = mark == TraceMark::AimBefore ? aim_before_ : aim_after_;
  if (!half.empty()) {
    return "the aim's " + std::string(mark == TraceMark::AimBefore ? "before" : "after") +
           " is marked twice";
  }
  aim_name_ = std::string(aim);
  half = local_pose(scene);
  if (mark == TraceMark::AimBefore) {
    return {};
  }
  const animation::BoundAimRecord record = scene.bound_rig.view.aim(*index);
  const std::span<const float> end = bone_rows(scene.player.publication().model, record.end_bone);
  std::array<float, 3> axis = transform(end, record.axis, 0.0F);
  const float length = std::sqrt((axis[0] * axis[0]) + (axis[1] * axis[1]) + (axis[2] * axis[2]));
  for (float& a : axis) {
    a = length > 0.0F ? a / length : a;
  }
  std::string out = "\"blend\":";
  put_exact(out, scene.player.aim_weight(*index));
  out += ",\"origin\":";
  put_floats(out, transform(end, {0.0F, 0.0F, 0.0F}, 1.0F));
  out += ",\"target\":";
  put_floats(out, point);
  out += ",\"end_axis\":";
  put_floats(out, axis);
  out += ",\"bound_bones\":[";
  for (std::uint32_t i = 0; i < record.bone_count; ++i) {
    out += i == 0U ? "" : ",";
    put_string(out,
               scene.skeleton.names.at(scene.bound_rig.view.aim_bone(record.first_bone + i).bone));
  }
  out += ']';
  aim_members_ = std::move(out);
  return {};
}

void TraceWriter::add_surface(const Surface& surface) {
  std::string out = "{\"screenshot\":";
  put_string(out, surface.screenshot);
  out += ",\"asset\":";
  put_string(out, surface.asset);
  out += ",\"surface\":";
  out += surface.probe;
  out += "}";
  surfaces_.push_back(std::move(out));
}

std::string TraceWriter::write(const std::filesystem::path& file) const {
  if (aim_before_.empty() != aim_after_.empty()) {
    return "the aim " + aim_name_ + " is marked " + (aim_before_.empty() ? "after" : "before") +
           " alone";
  }
  std::string out = "{\"warnings\":[";
  for (std::size_t i = 0; i < warnings_.size(); ++i) {
    out += i == 0U ? "" : ",";
    put_string(out, warnings_[i]);
  }
  out += "],\n\"samples\":[";
  for (std::size_t i = 0; i < samples_.size(); ++i) {
    out += i == 0U ? "\n" : ",\n";
    out += samples_[i];
  }
  out += "]";
  if (!aim_before_.empty()) {
    out += ",\n\"aim\":{" + aim_members_ + ",\"before\":" + aim_before_ +
           ",\"after\":" + aim_after_ + "}";
  }
  if (!surfaces_.empty()) {
    out += ",\n\"surfaces\":[";
    for (std::size_t i = 0; i < surfaces_.size(); ++i) {
      out += i == 0U ? "\n" : ",\n";
      out += surfaces_[i];
    }
    out += "]";
  }
  out += "}\n";
  errno = 0;
  std::ofstream stream(file, std::ios::binary | std::ios::trunc);
  if (stream) {
    stream.write(out.data(), static_cast<std::streamsize>(out.size()));
    stream.close();
  }
  if (!stream) {
    const int error = errno;
    return "writing " + file.string() +
           " failed: " + (error != 0 ? std::strerror(error) : "the stream reported an error");
  }
  return {};
}

} // namespace bw::dev_viewer

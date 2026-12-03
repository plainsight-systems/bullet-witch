// A model scene's final surface, its files and its probe text
// (surface_probe.hpp), development trace only.
#include "surface_probe.hpp"

#include "bw/animation/pose.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/skinned_instances.hpp"
#include "bw/rendering/model_scene.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace bw::hosts {

std::string capture_surface(const rendering::ModelScene& scene, bool fed,
                            std::span<const std::byte> copy, std::span<const float> skinning,
                            const math::Matrix4f& to_world, SurfaceLayout& layout,
                            std::vector<SurfaceVertex>& vertices) {
  const geometry::MeshAssetView& mesh = scene.model.mesh_view;
  std::vector<bool> shown(mesh.draw_count());
  for (std::uint32_t d = 0; d < mesh.draw_count(); ++d) {
    shown[d] = rendering::model_draws_shown(scene, mesh.draw(d).visibility);
  }
  if (std::string made = make_surface_layout(mesh, shown, layout); !made.empty()) {
    return made;
  }
  std::vector<std::span<const std::byte>> streams(mesh.group_count());
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const geometry::MeshGroupRecord group = mesh.group(g);
    bool deformed = group.morph_set != geometry::kNoMorphSet;
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      deformed = deformed || layout.draw_bone[d] == kNoSurfaceBone;
    }
    streams[g] = mesh.stream_bytes(group, 0);
    if (!(deformed && fed)) {
      continue;
    }
    const geometry::CopyRange range = copy.empty() || scene.feed_ids.empty()
                                          ? geometry::CopyRange{}
                                          : geometry::copy_range(scene.feed, scene.feed_ids[0], g);
    if (range.buffer == nullptr || range.offset + range.size > copy.size()) {
      return "finds no readable deformation copy of group " + std::to_string(g);
    }
    streams[g] = copy.subspan(range.offset, range.size);
  }
  return gather_surface(mesh, layout, streams, skinning, to_world, vertices);
}

std::string write_surface(const std::filesystem::path& file,
                          std::span<const SurfaceVertex> vertices) {
  std::error_code made;
  std::filesystem::create_directories(file.parent_path(), made);
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(vertices.data()),
            static_cast<std::streamsize>(vertices.size_bytes()));
  return made || !out ? "could not write " + file.string() : std::string{};
}

std::string read_surface(const std::filesystem::path& file, std::size_t count,
                         std::vector<SurfaceVertex>& out) {
  out.assign(count, SurfaceVertex{});
  std::ifstream in(file, std::ios::binary | std::ios::ate);
  if (!in || static_cast<std::size_t>(in.tellg()) != count * sizeof(SurfaceVertex)) {
    return "finds no baseline of " + std::to_string(count) + " vertices at " + file.string();
  }
  in.seekg(0);
  in.read(reinterpret_cast<char*>(out.data()),
          static_cast<std::streamsize>(count * sizeof(SurfaceVertex)));
  return in ? std::string{} : "could not read " + file.string();
}

std::string surface_probe_text(const SurfaceLayout& layout, const animation::Skeleton& skeleton,
                               std::span<const std::uint32_t> output_bones,
                               std::span<const SurfaceVertex> baseline,
                               std::span<const SurfaceVertex> simulated) {
  std::vector<bool> legs(skeleton.bone_count(), false);
  for (std::uint32_t b = 0; b < skeleton.bone_count(); ++b) {
    for (std::int32_t at = static_cast<std::int32_t>(b); at >= 0 && !legs[b];
         at = skeleton.parents[static_cast<std::size_t>(at)]) {
      const std::string_view bone = skeleton.names[static_cast<std::size_t>(at)];
      legs[b] = bone == "LeftUpLeg" || bone == "RightUpLeg";
    }
  }
  SurfaceProbe probe = probe_surface(layout, output_bones, legs, baseline, simulated);
  for (SurfaceRegion& region : probe.regions) {
    region.name = std::string(skeleton.names.at(region.bone));
  }
  return surface_probe_json(probe);
}

} // namespace bw::hosts

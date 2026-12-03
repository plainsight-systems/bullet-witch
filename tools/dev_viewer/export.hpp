#ifndef BW_DEV_VIEWER_EXPORT_HPP
#define BW_DEV_VIEWER_EXPORT_HPP

#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/model_scene.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the files of an Export command (bw/dev_viewer/
// script.hpp, contract 6), written from a model scene after its frame ran
// and from the bytes of its geometry feed's copy buffer that the frame read
// back, and the readings of that frame the development trace shares with
// it (contract 7). Private to the viewer; main.cpp reads the copy back and
// calls this.
// Nothing here touches the device: positions and normals of a draw whose
// group has a copy are decoded from `copy`, the buffer's bytes as the GPU
// left them, never computed again.
namespace bw::dev_viewer {

struct ExportCounts {
  std::uint32_t draws{};
  std::uint64_t vertices{};
};

// The step that failed and its detail; `step` empty on success.
struct ExportFailure {
  std::string step{};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return step.empty(); }
};

// The frame's published weight tracks in publication order, each in one
// of physics.json's three objects (script.hpp, contract 6). The names view
// the player's publication, valid until its next advance.
struct PublishedTrack {
  std::string_view name{};
  float value{};
};
struct PublishedTracks {
  std::vector<PublishedTrack> morph{};
  std::vector<PublishedTrack> material{};
  std::vector<PublishedTrack> unbound{};
};
[[nodiscard]] PublishedTracks published_tracks(const rendering::ModelScene& scene);

// `{"name":value,...}` of the tracks.
void put_tracks(std::string& out, std::span<const PublishedTrack> tracks);
// The shortest decimal that reads back as the float.
void put_float(std::string& out, float value);
// IEEE binary16 to binary32.
[[nodiscard]] float half_to_float(std::uint16_t h);
// The skeleton bone a draw is bound to whole, as drawn.obj names it.
[[nodiscard]] std::optional<std::uint32_t> draw_bone(const geometry::MeshAssetView& mesh,
                                                     std::uint32_t draw);
// The position of vertex `vertex` of draw `draw`, counted from the draw's
// first vertex, as drawn.obj reads it from `copy` for copy 0; a failure
// names the step.
[[nodiscard]] ExportFailure drawn_position(const rendering::ModelScene& scene,
                                           std::span<const std::byte> copy, std::uint32_t draw,
                                           std::uint32_t vertex, std::array<float, 3>& out);

// Writes drawn.obj and physics.json (the pose, the skinning palette and
// the published tracks) into `directory`, made when missing.
// `copy` is the whole copy buffer read back this frame, empty for a scene
// with no feed; a group's copy is read at its copy_range offset for the
// scene's copy 0.
[[nodiscard]] ExportFailure write_export(const std::filesystem::path& directory,
                                         const rendering::ModelScene& scene,
                                         std::span<const std::byte> copy, ExportCounts& counts);

} // namespace bw::dev_viewer

#endif

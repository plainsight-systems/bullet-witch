#ifndef BW_CHARACTER_VIEWER_EXPORT_HPP
#define BW_CHARACTER_VIEWER_EXPORT_HPP

#include "bw/rendering/model_scene.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

// Responsibility: the files of an Export command (bw/character_viewer/
// script.hpp, contract 6), written from a model scene after its frame ran
// and from the bytes of its geometry feed's copy buffer that the frame read
// back. Private to the viewer; main.cpp reads the copy back and calls this.
// Nothing here touches the device: positions and normals of a draw whose
// group has a copy are decoded from `copy`, the buffer's bytes as the GPU
// left them, never computed again.
namespace bw::character_viewer {

struct ExportCounts {
  std::uint32_t draws{};
  std::uint64_t vertices{};
  std::uint32_t particles{};
};

// The step that failed and its detail; `step` empty on success.
struct ExportFailure {
  std::string step{};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return step.empty(); }
};

// Writes drawn.obj, physics.json (the pose and the skinning palette alone
// for a model with no cloth) and, for a model with cloth, sheet.obj and,
// with a body collider, collider.obj into `directory`, made when missing;
// sheet.obj or collider.obj left there by an earlier export and not
// written by this one is removed.
// `copy` is the whole copy buffer read back this frame, empty for a scene
// with no feed; a group's copy is read at its copy_range offset for the
// scene's copy 0.
[[nodiscard]] ExportFailure write_export(const std::filesystem::path& directory,
                                         const rendering::ModelScene& scene,
                                         std::span<const std::byte> copy, ExportCounts& counts);

} // namespace bw::character_viewer

#endif

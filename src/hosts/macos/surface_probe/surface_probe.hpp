#ifndef BW_HOSTS_MACOS_SURFACE_PROBE_HPP
#define BW_HOSTS_MACOS_SURFACE_PROBE_HPP

#include "bw/animation/pose.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/model_scene.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

// The final-surface probes of game_host and character_viewer, development
// trace only (BW_CAPTURE_TRACE; bw/hosts/game_host_options.hpp and
// bw/character_viewer/viewer_options.hpp, --surface and
// --surface-baseline), one library both link. They measure the vertices the frame drew: each
// group's stream 0 as its deformation copy holds it this frame, or as
// cooked for a group the frame does not deform, a draw bound whole to one
// bone moved by that bone's skinning transform after, as the vertex shader
// does, then the model and object transforms. Nothing here skins on the CPU.
//
// A surface compares two captures of one costume at one mark: a baseline,
// the run with no secondary simulation (the animated pose), and the run
// with it. Only the vertices of shown draws are measured. Every probe is a
// measurement, not a verdict:
//   - regions: per output bone of the secondary rig, the vertices whose
//     largest cooked skin weight is on that bone, and the largest distance
//     between a vertex's two final positions;
//   - penetrations (witnesses kept: the vertex, its nearest body triangle
//     and both depths): a region vertex lies inside the drawn body when the
//     nearest triangle of the body (the shown triangles with no region
//     vertex) within kProbeReach is behind it along that triangle's mean
//     final normal; the depth is that distance. New: deeper than
//     kPenetrationDepth with simulation and not without; worsened: deeper
//     than it in both, and deeper with simulation; unresolved: no body
//     triangle within reach with simulation;
//   - crossings: two shown triangles that share no vertex and no twin, one
//     of them with a region vertex, that meet: properly (an edge through
//     the other's interior) or only at boundaries (a touch). A pair that
//     meets with simulation and not in the baseline is new; one that lies
//     coplanar and overlapping in the baseline is counted apart as a
//     baseline coplanar pair; leg crossings are the new proper ones whose
//     other triangle lies wholly on the leg and boot (bones from the
//     skeleton's upper legs down, not output bones);
//   - seams: twins, shown vertices with the same cooked position and skin, apart
//     by more than kSeamWidth with simulation and not without.
namespace bw::hosts {

inline constexpr float kProbeReach = 0.10F;
inline constexpr float kPenetrationDepth = 0.002F;
inline constexpr float kSeamWidth = 0.001F;
inline constexpr std::uint32_t kNoSurfaceBone = 0xFFFFFFFFU;

struct SurfaceVertex {
  std::array<float, 3> position{};
  std::array<float, 3> normal{};
};

// The cooked side of a surface, the same for every mark.
struct SurfaceLayout {
  // Each group's first vertex in the surface's vertex order.
  std::vector<std::uint32_t> group_first{};
  // Per draw: the bone it is bound to whole, or kNoSurfaceBone.
  std::vector<std::uint32_t> draw_bone{};
  // Per vertex: the draw holding it (kNoSurfaceBone when none), its
  // largest-weight skeleton bone (kNoSurfaceBone when unskinned) and its
  // twin, the lowest vertex with its cooked position and skin; whether a
  // shown draw holds it.
  std::vector<std::uint32_t> draw{};
  std::vector<std::uint32_t> dominant{};
  std::vector<std::uint32_t> twin{};
  std::vector<bool> shown{};
  // The shown draws' triangles.
  std::vector<std::array<std::uint32_t, 3>> triangles{};
};

// Builds the layout from the mesh and each draw's shown flag; the error's
// text, empty on success.
[[nodiscard]] std::string make_surface_layout(const geometry::MeshAssetView& mesh,
                                              const std::vector<bool>& draw_shown,
                                              SurfaceLayout& out);

// The final vertices: `streams` holds, per group, the stream-0 bytes the
// frame drew; `skinning` the published palette (empty before a pose: a
// bound draw then keeps its vertices); `to_world` the model times the
// object transform (row vectors). The error's text, empty on success.
[[nodiscard]] std::string
gather_surface(const geometry::MeshAssetView& mesh, const SurfaceLayout& layout,
               std::span<const std::span<const std::byte>> streams, std::span<const float> skinning,
               const math::Matrix4f& to_world, std::vector<SurfaceVertex>& out);

struct SurfaceRegion {
  std::uint32_t bone{};
  std::uint32_t vertices{};
  float max_displacement{};
  // The bone's name, filled by the caller.
  std::string name{};
};

// The counts beside each probe say what it measured over: the body's,
// the regions' and the leg's triangles and the twin classes of two or more
// shown vertices.
// A penetration witness: the region vertex, its nearest body triangle and
// its depths in the baseline and with simulation.
struct SurfaceWitness {
  std::uint32_t vertex{};
  std::uint32_t triangle{};
  float before{};
  float after{};
};
// The witnesses kept of each kind, deepest or most worsened first.
inline constexpr std::size_t kSurfaceWitnesses = 5;

struct SurfaceProbe {
  std::vector<SurfaceRegion> regions{};
  std::uint32_t body_triangles{};
  std::uint32_t region_triangles{};
  std::uint32_t leg_triangles{};
  std::uint32_t twin_classes{};
  std::uint32_t new_penetrations{};
  float deepest_new_penetration{};
  std::uint32_t worsened_penetrations{};
  float largest_worsening{};
  std::uint32_t unresolved_penetrations{};
  std::vector<SurfaceWitness> new_penetration_witnesses{};
  std::vector<SurfaceWitness> worsened_penetration_witnesses{};
  std::uint32_t new_proper_crossings{};
  std::uint32_t new_boundary_touches{};
  std::uint32_t baseline_coplanar_pairs{};
  std::uint32_t new_proper_leg_crossings{};
  std::vector<std::array<std::uint32_t, 2>> leg_crossing_witnesses{};
  std::uint32_t new_open_seams{};
  float widest_new_seam{};
};

// `output_bones` the rig's output bones; `leg_bone` per skeleton bone
// whether it is on the leg or boot. Precondition: baseline and simulated
// hold the layout's vertex count.
[[nodiscard]] SurfaceProbe probe_surface(const SurfaceLayout& layout,
                                         std::span<const std::uint32_t> output_bones,
                                         const std::vector<bool>& leg_bone,
                                         std::span<const SurfaceVertex> baseline,
                                         std::span<const SurfaceVertex> simulated);

// The probe as one JSON object, metres.
[[nodiscard]] std::string surface_probe_json(const SurfaceProbe& probe);

// The frame's surface of copy 0 of a model scene: its layout (shown flags
// from the scene) and its final vertices, a group's stream 0 from `copy`
// (the feed's copy buffer read back this frame) when the frame deformed
// it (`fed`, and the group shaped or holding a weighted draw), else as
// cooked. The error's text, empty on success.
[[nodiscard]] std::string capture_surface(const rendering::ModelScene& scene, bool fed,
                                          std::span<const std::byte> copy,
                                          std::span<const float> skinning,
                                          const math::Matrix4f& to_world, SurfaceLayout& layout,
                                          std::vector<SurfaceVertex>& vertices);

// A surface file: per vertex its position then its normal, six
// little-endian float32. read_surface refuses a missing file or one not of
// `count` vertices. The error's text, empty on success.
[[nodiscard]] std::string write_surface(const std::filesystem::path& file,
                                        std::span<const SurfaceVertex> vertices);
[[nodiscard]] std::string read_surface(const std::filesystem::path& file, std::size_t count,
                                       std::vector<SurfaceVertex>& out);

// The probe of `simulated` against `baseline` as JSON, regions named by
// the skeleton, the leg and boot every bone from her upper legs
// (LeftUpLeg, RightUpLeg) down.
[[nodiscard]] std::string surface_probe_text(const SurfaceLayout& layout,
                                             const animation::Skeleton& skeleton,
                                             std::span<const std::uint32_t> output_bones,
                                             std::span<const SurfaceVertex> baseline,
                                             std::span<const SurfaceVertex> simulated);

} // namespace bw::hosts

#endif

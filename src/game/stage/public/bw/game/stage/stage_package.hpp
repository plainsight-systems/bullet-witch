#ifndef BW_GAME_STAGE_STAGE_PACKAGE_HPP
#define BW_GAME_STAGE_STAGE_PACKAGE_HPP

#include "bw/characters/character_movement.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/loader.hpp"
#include "bw/content/stage_asset.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the game's policy over a stage package
// (bw/content/stage_asset.hpp; docs/architecture/scene.md, "A stage"):
// which package a stage name loads, which collision pieces it brings, the
// environment cube a region selects, the visibility class cutoffs of its
// camera, where the player is placed and where an inspection view stands.
//
// Contract.
//   1. load_stage_package(loader, id, out) loads `id` as a Stage asset and
//      decodes it; out holds the asset and the view of it. IdInvalid when
//      the text does not validate, LoadFailed with the loader's text,
//      DecodeFailed with the decoder's error and record. On a failure
//      `out` is empty.
//   2. stage_collisions(package) is the package's collision piece ids, in
//      its order: the pieces a placed character meets.
//   3. stage_environment(package, capture) is the environment set of
//      capture `capture` (the one the camera takes,
//      bw/rendering/stage_scene.hpp, stage_capture_at), capture 0's for an
//      index past the captures; no value when the package has no
//      environment sets (an authored preview package), whose views take
//      the engine's fixture light.
//   4. stage_class_cutoffs(package, far) is the four visibility class
//      cutoffs of a camera whose far distance is `far`: class 0 the far
//      distance, classes 1 to 3 the package's authored distances, kept by
//      class (they are not sorted); no value when the package authors none.
//   5. stage_number(name) is ten times the digit at the name's third
//      character plus the digit at its fourth ("st06" and "st06_boss" are
//      6, "st03_cd" is 3); no value for a name shorter than four
//      characters or whose third and fourth characters are not digits,
//      which the game's content never holds and which is refused rather
//      than read as a number. A package states its own
//      (stage_asset.hpp, header stage_number).
//   6. The start: the one point a package's player is put at and its
//      wide view looks at (StageStart). stage_scripted_start(header) is,
//      for a Script spawn, source Script, point the header's spawn and
//      facing its spawn_facing_degrees; no value for an Unscripted spawn,
//      whose header spawn is not read (it holds no position of the
//      game's). The facing is the script's fourth argument as the
//      converter stored it; the package's export records the script
//      call it came from (its file, function, instruction and offset).
//      Reading it as the yaw about +z from +x in degrees is an inference
//      that is not verified: the original turns its front, -z, about its
//      up by that angle as D3DX's rotation does, and the engine's frame
//      is taken to read that as the same angle.
//      stage_collision_lowest_z(pieces) is the least z of every vertex of
//      every part's simple and complex mesh of the pieces; no value when
//      they hold no vertex. stage_spawn_trace(start, lowest_z) is the line
//      the player is placed by, the player standing on the first face it
//      meets: from the start's point straight down to `lowest_z`, a drop
//      reaching the collision's lowest vertex; its facing the start's.
//   6a. stage_inspection_view(header, focus, draws, lens) is where a view
//      of the start stands. With an authored inspection view it is the
//      header's eye and target (`near` 0). Otherwise it looks at `focus`
//      (the start's point), yaw 0, pitched down by the lens's pitch. The
//      view's reach is its far distance, held to the largest of its class
//      1 to 3 cutoffs when it has cutoffs. The draws near the focus are
//      those whose box comes within the reach of it (`near` counts them);
//      the box framed is centred on the focus and holds each near draw's
//      box cut to the cube of the reach about the focus. The distance fits
//      that box's sphere (radius half its diagonal, times the aspect when
//      wider than tall) in half the lens's horizontal field, but is at
//      most the reach, so the focus stands where the view draws the
//      stage's classes (bw/rendering/stage_scene.hpp, contract 3b). No
//      draw near the focus is the explicit failure: no value. The stage's
//      collision never sets the view.
//   6b. stage_preview_start(scene, pieces, draws, settings, ask) is the
//      unscripted preview policy, for a package no script places the
//      player in. It is never an authored start: its source is
//      UnscriptedPreview. Its candidates are the triangles whose unit
//      normal's z is at least settings.walkable_floor_z, of the mesh each
//      part's simple queries read (its `use`; bw/content/collision_payload.hpp),
//      of the pieces in order; piece p's part k is the scene's body
//      numbered by the parts of the pieces before p plus k (precondition:
//      the pieces were added by add_stage_piece, in this order, as the
//      scene's first bodies). Each is ranked by the distance from its
//      centroid to the nearest draw box (0 inside one), then the
//      horizontal distance from its centroid to the centre of the box
//      holding every draw box, then piece, part and face. In rank order
//      each is tried until one holds, every candidate if none does:
//        a. her movement (bw/characters/character_movement.hpp) with
//           `settings` and `ask`, her place put above the centroid so her
//           capsule's lower sphere meets the triangle's plane
//           (settings.radius over the normal's z), ends its first tick
//           with no move on a walkable floor, not falling (that header's
//           contract 2);
//        b. the capsule at the place it ends overlaps nothing that blocks
//           `ask`;
//        c. the line by `ask` from the capsule's centre down by
//           half_height plus max_step_height meets this triangle first.
//      The start is its point the place the movement ended, facing 0, and
//      support the triangle. With none, the failure holds how many were
//      ranked and tried and, for the first kPreviewReportedCandidates
//      tried, the triangle and the step that refused it; with no draw box
//      or no candidate, nothing is tried.
//   7. The gimmicks a package keeps are resident and inactive: no gimmick
//      is drawn, collided with or moved while the game has not started
//      its slot (stage_asset.hpp, rule 10); nothing here starts one: the
//      game starts a slot through bw/game/stage/gimmicks.hpp.
//
// Core guidelines read: I.1, E.27, F.20.
namespace bw::game {

struct StagePackage {
  content::AssetHandle asset{};
  content::StagePayloadView view{};
};

enum class StagePackageError : std::uint8_t {
  None,
  IdInvalid,
  LoadFailed,
  DecodeFailed,
};

struct StagePackageFailure {
  StagePackageError error{StagePackageError::None};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == StagePackageError::None; }
};

[[nodiscard]] StagePackageFailure load_stage_package(const content::Loader& loader,
                                                     std::string_view id, StagePackage& out);

[[nodiscard]] std::vector<std::string> stage_collisions(const StagePackage& package);

[[nodiscard]] std::optional<content::StageEnvironmentRecord>
stage_environment(const StagePackage& package, std::uint32_t capture) noexcept;

[[nodiscard]] std::optional<std::array<float, 4>> stage_class_cutoffs(const StagePackage& package,
                                                                      float far) noexcept;

[[nodiscard]] std::optional<std::uint32_t> stage_number(std::string_view name) noexcept;

// Contract 6: where the start comes from.
enum class StageStartSource : std::uint8_t {
  // The package's script places the player.
  Script,
  // The unscripted preview policy chose it (contract 6b).
  UnscriptedPreview,
};

// A triangle of a stage piece: its piece in the package's order, its part
// and its index in the part's mesh that answers simple queries.
struct StageTriangle {
  std::uint32_t piece{};
  std::uint32_t part{};
  std::uint32_t face{};
};

struct StageStart {
  StageStartSource source{StageStartSource::Script};
  std::array<float, 3> point{};
  float facing_degrees{};
  // UnscriptedPreview: the triangle that supports her.
  StageTriangle support{};
};

[[nodiscard]] std::optional<StageStart>
stage_scripted_start(const content::StagePayloadHeader& header) noexcept;

[[nodiscard]] std::optional<float>
stage_collision_lowest_z(std::span<const content::CollisionPayloadView> pieces);

struct StageSpawnTrace {
  std::array<float, 3> from{};
  std::array<float, 3> to{};
  float facing_degrees{};
};
[[nodiscard]] StageSpawnTrace stage_spawn_trace(const StageStart& start, float lowest_z) noexcept;

// A placed draw of the stage: its box in the world, engine frame.
struct StageDrawBox {
  std::array<float, 3> min{};
  std::array<float, 3> max{};
};

struct StageInspectionView {
  std::array<float, 3> eye{};
  std::array<float, 3> target{};
  // Contract 6a: the draws near the focus the distance was fitted to.
  std::uint32_t near{};
};
// A lens: its vertical field of view, its width over its height, and how
// far a view may pitch down, degrees.
struct StageLens {
  float vertical_fov_degrees{};
  float aspect{};
  float pitch_down_degrees{};
  // Contract 6a: the view's far distance and its class cutoffs, if any.
  float far{};
  std::optional<std::array<float, 4>> class_cutoffs{};
};
[[nodiscard]] std::optional<StageInspectionView>
stage_inspection_view(const content::StagePayloadHeader& header, const std::array<float, 3>& focus,
                      std::span<const StageDrawBox> draws, const StageLens& lens);

// Contract 6b: the step that refused a candidate.
enum class StagePreviewRefusal : std::uint8_t {
  // a: her movement found no walkable floor (she would fall).
  Falls,
  // b: the capsule where she stands overlaps something that blocks.
  Blocked,
  // c: the floor under her is another face.
  OtherSupport,
};

struct StagePreviewTried {
  StageTriangle triangle{};
  std::array<float, 3> centroid{};
  StagePreviewRefusal refusal{};
};

inline constexpr std::size_t kPreviewReportedCandidates = 8;

struct StagePreviewResult {
  // The start, when a candidate held.
  std::optional<StageStart> start{};
  std::uint32_t ranked{};
  std::uint32_t tried{};
  // The first kPreviewReportedCandidates refused, in rank order.
  std::vector<StagePreviewTried> refused{};
};

[[nodiscard]] StagePreviewResult
stage_preview_start(const physics::Scene& scene,
                    std::span<const content::CollisionPayloadView> pieces,
                    std::span<const StageDrawBox> draws,
                    const characters::CharacterMovementSettings& settings, physics::Ask ask);

} // namespace bw::game

#endif

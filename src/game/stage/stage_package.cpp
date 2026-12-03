// The game's stage package policy (bw/game/stage/stage_package.hpp).
#include "bw/game/stage/stage_package.hpp"

#include "bw/content/asset_id.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/loader.hpp"
#include "bw/content/stage_asset.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/hit.hpp"
#include "bw/world/object.hpp"
#include "bw/world/tick_function.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace bw::game {

StagePackageFailure load_stage_package(const content::Loader& loader, std::string_view id,
                                       StagePackage& out) {
  out = StagePackage{};
  const content::AssetIdResult made = content::make_asset_id(id);
  if (!made.ok()) {
    return {StagePackageError::IdInvalid,
            std::string(id) + ": error " + std::to_string(static_cast<unsigned>(made.error))};
  }
  content::LoadResult loaded = loader.load(made.id, content::AssetKind::Stage);
  if (!loaded.ok()) {
    return {StagePackageError::LoadFailed, content::load_failure_text(loaded.failure)};
  }
  StagePackage built;
  built.asset = std::move(loaded.handle);
  const content::StagePayloadFailure decoded =
      content::decode_stage_payload(built.asset.payload(), built.view);
  if (!decoded.ok()) {
    return {StagePackageError::DecodeFailed,
            std::string(id) + ": error " + std::to_string(static_cast<unsigned>(decoded.error)) +
                " record " + std::to_string(decoded.index)};
  }
  out = std::move(built);
  return {};
}

std::vector<std::string> stage_collisions(const StagePackage& package) {
  std::vector<std::string> ids;
  ids.reserve(package.view.header().collision_count);
  for (std::uint32_t c = 0; c < package.view.header().collision_count; ++c) {
    ids.emplace_back(package.view.collision(c));
  }
  return ids;
}

std::optional<content::StageEnvironmentRecord> stage_environment(const StagePackage& package,
                                                                 std::uint32_t capture) noexcept {
  const content::StagePayloadHeader& h = package.view.header();
  if (h.environment_count == 0U) {
    return std::nullopt;
  }
  const std::uint32_t chosen = capture < h.capture_count ? capture : 0U;
  return package.view.environment(package.view.capture(chosen).environment);
}

std::optional<std::array<float, 4>> stage_class_cutoffs(const StagePackage& package,
                                                        float far) noexcept {
  const content::StagePayloadHeader& h = package.view.header();
  if (h.class_distance_state != 1U) {
    return std::nullopt;
  }
  return std::array<float, 4>{far, h.class_distances[0], h.class_distances[1],
                              h.class_distances[2]};
}

std::optional<std::uint32_t> stage_number(std::string_view name) noexcept {
  if (name.size() < 4U) {
    return std::nullopt;
  }
  const char tens = name[2];
  const char units = name[3];
  if (tens < '0' || tens > '9' || units < '0' || units > '9') {
    return std::nullopt;
  }
  return static_cast<std::uint32_t>((10 * (tens - '0')) + (units - '0'));
}

std::optional<StageStart> stage_scripted_start(const content::StagePayloadHeader& header) noexcept {
  if (header.spawn_state != static_cast<std::uint32_t>(content::StageSpawnState::Script)) {
    return std::nullopt;
  }
  StageStart start{};
  start.source = StageStartSource::Script;
  start.point = header.spawn;
  start.facing_degrees = header.spawn_facing_degrees;
  return start;
}

std::optional<float>
stage_collision_lowest_z(std::span<const content::CollisionPayloadView> pieces) {
  std::optional<float> lowest;
  const auto add = [&lowest](std::span<const float> positions) {
    for (std::size_t v = 2; v < positions.size(); v += 3U) {
      lowest = lowest.has_value() ? std::min(*lowest, positions[v]) : positions[v];
    }
  };
  for (const content::CollisionPayloadView& piece : pieces) {
    for (std::uint32_t k = 0; k < piece.part_count(); ++k) {
      const content::CollisionPartRecord part = piece.part(k);
      add(piece.positions(part.simple));
      add(piece.positions(part.complex));
    }
  }
  return lowest;
}

StageSpawnTrace stage_spawn_trace(const StageStart& start, float lowest_z) noexcept {
  StageSpawnTrace trace{};
  trace.from = start.point;
  trace.to = {std::get<0>(start.point), std::get<1>(start.point), lowest_z};
  trace.facing_degrees = start.facing_degrees;
  return trace;
}

std::optional<StageInspectionView> stage_inspection_view(const content::StagePayloadHeader& header,
                                                         const std::array<float, 3>& focus,
                                                         std::span<const StageDrawBox> draws,
                                                         const StageLens& lens) {
  if (header.inspection_state == 1U) {
    return StageInspectionView{header.inspection_eye, header.inspection_target, 0U};
  }
  // Departure from the focus framing below: the view stands within what
  // the stage draws, its far distance and its largest class cutoff
  // (contract 6a), and that reach also says which draws are near.
  float reach = lens.far;
  if (lens.class_cutoffs.has_value()) {
    const std::array<float, 4>& c = *lens.class_cutoffs;
    reach = std::min(reach, std::max({c[1], c[2], c[3]}));
  }
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Editor/UnrealEd/Private/EditorServer.cpp:4893-4960 (MoveViewportCamerasToActor:
  // the box framed is the union of the focused primitives' world bounds).
  // Departure from that source: the box is centred on the focus, the start, and holds each
  // near draw's box cut to the cube of the reach, so a draw spanning the stage does not
  // set the distance.
  std::array<float, 3> half{};
  std::uint32_t near = 0;
  for (const StageDrawBox& box : draws) {
    float gap_squared = 0.0F;
    for (std::size_t a = 0; a < 3U; ++a) {
      const float below = box.min.at(a) - focus.at(a);
      const float above = focus.at(a) - box.max.at(a);
      const float gap = std::max({below, above, 0.0F});
      gap_squared += gap * gap;
    }
    if (gap_squared > reach * reach) {
      continue;
    }
    ++near;
    for (std::size_t a = 0; a < 3U; ++a) {
      const float low = std::max(box.min.at(a) - focus.at(a), -reach);
      const float high = std::min(box.max.at(a) - focus.at(a), reach);
      half.at(a) = std::max({half.at(a), -low, high});
    }
  }
  if (near == 0U) {
    return std::nullopt;
  }
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Editor/UnrealEd/Private/EditorViewportClient.cpp:955-1003 (FocusViewportOnBox:
  // the box's sphere, scaled by the aspect when wider than tall, at its radius over the tangent
  // of half the horizontal field, backed off along the view's forward from the centre).
  // Omitted: its minimum focus radius and its orthographic branch: the near box is never
  // empty here and the game's views are perspective.
  constexpr float kPi = 3.14159265358979323846F;
  const float half_horizontal =
      std::atan(std::tan(lens.vertical_fov_degrees * kPi / 360.0F) * lens.aspect);
  float radius =
      std::sqrt((std::get<0>(half) * std::get<0>(half)) + (std::get<1>(half) * std::get<1>(half)) +
                (std::get<2>(half) * std::get<2>(half)));
  if (lens.aspect > 1.0F) {
    radius *= lens.aspect;
  }
  const float distance = std::min(radius / std::tan(half_horizontal), reach);
  const float pitch = lens.pitch_down_degrees * kPi / 180.0F;
  StageInspectionView view{};
  view.target = focus;
  view.near = near;
  // Forward is (cos p, 0, -sin p) at yaw 0; the eye backs off along it.
  view.eye = {std::get<0>(focus) - (distance * std::cos(pitch)), std::get<1>(focus),
              std::get<2>(focus) + (distance * std::sin(pitch))};
  return view;
}

namespace {

using math::Vector3f;

// Contract 6b: one candidate, its rank keys and where it stands.
struct Candidate {
  StageTriangle triangle{};
  physics::BodyId body{};
  Vector3f centroid{math::zero_init};
  // Its unit normal's z: her place stands radius / z above the centroid,
  // so her lower sphere meets the triangle's plane.
  float normal_z{1.0F};
  float terrain_gap{};
  float from_middle{};
};

// The mesh a part's simple queries read under its use: the complex mesh
// when the complex mesh answers both (bw/content/collision_payload.hpp).
const content::CollisionMeshRange& simple_mesh(const content::CollisionPartRecord& part) noexcept {
  return part.use == 2U ? part.complex : part.simple;
}

// The distance from a point to a box, 0 inside it.
float box_gap(const StageDrawBox& box, const Vector3f& p) noexcept {
  const std::array<float, 3> q{p.x, p.y, p.z};
  float squared = 0.0F;
  for (std::size_t a = 0; a < 3U; ++a) {
    const float gap = std::max({box.min.at(a) - q.at(a), q.at(a) - box.max.at(a), 0.0F});
    squared += gap * gap;
  }
  return std::sqrt(squared);
}

// The movement's intent with no move: the placed first tick only finds the
// floor (character_movement.hpp, contract 2).
struct Still final : characters::MovementIntentSource {
  characters::MovementIntent intent(const world::TickContext& /*context*/,
                                    const world::Transform& /*current*/) override {
    return {};
  }
};

} // namespace

StagePreviewResult stage_preview_start(const physics::Scene& scene,
                                       std::span<const content::CollisionPayloadView> pieces,
                                       std::span<const StageDrawBox> draws,
                                       const characters::CharacterMovementSettings& settings,
                                       physics::Ask ask) {
  StagePreviewResult result{};
  if (draws.empty()) {
    return result;
  }
  StageDrawBox all = draws.front();
  for (const StageDrawBox& box : draws) {
    for (std::size_t a = 0; a < 3U; ++a) {
      all.min.at(a) = std::min(all.min.at(a), box.min.at(a));
      all.max.at(a) = std::max(all.max.at(a), box.max.at(a));
    }
  }
  const float middle_x = (std::get<0>(all.min) + std::get<0>(all.max)) * 0.5F;
  const float middle_y = (std::get<1>(all.min) + std::get<1>(all.max)) * 0.5F;
  std::vector<Candidate> candidates;
  std::uint32_t body = 0;
  for (std::uint32_t p = 0; p < pieces.size(); ++p) {
    const content::CollisionPayloadView& piece = pieces[p];
    for (std::uint32_t k = 0; k < piece.part_count(); ++k, ++body) {
      const content::CollisionMeshRange& mesh = simple_mesh(piece.part(k));
      const std::span<const float> positions = piece.positions(mesh);
      const std::span<const std::uint32_t> indices = piece.indices(mesh);
      const auto corner = [&](std::size_t i) {
        const std::size_t v = std::size_t{indices[i]} * 3U;
        return Vector3f{positions[v], positions[v + 1U], positions[v + 2U]};
      };
      for (std::uint32_t f = 0; (std::size_t{f} * 3U) + 2U < indices.size(); ++f) {
        const Vector3f a = corner(std::size_t{f} * 3U);
        const Vector3f b = corner((std::size_t{f} * 3U) + 1U);
        const Vector3f c = corner((std::size_t{f} * 3U) + 2U);
        Vector3f normal = (b - a).cross(c - a);
        if (!normal.normalize() || normal.z < settings.walkable_floor_z) {
          continue;
        }
        Candidate candidate{};
        candidate.triangle = {p, k, f};
        candidate.body = physics::BodyId{body};
        candidate.centroid = (a + b + c) / 3.0F;
        candidate.normal_z = normal.z;
        candidate.terrain_gap = std::numeric_limits<float>::max();
        for (const StageDrawBox& box : draws) {
          candidate.terrain_gap = std::min(candidate.terrain_gap, box_gap(box, candidate.centroid));
        }
        const float dx = candidate.centroid.x - middle_x;
        const float dy = candidate.centroid.y - middle_y;
        candidate.from_middle = std::sqrt((dx * dx) + (dy * dy));
        candidates.push_back(candidate);
      }
    }
  }
  std::ranges::sort(candidates, [](const Candidate& l, const Candidate& r) {
    return std::tie(l.terrain_gap, l.from_middle, l.triangle.piece, l.triangle.part,
                    l.triangle.face) < std::tie(r.terrain_gap, r.from_middle, r.triangle.piece,
                                                r.triangle.part, r.triangle.face);
  });
  result.ranked = static_cast<std::uint32_t>(candidates.size());
  const Vector3f lift{0.0F, 0.0F, settings.half_height - settings.radius};
  for (const Candidate& candidate : candidates) {
    ++result.tried;
    const auto refuse = [&](StagePreviewRefusal refusal) {
      if (result.refused.size() < kPreviewReportedCandidates) {
        result.refused.push_back(
            {candidate.triangle,
             {candidate.centroid.x, candidate.centroid.y, candidate.centroid.z},
             refusal});
      }
    };
    // a. Her movement's first tick with no move, her lower sphere put on
    // the triangle's plane over the centroid: a walkable floor in reach,
    // or she falls.
    Still still;
    characters::CharacterMovement movement(scene, settings, still, ask);
    world::TickContext context{};
    context.clocks.step = 1.0 / 60.0;
    world::Transform placed{};
    placed.location =
        candidate.centroid + Vector3f{0.0F, 0.0F, settings.radius / candidate.normal_z};
    const world::Transform moved = movement.move(context, placed);
    if (movement.falling()) {
      refuse(StagePreviewRefusal::Falls);
      continue;
    }
    // b. Clearance where she stands.
    physics::QueryOptions options{};
    options.complexity = physics::Complexity::Simple;
    std::array<physics::Hit, 1> none{};
    if (scene
            .overlap(physics::capsule_shape({settings.radius, settings.half_height}),
                     moved.location + lift, math::Quaternion4f::identity, ask, options,
                     physics::QueryMode::Test, none)
            .blocking) {
      refuse(StagePreviewRefusal::Blocked);
      continue;
    }
    // c. The floor under her is this triangle.
    options.return_face = true;
    std::array<physics::Hit, 1> floor{};
    const Vector3f from = moved.location + lift;
    const physics::QueryResult met = scene.trace(
        from, from - Vector3f{0.0F, 0.0F, settings.half_height + settings.max_step_height}, ask,
        options, physics::QueryMode::Single, floor);
    if (met.count != 1U || floor[0].body != candidate.body ||
        floor[0].face != candidate.triangle.face) {
      refuse(StagePreviewRefusal::OtherSupport);
      continue;
    }
    StageStart start{};
    start.source = StageStartSource::UnscriptedPreview;
    start.point = {moved.location.x, moved.location.y, moved.location.z};
    start.support = candidate.triangle;
    result.start = start;
    return result;
  }
  return result;
}

} // namespace bw::game

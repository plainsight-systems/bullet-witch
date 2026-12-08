// Integration test: a stage's start, the one point her spawn and the wide
// view stand on, and the unscripted preview policy over a physics scene
// (bw/game/stage/stage_package.hpp, contracts 6, 6a and 6b), on a
// collision payload built here, with no game data.
#include "bw/characters/character_movement.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/stage_asset.hpp"
#include "bw/game/physics/stage_collision.hpp"
#include "bw/game/stage/stage_package.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/query.hpp"
#include "bw/physics/scene.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <vector>

namespace {

using bw::testing::require;

constexpr bw::characters::CharacterMovementSettings kSettings{
    .radius = 0.4F,
    .half_height = 0.85F,
    .walkable_floor_z = 0.69F,
    .gravity = 9.8F,
    .max_step_height = 0.45F,
    .turn_rate_degrees = 1440.0F,
};

using Triangle = std::array<std::array<float, 3>, 3>;

// A floor at height z under (x, y), facing up, and a ceiling one metre
// above the first floor, facing down: lower than her capsule.
constexpr Triangle floor_at(float x, float z) {
  return {{{x - 2.0F, -2.0F, z}, {x + 2.0F, -2.0F, z}, {x, 2.0F, z}}};
}
constexpr Triangle ceiling_at(float x) {
  return {{{x - 2.0F, -2.0F, 1.0F}, {x, 2.0F, 1.0F}, {x + 2.0F, -2.0F, 1.0F}}};
}

// A piece whose parts' simple meshes answer both queries
// (bw/content/collision_payload.hpp): the triangles before `split` are
// part 0's, the rest part 1's (none when `split` is their count); the
// words back the decoded view.
struct Piece {
  std::vector<std::uint32_t> words{};
  bw::content::CollisionPayloadView view{};
};

std::unique_ptr<Piece> make_piece(std::span<const Triangle> triangles, std::size_t split) {
  const auto vertices = static_cast<std::uint32_t>(triangles.size() * 3U);
  const auto first = static_cast<std::uint32_t>(split * 3U);
  const std::uint32_t parts = first == vertices ? 1U : 2U;
  const auto aligned = [](std::size_t bytes) { return (bytes + 15U) & ~std::size_t{15}; };
  bw::content::CollisionPayloadHeader header{};
  header.part_count = parts;
  header.vertex_count = vertices;
  header.index_count = vertices;
  header.parts_offset = static_cast<std::uint32_t>(aligned(sizeof(header)));
  header.positions_offset = static_cast<std::uint32_t>(
      aligned(header.parts_offset + (parts * sizeof(bw::content::CollisionPartRecord))));
  header.indices_offset =
      static_cast<std::uint32_t>(aligned(header.positions_offset + (vertices * 12U)));
  header.surfaces_offset =
      static_cast<std::uint32_t>(aligned(header.indices_offset + (vertices * 4U)));
  std::array<bw::content::CollisionPartRecord, 2> part{};
  part[0].use = 1;
  part[0].simple = {0, first, 0, first, 0, 0};
  part[1].use = 1;
  part[1].simple = {first, vertices - first, first, vertices - first, 0, 0};
  auto piece = std::make_unique<Piece>();
  piece->words.resize(header.surfaces_offset / 4U);
  auto* bytes = reinterpret_cast<std::byte*>(piece->words.data());
  std::memcpy(bytes, &header, sizeof(header));
  std::memcpy(bytes + header.parts_offset, part.data(), parts * sizeof(part[0]));
  std::size_t at = header.positions_offset;
  for (const Triangle& triangle : triangles) {
    for (const std::array<float, 3>& corner : triangle) {
      std::memcpy(bytes + at, corner.data(), 12U);
      at += 12U;
    }
  }
  for (std::uint32_t i = 0; i < vertices; ++i) {
    // Each index is relative to its mesh's first vertex.
    const std::uint32_t index = i < first ? i : i - first;
    std::memcpy(bytes + header.indices_offset + (std::size_t{i} * 4U), &index, 4U);
  }
  require(bw::content::decode_collision_payload(
              std::span<const std::byte>(bytes, piece->words.size() * 4U), piece->view)
              .ok(),
          "the built piece decodes");
  return piece;
}

struct World {
  std::unique_ptr<bw::physics::Backend> backend{};
  std::unique_ptr<bw::physics::Scene> scene{};
};

World make_world(const bw::content::CollisionPayloadView& piece) {
  World world{};
  bw::physics::BackendResult started = bw::physics::Backend::start(bw::memory::general_allocator());
  require(started.ok(), "the backend starts");
  world.backend = std::move(started.backend);
  world.scene = bw::physics::Scene::create(*world.backend, {});
  require(bw::game::add_stage_profiles(*world.scene).ok() &&
              bw::game::add_stage_piece(*world.scene, piece).ok(),
          "the piece's bodies");
  return world;
}

// (stage_package.hpp, contracts 6 and 6a): a Script spawn's start is the
// header's spawn and facing; the spawn line drops from that point and the
// wide view looks at it; an Unscripted spawn has no scripted start.
void scripted_start() {
  bw::content::StagePayloadHeader header{};
  header.spawn_state = static_cast<std::uint32_t>(bw::content::StageSpawnState::Script);
  header.spawn = {-384.88F, 353.66F, 8.9F};
  header.spawn_facing_degrees = 90.0F;
  const std::optional<bw::game::StageStart> scripted = bw::game::stage_scripted_start(header);
  require(scripted.has_value(), "a scripted start");
  const bw::game::StageStart start = scripted.value_or(bw::game::StageStart{});
  require(start.source == bw::game::StageStartSource::Script && start.point == header.spawn &&
              start.facing_degrees == 90.0F,
          "the script's start");
  const bw::game::StageSpawnTrace trace = bw::game::stage_spawn_trace(start, -10000.0F);
  const std::array<bw::game::StageDrawBox, 1> draws{
      bw::game::StageDrawBox{{-400.0F, 340.0F, 0.0F}, {-370.0F, 370.0F, 20.0F}}};
  const std::optional<bw::game::StageInspectionView> framed = bw::game::stage_inspection_view(
      header, start.point, draws, bw::game::StageLens{44.0F, 16.0F / 9.0F, 70.0F, 1000.0F, {}});
  require(framed.has_value(), "the wide view frames the start");
  const bw::game::StageInspectionView view = framed.value_or(bw::game::StageInspectionView{});
  require(trace.from == start.point && trace.facing_degrees == 90.0F &&
              view.target == start.point && view.near == 1U,
          "her spawn and the wide view stand on the start");
  header.spawn_state = static_cast<std::uint32_t>(bw::content::StageSpawnState::Unscripted);
  require(!bw::game::stage_scripted_start(header).has_value(), "no scripted start");
}

// (stage_package.hpp, contract 6b): the candidate nearest the middle is
// covered by a ceiling lower than her capsule and is refused; the next, in
// the piece's second part (its second body), is open and chosen, her
// place standing on it.
void preview_places() {
  const std::array<Triangle, 3> triangles{floor_at(0.0F, 0.0F), ceiling_at(0.0F),
                                          floor_at(10.0F, 0.0F)};
  const std::unique_ptr<Piece> piece = make_piece(triangles, 2U);
  const World world = make_world(piece->view);
  const std::array<bw::game::StageDrawBox, 1> draws{
      bw::game::StageDrawBox{{-3.0F, -3.0F, -1.0F}, {11.0F, 3.0F, 2.0F}}};
  const std::array<bw::content::CollisionPayloadView, 1> pieces{piece->view};
  const bw::game::StagePreviewResult result =
      bw::game::stage_preview_start(*world.scene, pieces, draws, kSettings,
                                    bw::physics::by_channel(bw::physics::kChannelCharacter));
  require(result.ranked == 2U && result.tried == 2U && result.refused.size() == 1U &&
              result.refused[0].triangle.face == 0U &&
              result.refused[0].refusal == bw::game::StagePreviewRefusal::Blocked,
          "the covered floor is tried first and refused");
  require(result.start.has_value(), "a placement");
  const bw::game::StageStart start = result.start.value_or(bw::game::StageStart{});
  require(start.source == bw::game::StageStartSource::UnscriptedPreview &&
              start.support.piece == 0U && start.support.part == 1U && start.support.face == 0U,
          "the open floor is chosen");
  const std::array<float, 3>& p = start.point;
  require(std::abs(p[0] - 10.0F) < 1.0e-3F && std::abs(p[1] + (2.0F / 3.0F)) < 1.0e-3F &&
              p[2] >= kSettings.radius + bw::characters::kMinFloorDistance - 1.0e-4F &&
              p[2] <= kSettings.radius + bw::characters::kMaxFloorDistance + 1.0e-4F,
          "she stands on it in the floor band");
}

// (stage_package.hpp, contract 6b): with every candidate refused the
// policy places nothing and says what it tried.
void preview_fails() {
  const std::array<Triangle, 2> triangles{floor_at(0.0F, 0.0F), ceiling_at(0.0F)};
  const std::unique_ptr<Piece> piece = make_piece(triangles, triangles.size());
  const World world = make_world(piece->view);
  const std::array<bw::game::StageDrawBox, 1> draws{
      bw::game::StageDrawBox{{-3.0F, -3.0F, -1.0F}, {3.0F, 3.0F, 2.0F}}};
  const std::array<bw::content::CollisionPayloadView, 1> pieces{piece->view};
  const bw::game::StagePreviewResult result =
      bw::game::stage_preview_start(*world.scene, pieces, draws, kSettings,
                                    bw::physics::by_channel(bw::physics::kChannelCharacter));
  require(!result.start.has_value() && result.ranked == 1U && result.tried == 1U &&
              result.refused.size() == 1U && result.refused[0].triangle.face == 0U &&
              result.refused[0].refusal == bw::game::StagePreviewRefusal::Blocked,
          "no placement, the refused candidate reported");
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"scripted_start", &scripted_start},
    Scenario{"preview_places", &preview_places},
    Scenario{"preview_fails", &preview_fails},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

// Integration test: the converted st01_a collision in a physics scene with
// the game's profiles, and her standard rig's sweeps through it
// (bw/game/physics/stage_collision.hpp, bw/camera/evaluator.hpp).
#include "bw/camera/evaluator.hpp"
#include "bw/camera/pose.hpp"
#include "bw/camera/scene_sweep.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/game/characters/alicia/view.hpp"
#include "bw/game/input/actions.hpp"
#include "bw/game/physics/stage_collision.hpp"
#include "bw/input/key_state.hpp"
#include "bw/input/player_input.hpp"
#include "bw/memory/allocator.hpp"
#include "bw/physics/scene.hpp"
#include "bw/platform/input/device_input.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace {

namespace alicia = bw::game::alicia;
using bw::math::Vector3f;
using bw::testing::require;

struct Arguments {
  std::filesystem::path asset{};
};

class Standard final : public bw::camera::Director {
public:
  bw::camera::RigId rig{};
  std::size_t run(double /*step*/, std::span<bw::camera::RigRequest> out) override {
    out[0] = bw::camera::RigRequest{rig, bw::camera::Layer::Main, nullptr};
    return 1;
  }
};

// (stage_collision.hpp, contracts 2 and 4; evaluator.hpp, contract 9): each
// part is one body in part order whose profile its category gives, so the
// camera channel passes the parts holding kCategoryCameraPasses where the
// character channel meets every part; and her standard rig, turned to face
// the read's wall spot's wall, is kept on her side of it by its sweeps.
void stage_run(const Arguments& arguments) {
  std::ifstream file(arguments.asset, std::ios::binary);
  const std::vector<char> text{std::istreambuf_iterator<char>(file), {}};
  std::vector<std::byte> bytes(text.size());
  std::transform(text.begin(), text.end(), bytes.begin(), [](char c) { return std::byte(c); });
  const bw::content::CookedParse parse = bw::content::parse_cooked_header(bytes);
  bw::content::CollisionPayloadView view;
  require(parse.ok() && bw::content::decode_collision_payload(
                            bw::content::cooked_payload(bytes, parse.header), view)
                            .ok(),
          "the asset decodes");
  bw::physics::BackendResult started = bw::physics::Backend::start(bw::memory::general_allocator());
  const std::unique_ptr<bw::physics::Scene> scene =
      bw::physics::Scene::create(*started.backend, {});
  require(bw::game::add_stage_profiles(*scene).ok() && bw::game::add_stage_piece(*scene, view).ok(),
          "the piece");

  // Through each part's first coarse triangle, every answer at most Overlap
  // so nothing nearer cuts the list.
  bw::physics::Responses overlap{};
  overlap.set_all(bw::physics::Response::Overlap);
  for (std::uint32_t part = 0; part < view.part_count(); ++part) {
    const bw::content::CollisionPartRecord record = view.part(part);
    const std::span<const float> p = view.positions(record.simple);
    const std::span<const std::uint32_t> i = view.indices(record.simple);
    const auto corner = [&](std::size_t k) {
      const std::size_t v = std::size_t{i[k]} * 3U;
      return Vector3f{p[v], p[v + 1U], p[v + 2U]};
    };
    const Vector3f centre = (corner(0) + corner(1) + corner(2)) / 3.0F;
    const Vector3f normal = (corner(1) - corner(0)).cross(corner(2) - corner(0)).safe_normal();
    for (const bw::physics::Channel channel :
         {bw::physics::kChannelCharacter, bw::physics::kChannelCamera}) {
      std::array<bw::physics::Hit, 64> out{};
      const bw::physics::QueryResult met = scene->trace(
          centre + normal * 0.5F, centre - normal * 0.25F,
          bw::physics::by_channel(channel, overlap), {}, bw::physics::QueryMode::Multi, out);
      const bool meets =
          std::any_of(out.begin(), out.begin() + met.count,
                      [&](const bw::physics::Hit& hit) { return hit.body.value == part; });
      const bool passes = channel == bw::physics::kChannelCamera &&
                          (record.category & bw::game::kCategoryCameraPasses) != 0U;
      require(meets != passes, part, "the part's answer to the channel");
    }
  }

  // Her place on the ground at the read's wall spot, the wall toward +y;
  // the stick held to the left until she faces -y (yaw 270), so the boom
  // reaches back at it.
  const Vector3f spot{-289.331F, -261.641F, 35.149F};
  std::array<bw::physics::Hit, 1> ground{};
  require(scene->trace(spot + Vector3f{0, 0, 2}, spot - Vector3f{0, 0, 2},
                       bw::physics::by_channel(bw::physics::kChannelCharacter), {},
                       bw::physics::QueryMode::Single, ground)
                  .count == 1U,
          "the ground");
  const auto input = bw::input::PlayerInput::create({});
  require(bw::game::load_game_input(*input).ok(), "the game's input");
  bw::camera::SceneSweep sweep(*scene);
  const auto evaluator = bw::camera::Evaluator::create({});
  evaluator->set_sweep_query(&sweep);
  require(evaluator->load_rigs(alicia::rigs(), *input).ok(), "her rigs load");
  Standard director;
  director.rig = evaluator->find_rig(alicia::kRigStandard);
  evaluator->set_director(&director);
  evaluator->context().owner_location =
      ground[0].location + Vector3f{0, 0, alicia::kBodyBelowPlace};
  bw::input::KeyState keys;
  const bw::camera::Evaluation* evaluation = nullptr;
  const auto turned = [&] {
    return evaluation != nullptr && evaluation->pose.yaw_degrees > 180.0F &&
           evaluation->pose.yaw_degrees <= 275.0F;
  };
  for (int guard = 0; guard < 600 && !turned(); ++guard) {
    keys.accumulate({bw::platform::InputElement::PadRightX, -1.0F});
    keys.begin_frame();
    input->evaluate(keys);
    evaluation = &evaluator->evaluate(1.0 / 60.0);
  }
  const Vector3f pivot = evaluator->context().owner_location + Vector3f{0, 0, alicia::kPivotHeight};
  const float yaw = evaluation->pose.yaw_degrees;
  const Vector3f unpushed =
      pivot + bw::camera::right(yaw) * alicia::kShoulder +
      bw::camera::forward(yaw, evaluation->pose.pitch_degrees) * -alicia::kBehind;
  const auto blocked = [&](const Vector3f& end) {
    std::array<bw::physics::Hit, 1> out{};
    return scene
        ->trace(pivot, end, bw::physics::by_channel(bw::physics::kChannelCamera), {},
                bw::physics::QueryMode::Test, out)
        .blocking;
  };
  require(blocked(unpushed) && !blocked(evaluation->pose.location),
          "the boom's end is through the wall and the camera is in front of it");
}

using Scenario = bw::testing::Scenario<Arguments>;
constexpr std::array kScenarios{Scenario{"stage_run", &stage_run}};

} // namespace

int main(int argc, char** argv) {
  return bw::testing::run_scenario(argc, argv, kScenarios, "<collision asset file>",
                                   [](std::span<char* const> rest, Arguments& out) {
                                     out.asset = rest.empty() ? "" : rest[0];
                                     return rest.size() == 1U;
                                   });
}

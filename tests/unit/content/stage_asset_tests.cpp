// Unit test: public contracts of bw/content/stage_asset.hpp; each scenario
// names the declarations it asserts.
#include "bw/content/stage_asset.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <utility>
#include <vector>

namespace {

using bw::content::StagePayloadError;
using bw::content::StagePayloadHeader;
using bw::testing::require;
namespace c = bw::content;

// A package of two meshes ("a" placed once, "b" its sky), one preload
// ("a"), one Cube capture (the default) giving one environment set, and
// one gimmick whose one part is the preload on joint 3, its spawn the
// script's.
struct Package {
  StagePayloadHeader header{};
  std::array<c::StageStringRecord, 2> meshes{{{0, 1}, {1, 1}}};
  c::StageInstanceRecord instance{0, 1, {1, 0, 0, 0, 1, 0, 0, 0, 1, 5, 6, 7}};
  c::StageStringRecord preload{0, 1};
  c::StageCaptureRecord capture{0, 1, {2, 1}, {}, 0, 0, 0, 0, {}, {}, 0};
  c::StageEnvironmentRecord environment{.light_direction = {0.0F, 0.0F, -1.0F},
                                        .camera_far = 1000.0F,
                                        .fog_max_opacity = 1.0F,
                                        .colour_gamma = 1.0F,
                                        .content_luminance = {1.0F, 1.0F, 1.0F}};
  c::StageGimmickRecord gimmick{{0, 1}, 0, 0, {}, 1, 0, 1, 0, 0, 0};
  c::StageGimmickPartRecord part{0, 3};
  std::uint32_t spawn_state{1};
  std::array<char, 3> strings{'a', 'b', 'c'};
};

std::vector<std::byte> bytes_of(Package p) {
  p.header = {2, 1, 0, 1, 1, 3, 256, 272, 336, 336, 352, 672, 1, 1};
  p.header.sky_transform = p.instance.transform;
  p.header.environment_count = 1;
  p.header.environments_offset = 464;
  // Two empty mesh volume records at 576; no volume, word or clip.
  p.header.mesh_volumes_offset = 576;
  p.header.volumes_offset = 608;
  p.header.draw_volumes_offset = 608;
  p.header.clips_offset = 608;
  p.header.gimmick_count = 1;
  p.header.gimmick_part_count = 1;
  p.header.gimmicks_offset = 608;
  p.header.gimmick_parts_offset = 656;
  p.header.gimmick_clips_offset = 672;
  p.header.resident_collisions_offset = 672;
  p.header.spawn_state = p.spawn_state;
  std::vector<std::byte> out(688);
  std::memcpy(out.data(), &p.header, sizeof(p.header));
  std::memcpy(out.data() + 256, p.meshes.data(), sizeof(p.meshes));
  std::memcpy(out.data() + 272, &p.instance, sizeof(p.instance));
  std::memcpy(out.data() + 336, &p.preload, sizeof(p.preload));
  std::memcpy(out.data() + 352, &p.capture, sizeof(p.capture));
  std::memcpy(out.data() + 464, &p.environment, sizeof(p.environment));
  std::memcpy(out.data() + 608, &p.gimmick, sizeof(p.gimmick));
  std::memcpy(out.data() + 656, &p.part, sizeof(p.part));
  std::memcpy(out.data() + 672, p.strings.data(), p.strings.size());
  return out;
}

// (stage_asset.hpp, contract rules 2 to 14): a package that keeps every
// rule decodes with its meshes, instance and gimmick; each row breaks one
// rule and is refused by that rule's name.
void decode_rules() {
  c::StagePayloadView view;
  const std::vector<std::byte> valid = bytes_of(Package{});
  require(c::decode_stage_payload(valid, view).ok() && view.mesh(1) == "b" &&
              view.instance(0).transform[9] == 5.0F && view.text(view.capture(0).cube) == "c" &&
              view.environment(view.capture(0).environment).camera_far == 1000.0F &&
              view.text(view.gimmick(0).name) == "a" && view.gimmick_part(0).joint == 3U,
          "the package decodes with its records");
  const std::array<std::pair<std::function<void(Package&)>, StagePayloadError>, 6> rows{{
      {[](Package& p) { p.meshes[0].length = 0; }, StagePayloadError::StringInvalid},
      // The sky is drawn where the camera is, never as a placed instance.
      {[](Package& p) { p.instance.mesh = 1; }, StagePayloadError::InstanceInvalid},
      {[](Package& p) { p.capture.cube.length = 9; }, StagePayloadError::CaptureInvalid},
      {[](Package& p) { p.environment.camera_far = 0.0F; }, StagePayloadError::EnvironmentInvalid},
      // A gimmick part names a preload of the package.
      {[](Package& p) { p.part.preload = 1; }, StagePayloadError::GimmickInvalid},
      {[](Package& p) { p.spawn_state = 0; }, StagePayloadError::SpawnInvalid},
  }};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    Package broken;
    rows[i].first(broken);
    require(c::decode_stage_payload(bytes_of(broken), view).error == rows[i].second, i,
            "the broken rule is named");
  }
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"decode_rules", &decode_rules},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

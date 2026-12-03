// Integration test: Alicia's locomotion with the real player (bw/game/characters/alicia/
// locomotion.hpp, contracts 3, 5, 6). Stand 3 s, walk 1 s, dash 0.5 s at their speeds. Catches
// weighted speeds for cycle distances, a restart or clips on own clocks, a moving pose root.
#include "bw/game/characters/alicia/locomotion.hpp"
#include "bw/testing/player_fixture.hpp"
#include <cmath>
namespace {
namespace al = bw::game::alicia;
namespace anim = bw::animation;
namespace cc = bw::content_converter;
namespace fx = bw::testing::player;
void locomotion_table() {
  const std::array<double, 3> time{3.0, 1.0, 0.5}, metres{0.0, al::kWalkSpeed, al::kRunSpeed / 2};
  std::array<std::vector<std::byte>, 4> bytes;
  al::LocomotionClips c;
  const std::array views{&c.stand, &c.walk, &c.dash};
  cc::EncodeFailure e{};
  anim::Player player;
  std::array<anim::SourceId, 4> id{};
  bool ok = anim::create_player(fx::fixture().skeleton, fx::fixture().rig, player).ok();
  for (std::size_t k = 0; k < 3; ++k) {
    cc::ClipAssetData clip = fx::detail::clip(8, static_cast<float>(time.at(k)) * fx::kRate);
    clip.loops = true;
    clip.skeleton_names_hash = fx::fixture().skeleton.names_hash;
    clip.tracks = {fx::detail::track(0, fx::detail::ramp(clip.end, {}, {0, float(metres[k]), 0}))};
    bytes.at(k) = fx::detail::encoded(cc::encode_clip_asset(clip, e), e, "clip");
    ok = ok && anim::decode_clip_asset(bytes.at(k), *views.at(k)).error == anim::ClipAssetError{} &&
         player.add_clip(*views.at(k), id.at(k)) == anim::PlayerError{};
  }
  cc::ClipSetData set{.maximum = al::kRunSpeed};
  set.samples = {{std::string(al::kStandClip), 0}, {std::string(al::kWalkClip), al::kWalkSpeed}};
  set.samples.push_back({std::string(al::kDashClip), al::kRunSpeed});
  bytes[3] = fx::detail::encoded(cc::encode_clip_set_asset(set, e), e, "set");
  ok = ok && anim::decode_clip_set_asset(bytes[3], c.set).error == anim::ClipSetAssetError{} &&
       player.add_set(c.set, std::span(id).first(3), id[3]) == anim::PlayerError{};
  al::LocomotionAnimation locomotion;
  bw::testing::require(ok && locomotion.setup(player, fx::kBase, id[3], c).ok(), "set up");
  const double mid = (al::kRunSpeed - 3.0) / (al::kRunSpeed - al::kWalkSpeed);
  const std::array<std::array<double, 3>, 4> rows{
      {{0, 1, 0}, {al::kWalkSpeed, 0, 1}, {3.0, 0, mid}, {al::kRunSpeed, 0, 0}}};
  double phase = 0.0;
  for (std::size_t r = 0; r < rows.size(); ++r) {
    const std::array<double, 3> w{rows[r][1], rows[r][2], 1 - rows[r][1] - rows[r][2]};
    const double inverse = w[0] / time[0] + w[1] / time[1] + w[2] / time[2];
    const double distance = w[1] * metres[1] + w[2] * metres[2], s = rows[r][0];
    const double rate = distance > 0.0 ? s / (distance * inverse) : 1.0;
    ok = locomotion.request(float(s)).ok();
    const al::LocomotionState st = locomotion.state();
    double off = std::abs(st.rate - rate) + std::abs(st.weights[0] - w[0]) +
                 std::abs(st.weights[1] - w[1]) + std::abs(st.weights[2] - w[2]);
    player.advance(1.0F / 60.0F);
    player.evaluate(std::array<float, 12>{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0});
    phase = std::fmod(phase + (rate * inverse / 60.0), 1.0);
    const anim::LayerReport report = player.layer_report(fx::kBase);
    off += std::abs(report.phase - phase) + std::abs(fx::local(player.publication().model, 0, 1));
    bw::testing::require(ok && off < 1e-5 && report.play.value == 1U, r, "weights, rate, phase");
  }
}
constexpr std::array kScenarios{bw::testing::Scenario<void>{"locomotion_table", &locomotion_table}};
} // namespace
int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

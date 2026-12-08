// Unit test: public contracts of bw/animation/sampling.hpp; each scenario
// names the contract it asserts. Clip payloads are laid out here from the
// records bw/animation/clip_asset.hpp states and read through its decoder.
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/sampling.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

namespace {

namespace anim = bw::animation;
using bw::testing::require;
using Bytes = std::vector<std::byte>;
using Quat = std::array<float, 4>;

constexpr float kTolerance = 1e-5F;

// A clip's records with channel offsets relative to the key block, which
// lay_out moves to the payload start.
struct Clip {
  anim::ClipPayloadHeader header{};
  std::vector<anim::ClipTrackRecord> tracks{};
  std::vector<anim::ClipWeightTrackRecord> weights{};
  std::vector<anim::ClipEventRecord> events{};
  std::string strings{};
  Bytes keys{};

  template <class T> std::uint32_t append(const std::vector<T>& values) {
    const auto at = static_cast<std::uint32_t>(keys.size());
    keys.resize(keys.size() + (values.size() * sizeof(T)));
    std::memcpy(keys.data() + at, values.data(), values.size() * sizeof(T));
    return at;
  }
  anim::ClipChannelRecord channel(anim::ClipKeyEncoding encoding, const std::vector<float>& times,
                                  const auto& values) {
    anim::ClipChannelRecord c{};
    c.key_count = static_cast<std::uint32_t>(times.size());
    c.encoding = static_cast<std::uint32_t>(encoding);
    c.times_offset = append(times);
    c.values_offset = append(values);
    return c;
  }
};

anim::ClipChannelRecord constant(std::array<float, 4> value) {
  anim::ClipChannelRecord c{};
  c.constant = value;
  return c;
}

void pad16(Bytes& bytes) { bytes.resize((bytes.size() + 15U) & ~std::size_t{15}); }

template <class T> std::uint32_t put(Bytes& bytes, const std::vector<T>& records) {
  pad16(bytes);
  const auto at = static_cast<std::uint32_t>(bytes.size());
  bytes.resize(bytes.size() + (records.size() * sizeof(T)));
  std::memcpy(bytes.data() + at, records.data(), records.size() * sizeof(T));
  return at;
}

Bytes lay_out(Clip clip) {
  Bytes bytes(sizeof(anim::ClipPayloadHeader));
  anim::ClipPayloadHeader& h = clip.header;
  h.track_count = static_cast<std::uint32_t>(clip.tracks.size());
  h.weight_track_count = static_cast<std::uint32_t>(clip.weights.size());
  h.event_count = static_cast<std::uint32_t>(clip.events.size());
  // The key block's place is known once the records are placed; the
  // records are written again after it.
  h.tracks_offset = put(bytes, clip.tracks);
  h.weight_tracks_offset = put(bytes, clip.weights);
  h.events_offset = put(bytes, clip.events);
  pad16(bytes);
  h.strings_offset = static_cast<std::uint32_t>(bytes.size());
  h.string_bytes = static_cast<std::uint32_t>(clip.strings.size());
  bytes.resize(bytes.size() + clip.strings.size());
  std::memcpy(bytes.data() + h.strings_offset, clip.strings.data(), clip.strings.size());
  pad16(bytes);
  h.keys_offset = static_cast<std::uint32_t>(bytes.size());
  h.keys_bytes = static_cast<std::uint32_t>(clip.keys.size());
  bytes.insert(bytes.end(), clip.keys.begin(), clip.keys.end());
  const auto move = [&h](anim::ClipChannelRecord& c) {
    if (c.key_count != 0U) {
      c.times_offset += h.keys_offset;
      c.values_offset += h.keys_offset;
    }
  };
  for (anim::ClipTrackRecord& t : clip.tracks) {
    move(t.rotation);
    move(t.translation);
    move(t.scale);
  }
  for (anim::ClipWeightTrackRecord& w : clip.weights) {
    move(w.channel);
  }
  std::memcpy(bytes.data() + h.tracks_offset, clip.tracks.data(),
              clip.tracks.size() * sizeof(anim::ClipTrackRecord));
  std::memcpy(bytes.data() + h.weight_tracks_offset, clip.weights.data(),
              clip.weights.size() * sizeof(anim::ClipWeightTrackRecord));
  std::memcpy(bytes.data(), &h, sizeof(h));
  return bytes;
}

anim::ClipAssetView decode(const Bytes& bytes) {
  anim::ClipAssetView view;
  require(anim::decode_clip_asset(bytes, view).error == anim::ClipAssetError::None,
          "the laid-out clip decodes");
  return view;
}

bool near(float a, float b) { return std::fabs(a - b) <= kTolerance; }
bool near(const Quat& a, const Quat& b) {
  return near(a[0], b[0]) && near(a[1], b[1]) && near(a[2], b[2]) && near(a[3], b[3]);
}
bool near3(const std::array<float, 3>& a, const std::array<float, 3>& b) {
  return near(a[0], b[0]) && near(a[1], b[1]) && near(a[2], b[2]);
}

Quat about_z(float degrees) {
  const float half = degrees * 3.14159265358979F / 360.0F;
  return {0.0F, 0.0F, std::sin(half), std::cos(half)};
}

anim::ClipTrackRecord track(std::uint32_t bone) {
  anim::ClipTrackRecord t{};
  t.bone = bone;
  t.rotation = constant({0.0F, 0.0F, 0.0F, 1.0F});
  t.scale = constant({1.0F, 1.0F, 1.0F, 0.0F});
  return t;
}

// (sampling.hpp, contracts 1 to 3). Bone 0 turns 160 degrees about z from
// identity, its second key stored negated, and moves linearly; bone 1 has
// no track; bone 2's rotation keys are half-floats; two weight tracks, one
// keyed and one constant.
void channel_values() {
  Clip clip;
  clip.header.bone_count = 3;
  clip.header.end = 10.0F;
  clip.header.rate = 30.0F;
  clip.header.interpolation = static_cast<std::uint32_t>(anim::ClipInterpolation::Linear);
  const Quat far = about_z(160.0F);
  anim::ClipTrackRecord turn = track(0);
  turn.rotation = clip.channel(anim::ClipKeyEncoding::Float4, {0.0F, 10.0F},
                               std::vector<float>{0, 0, 0, 1, -far[0], -far[1], -far[2], -far[3]});
  turn.translation = clip.channel(anim::ClipKeyEncoding::Float3, {0.0F, 10.0F},
                                  std::vector<float>{0, 0, 0, 10, 20, 30});
  anim::ClipTrackRecord halves = track(2);
  // (0, 0, 0, 1) then (0.5, -0.5, 0.5, -0.5): 0x3C00 is 1, 0x3800 0.5, 0xB800 -0.5.
  halves.rotation =
      clip.channel(anim::ClipKeyEncoding::Half4, {0.0F, 4.0F},
                   std::vector<std::uint16_t>{0, 0, 0, 0x3C00, 0x3800, 0xB800, 0x3800, 0xB800});
  clip.tracks = {turn, halves};
  clip.strings = "openjaw";
  anim::ClipWeightTrackRecord keyed{};
  keyed.name_length = 4;
  keyed.channel =
      clip.channel(anim::ClipKeyEncoding::Float1, {0.0F, 10.0F}, std::vector<float>{0.0F, 1.0F});
  anim::ClipWeightTrackRecord flat{};
  flat.name_offset = 4;
  flat.name_length = 3;
  flat.channel = constant({0.7F, 0.0F, 0.0F, 0.0F});
  clip.weights = {keyed, flat};
  const Bytes bytes = lay_out(clip);
  const anim::ClipAssetView view = decode(bytes);

  // Contract 1: a quarter of the way along the arc, the second key's sign
  // flipped: 40 degrees, where a linear blend would give another angle.
  const anim::ClipTrackRecord t0 = view.track(0);
  require(near(anim::sample_track(view, t0, 2.5F).rotation, about_z(40.0F)),
          "a rotation between keys is on the shorter arc by the sine weights");
  require(near3(anim::sample_track(view, t0, 2.5F).translation, {2.5F, 5.0F, 7.5F}),
          "a translation between keys is linear");
  require(near3(anim::sample_track(view, t0, 15.0F).translation, {10.0F, 20.0F, 30.0F}) &&
              near3(anim::sample_track(view, t0, -1.0F).translation, {0.0F, 0.0F, 0.0F}),
          "the last key holds past the end and the first before the start");
  require(
      near(anim::sample_track(view, view.track(1), 4.0F).rotation, Quat{0.5F, -0.5F, 0.5F, -0.5F}),
      "a half key decodes as four IEEE half-floats");

  // Contract 2: the untracked bone takes its fill.
  const anim::LocalTransform fill{{0.0F, 1.0F, 0.0F, 0.0F}, {7.0F, 8.0F, 9.0F}, {2.0F, 2.0F, 2.0F}};
  const std::array<anim::LocalTransform, 3> untracked{anim::identity_transform(), fill,
                                                      anim::identity_transform()};
  std::array<anim::LocalTransform, 3> pose{};
  anim::sample_clip(view, 2.5F, untracked, pose);
  require(pose[1].rotation == fill.rotation && pose[1].translation == fill.translation &&
              pose[1].scale == fill.scale && near(pose[0].rotation, about_z(40.0F)),
          "a bone with no track takes untracked[bone]; a tracked bone its track");

  // Contract 3.
  std::array<float, 2> values{};
  anim::sample_weight_tracks(view, 2.5F, values);
  require(near(values[0], 0.25F) && near(values[1], 0.7F),
          "weight tracks sample linearly between keys and give their constant");
}

// (sampling.hpp, contracts 4 and 5). Bone 0 turns 90 degrees about z and
// moves along y over ten frames; events start at 0, 5, 5 and 10.
void root_and_events() {
  Clip clip;
  clip.header.bone_count = 2;
  clip.header.end = 10.0F;
  clip.header.rate = 30.0F;
  clip.header.interpolation = static_cast<std::uint32_t>(anim::ClipInterpolation::Linear);
  const Quat quarter = about_z(90.0F);
  anim::ClipTrackRecord root = track(0);
  root.rotation =
      clip.channel(anim::ClipKeyEncoding::Float4, {0.0F, 10.0F},
                   std::vector<float>{0, 0, 0, 1, quarter[0], quarter[1], quarter[2], quarter[3]});
  root.translation = clip.channel(anim::ClipKeyEncoding::Float3, {0.0F, 10.0F},
                                  std::vector<float>{1, 0, 0, 1, 10, 0});
  clip.tracks = {root};
  for (const std::int32_t start : {0, 5, 5, 10}) {
    anim::ClipEventRecord event{};
    event.start = start;
    clip.events.push_back(event);
  }
  const Bytes bytes = lay_out(clip);
  const anim::ClipAssetView view = decode(bytes);

  // Contract 4: from frame 5 (45 degrees) to 10 the step (0, 5, 0) is seen
  // in the frame of frame 5.
  const anim::LocalTransform late = anim::root_motion(view, 0, 5.0F, 10.0F);
  const float s = 5.0F * std::sqrt(0.5F);
  require(near(late.rotation, about_z(45.0F)) && near3(late.translation, {s, s, 0.0F}),
          "root motion is the difference in the frame of the earlier value");
  const anim::LocalTransform whole = anim::root_motion(view, 0, 0.0F, 10.0F);
  const anim::LocalTransform split =
      anim::compose_root_motion(anim::root_motion(view, 0, 0.0F, 5.0F), late);
  require(near(split.rotation, whole.rotation) && near3(split.translation, whole.translation),
          "composing the two sides, the earlier first, gives the whole");
  require(near3(anim::root_motion(view, 1, 0.0F, 10.0F).translation, {0.0F, 0.0F, 0.0F}),
          "a bone with no track has no root motion");

  // Contract 5: a start time collected once across consecutive advances
  // and across a loop.
  struct Row {
    float from;
    float to;
    bool include;
    std::uint32_t first;
    std::uint32_t count;
  };
  constexpr std::array<Row, 3> kRows{
      {{0.0F, 5.0F, true, 0, 3}, {0.0F, 5.0F, false, 1, 2}, {5.0F, 10.0F, false, 3, 1}}};
  for (std::size_t r = 0; r < kRows.size(); ++r) {
    const anim::EventRun run =
        anim::events_between(view, kRows[r].from, kRows[r].to, kRows[r].include);
    require(run.first == kRows[r].first && run.count == kRows[r].count, r,
            "the events whose start is in (from, to], or [from, to] for the first advance");
  }
}

constexpr std::array<bw::testing::Scenario<void>, 2> kScenarios{{
    {"channel_values", channel_values},
    {"root_and_events", root_and_events},
}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

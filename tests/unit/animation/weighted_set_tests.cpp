// Unit test: public contracts of bw/animation/weighted_set.hpp. Set
// payloads are laid out here from the records bw/animation/clip_set_asset.hpp
// states and read through its decoder.
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/weighted_set.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace anim = bw::animation;
using bw::testing::require;
using Bytes = std::vector<std::byte>;

template <class T> std::uint32_t put(Bytes& bytes, const T* data, std::size_t size) {
  bytes.resize((bytes.size() + 15U) & ~std::size_t{15});
  const auto at = static_cast<std::uint32_t>(bytes.size());
  bytes.resize(bytes.size() + size);
  std::memcpy(bytes.data() + at, data, size);
  return at;
}

// One axis from `minimum` to `maximum`; samples of (clip id, coordinate).
Bytes lay_out(float minimum, float maximum, bool wrap,
              const std::vector<std::pair<std::string, float>>& samples) {
  anim::ClipSetPayloadHeader h{};
  h.axis_count = 1;
  h.axis = anim::ClipSetAxisRecord{minimum, maximum, wrap ? 1U : 0U, 0.0F};
  std::vector<anim::ClipSetSampleRecord> records;
  std::vector<anim::ClipSetSegmentRecord> segments;
  std::string strings;
  for (std::uint32_t i = 0; i < samples.size(); ++i) {
    records.push_back({static_cast<std::uint32_t>(strings.size()),
                       static_cast<std::uint32_t>(samples[i].first.size()), samples[i].second, 0});
    strings += samples[i].first;
    if (i > 0U) {
      segments.push_back({i - 1U, i});
    }
  }
  h.sample_count = static_cast<std::uint32_t>(records.size());
  h.segment_count = static_cast<std::uint32_t>(segments.size());
  h.string_bytes = static_cast<std::uint32_t>(strings.size());
  Bytes bytes(sizeof(h));
  h.samples_offset = put(bytes, records.data(), records.size() * sizeof(records[0]));
  h.segments_offset = put(bytes, segments.data(), segments.size() * sizeof(segments[0]));
  h.strings_offset = put(bytes, strings.data(), strings.size());
  std::memcpy(bytes.data(), &h, sizeof(h));
  return bytes;
}

// (weighted_set.hpp, contracts 1 and 2): wrapped and clamped coordinates
// fall on the right segment at 1 - f and f, heaviest first; a clamped end
// gives its sample alone; samples naming one clip merge; the set's length
// is the inverse of the weighted sum of rate over length.
void lookup() {
  const Bytes turn = lay_out(
      -180.0F, 180.0F, true,
      {{"s.ba", -180.0F}, {"s.ri", -90.0F}, {"s.fr", 0.0F}, {"s.le", 90.0F}, {"s.ba", 180.0F}});
  const Bytes clamp = lay_out(0.0F, 10.0F, false, {{"s.p", 2.0F}, {"s.q", 8.0F}});
  const Bytes same = lay_out(0.0F, 10.0F, false, {{"s.x", 0.0F}, {"s.x", 10.0F}});
  anim::ClipSetAssetView views[3];
  const Bytes* payloads[3] = {&turn, &clamp, &same};
  for (std::size_t s = 0; s < 3; ++s) {
    require(anim::decode_clip_set_asset(*payloads[s], views[s]).error ==
                anim::ClipSetAssetError::None,
            s, "the laid-out set decodes");
  }
  struct Row {
    std::size_t set;
    float coordinate;
    std::uint32_t count;
    std::array<std::uint32_t, 2> samples;
    std::array<float, 2> weights;
  };
  constexpr std::array rows{
      Row{0, 45.0F, 2, {2, 3}, {0.5F, 0.5F}},
      Row{0, 180.0F, 1, {0, 0}, {1.0F, 0.0F}},
      Row{0, 200.0F, 2, {0, 1}, {7.0F / 9.0F, 2.0F / 9.0F}},
      Row{0, -560.0F, 2, {4, 3}, {7.0F / 9.0F, 2.0F / 9.0F}},
      Row{1, -5.0F, 1, {0, 0}, {1.0F, 0.0F}},
      Row{1, 20.0F, 1, {1, 0}, {1.0F, 0.0F}},
      Row{1, 3.5F, 2, {0, 1}, {0.75F, 0.25F}},
      Row{2, 5.0F, 1, {0, 0}, {1.0F, 0.0F}},
  };
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const Row& row = rows[i];
    const anim::SetWeights w = anim::lookup_set(views[row.set], row.coordinate);
    require(w.count == row.count, i, "count " + std::to_string(w.count));
    for (std::uint32_t k = 0; k < w.count; ++k) {
      require(w.samples[k] == row.samples[k] && std::abs(w.weights[k] - row.weights[k]) < 1e-5F, i,
              "sample " + std::to_string(w.samples[k]) + " at " + std::to_string(w.weights[k]));
    }
  }
  const std::array<float, 2> seconds{1.0F, 2.0F};
  require(std::abs(anim::set_length(seconds, std::array<float, 2>{0.5F, 0.5F}) - (4.0F / 3.0F)) <
              1e-6F,
          "the set's length is 1 / sum(w / length)");
  require(anim::set_length(seconds, std::array<float, 2>{0.0F, 0.0F}) == 0.0F,
          "no weight gives length 0");
}

using Scenario = bw::testing::Scenario<void>;

constexpr std::array kScenarios{
    Scenario{"lookup", &lookup},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

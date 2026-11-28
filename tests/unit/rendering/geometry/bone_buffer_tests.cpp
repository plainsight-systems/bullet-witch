// Unit test: public contracts of bw/rendering/geometry/bone_buffer.hpp that
// are plain memory (contracts 1 to 4); declare_bone_upload's device work is
// the feed's integration test's. No device.
#include "bw/rendering/geometry/bone_buffer.hpp"
#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace {

namespace geometry = bw::geometry;
using bw::testing::require;
using geometry::BoneBufferError;

constexpr std::array<float, geometry::kBoneTransformFloats> kIdentity{1, 0, 0, 0, 0, 1,
                                                                      0, 0, 0, 0, 1, 0};

// Two transforms whose every float is `base` plus its position.
std::vector<float> pose(float base) {
  std::vector<float> floats(std::size_t{2} * geometry::kBoneTransformFloats);
  for (std::size_t i = 0; i < floats.size(); ++i) {
    floats[i] = base + static_cast<float>(i);
  }
  return floats;
}

bool equal(std::span<const float> a, std::span<const float> b) {
  return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

// (bone_buffer.hpp, contracts 1 to 4): a new range is identity in both
// slots; an upload swaps the slots so the previous one holds the pose
// before; a frame with no upload reads its current slot for both; one row
// per BoneBufferError, each changing nothing.
void slots() {
  geometry::BoneBuffer buffer(8);
  geometry::BoneRange range{};
  require(buffer.allocate(2, range) == BoneBufferError::None && range.first == 0U &&
              range.bone_count == 2U && buffer.used() == 4U,
          "a range of two slots of bone_count transforms");
  require(buffer.slots(range) == 0U, "a new range's current and previous slots are 0");
  for (std::uint32_t s = 0; s < 2; ++s) {
    for (std::size_t b = 0; b < 2; ++b) {
      require(equal(buffer.transforms(range, s).subspan(b * 12U, 12U), kIdentity),
              "a new range holds the identity in both slots");
    }
  }
  const std::vector<float> first = pose(100.0F);
  const std::vector<float> second = pose(200.0F);
  buffer.begin_frame();
  require(buffer.upload(range, first) == BoneBufferError::None, "upload");
  require(buffer.slots(range) == 1U && equal(buffer.transforms(range, 1), first),
          "the upload lands in the new current slot, slot 1, the previous slot 0");
  buffer.begin_frame();
  require(buffer.slots(range) == 3U, "with no upload the range reads its current slot for both");
  require(buffer.upload(range, second) == BoneBufferError::None, "upload");
  require(buffer.slots(range) == 2U && equal(buffer.transforms(range, 0), second) &&
              equal(buffer.transforms(range, 1), first),
          "the previous slot holds the pose before");

  geometry::BoneRange other{};
  struct Row {
    BoneBufferError got;
    BoneBufferError want;
  };
  const std::array<Row, 5> rows{{
      {buffer.allocate(3, other), BoneBufferError::Full},
      {buffer.allocate(0, other), BoneBufferError::CountInvalid},
      {buffer.upload(geometry::BoneRange{4, 2}, first), BoneBufferError::RangeInvalid},
      {buffer.upload(range, std::span<const float>(first).first(23)),
       BoneBufferError::SizeMismatch},
      {buffer.upload(range, first), BoneBufferError::UploadedTwice},
  }};
  for (std::size_t r = 0; r < rows.size(); ++r) {
    require(rows[r].got == rows[r].want, r, "the refusal is named");
  }
  require(buffer.used() == 4U && buffer.slots(range) == 2U &&
              equal(buffer.transforms(range, 0), second),
          "a refusal allocates and writes nothing");
}

constexpr std::array<bw::testing::Scenario<void>, 1> kScenarios{{{"slots", slots}}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

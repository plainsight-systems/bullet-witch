// Unit test: public contracts of bw/animation/pose.hpp; each scenario names
// the contracts it asserts. A three-bone skeleton payload is laid out here
// from the records bw/animation/skeleton_asset.hpp states and read through
// its decoder.
#include "bw/animation/pose.hpp"
#include "bw/animation/skeleton_asset.hpp"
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
using Rows = std::array<float, anim::kTransformFloats>;

constexpr float kTolerance = 1e-5F;
constexpr float kPi = 3.14159265358979F;

Quat about(int axis, float degrees) {
  Quat q{0.0F, 0.0F, 0.0F, std::cos(degrees * kPi / 360.0F)};
  q[static_cast<std::size_t>(axis)] = std::sin(degrees * kPi / 360.0F);
  return q;
}
Quat negated(const Quat& q) { return {-q[0], -q[1], -q[2], -q[3]}; }
// a * b, Hamilton: b applied first.
Quat product(const Quat& a, const Quat& b) {
  return {a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
          a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
          a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
          a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2]};
}

bool near(float a, float b) { return std::fabs(a - b) <= kTolerance; }
bool near(const Quat& a, const Quat& b) {
  return near(a[0], b[0]) && near(a[1], b[1]) && near(a[2], b[2]) && near(a[3], b[3]);
}
bool near3(const std::array<float, 3>& a, const std::array<float, 3>& b) {
  return near(a[0], b[0]) && near(a[1], b[1]) && near(a[2], b[2]);
}

// A transform as pose.hpp's three rows of four.
Rows rows_of(const anim::LocalTransform& t) {
  const auto [x, y, z, w] = t.rotation;
  const std::array<float, 9> r{
      1 - 2 * (y * y + z * z), 2 * (x * y - w * z),     2 * (x * z + w * y),
      2 * (x * y + w * z),     1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
      2 * (x * z - w * y),     2 * (y * z + w * x),     1 - 2 * (x * x + y * y)};
  Rows out{};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t c = 0; c < 3; ++c) {
      out[row * 4 + c] = r[row * 3 + c] * t.scale[c];
    }
    out[row * 4 + 3] = t.translation[row];
  }
  return out;
}

anim::LocalTransform transform(Quat rotation, std::array<float, 3> translation) {
  return {rotation, translation, {1.0F, 1.0F, 1.0F}};
}

// Bones 0 <- 1 <- 2. Block A: bone 0 turned 90 degrees about z at (0, 1,
// 0), bone 1 at (2, 0, 0) from it, bone 2 turned 90 degrees about x at (0,
// 0, 3) from bone 1. Block B: the model-space transforms of a different
// pose, so the two readings of a bind differ.
std::array<anim::BoneRecord, 3> bones() {
  std::array<anim::BoneRecord, 3> b{};
  b[0].a = transform(about(2, 90.0F), {0.0F, 1.0F, 0.0F});
  b[1].a = transform({0.0F, 0.0F, 0.0F, 1.0F}, {2.0F, 0.0F, 0.0F});
  b[2].a = transform(about(0, 90.0F), {0.0F, 0.0F, 3.0F});
  b[0].b = transform(about(1, 30.0F), {1.0F, 0.0F, 0.0F});
  b[1].b = transform(about(1, 60.0F), {1.0F, 2.0F, 0.0F});
  b[2].b = transform(about(0, 45.0F), {1.0F, 2.0F, 4.0F});
  for (std::uint32_t k = 0; k < 3; ++k) {
    b[k].parent = static_cast<std::int32_t>(k) - 1;
    b[k].name_offset = k;
    b[k].name_length = 1;
  }
  return b;
}

Bytes lay_out(const std::array<anim::BoneRecord, 3>& records, anim::BindBlock bind) {
  anim::SkeletonPayloadHeader header{};
  header.bone_count = 3;
  header.bind_block = static_cast<std::uint32_t>(bind);
  header.string_bytes = 3;
  header.bones_offset = 32;
  // The bones end at byte 344; the strings start at the next multiple of 16.
  header.strings_offset = 352;
  Bytes bytes(header.strings_offset + 16U);
  std::memcpy(bytes.data(), &header, sizeof(header));
  std::memcpy(bytes.data() + header.bones_offset, records.data(), sizeof(records));
  std::memcpy(bytes.data() + header.strings_offset, "abc", 3);
  return bytes;
}

anim::SkeletonFailure skeleton_of(const Bytes& bytes, anim::Skeleton& out) {
  anim::SkeletonAssetView view;
  require(anim::decode_skeleton_asset(bytes, view).error == anim::SkeletonAssetError::None,
          "the laid-out skeleton decodes");
  return anim::make_skeleton(view, out);
}

bool identity(std::span<const float> floats) {
  constexpr Rows kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  for (std::size_t i = 0; i < floats.size(); ++i) {
    if (!near(floats[i], kIdentity[i % kIdentity.size()])) {
      return false;
    }
  }
  return true;
}

// (pose.hpp, contracts 1 and 6): the rest is block A; the bind is block B
// read as model space, or block A composed down when A is the bind; local
// to model composes parents first; skinning at the bind is identity.
void skeleton_and_spaces() {
  const std::array<anim::BoneRecord, 3> records = bones();
  anim::Skeleton by_b;
  require(skeleton_of(lay_out(records, anim::BindBlock::B), by_b).ok(), "make_skeleton, bind B");
  require(by_b.rest[2].translation == records[2].a.translation, "the rest is block A as stored");
  std::vector<float> model(std::size_t{3} * anim::kTransformFloats);
  std::vector<float> skinning(model.size());
  for (std::size_t k = 0; k < 3; ++k) {
    const Rows rows = rows_of(records[k].b);
    std::copy(rows.begin(), rows.end(), model.begin() + static_cast<std::ptrdiff_t>(k * 12));
  }
  anim::skinning_transforms(by_b, model, skinning);
  require(identity(skinning), "skinning at block B's model-space transforms is identity");

  anim::Skeleton by_a;
  require(skeleton_of(lay_out(records, anim::BindBlock::A), by_a).ok(), "make_skeleton, bind A");
  anim::local_to_model(by_a, by_a.rest, model);
  // Bone 2: (0, 1, 0) + rot_z(90) * ((2, 0, 0) + (0, 0, 3)) = (0, 3, 3).
  require(near(model[24 + 3], 0.0F) && near(model[24 + 7], 3.0F) && near(model[24 + 11], 3.0F),
          "a child's model transform is its local transform under its parent's");
  anim::skinning_transforms(by_a, model, skinning);
  require(identity(skinning), "skinning at the rest is identity when block A is the bind");

  // One row per SkeletonError.
  std::array<anim::BoneRecord, 3> flat = records;
  flat[1].b.scale = {1.0F, 0.0F, 1.0F};
  anim::Skeleton refused;
  const anim::SkeletonFailure singular = skeleton_of(lay_out(flat, anim::BindBlock::B), refused);
  require(singular.error == anim::SkeletonError::BindNotInvertible && singular.index == 1U &&
              refused.bone_count() == 0U,
          "a bind with a zero scale is BindNotInvertible at its bone");
  require(skeleton_of(lay_out(records, anim::BindBlock::Unknown), refused).error ==
              anim::SkeletonError::BindBlockUnknown,
          "an unknown bind block is BindBlockUnknown");
}

// (pose.hpp, contracts 3 to 5) on one bone.
void blends() {
  // Contract 3: the second rotation, stored negated, is taken in the first's
  // hemisphere.
  const std::array<anim::LocalTransform, 1> a{transform({0, 0, 0, 1}, {0.0F, 0.0F, 0.0F})};
  const std::array<anim::LocalTransform, 1> b{
      transform(negated(about(2, 90.0F)), {2.0F, 4.0F, 6.0F})};
  const std::array<std::span<const anim::LocalTransform>, 2> poses{a, b};
  const std::array<float, 2> weights{0.5F, 0.5F};
  std::array<anim::LocalTransform, 1> out{};
  anim::blend_poses(poses, weights, out);
  require(near(out[0].rotation, about(2, 45.0F)) && near3(out[0].translation, {1.0F, 2.0F, 3.0F}),
          "a blend sums in the first rotation's hemisphere and normalizes once");

  // Contract 4: the delta acts after the pose's rotation, in the parent's
  // frame; translation and scale by the weight.
  std::array<anim::LocalTransform, 1> pose{
      anim::LocalTransform{about(0, 90.0F), {1.0F, 1.0F, 1.0F}, {2.0F, 2.0F, 2.0F}}};
  const std::array<anim::LocalTransform, 1> delta{
      anim::LocalTransform{about(2, 90.0F), {4.0F, 0.0F, 0.0F}, {3.0F, 3.0F, 3.0F}}};
  anim::apply_additive(delta, 1.0F, pose);
  require(near(pose[0].rotation, product(about(2, 90.0F), about(0, 90.0F))),
          "an additive rotation multiplies on the parent side");
  pose[0] = anim::LocalTransform{about(0, 90.0F), {1.0F, 1.0F, 1.0F}, {2.0F, 2.0F, 2.0F}};
  anim::apply_additive(delta, 0.5F, pose);
  require(near(pose[0].rotation, product(about(2, 45.0F), about(0, 90.0F))) &&
              near3(pose[0].translation, {3.0F, 1.0F, 1.0F}) &&
              near3(pose[0].scale, {4.0F, 4.0F, 4.0F}),
          "an additive at half weight: half the turn, half the step, scale times 1 + w (s - 1)");

  // Contract 5: per bone, weight times mask; at or under the threshold
  // the pose beneath stays, at 1 the layer's is taken, between it moves.
  const anim::LocalTransform beneath = transform({0, 0, 0, 1}, {0.0F, 0.0F, 0.0F});
  const anim::LocalTransform layer = transform(about(1, 90.0F), {8.0F, 0.0F, 0.0F});
  std::array<anim::LocalTransform, 3> under{beneath, beneath, beneath};
  const std::array<anim::LocalTransform, 3> over{layer, layer, layer};
  const std::array<float, 3> mask{1.0F, anim::kWeightThreshold, 0.5F};
  anim::apply_override(over, mask, 1.0F, under);
  require(near(under[0].rotation, layer.rotation) && near3(under[0].translation, {8.0F, 0, 0}),
          "a bone at full weight takes the layer's transform");
  require(under[1].rotation == beneath.rotation && under[1].translation == beneath.translation,
          "a bone at the threshold keeps the pose beneath");
  require(near(under[2].rotation, about(1, 45.0F)) && near3(under[2].translation, {4.0F, 0, 0}),
          "a bone between moves along the arc and the line");
}

// (pose.hpp, contracts 1 to 6).
void operations() {
  skeleton_and_spaces();
  blends();
}

constexpr std::array<bw::testing::Scenario<void>, 1> kScenarios{{
    {"operations", operations},
}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

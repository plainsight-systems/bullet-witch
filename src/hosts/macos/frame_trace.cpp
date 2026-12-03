#include "frame_trace.hpp"

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/controls.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"

#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <system_error>

// Responsibility: the out-of-line part of frame_trace.hpp.
//
// The fixture's payloads follow the public layouts (skeleton_asset.hpp,
// rig_asset.hpp), every section 16-aligned: the skeleton's header at 0,
// two bones at 48, one control point at 256, its one influence at 304 and
// the names "ab" at 320; the rig's header at 0, its one base layer at 64,
// its one root at 96 and the name "base" at 112.
namespace bw::hosts::trace {
namespace {

template <class T> void put(std::vector<std::byte>& bytes, std::size_t at, const T& value) {
  if (bytes.size() < at + sizeof(T)) {
    bytes.resize(at + sizeof(T));
  }
  std::memcpy(bytes.data() + at, &value, sizeof(T));
}

void put_text(std::vector<std::byte>& bytes, std::size_t at, std::string_view text) {
  if (bytes.size() < at + text.size()) {
    bytes.resize(at + text.size());
  }
  std::memcpy(bytes.data() + at, text.data(), text.size());
}

// The rows of a unit quaternion's rotation: row r is the image of axis r.
std::array<float, 9> frame_rows(const std::array<float, 4>& q) {
  const float x = q[0];
  const float y = q[1];
  const float z = q[2];
  const float w = q[3];
  return {1.0F - (2.0F * ((y * y) + (z * z))), 2.0F * ((x * y) + (z * w)),
          2.0F * ((x * z) - (y * w)),          2.0F * ((x * y) - (z * w)),
          1.0F - (2.0F * ((x * x) + (z * z))), 2.0F * ((y * z) + (x * w)),
          2.0F * ((x * z) + (y * w)),          2.0F * ((y * z) - (x * w)),
          1.0F - (2.0F * ((x * x) + (y * y)))};
}

} // namespace

std::string number(float value) {
  if (value == 0.0F) {
    return "0";
  }
  std::array<char, 32> buffer{};
  const std::to_chars_result result =
      std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
  return std::string(buffer.data(), result.ptr);
}

std::string numbers(std::span<const float> values) {
  std::string out = "[";
  for (std::size_t i = 0; i < values.size(); ++i) {
    out += (i == 0U ? "" : ",") + number(values[i]);
  }
  return out + "]";
}

std::string matrix(const math::Matrix4f& m) {
  std::string out = "[";
  for (std::size_t r = 0; r < 4U; ++r) {
    out += (r == 0U ? "" : ",") + numbers(m.m.at(r));
  }
  return out + "]";
}

std::optional<ControlFixture> control_fixture(std::string& failure) {
  ControlFixture fixture{};
  fixture.points = {0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F};
  fixture.expected_bind_frame = {0.0F, -1.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F};

  std::vector<std::byte> skeleton_bytes;
  animation::SkeletonPayloadHeader skeleton_header{};
  skeleton_header.bone_count = 2;
  skeleton_header.string_bytes = 2;
  skeleton_header.control_point_count = 1;
  skeleton_header.bones_offset = 48;
  skeleton_header.control_points_offset = 256;
  skeleton_header.control_point_influence_count = 1;
  skeleton_header.control_point_influences_offset = 304;
  skeleton_header.strings_offset = 320;
  put(skeleton_bytes, 0, skeleton_header);
  constexpr std::array<float, 12> kIdentityRows{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  animation::BoneRecord root{
      0, 1, animation::kNoParent, {{0, 0, 0, 1}, {0, 0, 0}, {1, 1, 1}}, kIdentityRows};
  animation::BoneRecord child{
      1, 1, 0, {{0, 0, 0, 1}, {0, 0, 1}, {1, 1, 1}}, {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, -1}};
  put(skeleton_bytes, 48, root);
  put(skeleton_bytes, 148, child);
  put(skeleton_bytes, 256, animation::ControlPointRecord{1, fixture.points, 0, 1});
  put(skeleton_bytes, 304, animation::ControlPointInfluenceRecord{1, 1.0F});
  put_text(skeleton_bytes, 320, "ab");

  std::vector<std::byte> rig_bytes;
  animation::RigPayloadHeader rig_header{};
  rig_header.layer_count = 1;
  rig_header.root_count = 1;
  rig_header.string_bytes = 4;
  // Sections after the header, each at a 16-byte boundary.
  constexpr std::uint32_t kLayers = sizeof(animation::RigPayloadHeader);
  constexpr std::uint32_t kRoots = kLayers + 32U;
  constexpr std::uint32_t kStrings = kRoots + 16U;
  rig_header.layers_offset = kLayers;
  rig_header.roots_offset = kRoots;
  rig_header.strings_offset = kStrings;
  put(rig_bytes, 0, rig_header);
  put(rig_bytes, kLayers,
      animation::RigLayerRecord{{0, 4}, 0, animation::kNoMask, animation::kNoGroup, 0});
  put(rig_bytes, kRoots, animation::RigRootRecord{0});
  put_text(rig_bytes, kStrings, "base");

  animation::SkeletonAssetView skeleton_view{};
  animation::Skeleton skeleton{};
  animation::RigAssetView rig_view{};
  animation::BoundRig bound{};
  if (animation::decode_skeleton_asset(skeleton_bytes, skeleton_view).error !=
          animation::SkeletonAssetError::None ||
      !animation::make_skeleton(skeleton_view, skeleton).ok()) {
    failure = "the fixture's skeleton does not decode";
    return std::nullopt;
  }
  if (animation::decode_rig_asset(rig_bytes, rig_view).error != animation::RigAssetError::None ||
      !animation::bind_rig(rig_view, skeleton, bound).ok()) {
    failure = "the fixture's rig does not decode or bind";
    return std::nullopt;
  }
  // Skinning transforms, three rows of four a bone: the identity at the
  // bind pose; then bone 1 turned a quarter about +z about the origin.
  std::array<float, 24> skinning{};
  std::copy(kIdentityRows.begin(), kIdentityRows.end(), skinning.begin());
  std::copy(kIdentityRows.begin(), kIdentityRows.end(), skinning.begin() + 12);
  const std::span<const float, animation::kTransformFloats> world(kIdentityRows);
  fixture.bind_frame = frame_rows(animation::root_frame(bound.view, 0, skinning, world).rotation);
  constexpr std::array<float, 12> kTurned{0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 1, 0};
  std::copy(kTurned.begin(), kTurned.end(), skinning.begin() + 12);
  fixture.turned_frame = frame_rows(animation::root_frame(bound.view, 0, skinning, world).rotation);
  return fixture;
}

} // namespace bw::hosts::trace

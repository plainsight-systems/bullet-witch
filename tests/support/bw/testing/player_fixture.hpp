#ifndef BW_TESTS_SUPPORT_BW_TESTING_PLAYER_FIXTURE_HPP
#define BW_TESTS_SUPPORT_BW_TESTING_PLAYER_FIXTURE_HPP
// Test fixture A of the animation slice: an eight-bone skeleton with two
// control points, its rigs bound to it through the public path (rig data
// and skeleton data encoded with the converter's encoders, decoded,
// make_skeleton, bind_rig), and a handful of clips and one clip set,
// decoded once, for the player's and the controls' integration tests.
// Every value is chosen so that a time or a weight can be read off the
// pose:
//   skeleton  bone 0 the root, bone 1 under it, bone 2 under bone 1; bones
//             3 to 7 under bone 0, at the rest places of the controls'
//             chains, rest and bind alike: 3 (0.2, s, 0) and 4 (-0.2, s,
//             0) with s = sqrt(0.96), 5 (0, 0, 2), 6 (0, -2, 0), 7 (1, 0,
//             0). Bone 2 rests at (0, 0, 1) under bone 1 and is bound at
//             the origin turned as control point 0's frame, so the node
//             that drives it rests 1 below that frame's position with no
//             turn of its own.
//             control point 0 carried by bone 1 from (0, 1, 0), its frame's
//             Z +y and X +z; control point 1 carried by bone 0, the
//             identity frame at the origin.
//   rig       layer 0 `base`, 1 `upper` (override, mask 1 on bone 2 alone),
//             2 `additive`;
//   groups    layer 0 `base`; 1 `ga` and 2 `gb`, override layers on bone 2
//             alone, in group `g`; 3 `ra` in group `r1` and 4 `rb` in group
//             `r2`, override layers whose mask gives the root bone 1;
//   clips, each at kRate frames a second, so one kStep is one frame, every
//   rotation identity and every scale 1, each of the skeleton by bone count
//   and names hash unless named otherwise:
//     a   end 8;  root z = frame; bone 1 x = frame; bone 2 x = 1;
//               tracks ta 1, pa 4; an Se event at frame 3
//     b   end 16; root z = 2 * frame; bone 1 x = 100 + frame; bone 2 x = 2;
//               tracks ta 3, tb 1
//     up  end 8;  bone 1 x = 50; bone 2 x = 5; no root track; track ta 7
//     add end 8;  a delta: bone 2 y = 3, nothing else; track tadd 2; a Vo
//               event at frame 1
//     none        no bone track and no skeleton; track te 1
//     wide        a bone track for a skeleton of five bones
//     renamed     a bone track for a skeleton of eight bones whose names
//                 hash is not this skeleton's
//   set       a at 0 and b at 10 on a clamped axis from 0 to 10.
//   controls  the rig with the controls (controls.hpp):
//     aim `aim`  end bone 2, axis +z, bone 0 a share of 0.25 and bone 1
//                0.75, blend 0.5 s, no clamp;
//     chain 0    interval kChainStep, 4 steps, gravity (3, 0, 0), no cone,
//                world damping (0.5, 0.25, 0.75) times 0.5 * noise + 0.5,
//                no idle wind, damping 0.25; root 0 at control point 0;
//                node 1 rests at bone 2's bind place, 1 below the root
//                (rest offset (0, 0, -1) in the root's frame), no pull, a
//                wind scale of 0.5, and drives bone 2;
//     chain 1    the same interval, no gravity, wind or pull, a 60 degree
//                cone; root 0 at control point 1; nodes 1 to 5 under node
//                0: at bones 3 and 4, linked with a rest length of 0.4
//                and compliance kChainStep^2; at bone 5, testing a capsule
//                on bone 0 at (0, 0, 2) along x, half length 0.5, radius
//                0.5; at bone 6, testing a floor 1 below the character;
//                and halfway between node 0 and node 3, at (0, 0, 1);
//     chain 2    the same interval, no cone; root 0 at control point 1;
//                node 1 at bone 7, (1, 0, 0), with a pull of 0.5.
// A local translation is read from the model-space transforms the
// publication holds: rotations are identity, so bone k's local x is its
// model x less its parent's, for bones 0 to 2.

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <vector>

namespace bw::testing::player {

namespace anim = bw::animation;
namespace cc = bw::content_converter;

inline constexpr float kRate = 8.0F;
inline constexpr float kStep = 1.0F / kRate;
inline constexpr std::uint32_t kBase = 0;
inline constexpr std::uint32_t kUpper = 1;
inline constexpr std::uint32_t kAdditive = 2;
inline constexpr float kChainStep = 0.0625F;
// The layers of the groups rig.
inline constexpr std::uint32_t kGa = 1;
inline constexpr std::uint32_t kGb = 2;
inline constexpr std::uint32_t kRa = 3;
inline constexpr std::uint32_t kRb = 4;

struct Fixture {
  std::vector<std::byte> skeleton_bytes{};
  anim::Skeleton skeleton{};
  // A skeleton of four bones, for a rig bound to another skeleton.
  std::vector<std::byte> wide_skeleton_bytes{};
  anim::Skeleton wide_skeleton{};
  // The rig; a rig whose aim lists a bone that is not an ancestor of its
  // end bone; the rig bound to the four-bone skeleton; the controls rig;
  // the groups rig. Each view reads its bound rig in `bound`.
  std::array<anim::BoundRig, 5> bound{};
  anim::BoundRigView rig{};
  anim::BoundRigView bad_aim{};
  anim::BoundRigView wide_rig{};
  anim::BoundRigView controls{};
  anim::BoundRigView groups{};
  // a, b, up, add, none, wide, renamed.
  std::array<std::vector<std::byte>, 7> clip_bytes{};
  std::array<anim::ClipAssetView, 7> clips{};
  std::vector<std::byte> set_bytes{};
  anim::ClipSetAssetView set{};
};

enum Clip : std::uint8_t { A, B, Up, Add, None, Wide, Renamed };

namespace detail {

inline cc::ClipChannelData constant(std::array<float, 4> value) {
  cc::ClipChannelData channel{};
  channel.constant = value;
  return channel;
}

// Two Float3 keys at frames 0 and `end`.
inline cc::ClipChannelData ramp(float end, std::array<float, 3> first, std::array<float, 3> last) {
  cc::ClipChannelData channel{};
  channel.encoding = anim::ClipKeyEncoding::Float3;
  channel.times = {0.0F, end};
  channel.values.resize(2 * sizeof(first));
  std::memcpy(channel.values.data(), first.data(), sizeof(first));
  std::memcpy(channel.values.data() + sizeof(first), last.data(), sizeof(last));
  return channel;
}

inline cc::ClipTrackData track(std::uint32_t bone, cc::ClipChannelData translation) {
  cc::ClipTrackData t{};
  t.bone = bone;
  t.rotation = constant({0.0F, 0.0F, 0.0F, 1.0F});
  t.rotation.encoding = anim::ClipKeyEncoding::Float4;
  t.translation = std::move(translation);
  t.scale = constant({1.0F, 1.0F, 1.0F, 0.0F});
  return t;
}

inline cc::ClipWeightTrackData weight(const char* name, float value) {
  cc::ClipWeightTrackData w{};
  w.name = name;
  w.channel = constant({value, 0.0F, 0.0F, 0.0F});
  w.channel.encoding = anim::ClipKeyEncoding::Float1;
  return w;
}

inline anim::ClipEventRecord event(anim::ClipEventKind kind, std::int32_t frame) {
  anim::ClipEventRecord e{};
  e.kind = static_cast<std::uint32_t>(kind);
  e.start = frame;
  return e;
}

inline cc::ClipAssetData clip(std::uint32_t bones, float end) {
  cc::ClipAssetData c{};
  c.bone_count = bones;
  c.end = end;
  c.rate = kRate;
  return c;
}

inline std::vector<std::byte> encoded(const std::vector<std::byte>& bytes,
                                      const cc::EncodeFailure& failure, const char* what) {
  require(failure.ok() && !bytes.empty(), std::string("fixture A encodes ") + what);
  return bytes;
}

inline anim::BoneTransformRecord at(float x, float y, float z) {
  return anim::BoneTransformRecord{{0.0F, 0.0F, 0.0F, 1.0F}, {x, y, z}, {1.0F, 1.0F, 1.0F}};
}

inline anim::BoneTransformRecord turned(std::array<float, 4> rotation) {
  return anim::BoneTransformRecord{rotation, {0.0F, 0.0F, 0.0F}, {1.0F, 1.0F, 1.0F}};
}

// A skeleton of bones named bone0 onward; parents[k] is bone k's parent.
inline cc::SkeletonAssetData skeleton(const std::vector<std::int32_t>& parents,
                                      const std::vector<anim::BoneTransformRecord>& rest,
                                      const std::vector<anim::BoneTransformRecord>& bind) {
  cc::SkeletonAssetData s{};
  s.bind_block = anim::BindBlock::B;
  for (std::size_t b = 0; b < parents.size(); ++b) {
    s.bones.push_back({"bone" + std::to_string(b), static_cast<std::uint32_t>(b), parents[b], 0, 0,
                       rest[b], bind[b]});
  }
  return s;
}

inline cc::RigData rig() {
  cc::RigData r{};
  r.layers = {{"base", anim::LayerKind::Base, anim::kNoMask},
              {"upper", anim::LayerKind::Override, 0},
              {"additive", anim::LayerKind::Additive, anim::kNoMask}};
  r.masks = {{{anim::MaskEntryKind::Bone, "bone2", 1.0F}}};
  return r;
}

inline cc::RigData groups_rig() {
  cc::RigData r{};
  r.layers = {{"base", anim::LayerKind::Base, anim::kNoMask, anim::kNoGroup},
              {"ga", anim::LayerKind::Override, 0, 0},
              {"gb", anim::LayerKind::Override, 0, 0},
              {"ra", anim::LayerKind::Override, 1, 1},
              {"rb", anim::LayerKind::Override, 1, 2}};
  r.masks = {{{anim::MaskEntryKind::Bone, "bone2", 1.0F}},
             {{anim::MaskEntryKind::Bone, "bone0", 1.0F}}};
  r.groups = {"g", "r1", "r2"};
  return r;
}

// NOLINTBEGIN(bugprone-easily-swappable-parameters)
inline anim::RigChainRecord chain(std::uint32_t first_node, std::uint32_t nodes,
                                  std::uint32_t first_root) {
  // NOLINTEND(bugprone-easily-swappable-parameters)
  anim::RigChainRecord c{};
  c.first_node = first_node;
  c.node_count = nodes;
  c.first_root = first_root;
  c.root_count = 1;
  c.step_seconds = kChainStep;
  c.max_steps = 4;
  c.cone_radians = std::numbers::pi_v<float>;
  c.damping = 0.25F;
  c.gust_scale = 1.0F;
  return c;
}

inline cc::RigNodeData at_root() { return {anim::kNoRigIndex, anim::NodePlace::Root, 0, 0, {}, 0}; }

inline cc::RigNodeData at_bone(const char* bone, std::uint32_t mask = 0) {
  return {0, anim::NodePlace::Bone, 0, 0, bone, mask};
}

inline cc::RigData controls_rig() {
  cc::RigData r = rig();
  r.aims = {{"aim", "bone2", {0.0F, 0.0F, 1.0F}, 0.5F, 0.0F, {{"bone0", 0.25F}, {"bone1", 0.75F}}}};
  anim::RigChainRecord free = chain(0, 2, 0);
  free.gravity = {3.0F, 0.0F, 0.0F};
  free.world_damping = {0.5F, 0.25F, 0.75F};
  free.world_damping_noise_slope = 0.5F;
  free.world_damping_noise_offset = 0.5F;
  free.wind_per_length = 0.5F;
  anim::RigChainRecord full = chain(2, 6, 1);
  full.cone_radians = std::numbers::pi_v<float> / 3.0F;
  full.first_link = 0;
  full.link_count = 1;
  full.first_collider = 0;
  full.collider_count = 2;
  // F = link_per_length * h / 0.4 = 2 / 3, so the compliance h^2 (2 / F - 2)
  // is h^2.
  full.link_per_length = (2.0F / 3.0F) * 0.4F / kChainStep;
  anim::RigChainRecord pull = chain(8, 2, 2);
  pull.first_link = 1;
  pull.first_collider = 2;
  pull.stiffness_per_length = 0.5F / kChainStep;
  r.chains = {free, full, pull};
  r.nodes = {at_root(),           at_bone("bone2"),
             at_root(),           at_bone("bone3"),
             at_bone("bone4"),    at_bone("bone5", 1),
             at_bone("bone6", 2), {0, anim::NodePlace::Mid, 0, 3, {}, 0},
             at_root(),           at_bone("bone7")};
  r.links = {{1, 2}};
  r.colliders = {
      {"bone0",
       {static_cast<std::uint32_t>(anim::ColliderKind::Capsule),
        {},
        {0, 0, 2},
        {1, 0, 0},
        0.5F,
        0.5F,
        0.0F}},
      {{}, {static_cast<std::uint32_t>(anim::ColliderKind::Floor), {}, {}, {}, 0, 0, -1}}};
  r.roots = {{0}, {1}, {1}};
  return r;
}

// Decodes a rig's data and binds it to `skeleton`.
inline anim::BoundRigView bound(const cc::RigData& data, const anim::Skeleton& skeleton,
                                anim::BoundRig& out) {
  cc::EncodeFailure failure{};
  const std::vector<std::byte> bytes =
      encoded(cc::encode_rig_asset(data, failure), failure, "a rig");
  anim::RigAssetView view;
  require(anim::decode_rig_asset(bytes, view).error == anim::RigAssetError::None,
          "fixture A's rig decodes");
  require(anim::bind_rig(view, skeleton, out).ok(), "fixture A's rig binds");
  return out.view;
}

inline void make_skeleton(const cc::SkeletonAssetData& data, std::vector<std::byte>& bytes,
                          anim::Skeleton& out) {
  cc::EncodeFailure failure{};
  bytes = encoded(cc::encode_skeleton_asset(data, failure), failure, "a skeleton");
  anim::SkeletonAssetView view;
  require(anim::decode_skeleton_asset(bytes, view).error == anim::SkeletonAssetError::None &&
              anim::make_skeleton(view, out).ok(),
          "fixture A's skeleton");
}

} // namespace detail

// Built once per executable; every view reads the fixture's own bytes.
inline const Fixture& fixture() {
  static const std::unique_ptr<Fixture> built = [] {
    auto f = std::make_unique<Fixture>();
    const float s = std::sqrt(0.96F);
    // Control point 0's frame: columns X +z, Y +x, Z +y.
    const std::array<float, 4> frame0{0.5F, 0.5F, 0.5F, -0.5F};
    cc::SkeletonAssetData skeleton = detail::skeleton(
        {-1, 0, 1, 0, 0, 0, 0, 0},
        {detail::at(0, 0, 0), detail::at(0, 1, 0), detail::at(0, 0, 1), detail::at(0.2F, s, 0),
         detail::at(-0.2F, s, 0), detail::at(0, 0, 2), detail::at(0, -2, 0), detail::at(1, 0, 0)},
        {detail::at(0, 0, 0), detail::at(0, 1, 0), detail::turned(frame0), detail::at(0.2F, s, 0),
         detail::at(-0.2F, s, 0), detail::at(0, 0, 2), detail::at(0, -2, 0), detail::at(1, 0, 0)});
    skeleton.control_points = {{true, {0, 1, 0, 0, 0, 0, 1, 1, 0}, {1}, {1.0F}},
                               {true, {0, 0, 0, 0, 0, -1, 0, 1, 0}, {0}, {1.0F}}};
    detail::make_skeleton(skeleton, f->skeleton_bytes, f->skeleton);
    const std::vector<anim::BoneTransformRecord> line{detail::at(0, 0, 0), detail::at(0, 1, 0),
                                                      detail::at(0, 1, 0), detail::at(0, 1, 0)};
    detail::make_skeleton(detail::skeleton({-1, 0, 1, 2}, line, line), f->wide_skeleton_bytes,
                          f->wide_skeleton);

    cc::RigData bad = detail::rig();
    bad.aims = {{"aim", "bone1", {1.0F, 0.0F, 0.0F}, 0.0F, 0.0F, {{"bone2", 1.0F}}}};
    f->rig = detail::bound(detail::rig(), f->skeleton, f->bound[0]);
    f->bad_aim = detail::bound(bad, f->skeleton, f->bound[1]);
    f->wide_rig = detail::bound(detail::rig(), f->wide_skeleton, f->bound[2]);
    f->controls = detail::bound(detail::controls_rig(), f->skeleton, f->bound[3]);
    f->groups = detail::bound(detail::groups_rig(), f->skeleton, f->bound[4]);

    cc::EncodeFailure failure{};
    const std::uint32_t bones = f->skeleton.bone_count();
    std::array<cc::ClipAssetData, 7> clips{detail::clip(bones, 8), detail::clip(bones, 16),
                                           detail::clip(bones, 8), detail::clip(bones, 8),
                                           detail::clip(0, 8),     detail::clip(5, 8),
                                           detail::clip(bones, 8)};
    clips[A].tracks = {detail::track(0, detail::ramp(8, {0, 0, 0}, {0, 0, 8})),
                       detail::track(1, detail::ramp(8, {0, 0, 0}, {8, 0, 0})),
                       detail::track(2, detail::constant({1, 0, 0, 0}))};
    clips[A].weight_tracks = {detail::weight("ta", 1), detail::weight("pa", 4)};
    clips[A].events = {detail::event(anim::ClipEventKind::Se, 3)};
    clips[B].tracks = {detail::track(0, detail::ramp(16, {0, 0, 0}, {0, 0, 32})),
                       detail::track(1, detail::ramp(16, {100, 0, 0}, {116, 0, 0})),
                       detail::track(2, detail::constant({2, 0, 0, 0}))};
    clips[B].weight_tracks = {detail::weight("ta", 3), detail::weight("tb", 1)};
    clips[Up].tracks = {detail::track(1, detail::constant({50, 0, 0, 0})),
                        detail::track(2, detail::constant({5, 0, 0, 0}))};
    clips[Up].weight_tracks = {detail::weight("ta", 7)};
    clips[Add].tracks = {detail::track(2, detail::constant({0, 3, 0, 0}))};
    clips[Add].weight_tracks = {detail::weight("tadd", 2)};
    clips[Add].events = {detail::event(anim::ClipEventKind::Vo, 1)};
    clips[None].weight_tracks = {detail::weight("te", 1)};
    clips[Wide].tracks = {detail::track(0, detail::constant({0, 0, 0, 0}))};
    clips[Renamed].tracks = {detail::track(0, detail::constant({0, 0, 0, 0}))};
    for (std::size_t c = 0; c < clips.size(); ++c) {
      if (!clips[c].tracks.empty()) {
        clips[c].skeleton_names_hash = f->skeleton.names_hash;
      }
    }
    clips[Renamed].skeleton_names_hash = f->skeleton.names_hash + 1U;
    for (std::size_t c = 0; c < clips.size(); ++c) {
      f->clip_bytes[c] =
          detail::encoded(cc::encode_clip_asset(clips[c], failure), failure, "a clip");
      require(anim::decode_clip_asset(f->clip_bytes[c], f->clips[c]).error ==
                  anim::ClipAssetError::None,
              "fixture A's clip decodes");
    }

    cc::ClipSetData set{};
    set.minimum = 0.0F;
    set.maximum = 10.0F;
    set.samples = {{"fixture.clip.a", 0.0F}, {"fixture.clip.b", 10.0F}};
    f->set_bytes = detail::encoded(cc::encode_clip_set_asset(set, failure), failure, "the set");
    require(anim::decode_clip_set_asset(f->set_bytes, f->set).error ==
                anim::ClipSetAssetError::None,
            "fixture A's set decodes");
    return f;
  }();
  return *built;
}

// Local translation component `axis` of `bone` in a publication's model
// space, less its parent's (rotations are identity throughout).
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
inline float local(std::span<const float> model, std::uint32_t bone, std::uint32_t axis) {
  const auto at = [&](std::uint32_t b) {
    return model[(std::size_t{b} * anim::kTransformFloats) + (std::size_t{axis} * 4U) + 3U];
  };
  return bone == 0U ? at(0) : at(bone) - at(bone - 1U);
}

} // namespace bw::testing::player

#endif

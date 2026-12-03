// Integration test: public contracts of bw/animation/bound_rig.hpp. The
// rig asset is cooked from a description and the skeleton encoded with the
// converter's encoders (bw/content_converter/), decoded, and bound.
#include "bw/animation/bound_rig.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/rig_text.hpp"
#include "bw/testing/bind_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace cc = bw::content_converter;
namespace a = bw::animation;
using bw::testing::require;

// Five bones in a line up the y axis, bind block B (model space): root at
// the origin, spine at 1, head at 2, hair at 2.5 and tip at 3, tip turned a
// quarter about y. Control point 0: P0 at the head, P1 below it, P2 along
// +x; carried by the head. Its frame at bind: Z = P0 - P1 = +y, X =
// cross(-y, +x) = +z, Y = cross(Z, X) = +x. Control point 1 is absent.
const std::array<float, 4> kTipRotation{0.0F, std::numbers::sqrt2_v<float> / 2.0F, 0.0F,
                                        std::numbers::sqrt2_v<float> / 2.0F};

a::Skeleton skeleton() {
  cc::SkeletonAssetData s;
  const std::array<std::string_view, 5> names{"root", "spine", "head", "hair", "tip"};
  const std::array<float, 5> heights{0.0F, 1.0F, 2.0F, 2.5F, 3.0F};
  for (std::size_t b = 0; b < names.size(); ++b) {
    cc::BoneData bone;
    bone.name = std::string(names[b]);
    bone.parent = static_cast<std::int32_t>(b) - 1;
    a::BoneTransformRecord bind{};
    bind.rotation = b == 4U ? kTipRotation : std::array<float, 4>{0.0F, 0.0F, 0.0F, 1.0F};
    bind.translation = {0.0F, heights[b], 0.0F};
    bind.scale = {1.0F, 1.0F, 1.0F};
    bone.local_rest = bind;
    bone.local_rest.rotation = {0.0F, 0.0F, 0.0F, 1.0F};
    bone.inverse_bind = bw::testing::inverse_bind_of(bind);
    s.bones.push_back(bone);
  }
  s.control_points = {{true, {0.0F, 2.0F, 0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 2.0F, 0.0F}, {2}, {1.0F}},
                      {}};
  cc::EncodeFailure failure{};
  const std::vector<std::byte> bytes = cc::encode_skeleton_asset(s, failure);
  a::SkeletonAssetView view;
  a::Skeleton out;
  require(failure.ok() &&
              a::decode_skeleton_asset(bytes, view).error == a::SkeletonAssetError::None &&
              a::make_skeleton(view, out).ok(),
          "the skeleton");
  return out;
}

constexpr std::string_view kRig = "character sx0\n"
                                  "layer base base\n"
                                  "layer upper override upper\n"
                                  "layer extra additive\n"
                                  "group g upper extra\n"
                                  "mask upper\n"
                                  "branch spine 2\n"
                                  "bone tip 0.25\n"
                                  "chain hair\n"
                                  "step 0.05 4\n"
                                  "gravity 0 -9.8 0\n"
                                  "cone 30\n"
                                  "idle_wind 1 0 0 2\n"
                                  "gust_scale 1\n"
                                  "world_damping 0.5 0.5 0.5 0.2 0.8\n"
                                  "damping 0.1\n"
                                  "stiffness_per_length 4\n"
                                  "wind_per_length 0.0625\n"
                                  "link_per_length 2\n"
                                  "capsule spine 0 0 0 0 1 0 0.5 0.1\n"
                                  "floor 0\n"
                                  "root 0 0\n"
                                  "node 0 - at 0\n"
                                  "node 1 0 bone bone hair mask 3\n"
                                  "node 2 1 bone mask 1 bone tip\n"
                                  "node 3 1 mid 1 2\n"
                                  "link 2 3\n"
                                  "aim look head 0 0 2 0.25 60\n"
                                  "turn spine 0.4\n"
                                  "turn head 0.6\n";

// The description cooked, encoded and decoded; the bytes outlive the view.
struct Asset {
  std::vector<std::byte> bytes{};
  a::RigAssetView view{};
};

void cook(std::string_view text, Asset& out) {
  const cc::RigTextParse parse = cc::parse_rig_text(text);
  cc::RigData data;
  require(parse.ok() && cc::cook_rig(parse.description, data).ok(), "the description cooks");
  cc::EncodeFailure failure{};
  out.bytes = cc::encode_rig_asset(data, failure);
  require(failure.ok() && a::decode_rig_asset(out.bytes, out.view).error == a::RigAssetError::None,
          "the rig asset decodes");
}

// (bound_rig.hpp, contract 9): the five-bone rig bound: names resolved;
// masks by branch depth and a later bone entry; the root's points and
// influences the control point's; the aim's bones. Then one row per
// RigBindError the public path reaches. Alone catches a mask depth rule or
// a root's control point read wrong.
void bind() {
  const a::Skeleton s = skeleton();
  Asset asset;
  cook(kRig, asset);
  a::BoundRig rig;
  require(a::bind_rig(asset.view, s, rig).ok(), "the rig binds");
  const a::BoundRigView& v = rig.view;
  require(v.header().bone_count == 5U && v.layer_count() == 3U && v.layer(1).mask == 0U &&
              v.find_layer("extra") == 2U,
          "the layers, the override naming mask 0");
  require(v.group_count() == 1U && v.layer(0).group == a::kNoGroup && v.layer(1).group == 0U &&
              v.layer(2).group == 0U,
          "each layer keeps the rig's group index; the group count is the rig's");
  const std::array<float, 5> weights{0.0F, 0.5F, 1.0F, 1.0F, 0.25F};
  for (std::uint32_t b = 0; b < 5U; ++b) {
    require(v.mask_weight(0, b) == weights[b], b,
            "branch weights min((d + 1) / depth, 1), the later bone entry replacing one");
  }
  require(v.header().root_count == 1U && v.root(0).points[1] == 2.0F &&
              v.root(0).influence_count == 1U && v.root_influence(0).bone == 2U &&
              v.root_influence(0).weight == 1.0F,
          "the root's points and influences the control point's");
  require(v.aim_count() == 1U && v.aim(0).end_bone == 2U && v.aim(0).bone_count == 2U &&
              v.aim_bone(0).bone == 1U && v.aim_bone(1).bone == 2U && v.find_aim("look") == 0U,
          "the aim's end bone and turned bones");

  using E = a::RigBindError;
  struct Row {
    std::string_view from;
    std::string_view to;
    E error;
  };
  const std::array<Row, 2> rows{{
      {"bone tip 0.25", "bone nobody 0.25", E::BoneUnknown},
      {"root 0 0", "root 0 1", E::ControlPointInvalid},
  }};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    std::string text(kRig);
    text.replace(text.find(rows[i].from), rows[i].from.size(), rows[i].to);
    Asset changed;
    cook(text, changed);
    a::BoundRig out;
    const a::RigBindFailure failure = a::bind_rig(changed.view, s, out);
    require(failure.error == rows[i].error && out.bytes.empty(), i,
            "a bind error named, the output left empty");
    require(failure.error != E::BoneUnknown || (failure.name == "nobody" && failure.index == 1U), i,
            "BoneUnknown names the bone and the mask entry");
  }
}

constexpr std::array<bw::testing::Scenario<void>, 1> kScenarios{{
    {"bind", bind},
}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

// Unit test: public contracts of bw/content_converter/rig_text.hpp and
// bw/content_converter/clip_set_text.hpp; each scenario names the
// declarations it asserts.
#include "bw/animation/rig_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/clip_set_text.hpp"
#include "bw/content_converter/rig_text.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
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

bool near(float x, float y) { return std::fabs(x - y) <= 1e-5F; }
bool near(const std::array<float, 3>& x, const std::array<float, 3>& y) {
  return near(x[0], y[0]) && near(x[1], y[1]) && near(x[2], y[2]);
}
constexpr std::string_view kRig = "# a rig of five bones\n"
                                  "character sx0 sx1\n"
                                  "layer base base\n"
                                  "group g upper extra\n"
                                  "garment skirt cone 60 skirt_ hem\n"
                                  "gravity 0 -6.125 0.5\n"
                                  "damping 0.25\n"
                                  "world_damping 0.3 0.45 0.2 0.7 0.5\n"
                                  "layer upper override upper\r\n"
                                  "layer extra additive\n"
                                  "mask upper\n"
                                  "branch spine 2\n"
                                  "bone tip 0.25\n"
                                  "body_min_size 0.17\n"
                                  "cloth_wind 0.5 0 -4\n"
                                  "\n"
                                  "chain hair\n"
                                  "step 0.05 4\n"
                                  "gravity 0 -9.8 1.5\n"
                                  "cone 30\n"
                                  "idle_wind 1 0 0.5 2\n"
                                  "gust_scale 4.5\n"
                                  "world_damping 0.25 0.5 0.75 0.2 0.8\n"
                                  "damping 0.1\n"
                                  "stiffness_per_length 4\n"
                                  "wind_per_length 0.0625\n"
                                  "link_per_length 2\n"
                                  "capsule spine 0 0 0.2 0 0.6 0.8 0.5 0.1\n"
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

// (rig_text.hpp, contract 1 and the grammar): the description's statements
// as written, in file order, comments, blank lines and a '\r' skipped; then
// one row per RigTextError, each a line that breaks one rule, named with its
// line and word. Alone catches a statement read into the wrong field or a
// node option order not admitted.
void rig_parse() {
  const cc::RigTextParse parse = cc::parse_rig_text(kRig);
  require(parse.ok(), "the description parses");
  const cc::RigDescription& d = parse.description;
  require(d.characters == std::vector<std::string>{"sx0", "sx1"} && d.layers.size() == 3U &&
              d.layers[1].mask == "upper" && d.layers[1].kind == a::LayerKind::Override &&
              d.layers[2].kind == a::LayerKind::Additive,
          "the character and the layers");
  require(d.groups.size() == 1U && d.groups[0].name == "g" &&
              d.groups[0].layers == std::vector<std::string>{"upper", "extra"} &&
              d.groups[0].line == 4U,
          "a group, its LAYER words as written, before the layers it names");
  require(d.garments.size() == 1U && d.garments[0].name == "skirt" &&
              d.garments[0].cone_degrees == 60.0F &&
              d.garments[0].prefixes == std::vector<std::string>{"skirt_", "hem"} &&
              d.body_min_size == 0.17F && d.cloth_wind == std::array<float, 3>{0.5F, 0.0F, -4.0F},
          "the garment's name, cone and prefixes in order, the minimum size, the cloth's wind "
          "as written");
  const cc::RigTextGarment& g = d.garments[0];
  require(g.gravity == std::array<float, 3>{0.0F, -6.125F, 0.5F} && g.damping == 0.25F &&
              g.world_damping == std::array<float, 3>{0.3F, 0.45F, 0.2F} &&
              g.world_damping_noise_slope == 0.7F && g.world_damping_noise_offset == 0.5F,
          "the garment block's values as written, beside the chain's statements of the same "
          "words");
  require(d.masks.size() == 1U && d.masks[0].entries.size() == 2U && d.masks[0].entries[0].branch &&
              d.masks[0].entries[0].value == 2.0F && d.masks[0].entries[1].bone == "tip",
          "the mask's statements in order");
  require(d.chains.size() == 1U, "one chain");
  const cc::RigTextChain& c = d.chains[0];
  require(c.step_seconds == 0.05F && c.max_steps == 4U && c.gravity[1] == -9.8F &&
              c.cone_degrees == 30.0F && c.idle_wind_strength == 2.0F &&
              c.world_damping_noise_offset == 0.8F && c.damping == 0.1F &&
              c.stiffness_per_length == 4.0F && c.wind_per_length == 0.0625F &&
              c.link_per_length == 2.0F && c.gust_scale == 4.5F,
          "the chain's values");
  require(c.colliders.size() == 2U && c.colliders[0].bone == "spine" &&
              c.colliders[0].radius == 0.1F && c.colliders[1].kind == a::ColliderKind::Floor &&
              c.roots.size() == 1U && c.links.size() == 1U && c.links[0].second == 3U,
          "colliders, roots and links");
  require(c.nodes.size() == 4U && c.nodes[0].place == cc::RigNodePlace::Root &&
              c.nodes[1].bone == "hair" && c.nodes[1].mask == 3U && c.nodes[2].bone == "tip" &&
              c.nodes[2].mask == 1U && c.nodes[3].place == cc::RigNodePlace::Mid &&
              c.nodes[3].a == 1U && c.nodes[3].b == 2U && c.nodes[3].parent == 1,
          "nodes, options in either order");
  require(d.aims.size() == 1U && d.aims[0].end_bone == "head" && d.aims[0].clamp_degrees == 60.0F &&
              d.aims[0].turns.size() == 2U && d.aims[0].turns[1].share == 0.6F,
          "the aim and its turns");

  using E = cc::RigTextError;
  struct Row {
    std::string_view text;
    E error;
    std::size_t line;
    std::string_view word;
  };
  const std::array<Row, 8> rows{{
      {"character sx0\njump 1\n", E::UnknownStatement, 2, "jump"},
      {"character sx0\nchain c\ncone 1 2\n", E::ArgumentCount, 3, "cone"},
      // A chain with no gust_scale is named at its `chain` line.
      {"character sx0\nchain c\nstep 0.05 4\n", E::InvalidNumber, 2, "chain"},
      {"character sx0\nlayer x sideways\n", E::UnknownKeyword, 2, "sideways"},
      {"layer base base\ncharacter sx0\n", E::OutOfPlace, 1, "layer"},
      {"character sx0\nchain c\nnode 1 - at 0\n", E::NodeOrder, 3, "1"},
      // Finite SLOPE and OFFSET (3e38 each) whose sum is not finite.
      {"character sx0\nbody_min_size 0.2\ngarment g cone 60 b\ngravity 0 -6 0\ndamping 0.25\n"
       "world_damping 0 0 0 300000000000000000000000000000000000000 "
       "300000000000000000000000000000000000000\n",
       E::GarmentInvalid, 6, "300000000000000000000000000000000000000"},
      {"character sx0\ngarment g cone 60 b\ngravity 0 -6 0\ndamping 0.25\n"
       "world_damping 0.3 0.45 0.3 0.7 0.5\n",
       E::BodyMinSizeInvalid, 2, "garment"},
  }};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const cc::RigTextParse failed = cc::parse_rig_text(rows[i].text);
    require(failed.error == rows[i].error && failed.line == rows[i].line &&
                failed.word == rows[i].word,
            i, "a parse error named with its line and word");
  }
}

// (rig_text.hpp, contract 2): the rig cooked from the description alone:
// the override naming its mask; Bone and Branch entries in file order;
// node places, bones, masks and references as stated; the chain's damping
// and three per-length values as stated; the gravity, the idle wind's
// direction, the capsule's centre and axis and the aim's axis mirrored in
// z, the aim's axis normalized; the world damping kept; degrees made
// radians. Then one row per RigCookError. Alone catches a place or a
// direction left in the original's space, or a factor mirrored.
void rig_cook() {
  const cc::RigTextParse parse = cc::parse_rig_text(kRig);
  require(parse.ok(), "the description parses");
  cc::RigData rig;
  require(cc::cook_rig(parse.description, rig).ok(), "the rig cooks");
  require(rig.layers.size() == 3U && rig.layers[1].mask == 0U && rig.layers[0].mask == a::kNoMask,
          "the layers, the override naming mask 0");
  require(rig.groups == std::vector<std::string>{"g"} && rig.layers[0].group == a::kNoGroup &&
              rig.layers[1].group == 0U && rig.layers[2].group == 0U,
          "the groups in file order; each layer carries its group's index");
  require(rig.masks.size() == 1U && rig.masks[0].size() == 2U &&
              rig.masks[0][0].kind == a::MaskEntryKind::Branch && rig.masks[0][0].bone == "spine" &&
              rig.masks[0][0].value == 2.0F && rig.masks[0][1].kind == a::MaskEntryKind::Bone &&
              rig.masks[0][1].bone == "tip" && rig.masks[0][1].value == 0.25F,
          "the mask's entries in file order");
  require(rig.chains.size() == 1U, "one chain");
  const a::RigChainRecord& c = rig.chains[0];
  require(near(c.gravity, {0.0F, -9.8F, -1.5F}) && near(c.idle_wind_direction, {1.0F, 0.0F, -0.5F}),
          "the gravity and the idle wind's direction take -z");
  require(near(c.world_damping, {0.25F, 0.5F, 0.75F}) && c.world_damping_noise_slope == 0.2F &&
              c.world_damping_noise_offset == 0.8F,
          "the world damping is a factor per axis, kept");
  require(near(c.cone_radians, std::numbers::pi_v<float> / 6.0F) && c.damping == 0.1F &&
              c.stiffness_per_length == 4.0F && c.wind_per_length == 0.0625F &&
              c.link_per_length == 2.0F && c.idle_wind_strength == 2.0F &&
              c.step_seconds == 0.05F && c.max_steps == 4U && c.gust_scale == 4.5F,
          "the cone in radians; damping, the per-length values and the gust scale as stated");
  require(c.node_count == 4U && c.link_count == 1U && c.collider_count == 2U &&
              c.root_count == 1U && rig.roots.size() == 1U && rig.roots[0].control_point == 0U,
          "the chain's ranges and its root's control point");
  require(rig.colliders.size() == 2U && rig.colliders[0].bone == "spine" &&
              near(rig.colliders[0].record.center, {0.0F, 0.0F, -0.2F}) &&
              near(rig.colliders[0].record.axis, {0.0F, 0.6F, -0.8F}) &&
              rig.colliders[0].record.radius == 0.1F && rig.colliders[1].bone.empty() &&
              rig.colliders[1].record.kind == static_cast<std::uint32_t>(a::ColliderKind::Floor),
          "the capsule's centre and axis take -z; the floor names no bone");
  require(rig.nodes.size() == 4U && rig.nodes[0].place == a::NodePlace::Root &&
              rig.nodes[0].parent == a::kNoRigIndex && rig.nodes[1].place == a::NodePlace::Bone &&
              rig.nodes[1].bone == "hair" && rig.nodes[1].collider_mask == 3U &&
              rig.nodes[2].bone == "tip" && rig.nodes[3].place == a::NodePlace::Mid &&
              rig.nodes[3].a == 1U && rig.nodes[3].b == 2U && rig.nodes[3].bone.empty() &&
              rig.links.size() == 1U && rig.links[0].first == 2U && rig.links[0].second == 3U,
          "the nodes' places, bones, masks and references; the link");
  // The description's axis (0, 0, 2) takes -z and is normalized.
  require(rig.aims.size() == 1U && rig.aims[0].end_bone == "head" &&
              near(rig.aims[0].axis, {0.0F, 0.0F, -1.0F}) &&
              near(rig.aims[0].clamp_radians, std::numbers::pi_v<float> / 3.0F) &&
              rig.aims[0].turns.size() == 2U && rig.aims[0].turns[0].bone == "spine",
          "the aim, its axis mirrored and normalized and its clamp in radians");

  using E = cc::RigCookError;
  struct Row {
    std::string_view from;
    std::string_view to;
    E error;
  };
  const std::array<Row, 4> rows{{
      {"layer upper override upper", "layer upper override lower", E::MaskUnknown},
      {"group g upper extra", "group g upper nobody", E::GroupInvalid},
      {"node 0 - at 0", "node 0 - at 5", E::ReferenceInvalid},
      {"damping 0.1", "damping 2", E::EncodeFailed},
  }};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    std::string text(kRig);
    text.replace(text.find(rows[i].from), rows[i].from.size(), rows[i].to);
    const cc::RigTextParse changed = cc::parse_rig_text(text);
    require(changed.ok(), i, "the changed description parses");
    cc::RigData out;
    const cc::RigCookFailure failure = cc::cook_rig(changed.description, out);
    require(failure.error == rows[i].error &&
                (failure.line != 0U || rows[i].error == E::EncodeFailed),
            i, "a cook error named with its line");
  }
}

// (clip_set_text.hpp, parse_clip_set_text): a set's axis and samples in
// file order, both smoothing fields 0; then one row per ClipSetTextError.
// Alone catches a sample or an axis read into the wrong field.
void clip_set_parse() {
  const cc::ClipSetTextParse parse =
      cc::parse_clip_set_text("axis -180 180 wrap\n"
                              "sample model.pw0.motion.compress.pw0_shoot_walk_ba_l -180\n"
                              "# the front\n"
                              "sample model.pw0.motion.compress.pw0_shoot_walk_fr_l 0\n");
  require(parse.ok() && parse.set.minimum == -180.0F && parse.set.maximum == 180.0F &&
              parse.set.wrap && parse.set.smoothing_time == 0.0F && parse.set.weight_speed == 0.0F,
          "the axis");
  require(parse.set.samples.size() == 2U &&
              parse.set.samples[1].clip_id == "model.pw0.motion.compress.pw0_shoot_walk_fr_l" &&
              parse.set.samples[0].coordinate == -180.0F,
          "the samples in file order");
  using E = cc::ClipSetTextError;
  struct Row {
    std::string_view text;
    E error;
    std::size_t line;
    std::string_view word;
  };
  const std::array<Row, 6> rows{{
      {"axis 0 1 clamp\nblend 2\n", E::UnknownStatement, 2, "blend"},
      {"axis 0 1\n", E::ArgumentCount, 1, "axis"},
      {"axis 0 x clamp\n", E::InvalidNumber, 1, "x"},
      {"axis 0 1 loop\n", E::UnknownKeyword, 1, "loop"},
      {"sample model.a 0\naxis 0 1 clamp\n", E::OutOfPlace, 1, "sample"},
      {"axis 0 1 clamp\nsample model..a 0\n", E::ClipIdInvalid, 2, "model..a"},
  }};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const cc::ClipSetTextParse failed = cc::parse_clip_set_text(rows[i].text);
    require(failed.error == rows[i].error && failed.line == rows[i].line &&
                failed.word == rows[i].word,
            i, "a parse error named with its line and word");
  }
}

constexpr std::array<bw::testing::Scenario<void>, 3> kScenarios{{
    {"rig_parse", rig_parse},
    {"rig_cook", rig_cook},
    {"clip_set_parse", clip_set_parse},
}};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

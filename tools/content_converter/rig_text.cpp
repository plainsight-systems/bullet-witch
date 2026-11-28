#include "bw/content_converter/rig_text.hpp"

#include "bw/animation/rig_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "description_text.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/content_converter/rig_text.hpp.
//
// Readings of the header that the code encodes:
//   Parse. A statement's first word is checked first (UnknownStatement),
//   then its word count (ArgumentCount, the statement's first word), then
//   its place (OutOfPlace, the first word), then its words left to right.
//   A `root` INDEX must be the chain's next root index, as a node's must:
//   NodeOrder names it otherwise. In a `node` statement the options after
//   the place may come in either order, each once; a repeated or unknown
//   option word is UnknownKeyword and an option with no value
//   ArgumentCount. `layer`, `group`, `body_min_size` and `cloth_wind`
//   statements may appear anywhere after the `character` line; they belong
//   to no block and leave the block being read open. A `garment` starts a
//   block, as `mask`, `chain` and `aim` do. A `garment`'s words are read left
//   to right: a NAME an earlier `garment` has is GarmentInvalid naming the
//   NAME; a third word other than `cone` is UnknownKeyword; a cone not
//   above 0 or above 180 is GarmentInvalid naming DEGREES. In its block, a
//   `gravity`, `damping` or `world_damping` is the garment's: a second of
//   one is GarmentInvalid naming its first word; a value out of range is
//   GarmentInvalid naming that value's word (for the product rule, the
//   axis's); values that differ from the first garment's, when the first
//   garment states that statement, are GarmentInvalid naming the
//   statement's first word. A block missing one of the three is
//   GarmentInvalid at the end of the text, named at its `garment` line and
//   first word. A
//   `body_min_size` not above 0 is BodyMinSizeInvalid naming the value, a
//   second one BodyMinSizeInvalid naming its first word. A description
//   with a `garment` and no `body_min_size` is BodyMinSizeInvalid at the
//   end of the text, named at the first `garment`'s line and first word.
//   A second `cloth_wind` is GarmentInvalid naming its first word.
//   Cook. The checks of 2a run statement by statement in description
//   order: layers, then groups, then chains (nodes, then links). A group's
//   LAYER word that names no layer, or a layer an earlier LAYER word of any
//   group named, is GroupInvalid at the group's line. A node with no parent
//   must be placed `at` a root and a node with one must not be; `at ROOT`
//   names one of the chain's `root` lines; a `bone` node names its bone; a
//   `mid` node's A and B are other nodes of its chain; a mask bit at or
//   past the chain's collider lines; a link's two nodes are of its chain:
//   each is ReferenceInvalid otherwise. A root's control point is written
//   as stated; whether a model has it is binding's (bound_rig.hpp). The
//   aim's axis is normalized in single precision after its z is negated.
namespace bw::content_converter {

namespace {

// ---- parse ----------------------------------------------------------------

enum class Block : std::uint8_t { None, Mask, Chain, Aim, Garment };

struct Parser {
  RigTextParse parse{};
  bool character{};
  Block block{Block::None};
  // The first `garment` statement's first word, for finish().
  std::string_view first_garment{};
  bool cloth_wind_seen{};
  // Per garment, its `garment` line and first word and how many of each of
  // its block's statements it holds, for finish().
  struct GarmentSeen {
    std::size_t line{};
    std::string_view word{};
    std::uint32_t gravity{};
    std::uint32_t damping{};
    std::uint32_t world_damping{};
  };
  std::vector<GarmentSeen> garments_seen{};
  // Per chain, its `chain` line and first word and how many `gust_scale`
  // statements it holds, for finish().
  struct ChainSeen {
    std::size_t line{};
    std::string_view word{};
    std::uint32_t gust_scales{};
  };
  std::vector<ChainSeen> chains_seen{};

  bool fail(RigTextError error, std::size_t line, std::string_view word) {
    parse.error = error;
    parse.line = line;
    parse.word = word;
    return false;
  }
  bool count(const description::Statement& s, std::size_t words) {
    return s.words.size() == words || fail(RigTextError::ArgumentCount, s.line, s.words[0]);
  }
  bool in(const description::Statement& s, Block wanted) {
    return block == wanted || fail(RigTextError::OutOfPlace, s.line, s.words[0]);
  }
  bool number(const description::Statement& s, std::size_t word, float& out) {
    const std::optional<float> value = description::number(s.words[word]);
    if (!value) {
      return fail(RigTextError::InvalidNumber, s.line, s.words[word]);
    }
    out = *value;
    return true;
  }
  bool integer(const description::Statement& s, std::size_t word, std::uint32_t& out) {
    const std::optional<std::uint32_t> value = description::integer(s.words[word]);
    if (!value) {
      return fail(RigTextError::InvalidNumber, s.line, s.words[word]);
    }
    out = *value;
    return true;
  }
  bool vector(const description::Statement& s, std::size_t first, std::array<float, 3>& out) {
    return number(s, first, out[0]) && number(s, first + 1U, out[1]) &&
           number(s, first + 2U, out[2]);
  }
  RigTextChain& chain() { return parse.description.chains.back(); }

  bool layer(const description::Statement& s);
  bool group(const description::Statement& s);
  bool garment(const description::Statement& s);
  bool garment_statement(const description::Statement& s);
  bool body_min_size(const description::Statement& s);
  bool cloth_wind(const description::Statement& s);
  bool finish();
  bool mask_statement(const description::Statement& s);
  bool chain_statement(const description::Statement& s);
  bool node(const description::Statement& s);
  bool aim_statement(const description::Statement& s);
  bool statement(const description::Statement& s);
};

bool Parser::layer(const description::Statement& s) {
  if (s.words.size() < 3U || s.words.size() > 4U) {
    return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
  }
  RigTextLayer layer{std::string(s.words[1]), animation::LayerKind::Base, {}, s.line};
  const std::string_view kind = s.words[2];
  if (kind == "base" || kind == "additive") {
    layer.kind = kind == "base" ? animation::LayerKind::Base : animation::LayerKind::Additive;
    if (s.words.size() != 3U) {
      return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
    }
  } else if (kind == "override") {
    layer.kind = animation::LayerKind::Override;
    if (s.words.size() != 4U) {
      return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
    }
    layer.mask = std::string(s.words[3]);
  } else {
    return fail(RigTextError::UnknownKeyword, s.line, kind);
  }
  parse.description.layers.push_back(std::move(layer));
  return true;
}

bool Parser::group(const description::Statement& s) {
  // group NAME LAYER [LAYER]...
  if (s.words.size() < 3U) {
    return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
  }
  RigTextGroup group{std::string(s.words[1]), {}, s.line};
  for (std::size_t w = 2; w < s.words.size(); ++w) {
    group.layers.emplace_back(s.words[w]);
  }
  parse.description.groups.push_back(std::move(group));
  return true;
}

bool Parser::garment(const description::Statement& s) {
  // garment NAME cone DEGREES PREFIX [PREFIX]...
  if (s.words.size() < 5U) {
    return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
  }
  RigTextGarment garment;
  garment.name = std::string(s.words[1]);
  garment.line = s.line;
  std::vector<RigTextGarment>& garments = parse.description.garments;
  if (std::any_of(garments.begin(), garments.end(),
                  [&](const RigTextGarment& earlier) { return earlier.name == garment.name; })) {
    return fail(RigTextError::GarmentInvalid, s.line, s.words[1]);
  }
  if (s.words[2] != "cone") {
    return fail(RigTextError::UnknownKeyword, s.line, s.words[2]);
  }
  if (!number(s, 3U, garment.cone_degrees)) {
    return false;
  }
  if (!(garment.cone_degrees > 0.0F) || garment.cone_degrees > 180.0F) {
    return fail(RigTextError::GarmentInvalid, s.line, s.words[3]);
  }
  for (std::size_t w = 4; w < s.words.size(); ++w) {
    garment.prefixes.emplace_back(s.words[w]);
  }
  if (garments.empty()) {
    first_garment = s.words[0];
  }
  garments.push_back(std::move(garment));
  garments_seen.push_back({s.line, s.words[0]});
  block = Block::Garment;
  return true;
}

bool Parser::garment_statement(const description::Statement& s) {
  // gravity X Y Z | damping VALUE | world_damping X Y Z SLOPE OFFSET
  const std::string_view first = s.words[0];
  std::vector<RigTextGarment>& garments = parse.description.garments;
  RigTextGarment& g = garments.back();
  const RigTextGarment& front = garments.front();
  GarmentSeen& seen = garments_seen.back();
  const GarmentSeen& front_seen = garments_seen.front();
  const bool later = garments.size() > 1U;
  if (first == "gravity") {
    if (!count(s, 4U)) {
      return false;
    }
    if (seen.gravity++ != 0U) {
      return fail(RigTextError::GarmentInvalid, s.line, first);
    }
    if (!vector(s, 1U, g.gravity)) {
      return false;
    }
    if (later && front_seen.gravity != 0U && g.gravity != front.gravity) {
      return fail(RigTextError::GarmentInvalid, s.line, first);
    }
    return true;
  }
  if (first == "damping") {
    if (!count(s, 2U)) {
      return false;
    }
    if (seen.damping++ != 0U) {
      return fail(RigTextError::GarmentInvalid, s.line, first);
    }
    if (!number(s, 1U, g.damping)) {
      return false;
    }
    if (!(g.damping >= 0.0F) || !(g.damping < 1.0F)) {
      return fail(RigTextError::GarmentInvalid, s.line, s.words[1]);
    }
    if (later && front_seen.damping != 0U && g.damping != front.damping) {
      return fail(RigTextError::GarmentInvalid, s.line, first);
    }
    return true;
  }
  // world_damping
  if (!count(s, 6U)) {
    return false;
  }
  if (seen.world_damping++ != 0U) {
    return fail(RigTextError::GarmentInvalid, s.line, first);
  }
  if (!vector(s, 1U, g.world_damping) || !number(s, 4U, g.world_damping_noise_slope) ||
      !number(s, 5U, g.world_damping_noise_offset)) {
    return false;
  }
  for (std::size_t a = 0; a < 3U; ++a) {
    if (!(g.world_damping[a] >= 0.0F) || !(g.world_damping[a] <= 1.0F)) {
      return fail(RigTextError::GarmentInvalid, s.line, s.words[1U + a]);
    }
  }
  if (!(g.world_damping_noise_slope >= 0.0F)) {
    return fail(RigTextError::GarmentInvalid, s.line, s.words[4]);
  }
  if (!(g.world_damping_noise_offset >= 0.0F)) {
    return fail(RigTextError::GarmentInvalid, s.line, s.words[5]);
  }
  // Finite inputs can still sum past the float range; the cloth decoder
  // refuses such constants (its product is then not finite), so the parse
  // does too.
  const float noise_sum = g.world_damping_noise_slope + g.world_damping_noise_offset;
  if (!std::isfinite(noise_sum)) {
    return fail(RigTextError::GarmentInvalid, s.line, s.words[5]);
  }
  for (std::size_t a = 0; a < 3U; ++a) {
    if (g.world_damping[a] * noise_sum > 1.0F) {
      return fail(RigTextError::GarmentInvalid, s.line, s.words[1U + a]);
    }
  }
  if (later && front_seen.world_damping != 0U &&
      (g.world_damping != front.world_damping ||
       g.world_damping_noise_slope != front.world_damping_noise_slope ||
       g.world_damping_noise_offset != front.world_damping_noise_offset)) {
    return fail(RigTextError::GarmentInvalid, s.line, first);
  }
  return true;
}

bool Parser::body_min_size(const description::Statement& s) {
  if (!count(s, 2U)) {
    return false;
  }
  if (parse.description.body_min_size) {
    return fail(RigTextError::BodyMinSizeInvalid, s.line, s.words[0]);
  }
  float metres = 0.0F;
  if (!number(s, 1U, metres)) {
    return false;
  }
  if (!(metres > 0.0F)) {
    return fail(RigTextError::BodyMinSizeInvalid, s.line, s.words[1]);
  }
  parse.description.body_min_size = metres;
  return true;
}

bool Parser::cloth_wind(const description::Statement& s) {
  if (!count(s, 4U)) {
    return false;
  }
  if (cloth_wind_seen) {
    return fail(RigTextError::GarmentInvalid, s.line, s.words[0]);
  }
  cloth_wind_seen = true;
  return vector(s, 1U, parse.description.cloth_wind);
}

// The rule read over the whole text: a garment needs a body_min_size.
bool Parser::finish() {
  const RigDescription& d = parse.description;
  // Every chain holds one `gust_scale` above 0; one with none, with a
  // second, or with a value not above 0 is named at its `chain` line.
  for (std::size_t c = 0; c < chains_seen.size(); ++c) {
    if (chains_seen[c].gust_scales != 1U || !(d.chains[c].gust_scale > 0.0F)) {
      return fail(RigTextError::InvalidNumber, chains_seen[c].line, chains_seen[c].word);
    }
  }
  // Every garment block states its three values.
  for (const GarmentSeen& seen : garments_seen) {
    if (seen.gravity == 0U || seen.damping == 0U || seen.world_damping == 0U) {
      return fail(RigTextError::GarmentInvalid, seen.line, seen.word);
    }
  }
  if (!d.garments.empty() && !d.body_min_size) {
    return fail(RigTextError::BodyMinSizeInvalid, d.garments.front().line, first_garment);
  }
  return true;
}

bool Parser::mask_statement(const description::Statement& s) {
  const std::string_view first = s.words[0];
  if (first == "mask") {
    if (!count(s, 2U)) {
      return false;
    }
    parse.description.masks.push_back({std::string(s.words[1]), {}});
    block = Block::Mask;
    return true;
  }
  // bone or branch
  if (!count(s, 3U) || !in(s, Block::Mask)) {
    return false;
  }
  RigTextMaskEntry entry{first == "branch", std::string(s.words[1]), 0.0F, s.line};
  if (!number(s, 2U, entry.value)) {
    return false;
  }
  parse.description.masks.back().entries.push_back(std::move(entry));
  return true;
}

bool Parser::node(const description::Statement& s) {
  if (s.words.size() < 4U) {
    return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
  }
  if (!in(s, Block::Chain)) {
    return false;
  }
  RigTextNode node;
  node.line = s.line;
  std::uint32_t index = 0;
  if (!integer(s, 1U, index)) {
    return false;
  }
  if (index != chain().nodes.size()) {
    return fail(RigTextError::NodeOrder, s.line, s.words[1]);
  }
  if (s.words[2] != "-") {
    std::uint32_t parent = 0;
    if (!integer(s, 2U, parent)) {
      return false;
    }
    if (parent >= index) {
      return fail(RigTextError::NodeOrder, s.line, s.words[2]);
    }
    node.parent = static_cast<std::int32_t>(parent);
  }
  std::size_t at = 3;
  const std::string_view place = s.words[at];
  if (place == "at") {
    node.place = RigNodePlace::Root;
    if (s.words.size() < at + 2U) {
      return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
    }
    if (!integer(s, at + 1U, node.a)) {
      return false;
    }
    at += 2U;
  } else if (place == "bone") {
    node.place = RigNodePlace::Bone;
    at += 1U;
  } else if (place == "mid") {
    node.place = RigNodePlace::Mid;
    if (s.words.size() < at + 3U) {
      return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
    }
    if (!integer(s, at + 1U, node.a) || !integer(s, at + 2U, node.b)) {
      return false;
    }
    at += 3U;
  } else {
    return fail(RigTextError::UnknownKeyword, s.line, place);
  }
  bool bone = false;
  bool mask = false;
  while (at < s.words.size()) {
    const std::string_view option = s.words[at];
    const bool is_bone = option == "bone" && !bone;
    const bool is_mask = option == "mask" && !mask;
    if (!is_bone && !is_mask) {
      return fail(RigTextError::UnknownKeyword, s.line, option);
    }
    if (at + 1U >= s.words.size()) {
      return fail(RigTextError::ArgumentCount, s.line, s.words[0]);
    }
    if (is_bone) {
      node.bone = std::string(s.words[at + 1U]);
      bone = true;
    } else {
      const std::optional<std::uint32_t> bits = description::hexadecimal(s.words[at + 1U]);
      if (!bits) {
        return fail(RigTextError::InvalidNumber, s.line, s.words[at + 1U]);
      }
      node.mask = *bits;
      mask = true;
    }
    at += 2U;
  }
  chain().nodes.push_back(std::move(node));
  return true;
}

bool Parser::chain_statement(const description::Statement& s) {
  const std::string_view first = s.words[0];
  if (first == "chain") {
    if (!count(s, 2U)) {
      return false;
    }
    parse.description.chains.push_back({});
    chains_seen.push_back({s.line, first, 0U});
    chain().name = std::string(s.words[1]);
    block = Block::Chain;
    return true;
  }
  if (first == "node") {
    return node(s);
  }
  struct Shape {
    std::string_view word;
    std::size_t words;
  };
  constexpr std::array<Shape, 14> kShapes{{{"step", 3},
                                           {"gravity", 4},
                                           {"cone", 2},
                                           {"idle_wind", 5},
                                           {"gust_scale", 2},
                                           {"world_damping", 6},
                                           {"damping", 2},
                                           {"stiffness_per_length", 2},
                                           {"wind_per_length", 2},
                                           {"link_per_length", 2},
                                           {"capsule", 10},
                                           {"floor", 2},
                                           {"root", 3},
                                           {"link", 3}}};
  const auto* shape =
      std::find_if(kShapes.begin(), kShapes.end(), [&](const Shape& x) { return x.word == first; });
  if (!count(s, shape->words) || !in(s, Block::Chain)) {
    return false;
  }
  RigTextChain& c = chain();
  if (first == "step") {
    return number(s, 1U, c.step_seconds) && integer(s, 2U, c.max_steps);
  }
  if (first == "gravity") {
    return vector(s, 1U, c.gravity);
  }
  if (first == "cone") {
    return number(s, 1U, c.cone_degrees);
  }
  if (first == "idle_wind") {
    return vector(s, 1U, c.idle_wind_direction) && number(s, 4U, c.idle_wind_strength);
  }
  if (first == "gust_scale") {
    ++chains_seen.back().gust_scales;
    return number(s, 1U, c.gust_scale);
  }
  if (first == "world_damping") {
    return vector(s, 1U, c.world_damping) && number(s, 4U, c.world_damping_noise_slope) &&
           number(s, 5U, c.world_damping_noise_offset);
  }
  if (first == "damping") {
    return number(s, 1U, c.damping);
  }
  if (first == "stiffness_per_length") {
    return number(s, 1U, c.stiffness_per_length);
  }
  if (first == "wind_per_length") {
    return number(s, 1U, c.wind_per_length);
  }
  if (first == "link_per_length") {
    return number(s, 1U, c.link_per_length);
  }
  if (first == "capsule") {
    RigTextCollider collider;
    collider.kind = animation::ColliderKind::Capsule;
    collider.bone = std::string(s.words[1]);
    collider.line = s.line;
    if (!vector(s, 2U, collider.center) || !vector(s, 5U, collider.axis) ||
        !number(s, 8U, collider.half_length) || !number(s, 9U, collider.radius)) {
      return false;
    }
    c.colliders.push_back(std::move(collider));
    return true;
  }
  if (first == "floor") {
    RigTextCollider collider;
    collider.kind = animation::ColliderKind::Floor;
    collider.line = s.line;
    if (!number(s, 1U, collider.offset)) {
      return false;
    }
    c.colliders.push_back(std::move(collider));
    return true;
  }
  if (first == "root") {
    std::uint32_t index = 0;
    RigTextRoot root{0, s.line};
    if (!integer(s, 1U, index)) {
      return false;
    }
    if (index != c.roots.size()) {
      return fail(RigTextError::NodeOrder, s.line, s.words[1]);
    }
    if (!integer(s, 2U, root.control_point)) {
      return false;
    }
    c.roots.push_back(root);
    return true;
  }
  // link
  RigTextLink link{0, 0, s.line};
  if (!integer(s, 1U, link.first) || !integer(s, 2U, link.second)) {
    return false;
  }
  c.links.push_back(link);
  return true;
}

bool Parser::aim_statement(const description::Statement& s) {
  if (s.words[0] == "aim") {
    if (!count(s, 8U)) {
      return false;
    }
    RigTextAim aim;
    aim.name = std::string(s.words[1]);
    aim.end_bone = std::string(s.words[2]);
    aim.line = s.line;
    if (!vector(s, 3U, aim.axis) || !number(s, 6U, aim.blend_seconds) ||
        !number(s, 7U, aim.clamp_degrees)) {
      return false;
    }
    parse.description.aims.push_back(std::move(aim));
    block = Block::Aim;
    return true;
  }
  // turn
  if (!count(s, 3U) || !in(s, Block::Aim)) {
    return false;
  }
  RigTextTurn turn{std::string(s.words[1]), 0.0F, s.line};
  if (!number(s, 2U, turn.share)) {
    return false;
  }
  parse.description.aims.back().turns.push_back(std::move(turn));
  return true;
}

bool Parser::statement(const description::Statement& s) {
  const std::string_view first = s.words[0];
  constexpr std::array<std::string_view, 21> kKnown{"character",
                                                    "layer",
                                                    "mask",
                                                    "bone",
                                                    "branch",
                                                    "chain",
                                                    "step",
                                                    "gravity",
                                                    "cone",
                                                    "idle_wind",
                                                    "gust_scale",
                                                    "world_damping",
                                                    "damping",
                                                    "stiffness_per_length",
                                                    "wind_per_length",
                                                    "link_per_length",
                                                    "capsule",
                                                    "floor",
                                                    "root",
                                                    "node",
                                                    "link"};
  const bool known = std::find(kKnown.begin(), kKnown.end(), first) != kKnown.end() ||
                     first == "aim" || first == "turn" || first == "group" || first == "garment" ||
                     first == "body_min_size" || first == "cloth_wind";
  if (!known) {
    return fail(RigTextError::UnknownStatement, s.line, first);
  }
  if (first == "character") {
    // One name or more.
    if (s.words.size() < 2U) {
      return fail(RigTextError::ArgumentCount, s.line, first);
    }
    if (character) {
      return fail(RigTextError::OutOfPlace, s.line, first);
    }
    for (std::size_t w = 1; w < s.words.size(); ++w) {
      parse.description.characters.emplace_back(s.words[w]);
    }
    character = true;
    return true;
  }
  if (!character) {
    return fail(RigTextError::OutOfPlace, s.line, first);
  }
  if (first == "layer") {
    return layer(s);
  }
  if (first == "group") {
    return group(s);
  }
  if (first == "garment") {
    return garment(s);
  }
  if (first == "body_min_size") {
    return body_min_size(s);
  }
  if (first == "cloth_wind") {
    return cloth_wind(s);
  }
  if (block == Block::Garment &&
      (first == "gravity" || first == "damping" || first == "world_damping")) {
    return garment_statement(s);
  }
  if (first == "mask" || first == "bone" || first == "branch") {
    return mask_statement(s);
  }
  if (first == "aim" || first == "turn") {
    return aim_statement(s);
  }
  return chain_statement(s);
}

// ---- cook -----------------------------------------------------------------

struct Cook {
  RigCookFailure failure{};

  bool fail(RigCookError error, std::size_t line) {
    failure.error = error;
    failure.line = line;
    return false;
  }
};

// conversion.hpp, "Space": the description's places and directions are
// the original's; each takes -z here (contract 2d).
std::array<float, 3> mirrored(std::array<float, 3> v) {
  v[2] = -v[2];
  return v;
}

float radians(float degrees) { return degrees * (std::numbers::pi_v<float> / 180.0F); }

bool cook_layers(Cook& k, const RigDescription& description, RigData& out) {
  for (const RigTextMask& mask : description.masks) {
    std::vector<RigMaskEntryData> entries;
    entries.reserve(mask.entries.size());
    for (const RigTextMaskEntry& entry : mask.entries) {
      entries.push_back(
          {entry.branch ? animation::MaskEntryKind::Branch : animation::MaskEntryKind::Bone,
           entry.bone, entry.value});
    }
    out.masks.push_back(std::move(entries));
  }
  for (const RigTextLayer& layer : description.layers) {
    RigLayerData data{layer.name, layer.kind, animation::kNoMask};
    if (layer.kind == animation::LayerKind::Override) {
      const auto found = std::find_if(description.masks.begin(), description.masks.end(),
                                      [&](const RigTextMask& m) { return m.name == layer.mask; });
      if (found == description.masks.end()) {
        return k.fail(RigCookError::MaskUnknown, layer.line);
      }
      data.mask = static_cast<std::uint32_t>(found - description.masks.begin());
    }
    out.layers.push_back(std::move(data));
  }
  // Contract 2a: each LAYER word names a layer, and no layer twice; groups
  // in file order, each layer carrying its group's index.
  for (const RigTextGroup& group : description.groups) {
    const auto index = static_cast<std::uint32_t>(out.groups.size());
    for (const std::string& name : group.layers) {
      const auto found = std::find_if(description.layers.begin(), description.layers.end(),
                                      [&](const RigTextLayer& l) { return l.name == name; });
      if (found == description.layers.end()) {
        return k.fail(RigCookError::GroupInvalid, group.line);
      }
      RigLayerData& layer =
          out.layers[static_cast<std::size_t>(found - description.layers.begin())];
      if (layer.group != animation::kNoGroup) {
        return k.fail(RigCookError::GroupInvalid, group.line);
      }
      layer.group = index;
    }
    out.groups.push_back(group.name);
  }
  return true;
}

bool cook_chain(Cook& k, const RigTextChain& chain, RigData& out) {
  animation::RigChainRecord record{};
  record.first_node = static_cast<std::uint32_t>(out.nodes.size());
  record.node_count = static_cast<std::uint32_t>(chain.nodes.size());
  record.first_link = static_cast<std::uint32_t>(out.links.size());
  record.link_count = static_cast<std::uint32_t>(chain.links.size());
  record.first_collider = static_cast<std::uint32_t>(out.colliders.size());
  record.collider_count = static_cast<std::uint32_t>(chain.colliders.size());
  record.first_root = static_cast<std::uint32_t>(out.roots.size());
  record.root_count = static_cast<std::uint32_t>(chain.roots.size());
  record.step_seconds = chain.step_seconds;
  record.max_steps = chain.max_steps;
  record.gravity = mirrored(chain.gravity);
  record.cone_radians = radians(chain.cone_degrees);
  record.idle_wind_direction = mirrored(chain.idle_wind_direction);
  record.idle_wind_strength = chain.idle_wind_strength;
  // A factor per axis, not a direction: kept.
  record.world_damping = chain.world_damping;
  record.world_damping_noise_slope = chain.world_damping_noise_slope;
  record.world_damping_noise_offset = chain.world_damping_noise_offset;
  record.damping = chain.damping;
  record.stiffness_per_length = chain.stiffness_per_length;
  record.wind_per_length = chain.wind_per_length;
  record.link_per_length = chain.link_per_length;
  record.gust_scale = chain.gust_scale;
  for (const RigTextCollider& collider : chain.colliders) {
    RigColliderData data;
    data.bone = collider.kind == animation::ColliderKind::Capsule ? collider.bone : std::string();
    data.record.kind = static_cast<std::uint32_t>(collider.kind);
    data.record.center = mirrored(collider.center);
    data.record.axis = mirrored(collider.axis);
    data.record.half_length = collider.half_length;
    data.record.radius = collider.radius;
    data.record.offset = collider.offset;
    out.colliders.push_back(std::move(data));
  }
  for (const RigTextRoot& root : chain.roots) {
    out.roots.push_back({root.control_point});
  }
  const std::size_t count = chain.nodes.size();
  const std::uint64_t colliders = chain.colliders.size() >= 32U
                                      ? 0xFFFFFFFFULL
                                      : (std::uint64_t{1} << chain.colliders.size()) - 1U;
  for (std::size_t n = 0; n < count; ++n) {
    const RigTextNode& node = chain.nodes[n];
    const bool has_parent = node.parent != animation::kNoRigIndex;
    bool valid = has_parent != (node.place == RigNodePlace::Root) && (node.mask & ~colliders) == 0U;
    if (node.place == RigNodePlace::Root) {
      valid = valid && node.a < chain.roots.size();
    } else if (node.place == RigNodePlace::Bone) {
      valid = valid && !node.bone.empty();
    } else {
      valid = valid && node.a < count && node.b < count && node.a != n && node.b != n;
    }
    if (!valid) {
      return k.fail(RigCookError::ReferenceInvalid, node.line);
    }
    RigNodeData data;
    data.parent = node.parent;
    data.place = node.place == RigNodePlace::Root   ? animation::NodePlace::Root
                 : node.place == RigNodePlace::Bone ? animation::NodePlace::Bone
                                                    : animation::NodePlace::Mid;
    data.a = node.a;
    data.b = node.place == RigNodePlace::Mid ? node.b : 0U;
    data.bone = node.bone;
    data.collider_mask = node.mask;
    out.nodes.push_back(std::move(data));
  }
  for (const RigTextLink& link : chain.links) {
    if (link.first >= count || link.second >= count) {
      return k.fail(RigCookError::ReferenceInvalid, link.line);
    }
    out.links.push_back({link.first, link.second});
  }
  out.chains.push_back(record);
  return true;
}

void cook_aims(const RigDescription& description, RigData& out) {
  for (const RigTextAim& aim : description.aims) {
    RigAimData data;
    data.name = aim.name;
    data.end_bone = aim.end_bone;
    const std::array<float, 3> axis = mirrored(aim.axis);
    const float length = std::sqrt((axis[0] * axis[0]) + (axis[1] * axis[1]) + (axis[2] * axis[2]));
    data.axis = length > 0.0F
                    ? std::array<float, 3>{axis[0] / length, axis[1] / length, axis[2] / length}
                    : axis;
    data.blend_seconds = aim.blend_seconds;
    data.clamp_radians = radians(aim.clamp_degrees);
    data.turns.reserve(aim.turns.size());
    for (const RigTextTurn& turn : aim.turns) {
      data.turns.push_back({turn.bone, turn.share});
    }
    out.aims.push_back(std::move(data));
  }
}

} // namespace

RigTextParse parse_rig_text(std::string_view text) {
  Parser parser;
  for (const description::Statement& s : description::statements(text)) {
    if (!parser.statement(s)) {
      return std::move(parser.parse);
    }
  }
  parser.finish();
  return std::move(parser.parse);
}

RigCookFailure cook_rig(const RigDescription& description, RigData& out) {
  out = {};
  Cook k;
  RigData data;
  if (!cook_layers(k, description, data)) {
    return k.failure;
  }
  for (const RigTextChain& chain : description.chains) {
    if (!cook_chain(k, chain, data)) {
      return k.failure;
    }
  }
  cook_aims(description, data);
  EncodeFailure encode{};
  if (encode_rig_asset(data, encode).empty()) {
    k.failure.error = RigCookError::EncodeFailed;
    k.failure.encode = encode;
    return k.failure;
  }
  out = std::move(data);
  return {};
}

} // namespace bw::content_converter

#ifndef BW_CONTENT_CONVERTER_RIG_TEXT_HPP
#define BW_CONTENT_CONVERTER_RIG_TEXT_HPP
#include "bw/animation/rig_asset.hpp"
#include "bw/content_converter/asset_data.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: a rig description, the text we write in the tree, and
// the cook that turns it into rig data
// (bw/animation/rig_asset.hpp; docs/architecture/content.md, "Identity":
// `remaster.chara.<name>.rig`). The parse is a pure function of the text
// and the cook a pure function of the description: a rig names bones and
// holds what its author stated, and is bound to each model that uses it
// at run time, so no skeleton is read here. Two statements belong to the
// conversion of the models the description lists and not to the rig:
// `garment`, which says which of their geometry is cloth and holds the
// garment's block, and `body_min_size`, which sizes their bodies
// (conversion.hpp, "Cloth and bodies"; cloth_conversion.hpp).
//
// Grammar. One statement per line; words separated by spaces or tabs; a
// blank line or one whose first word starts with '#' is skipped; a '\r'
// before the line's end is dropped. Numbers are decimal floats with no
// exponent, or decimal integers where an index or count is meant; HEX is
// hexadecimal digits. A bone is named as the skeleton names it.
//   character NAME [NAME]...      the models played with this rig, by
//                                 their directory's name, lower case
//                                 (`pw0 pw1`): the conversion writes the
//                                 rig's id into each one's skeleton
//                                 (conversion.hpp); once, first
//   garment NAME cone DEGREES PREFIX [PREFIX]...
//                                 starts a garment of every character of
//                                 the rig: its sway bones are the bones
//                                 whose names begin with a PREFIX,
//                                 bytewise, and its geometry the triangles
//                                 with a vertex weighted to one of them;
//                                 DEGREES is the cone that sizes its max
//                                 distances (cloth_conversion.hpp,
//                                 max_distances). The rig's own data does
//                                 not hold it or its block. This project's
//                                 statement: which geometry is cloth is
//                                 an artist's choice the sources leave to
//                                 the author, and the cone is the
//                                 original's value
//   In a garment's block, its values in the words of the chain's
//   statements below, each stated once and all three required, on the
//   interval cloth_conversion.hpp's kGarmentStepSeconds (the game's chain
//   step, 1/30 s):
//     gravity X Y Z               the garment's gravity, metres a second
//                                 squared, the description's space
//     damping VALUE               the share of its velocity a particle
//                                 loses each interval; at least 0, below 1
//     world_damping X Y Z SLOPE OFFSET
//                                 the share of the reference bone's
//                                 movement along each world axis a
//                                 particle does not follow is X, Y, Z
//                                 times SLOPE * noise + OFFSET
//                                 (bw/cloth/simulation.hpp, step 2); X, Y
//                                 and Z each 0 to 1, SLOPE and OFFSET at
//                                 least 0, SLOPE + OFFSET finite in single
//                                 precision, and each of X, Y, Z times
//                                 (SLOPE + OFFSET) at most 1
//   This project's statements: the values are the game's chain record for
//   the garment.
//   body_min_size METRES          the minimum bone size of the characters'
//                                 bodies (cloth_conversion.hpp,
//                                 fit_bodies); once. Belongs to no block.
//                                 This project's value: the source's
//                                 default of 0.20 loses the feet and the
//                                 pelvis of the game's models, 0.17 keeps
//                                 every one
//   cloth_wind X Y Z              the cloth's own wind of the characters'
//                                 garments, a velocity in m/s in the
//                                 description's space (the conversion
//                                 negates z, as the build does a chain's
//                                 idle wind); once, optional, (0, 0, 0)
//                                 without one. Belongs to no block
//   layer NAME base|additive      a layer of the stack, in stack order
//   layer NAME override MASK      an override layer and its mask's name
//   group NAME LAYER [LAYER]...   a group: the layers, by their `layer`
//                                 names, on which abilities' clips play
//                                 one at a time (bw/animation/player.hpp,
//                                 contract 3d); a layer is in at most one
//                                 group and the base layer, the first
//                                 `layer`, in none. Belongs to no block, as
//                                 `layer` does; it may come before or after
//                                 the layers it names
//   mask NAME                     starts a mask; every bone 0 until set
//   bone NAME WEIGHT              sets one bone of the mask
//   branch NAME DEPTH             sets the bone and every bone under it:
//                                 a bone d levels under it gets
//                                 min((d + 1) / DEPTH, 1)
//   chain NAME                    starts a chain
//   step SECONDS MAXSTEPS         its interval and steps per evaluation
//   gravity X Y Z                 units per second squared
//   cone DEGREES
//   idle_wind X Y Z STRENGTH
//   gust_scale VALUE              what a gust's speed in m/s is multiplied
//                                 by for this chain (controls.hpp,
//                                 contract 5); above 0; once in every
//                                 chain: a chain without it, with a
//                                 second, or with a value not above 0,
//                                 is InvalidNumber, named at the `chain`
//                                 line
//   world_damping X Y Z SLOPE OFFSET
//   damping VALUE                 every node's damping
//   stiffness_per_length VALUE    a node's stiffness is VALUE * step /
//                                 (the sum of rest lengths from its
//                                 chain's root down to it)
//   wind_per_length VALUE         a node's wind scale is VALUE * its rest
//                                 length
//   link_per_length VALUE         a link corrects VALUE * step / (its
//                                 rest length) of its error a solve; its
//                                 compliance is the one that gives that
//                                 (below)
//   capsule BONE CX CY CZ AX AY AZ HALF RADIUS
//   floor OFFSET
//   root INDEX POINT              root INDEX of the chain is control
//                                 point POINT of the character
//   node INDEX PARENT at ROOT|bone|mid A B [bone BONE] [mask HEX]
//                                 node INDEX of the chain, in index order
//                                 from 0; PARENT a lower index or `-`.
//                                 Its rest place: `at ROOT` the root's
//                                 frame, for a node with no parent;
//                                 `bone` its bone's bind place; `mid A B`
//                                 halfway between nodes A and B. `bone
//                                 BONE` names the bone it drives; `mask`
//                                 the colliders it tests, bit i the i-th
//                                 collider line of the chain
//   link A B                      a link between nodes A and B
//   aim NAME END AX AY AZ BLEND CLAMP
//                                 an aim: its end bone, the aimed axis in
//                                 that bone's space, its blend time in
//                                 seconds and its clamp in degrees, 0 off
//   turn BONE SHARE               a bone the last aim turns, and its share
// The statements after `mask`, `chain`, `aim` and `garment` belong to the
// last one started.
//
// Contract.
//   1. parse_rig_text(text) gives the description, statements in file
//      order. The first line in error ends the parse and is named with its
//      1-based line and offending word: UnknownStatement; ArgumentCount;
//      InvalidNumber; UnknownKeyword (a layer kind, `at`, `bone`, `mid`,
//      `mask` misspelled); OutOfPlace (a statement before the `character`
//      line or outside the block it belongs to, or a second `character`);
//      NodeOrder (a node or root index that is not the next of its
//      chain, or a parent that is not lower); GarmentInvalid (a `garment`
//      whose cone is not above 0 or above 180 degrees, or whose NAME an
//      earlier `garment` has; a garment block without one of `gravity`,
//      `damping` and `world_damping`, named at the `garment` line; a
//      second of one of those in one block, named at the second; a value
//      outside the range its grammar line states, named at its statement;
//      a garment whose `gravity`, `damping` or `world_damping` values
//      differ from the first garment's, named at its statement: a
//      description's garments are one cloth to the step, with one set of
//      constants); BodyMinSizeInvalid (a `body_min_size` not
//      above 0, a second `body_min_size`, or a description with a
//      `garment` and no `body_min_size`, named at the first `garment`'s
//      line). `cone` misspelled is UnknownKeyword; a `garment` with no
//      PREFIX is ArgumentCount. A second `cloth_wind` is GarmentInvalid.
//   2. cook_rig(description, out) writes the rig's data
//      (bw/animation/rig_asset.hpp), a pure function of the description.
//      It needs no skeleton: every bone stays a name, and what depends on
//      a model's bones or proportions is made when the rig is bound to
//      that model (bw/animation/bound_rig.hpp, bind_rig):
//      a. a layer's mask resolves against the masks (MaskUnknown); node,
//         root and collider references resolve within their chain
//         (ReferenceInvalid); a group's LAYER words resolve against the
//         layers' names, and no layer is named twice by the groups
//         (GroupInvalid); each names the statement's line. Groups are
//         written in file order and each layer carries its group's index;
//         a base layer in a group or two groups of one NAME fail by the
//         decoder's rule (rig_asset.hpp, rules 2 and 9);
//      b. a `bone NAME WEIGHT` statement is a Bone mask entry and a
//         `branch NAME DEPTH` statement a Branch entry, in file order; a
//         node's place is Root, Bone or Mid as its statement says; the
//         chain's `damping` and three `per_length` values are written on
//         the chain as stated;
//      c. an aim's axis is normalized; degrees become radians;
//      d. the description holds places and directions in the
//         original's space, and the cook takes each into
//         the engine's space (conversion.hpp, "Space") by negating its z:
//         a capsule's centre and axis, a chain's gravity and idle wind
//         direction, an aim's axis. `world_damping` is a factor per axis,
//         not a direction, and is kept.
//      The result passes decode_rig_asset; a description the decoder
//      would refuse fails here by the decoder's rule through
//      encode_rig_asset.
//
// Core guidelines read: I.1 and Con.5 (the parse reads the text and
// nothing else; the cook the description), E.27 (named errors with
// the line), F.20.
namespace bw::content_converter {
enum class RigNodePlace : std::uint8_t { Root, Bone, Mid };

struct RigTextNode {
  std::int32_t parent{animation::kNoRigIndex};
  RigNodePlace place{RigNodePlace::Bone};
  // Root: the chain's root index. Mid: the two nodes.
  std::uint32_t a{};
  std::uint32_t b{};
  std::string bone{};
  std::uint32_t mask{};
  std::size_t line{};
};

struct RigTextCollider {
  animation::ColliderKind kind{animation::ColliderKind::Capsule};
  std::string bone{};
  std::array<float, 3> center{};
  std::array<float, 3> axis{};
  float half_length{};
  float radius{};
  float offset{};
  std::size_t line{};
};

struct RigTextRoot {
  std::uint32_t control_point{};
  std::size_t line{};
};

struct RigTextLink {
  std::uint32_t first{};
  std::uint32_t second{};
  std::size_t line{};
};

struct RigTextChain {
  std::string name{};
  float step_seconds{};
  std::uint32_t max_steps{};
  std::array<float, 3> gravity{};
  float cone_degrees{};
  std::array<float, 3> idle_wind_direction{};
  float idle_wind_strength{};
  float gust_scale{};
  std::array<float, 3> world_damping{};
  float world_damping_noise_slope{};
  float world_damping_noise_offset{};
  float damping{};
  float stiffness_per_length{};
  float wind_per_length{};
  float link_per_length{};
  std::vector<RigTextCollider> colliders{};
  std::vector<RigTextRoot> roots{};
  std::vector<RigTextNode> nodes{};
  std::vector<RigTextLink> links{};
};

// One `garment` statement and its block, values as written.
struct RigTextGarment {
  std::string name{};
  float cone_degrees{};
  // At least one.
  std::vector<std::string> prefixes{};
  std::array<float, 3> gravity{};
  float damping{};
  std::array<float, 3> world_damping{};
  float world_damping_noise_slope{};
  float world_damping_noise_offset{};
  std::size_t line{};
};

struct RigTextMaskEntry {
  bool branch{};
  std::string bone{};
  // The weight of a `bone` statement, the depth of a `branch` one.
  float value{};
  std::size_t line{};
};

struct RigTextMask {
  std::string name{};
  std::vector<RigTextMaskEntry> entries{};
};

struct RigTextLayer {
  std::string name{};
  animation::LayerKind kind{animation::LayerKind::Base};
  std::string mask{};
  std::size_t line{};
};

struct RigTextGroup {
  std::string name{};
  // The LAYER words, as written; at least one.
  std::vector<std::string> layers{};
  std::size_t line{};
};

struct RigTextTurn {
  std::string bone{};
  float share{};
  std::size_t line{};
};

struct RigTextAim {
  std::string name{};
  std::string end_bone{};
  std::array<float, 3> axis{};
  float blend_seconds{};
  float clamp_degrees{};
  std::vector<RigTextTurn> turns{};
  std::size_t line{};
};

struct RigDescription {
  // The names of the `character` line, in its order; at least one.
  std::vector<std::string> characters{};
  std::vector<RigTextGarment> garments{};
  // The `body_min_size` statement's metres; none without one.
  std::optional<float> body_min_size{};
  // The `cloth_wind` statement's velocity, as written; 0 without one.
  std::array<float, 3> cloth_wind{};
  std::vector<RigTextLayer> layers{};
  std::vector<RigTextGroup> groups{};
  std::vector<RigTextMask> masks{};
  std::vector<RigTextChain> chains{};
  std::vector<RigTextAim> aims{};
};

enum class RigTextError : std::uint8_t {
  None,
  UnknownStatement,
  ArgumentCount,
  InvalidNumber,
  UnknownKeyword,
  OutOfPlace,
  NodeOrder,
  GarmentInvalid,
  BodyMinSizeInvalid,
};

struct RigTextParse {
  RigDescription description{};
  RigTextError error{RigTextError::None};
  std::size_t line{};
  std::string_view word{};
  [[nodiscard]] bool ok() const noexcept { return error == RigTextError::None; }
};

[[nodiscard]] RigTextParse parse_rig_text(std::string_view text);

enum class RigCookError : std::uint8_t {
  None,
  MaskUnknown,
  ReferenceInvalid,
  // encode_rig_asset refused the result; `encode` holds its failure.
  EncodeFailed,
  GroupInvalid,
};

struct RigCookFailure {
  RigCookError error{RigCookError::None};
  // The description line concerned, or 0.
  std::size_t line{};
  EncodeFailure encode{};
  [[nodiscard]] bool ok() const noexcept { return error == RigCookError::None; }
};

[[nodiscard]] RigCookFailure cook_rig(const RigDescription& description, RigData& out);

} // namespace bw::content_converter

#endif

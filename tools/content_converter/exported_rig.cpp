#include "bw/content_converter/exported_rig.hpp"

#include "bw/animation/skeleton_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/source_bases.hpp"
#include "bw/math/frame/basis.hpp"

#include "character_import_parsers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of exported_rig.hpp.
//
// Readings of the header that the code encodes:
//   The checks run in this order, the first failure named: the rig file's
//   parse and root keys, the bones, the layers, then, for a model with
//   control points or an aim, the mask, the controller, the face, the
//   provenance blocks, the sockets file, the aims and the control points.
//   A socket's bind place and an aim's axis are computed in double over the
//   stored floats and rounded to float once, after the change of basis.
namespace bw::content_converter {

namespace {

using parsers::GltfModel;
using parsers::JsonValue;

constexpr double kShareTolerance = 0.0001;
// Rule 9: the face expressions below this play in source bank 2.
constexpr std::uint32_t kBankTwoExpressions = 2;

using Vec3 = std::array<double, 3>;
using Quat = std::array<double, 4>;

Vec3 rotate(const Quat& q, const Vec3& v) {
  const Vec3 u{q[0], q[1], q[2]};
  const double w = q[3];
  const Vec3 c1{(u[1] * v[2]) - (u[2] * v[1]), (u[2] * v[0]) - (u[0] * v[2]),
                (u[0] * v[1]) - (u[1] * v[0])};
  const Vec3 t{2.0 * c1[0], 2.0 * c1[1], 2.0 * c1[2]};
  const Vec3 c2{(u[1] * t[2]) - (u[2] * t[1]), (u[2] * t[0]) - (u[0] * t[2]),
                (u[0] * t[1]) - (u[1] * t[0])};
  return {v[0] + (w * t[0]) + c2[0], v[1] + (w * t[1]) + c2[1], v[2] + (w * t[2]) + c2[2]};
}

Quat product(const Quat& a, const Quat& b) {
  return {(a[3] * b[0]) + (a[0] * b[3]) + (a[1] * b[2]) - (a[2] * b[1]),
          (a[3] * b[1]) - (a[0] * b[2]) + (a[1] * b[3]) + (a[2] * b[0]),
          (a[3] * b[2]) + (a[0] * b[1]) - (a[1] * b[0]) + (a[2] * b[3]),
          (a[3] * b[3]) - (a[0] * b[0]) - (a[1] * b[1]) - (a[2] * b[2])};
}

std::array<float, 3> engine(const Vec3& v) {
  const math::Vector3f e = math::to_engine_point(
      kExportBasis,
      math::Vector3f{static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])});
  return {e.x, e.y, e.z};
}

// The JSON checks: each names the failing path in `failure` and answers
// false, so a reader stops at its first failure.
struct Reader {
  ImportFailure failure{};

  bool fail(ImportError error, const std::string& where) {
    if (failure.ok()) {
      failure = ImportFailure{error, where};
    }
    return false;
  }
  bool bad(const std::string& where) { return fail(ImportError::JsonInvalid, where); }

  // Exactly the keys `required`, plus any of `optional`.
  bool keys(const JsonValue& value, const std::string& where,
            std::initializer_list<std::string_view> required,
            std::initializer_list<std::string_view> optional = {}) {
    if (!value.is_object()) {
      return bad(where);
    }
    std::string unknown;
    value.for_each_member([&](std::string_view key, const JsonValue& /*member*/) {
      if (unknown.empty() && std::find(required.begin(), required.end(), key) == required.end() &&
          std::find(optional.begin(), optional.end(), key) == optional.end()) {
        unknown = std::string(key);
      }
    });
    if (!unknown.empty()) {
      return bad(where + "." + unknown);
    }
    for (const std::string_view key : required) {
      if (!value.member(key).present()) {
        return bad(where + "." + std::string(key));
      }
    }
    return true;
  }
  bool strings(const JsonValue& value, const std::string& where,
               std::initializer_list<std::string_view> names) {
    for (const std::string_view name : names) {
      if (!value.member(name).as_string()) {
        return bad(where + "." + std::string(name));
      }
    }
    return true;
  }
  bool numbers(const JsonValue& value, const std::string& where,
               std::initializer_list<std::string_view> names) {
    for (const std::string_view name : names) {
      const std::optional<double> number = value.member(name).as_number();
      if (!number || !std::isfinite(*number)) {
        return bad(where + "." + std::string(name));
      }
    }
    return true;
  }
  bool integers(const JsonValue& value, const std::string& where,
                std::initializer_list<std::string_view> names) {
    for (const std::string_view name : names) {
      if (!value.member(name).as_int()) {
        return bad(where + "." + std::string(name));
      }
    }
    return true;
  }
  bool arrays(const JsonValue& value, const std::string& where,
              std::initializer_list<std::string_view> names) {
    for (const std::string_view name : names) {
      if (!value.member(name).is_array()) {
        return bad(where + "." + std::string(name));
      }
    }
    return true;
  }
  std::optional<double> number(const JsonValue& value, const std::string& where) {
    const std::optional<double> n = value.as_number();
    if (!n || !std::isfinite(*n)) {
      bad(where);
      return std::nullopt;
    }
    return n;
  }
  bool string_list(const JsonValue& value, const std::string& where,
                   std::vector<std::string>& out) {
    if (!value.is_array()) {
      return bad(where);
    }
    for (std::size_t i = 0; i < value.array_size(); ++i) {
      const std::optional<std::string_view> text = value.element(i).as_string();
      if (!text || text->empty()) {
        return bad(where + "." + std::to_string(i));
      }
      out.emplace_back(*text);
    }
    return true;
  }
  bool number_list(const JsonValue& value, const std::string& where, std::size_t count,
                   std::vector<double>& out) {
    if (!value.is_array() || value.array_size() != count) {
      return bad(where);
    }
    for (std::size_t i = 0; i < count; ++i) {
      const std::optional<double> n = number(value.element(i), where + "." + std::to_string(i));
      if (!n) {
        return false;
      }
      out.push_back(*n);
    }
    return true;
  }
};

// Rule 9's bank rule: expressions 0 and 1 play in source bank 2, every
// other in source bank 1.
std::uint32_t face_bank(std::uint32_t expression) noexcept {
  return expression < kBankTwoExpressions ? 2U : 1U;
}

// The text or number of a member already checked.
std::string text_of(const JsonValue& value) { return std::string(value.as_string().value_or("")); }
double number_of(const JsonValue& value) { return value.as_number().value_or(0.0); }

bool read_bones(Reader& r, const JsonValue& list, std::span<const std::string> bones) {
  if (!list.is_array()) {
    return r.bad("rig.bones");
  }
  if (list.array_size() != bones.size()) {
    return r.fail(ImportError::BoneOrderInvalid, "rig.bones");
  }
  for (std::size_t b = 0; b < bones.size(); ++b) {
    const JsonValue bone = list.element(b);
    const std::string at = "rig.bones." + std::to_string(b);
    if (!r.keys(bone, at, {"name", "parent"})) {
      return false;
    }
    const std::optional<std::string_view> name = bone.member("name").as_string();
    if (name != std::optional<std::string_view>{bones[b]}) {
      return r.fail(ImportError::BoneOrderInvalid, at + ".name");
    }
    const JsonValue parent = bone.member("parent");
    const std::optional<std::string_view> parent_name = parent.as_string();
    if (!parent.is_null() &&
        (!parent_name ||
         std::find(bones.begin(), bones.begin() + static_cast<std::ptrdiff_t>(b), *parent_name) ==
             bones.begin() + static_cast<std::ptrdiff_t>(b))) {
      return r.fail(ImportError::BoneOrderInvalid, at + ".parent");
    }
  }
  return true;
}

bool read_layers(Reader& r, const JsonValue& layers, ExportedRig& out) {
  if (!r.keys(layers, "rig.layers", {"source", "stack"}) ||
      !r.strings(layers, "rig.layers", {"source"}) || !r.arrays(layers, "rig.layers", {"stack"})) {
    return false;
  }
  const JsonValue stack = layers.member("stack");
  for (std::size_t l = 0; l < stack.array_size(); ++l) {
    const JsonValue layer = stack.element(l);
    const std::string at = "rig.layers.stack." + std::to_string(l);
    if (!r.keys(layer, at, {"name", "kind"}, {"mask", "source_bank", "plays"}) ||
        !r.strings(layer, at, {"name", "kind"})) {
      return false;
    }
    ExportedRigLayer read;
    read.name = text_of(layer.member("name"));
    const std::string kind = text_of(layer.member("kind"));
    const bool override_layer = kind == "override";
    if (kind == "base") {
      read.kind = animation::LayerKind::Base;
    } else if (kind == "additive") {
      read.kind = animation::LayerKind::Additive;
    } else if (override_layer) {
      read.kind = animation::LayerKind::Override;
    } else {
      return r.bad(at + ".kind");
    }
    // An optional field is typed whenever it is present.
    const bool has_mask = layer.member("mask").present();
    const std::optional<std::string_view> mask = layer.member("mask").as_string();
    if (has_mask != mask.has_value() || override_layer != has_mask || (mask && mask->empty())) {
      return r.bad(at + ".mask");
    }
    read.mask = mask ? std::string(*mask) : std::string();
    if (layer.member("plays").present() && !layer.member("plays").as_string()) {
      return r.bad(at + ".plays");
    }
    if (layer.member("source_bank").present()) {
      const std::optional<std::uint64_t> bank = layer.member("source_bank").as_uint();
      if (!bank || *bank < 1U || *bank > kFaceLayerNames.size() ||
          read.name != kFaceLayerNames.at(*bank - 1U)) {
        return r.bad(at + ".source_bank");
      }
      read.face_pool = static_cast<std::uint32_t>(*bank - 1U);
    }
    out.layers.push_back(std::move(read));
  }
  return true;
}

bool read_mask(Reader& r, const JsonValue& masks, std::span<const std::string> bones,
               ExportedRig& out) {
  const JsonValue upper = masks.member("upper");
  if (!r.keys(masks, "rig.masks", {"upper"}) ||
      !r.keys(upper, "rig.masks.upper", {"source", "clips", "clips_sha256", "rule", "bones"}) ||
      !r.strings(upper, "rig.masks.upper", {"source", "clips_sha256", "rule"}) ||
      !r.numbers(upper, "rig.masks.upper", {"clips"}) ||
      !r.string_list(upper.member("bones"), "rig.masks.upper.bones", out.upper_mask)) {
    return false;
  }
  for (const std::string& bone : out.upper_mask) {
    if (std::find(bones.begin(), bones.end(), bone) == bones.end()) {
      return r.fail(ImportError::JointUnmatched, "rig.masks.upper.bones " + bone);
    }
  }
  return true;
}

bool read_controller(Reader& r, const JsonValue& controller, ExportedRig& out) {
  const JsonValue limits = controller.member("pitch_limits");
  const std::string at = "rig.controller.pitch_limits";
  std::vector<double> degrees;
  if (!r.keys(controller, "rig.controller", {"pitch_limits"}) ||
      !r.keys(limits, at,
              {"source", "member", "member_sha256", "node", "node_offset", "payload_offset",
               "degrees", "index", "no_clamp_above_degrees", "owner"}) ||
      !r.strings(limits, at, {"source", "member", "member_sha256", "node", "index", "owner"}) ||
      !r.numbers(limits, at, {"node_offset", "payload_offset", "no_clamp_above_degrees"}) ||
      !r.number_list(limits.member("degrees"), at + ".degrees", 4U, degrees)) {
    return false;
  }
  std::array<float, 4> stored{};
  for (std::size_t k = 0; k < 4U; ++k) {
    stored.at(k) = static_cast<float>(degrees[k]);
  }
  out.pitch_limits_degrees = stored;
  out.no_clamp_above_degrees =
      static_cast<float>(number_of(limits.member("no_clamp_above_degrees")));
  return true;
}

bool read_face(Reader& r, const JsonValue& face, ExportedRig& out) {
  const std::string at = "rig.face";
  if (!r.keys(face, at,
              {"slots", "shape_source", "shape_source_sha256", "pools", "fac_value",
               "runtime_layers", "fac_events", "fac_source", "fac_source_sha256", "tables"}) ||
      !r.strings(
          face, at,
          {"shape_source", "shape_source_sha256", "fac_source", "fac_source_sha256", "tables"}) ||
      !r.arrays(face, at, {"slots", "fac_events"})) {
    return false;
  }
  const JsonValue pools = face.member("pools");
  if (!r.keys(pools, at + ".pools", {"count", "controllers_each", "bank0", "bank1", "bank2"}) ||
      !r.strings(pools, at + ".pools", {"bank0", "bank1", "bank2"})) {
    return false;
  }
  if (pools.member("count").as_uint() != std::optional<std::uint64_t>{3U} ||
      pools.member("controllers_each").as_uint() != std::optional<std::uint64_t>{4U}) {
    return r.bad(at + ".pools.count");
  }
  const JsonValue value = face.member("fac_value");
  const JsonValue layers = face.member("runtime_layers");
  if (!r.keys(value, at + ".fac_value",
              {"field", "expression", "weight_percent", "duration_frames"}) ||
      !r.strings(value, at + ".fac_value",
                 {"field", "expression", "weight_percent", "duration_frames"}) ||
      !r.keys(layers, at + ".runtime_layers", {"face1", "face2", "bank0"}) ||
      !r.strings(layers, at + ".runtime_layers", {"face1", "face2", "bank0"})) {
    return false;
  }
  const JsonValue slots = face.member("slots");
  for (std::size_t s = 0; s < slots.array_size(); ++s) {
    const JsonValue slot = slots.element(s);
    const std::string where = at + ".slots." + std::to_string(s);
    if (!r.keys(slot, where, {"slot", "name", "resolved", "repeating", "clip"}) ||
        !r.strings(slot, where, {"name", "resolved"})) {
      return false;
    }
    if (slot.member("slot").as_uint() != std::optional<std::uint64_t>{s}) {
      return r.bad(where + ".slot");
    }
    if (!slot.member("repeating").as_bool()) {
      return r.bad(where + ".repeating");
    }
    const JsonValue clip = slot.member("clip");
    const std::optional<std::string_view> clip_name = clip.as_string();
    if (!clip.is_null() && (!clip_name || clip_name->empty())) {
      return r.bad(where + ".clip");
    }
    out.face_slots.push_back({static_cast<std::uint32_t>(s),
                              clip_name ? std::string(*clip_name) : std::string(),
                              face_bank(static_cast<std::uint32_t>(s))});
  }
  const JsonValue events = face.member("fac_events");
  for (std::size_t e = 0; e < events.array_size(); ++e) {
    const JsonValue event = events.element(e);
    const std::string where = at + ".fac_events." + std::to_string(e);
    if (!r.keys(event, where,
                {"clip", "time_frames", "end_frames", "value", "expression", "slot_clip",
                 "weight_percent", "duration_frames", "bank"}) ||
        !r.strings(event, where, {"clip"}) ||
        !r.numbers(event, where,
                   {"time_frames", "end_frames", "value", "expression", "weight_percent",
                    "duration_frames"})) {
      return false;
    }
    // Rule 9: the event's bank is the bank rule's for its expression, and
    // its clip is that expression's slot's.
    const std::optional<std::uint64_t> expression = event.member("expression").as_uint();
    if (!expression || *expression >= out.face_slots.size()) {
      return r.bad(where + ".expression");
    }
    const std::optional<std::uint64_t> bank = event.member("bank").as_uint();
    if (bank != std::optional<std::uint64_t>{face_bank(static_cast<std::uint32_t>(*expression))}) {
      return r.bad(where + ".bank");
    }
    const JsonValue slot_clip = event.member("slot_clip");
    const std::string& clip = out.face_slots[*expression].clip;
    if (clip.empty() ? !slot_clip.is_null()
                     : slot_clip.as_string() != std::optional<std::string_view>{clip}) {
      return r.bad(where + ".slot_clip");
    }
  }
  return true;
}

// Each element of the array `list` read by `element`, named by its index.
template <typename Read> bool each(const JsonValue& list, const std::string& at, Read element) {
  for (std::size_t i = 0; i < list.array_size(); ++i) {
    if (!element(list.element(i), at + "." + std::to_string(i))) {
      return false;
    }
  }
  return true;
}

// Rule 1: the secondary motion's authoring tables, read for their keys and
// types at every level; nothing of them is cooked.
bool read_chain_source(Reader& r, const JsonValue& chain) {
  const std::string at = "rig.chain_source";
  if (!r.keys(chain, at,
              {"tables", "nodes", "roots", "capsules", "capsule_units", "field_meanings"}) ||
      !r.strings(chain, at, {"tables", "capsule_units", "field_meanings"}) ||
      !r.arrays(chain, at, {"nodes", "roots", "capsules"})) {
    return false;
  }
  const auto node = [&r](const JsonValue& entry, const std::string& where) {
    if (!r.keys(entry, where,
                {"node", "type", "mask", "a", "b", "c", "d", "e", "f", "k", "bone"}) ||
        !r.integers(entry, where, {"node", "type", "mask", "a", "b", "c", "d", "e", "f"}) ||
        !r.numbers(entry, where, {"k"})) {
      return false;
    }
    const JsonValue bone = entry.member("bone");
    return bone.is_null() || bone.as_string() || r.bad(where + ".bone");
  };
  const auto root = [&r](const JsonValue& entry, const std::string& where) {
    return r.keys(entry, where, {"node", "control_point", "control_point_present"}) &&
           r.integers(entry, where, {"node", "control_point"}) &&
           (entry.member("control_point_present").as_bool().has_value() ||
            r.bad(where + ".control_point_present"));
  };
  const auto capsule = [&r](const JsonValue& entry, const std::string& where) {
    std::vector<double> centre;
    std::vector<double> axis;
    return r.keys(entry, where,
                  {"index", "bone", "center_bone_local", "axis_bone_local", "half_length",
                   "radius"}) &&
           r.integers(entry, where, {"index"}) && r.strings(entry, where, {"bone"}) &&
           r.numbers(entry, where, {"half_length", "radius"}) &&
           r.number_list(entry.member("center_bone_local"), where + ".center_bone_local", 3U,
                         centre) &&
           r.number_list(entry.member("axis_bone_local"), where + ".axis_bone_local", 3U, axis);
  };
  return each(chain.member("nodes"), at + ".nodes", node) &&
         each(chain.member("roots"), at + ".roots", root) &&
         each(chain.member("capsules"), at + ".capsules", capsule);
}

bool read_provenance(Reader& r, const JsonValue& root) {
  const JsonValue checks = root.member("checks");
  std::vector<std::string> poses;
  return read_chain_source(r, root.member("chain_source")) &&
         r.keys(checks, "rig.checks",
                {"poses", "worst_point_mm", "worst_frame_deg", "worst_aim_axis_deg", "note"}) &&
         r.string_list(checks.member("poses"), "rig.checks.poses", poses) &&
         r.strings(checks, "rig.checks", {"note"}) &&
         r.numbers(checks, "rig.checks",
                   {"worst_point_mm", "worst_frame_deg", "worst_aim_axis_deg"});
}

// One sockets entry: the socket's node name, its bone and what it carries.
struct SocketEntry {
  std::string name{};
  std::string bone{};
  std::optional<std::string> aim{};
  std::uint32_t control_point{};
  std::uint32_t point{};
  double weight{};
};

bool read_socket_entries(Reader& r, const JsonValue& sockets, std::span<const std::string> bones,
                         std::vector<SocketEntry>& out) {
  const std::string at = "rig.sockets";
  const JsonValue checks = sockets.member("checks");
  std::vector<std::string> poses;
  if (!r.keys(sockets, at, {"file", "kind", "rule", "entries", "checks"}) ||
      !r.strings(sockets, at, {"file", "kind", "rule"}) || !r.arrays(sockets, at, {"entries"}) ||
      !r.keys(checks, at + ".checks",
              {"poses", "sockets", "worst_socket_mm", "worst_weighted_point_mm", "worst_frame_deg",
               "worst_aim_axis_deg", "aim_axis", "bone_rest_trs_worst", "note"}) ||
      !r.string_list(checks.member("poses"), at + ".checks.poses", poses) ||
      !r.strings(checks, at + ".checks", {"aim_axis", "note"}) ||
      !r.numbers(checks, at + ".checks",
                 {"sockets", "worst_socket_mm", "worst_weighted_point_mm", "worst_frame_deg",
                  "worst_aim_axis_deg", "bone_rest_trs_worst"})) {
    return false;
  }
  const JsonValue entries = sockets.member("entries");
  for (std::size_t e = 0; e < entries.array_size(); ++e) {
    const JsonValue entry = entries.element(e);
    const std::string where = at + ".entries." + std::to_string(e);
    SocketEntry read;
    if (entry.member("aim").present()) {
      if (!r.keys(entry, where, {"name", "bone", "aim", "x_axis"}) ||
          !r.strings(entry, where, {"name", "bone", "aim", "x_axis"})) {
        return false;
      }
      read.aim = text_of(entry.member("aim"));
    } else {
      if (!r.keys(entry, where, {"name", "bone", "control_point", "point", "weight"}) ||
          !r.strings(entry, where, {"name", "bone"})) {
        return false;
      }
      const std::optional<std::uint64_t> cp = entry.member("control_point").as_uint();
      const std::optional<std::uint64_t> point = entry.member("point").as_uint();
      const std::optional<double> weight = entry.member("weight").as_number();
      if (!cp || *cp > animation::kMaxBones || !point || *point > 2U || !weight ||
          !(*weight > 0.0) || !std::isfinite(*weight)) {
        return r.bad(where);
      }
      read.control_point = static_cast<std::uint32_t>(*cp);
      read.point = static_cast<std::uint32_t>(*point);
      read.weight = *weight;
    }
    read.name = text_of(entry.member("name"));
    read.bone = text_of(entry.member("bone"));
    if (std::find(bones.begin(), bones.end(), read.bone) == bones.end()) {
      return r.fail(ImportError::JointUnmatched, where + ".bone " + read.bone);
    }
    for (const SocketEntry& earlier : out) {
      if (earlier.name == read.name) {
        return r.bad(where + ".name");
      }
    }
    out.push_back(std::move(read));
  }
  return true;
}

// Rule 7: the sockets file's nodes, checked; each socket's bind place and
// its node's rotation in its bone's space, by entry.
struct SocketPlace {
  Vec3 place{};
  Quat local_rotation{0.0, 0.0, 0.0, 1.0};
};

bool read_sockets_file(Reader& r, std::span<const std::byte> glb,
                       std::span<const std::string> bones, const JsonValue& rig_bones,
                       const std::vector<SocketEntry>& entries, std::vector<SocketPlace>& out) {
  GltfModel model;
  const parsers::GltfLoad loaded = model.load(glb, false);
  if (loaded != parsers::GltfLoad::Ok) {
    return r.fail(loaded == parsers::GltfLoad::ExternalUri ? ImportError::ExternalUri
                                                           : ImportError::GlbInvalid,
                  "sockets " + model.detail());
  }
  const std::vector<GltfModel::SceneNode> nodes = model.scene_nodes();
  std::map<std::string, std::size_t, std::less<>> by_name;
  std::size_t roots = 0;
  for (std::size_t n = 0; n < nodes.size(); ++n) {
    const GltfModel::SceneNode& node = nodes[n];
    if (node.name.empty() || node.matrix || node.content ||
        node.rest.scale != std::array<float, 3>{1.0F, 1.0F, 1.0F} ||
        !by_name.emplace(node.name, n).second) {
      return r.fail(ImportError::SocketsInvalid, "node " + std::to_string(n) + " " + node.name);
    }
    roots += node.parent ? 0U : 1U;
  }
  if (roots != 1U) {
    return r.fail(ImportError::SocketsInvalid, "roots " + std::to_string(roots));
  }
  const auto parent_name = [&](std::size_t n) -> std::string_view {
    return nodes[n].parent ? std::string_view(nodes[*nodes[n].parent].name) : std::string_view{};
  };
  // Every node is a bone under its rule 2 parent, a socket under its
  // entry's bone, that socket's marker, or the one root above the
  // skeleton's root.
  for (std::size_t n = 0; n < nodes.size(); ++n) {
    const std::string& name = nodes[n].name;
    const auto bone = std::find(bones.begin(), bones.end(), name);
    const auto entry = std::find_if(entries.begin(), entries.end(),
                                    [&](const SocketEntry& e) { return e.name == name; });
    bool placed = false;
    if (bone != bones.end()) {
      const JsonValue parent =
          rig_bones.element(static_cast<std::size_t>(bone - bones.begin())).member("parent");
      const std::optional<std::size_t> up = nodes[n].parent;
      placed = parent.is_null()
                   ? (up.has_value() && !nodes[up.value_or(0U)].parent.has_value())
                   : parent.as_string() == std::optional<std::string_view>{parent_name(n)};
    } else if (entry != entries.end()) {
      placed = parent_name(n) == entry->bone;
    } else if (name.starts_with("Marker_")) {
      placed = parent_name(n) == std::string_view(name).substr(7);
    } else {
      placed = !nodes[n].parent;
    }
    if (!placed) {
      return r.fail(ImportError::SocketsInvalid, "node " + name);
    }
  }
  const auto global = [&](std::size_t n) {
    std::vector<std::size_t> chain;
    for (std::optional<std::size_t> at = n; at; at = nodes[*at].parent) {
      chain.push_back(*at);
    }
    Vec3 place{};
    Quat rotation{0.0, 0.0, 0.0, 1.0};
    for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
      const parsers::NodeTransform& rest = nodes[*it].rest;
      const Vec3 t{rest.translation[0], rest.translation[1], rest.translation[2]};
      const Vec3 moved = rotate(rotation, t);
      place = {place[0] + moved[0], place[1] + moved[1], place[2] + moved[2]};
      rotation = product(rotation,
                         {rest.rotation[0], rest.rotation[1], rest.rotation[2], rest.rotation[3]});
    }
    return place;
  };
  out.clear();
  for (const SocketEntry& entry : entries) {
    const auto found = by_name.find(entry.name);
    if (found == by_name.end()) {
      return r.fail(ImportError::SocketsInvalid, "socket " + entry.name + " missing");
    }
    const parsers::NodeTransform& rest = nodes[found->second].rest;
    out.push_back({global(found->second),
                   {rest.rotation[0], rest.rotation[1], rest.rotation[2], rest.rotation[3]}});
  }
  return true;
}

bool read_aims(Reader& r, const JsonValue& aims, std::span<const std::string> bones,
               const std::vector<SocketEntry>& entries, ExportedRig& out) {
  if (!aims.is_array()) {
    return r.bad("rig.aims");
  }
  for (std::size_t a = 0; a < aims.array_size(); ++a) {
    const JsonValue aim = aims.element(a);
    const std::string at = "rig.aims." + std::to_string(a);
    std::vector<double> axis_bind;
    std::vector<double> axis_bone;
    std::vector<double> axis_local;
    std::vector<std::string> rotated;
    std::vector<std::string> reset;
    std::vector<std::string> dropped;
    if (!r.keys(aim, at,
                {"name", "rotated_bones", "end_bone", "share_per_bone", "end_axis",
                 "end_axis_local_game", "end_axis_model_at_bind", "end_axis_in_end_bone_frame",
                 "blend_seconds", "blend", "decomposition", "reset_each_tick",
                 "unresolved_names_dropped", "source"}) ||
        !r.strings(aim, at, {"name", "end_bone", "end_axis", "blend", "decomposition", "source"}) ||
        !r.number_list(aim.member("end_axis_local_game"), at + ".end_axis_local_game", 3U,
                       axis_local) ||
        !r.numbers(aim, at, {"share_per_bone", "blend_seconds"}) ||
        !r.number_list(aim.member("end_axis_model_at_bind"), at + ".end_axis_model_at_bind", 3U,
                       axis_bind) ||
        !r.number_list(aim.member("end_axis_in_end_bone_frame"), at + ".end_axis_in_end_bone_frame",
                       3U, axis_bone) ||
        !r.string_list(aim.member("rotated_bones"), at + ".rotated_bones", rotated) ||
        !r.string_list(aim.member("reset_each_tick"), at + ".reset_each_tick", reset) ||
        !r.string_list(aim.member("unresolved_names_dropped"), at + ".unresolved_names_dropped",
                       dropped)) {
      return false;
    }
    RigAimData read;
    read.name = text_of(aim.member("name"));
    read.end_bone = text_of(aim.member("end_bone"));
    read.blend_seconds = static_cast<float>(number_of(aim.member("blend_seconds")));
    const double share = number_of(aim.member("share_per_bone"));
    if (rotated.empty() || !(share > 0.0) ||
        std::abs((share * static_cast<double>(rotated.size())) - 1.0) > kShareTolerance ||
        read.blend_seconds < 0.0F) {
      return r.bad(at + ".share_per_bone");
    }
    for (const std::string& bone : rotated) {
      if (std::find(bones.begin(), bones.end(), bone) == bones.end()) {
        std::string where = at;
        where += ".rotated_bones ";
        where += bone;
        return r.fail(ImportError::JointUnmatched, where);
      }
      read.turns.push_back({bone, static_cast<float>(share)});
    }
    const auto socket = std::find_if(entries.begin(), entries.end(), [&](const SocketEntry& e) {
      return e.aim && *e.aim == read.name;
    });
    if (socket == entries.end() || socket->bone != read.end_bone) {
      return r.bad(at + ".end_bone");
    }
    // The aimed axis is the end bone's local axis the rig states, changed
    // into the engine's frame once, by the export's basis.
    const std::array<float, 3> e = engine({axis_local[0], axis_local[1], axis_local[2]});
    const double length =
        std::sqrt((static_cast<double>(e[0]) * e[0]) + (static_cast<double>(e[1]) * e[1]) +
                  (static_cast<double>(e[2]) * e[2]));
    if (!(length > 0.0) || !std::isfinite(length)) {
      return r.bad(at + " axis");
    }
    for (std::size_t c = 0; c < 3U; ++c) {
      read.axis.at(c) = static_cast<float>(e.at(c) / length);
    }
    read.clamp_radians = 0.0F;
    out.aims.push_back(std::move(read));
  }
  return true;
}

bool read_control_points(Reader& r, const JsonValue& block, std::span<const std::string> bones,
                         const std::vector<SocketEntry>& entries,
                         const std::vector<SocketPlace>& places, ExportedRig& out) {
  const std::string at = "rig.control_points";
  if (!r.keys(block, at, {"record", "count", "points"}) || !r.strings(block, at, {"record"}) ||
      !r.arrays(block, at, {"points"})) {
    return false;
  }
  const JsonValue points = block.member("points");
  if (block.member("count").as_uint() != std::optional<std::uint64_t>{points.array_size()}) {
    return r.bad(at + ".count");
  }
  out.control_points.assign(points.array_size(), ControlPointAssetData{});
  for (std::size_t i = 0; i < points.array_size(); ++i) {
    const JsonValue cp = points.element(i);
    const std::string where = at + ".points." + std::to_string(i);
    if (cp.is_null()) {
      continue;
    }
    std::vector<std::string> names;
    if (!r.keys(cp, where, {"index", "points", "bones", "weights"}) ||
        !r.string_list(cp.member("bones"), where + ".bones", names)) {
      return false;
    }
    std::vector<double> weights;
    if (cp.member("index").as_uint() != std::optional<std::uint64_t>{i} || names.empty() ||
        names.size() > animation::kMaxControlPointInfluences ||
        !r.number_list(cp.member("weights"), where + ".weights", names.size(), weights)) {
      return r.fail(ImportError::ControlPointInvalid, where);
    }
    const JsonValue stated = cp.member("points");
    for (std::size_t k = 0; k < 3U; ++k) {
      std::vector<double> xyz;
      if (stated.array_size() != 3U ||
          !r.number_list(stated.element(k), where + ".points." + std::to_string(k), 3U, xyz)) {
        return r.bad(where + ".points");
      }
    }
    ControlPointAssetData read;
    read.present = true;
    for (std::size_t b = 0; b < names.size(); ++b) {
      const auto bone = std::find(bones.begin(), bones.end(), names[b]);
      if (bone == bones.end() || !(weights[b] > 0.0)) {
        return r.fail(ImportError::ControlPointInvalid, where + ".bones " + names[b]);
      }
      read.bones.push_back(static_cast<std::uint32_t>(bone - bones.begin()));
      read.weights.push_back(static_cast<float>(weights[b]));
    }
    for (std::uint32_t k = 0; k < 3U; ++k) {
      Vec3 sum{};
      double total = 0.0;
      std::vector<std::string> socket_bones;
      for (std::size_t e = 0; e < entries.size(); ++e) {
        const SocketEntry& entry = entries[e];
        if (entry.aim || entry.control_point != i || entry.point != k) {
          continue;
        }
        const auto b = std::find(names.begin(), names.end(), entry.bone);
        if (b == names.end() || static_cast<float>(entry.weight) !=
                                    read.weights[static_cast<std::size_t>(b - names.begin())]) {
          return r.fail(ImportError::ControlPointInvalid, where + " socket " + entry.name);
        }
        socket_bones.push_back(entry.bone);
        for (std::size_t c = 0; c < 3U; ++c) {
          sum.at(c) += entry.weight * places[e].place.at(c);
        }
        total += entry.weight;
      }
      std::sort(socket_bones.begin(), socket_bones.end());
      std::vector<std::string> sorted = names;
      std::sort(sorted.begin(), sorted.end());
      if (socket_bones != sorted || !(total > 0.0)) {
        return r.fail(ImportError::ControlPointInvalid,
                      where + " point " + std::to_string(k) + " sockets");
      }
      const std::array<float, 3> p = engine({sum[0] / total, sum[1] / total, sum[2] / total});
      std::copy(p.begin(), p.end(), read.points.begin() + static_cast<std::ptrdiff_t>(k * 3U));
    }
    out.control_points[i] = std::move(read);
  }
  // A socket entry naming no control point the file holds is read by no
  // rule above.
  for (const SocketEntry& entry : entries) {
    if (!entry.aim && (entry.control_point >= out.control_points.size() ||
                       !out.control_points[entry.control_point].present)) {
      return r.fail(ImportError::ControlPointInvalid, "socket " + entry.name);
    }
  }
  return true;
}

} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
ExportedRig import_rig(std::span<const std::byte> rig_json, std::span<const std::byte> sockets_glb,
                       std::span<const std::string> bones) {
  ExportedRig out;
  Reader r;
  const auto fail = [&]() {
    ExportedRig failed;
    failed.failure = r.failure;
    return failed;
  };
  const parsers::JsonDocument document(rig_json);
  if (!document.ok()) {
    r.bad("rig");
    return fail();
  }
  const JsonValue root = document.root();
  const bool full = root.member("control_points").present();
  const std::initializer_list<std::string_view> base{
      "schema", "asset", "units", "basis", "source", "bones", "layers", "secondary", "absent"};
  const std::initializer_list<std::string_view> rich{
      "schema",         "asset",     "units",  "basis",   "source",      "bones",
      "layers",         "secondary", "absent", "masks",   "aims",        "controller",
      "control_points", "face",      "checks", "sockets", "chain_source"};
  if (!r.keys(root, "rig", full ? rich : base) ||
      !r.strings(root, "rig", {"asset", "basis", "source"}) || !r.arrays(root, "rig", {"absent"})) {
    return fail();
  }
  if (root.member("schema").as_uint() != std::optional<std::uint64_t>{1U}) {
    r.bad("rig.schema");
    return fail();
  }
  if (root.member("units").as_string() != std::optional<std::string_view>{"metres"}) {
    r.bad("rig.units");
    return fail();
  }
  const JsonValue secondary = root.member("secondary");
  if (!r.keys(secondary, "rig.secondary", {"status"}) ||
      !r.strings(secondary, "rig.secondary", {"status"}) ||
      !read_bones(r, root.member("bones"), bones) || !read_layers(r, root.member("layers"), out)) {
    return fail();
  }
  if (!full) {
    return out;
  }
  std::vector<SocketEntry> entries;
  std::vector<SocketPlace> places;
  if (!read_provenance(r, root) || !read_mask(r, root.member("masks"), bones, out) ||
      !read_controller(r, root.member("controller"), out) ||
      !read_face(r, root.member("face"), out) ||
      !read_socket_entries(r, root.member("sockets"), bones, entries) ||
      !read_sockets_file(r, sockets_glb, bones, root.member("bones"), entries, places) ||
      !read_aims(r, root.member("aims"), bones, entries, out) ||
      !read_control_points(r, root.member("control_points"), bones, entries, places, out)) {
    return fail();
  }
  return out;
}

RigCookFailure cook_exported_rig(const RigDescription& authored, const ExportedRig& exported,
                                 RigData& out) {
  out = {};
  RigCookFailure failure;
  if (authored.layers.size() != exported.layers.size()) {
    failure.error = RigCookError::LayersDiffer;
    return failure;
  }
  for (std::size_t l = 0; l < authored.layers.size(); ++l) {
    const RigTextLayer& a = authored.layers[l];
    const ExportedRigLayer& e = exported.layers[l];
    if (a.name != e.name || a.kind != e.kind || a.mask != e.mask) {
      failure.error = RigCookError::LayersDiffer;
      failure.line = a.line;
      return failure;
    }
  }
  // The aims are the description's; the exported aims must name the same
  // bones, shares and blend, and carry the aimed axis.
  if (authored.aims.size() != exported.aims.size()) {
    failure.error = RigCookError::AimsDiffer;
    return failure;
  }
  for (std::size_t a = 0; a < authored.aims.size(); ++a) {
    const RigTextAim& mine = authored.aims[a];
    const RigAimData& theirs = exported.aims[a];
    bool same = mine.name == theirs.name && mine.end_bone == theirs.end_bone &&
                mine.turns.size() == theirs.turns.size() &&
                std::abs(mine.blend_seconds - theirs.blend_seconds) <= kShareTolerance;
    for (std::size_t t = 0; same && t < mine.turns.size(); ++t) {
      same = mine.turns[t].bone == theirs.turns[t].bone &&
             std::abs(mine.turns[t].share - theirs.turns[t].share) <= kShareTolerance;
    }
    if (!same) {
      failure.error = RigCookError::AimsDiffer;
      failure.line = mine.line;
      return failure;
    }
  }
  RigDescription playback;
  playback.characters = authored.characters;
  playback.layers = authored.layers;
  playback.groups = authored.groups;
  playback.aims = authored.aims;
  if (exported.upper_mask.empty()) {
    playback.masks = authored.masks;
  } else {
    RigTextMask upper;
    upper.name = "upper";
    for (const std::string& bone : exported.upper_mask) {
      upper.entries.push_back({false, bone, 1.0F, 0});
    }
    playback.masks.push_back(std::move(upper));
  }
  RigData data;
  failure = cook_rig(playback, data);
  if (!failure.ok()) {
    return failure;
  }
  // The aimed axis is the exported rig's, changed into the engine's frame
  // once as it was read; the description's axis is not a second source.
  for (std::size_t a = 0; a < data.aims.size(); ++a) {
    data.aims[a].axis = exported.aims[a].axis;
  }
  for (const ExportedFaceSlot& slot : exported.face_slots) {
    RigFaceSlotData cooked;
    if (!slot.clip.empty()) {
      const std::string_view layer_name = kFaceLayerNames.at(slot.bank - 1U);
      const auto layer = std::find_if(data.layers.begin(), data.layers.end(),
                                      [&](const RigLayerData& l) { return l.name == layer_name; });
      if (layer == data.layers.end()) {
        failure.error = RigCookError::LayersDiffer;
        return failure;
      }
      cooked.clip = slot.clip;
      cooked.layer = static_cast<std::uint32_t>(layer - data.layers.begin());
    }
    data.face_slots.push_back(std::move(cooked));
  }
  data.pitch_limits_degrees = exported.pitch_limits_degrees;
  data.pitch_no_clamp_degrees = exported.no_clamp_above_degrees;
  EncodeFailure encode{};
  if (encode_rig_asset(data, encode).empty()) {
    failure.error = RigCookError::EncodeFailed;
    failure.encode = encode;
    return failure;
  }
  out = std::move(data);
  return failure;
}

} // namespace bw::content_converter

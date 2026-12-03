// A costume's exported secondary motion rig read into the secondary
// payload, and the payload's encoder (secondary_import.hpp).
#include "bw/content_converter/secondary_import.hpp"

#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/character_import.hpp"
#include "bw/content_converter/source_bases.hpp"
#include "bw/math/frame/basis.hpp"
#include "bw/math/rotation/quaternion.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/physics/secondary_asset.hpp"

#include "character_import_parsers.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace bw::content_converter {
namespace {

using parsers::JsonDocument;
using parsers::JsonValue;

constexpr std::string_view kRoot = "secondary";
// The texts of the formulas this import translates (contract 1).
constexpr std::string_view kExposureText =
    "per dynamic body: wind_exposure_scale_m * (1 - |wind_dir . segment_dir|)";
constexpr std::string_view kMappingText =
    "g = max(0, gain * (0.5 (n1 + 1) strength)^2) (strength: content value); wind velocity per "
    "reference step = g * dir * exposure; acceleration = velocity_to_acceleration_s1 * that, "
    "applied mass-normalised; noise f = 0.5 n2 + 0.5";
constexpr std::string_view kCarryScaleText = "0.7 * f + 0.5";
constexpr std::string_view kBasisPrefix =
    "export basis: the game's model frame with x negated, +Y up, metres";
// The carry scale's slope and offset, as its text states them, and its
// value at the noise's mean (f = 0.5, the octave sum of sines averaging 0),
// which both of the rig's motion scales are made from (contract 8): the
// acceleration scale A = q i and the velocity scale V = d A.
constexpr float kCarrySlope = 0.7F;
constexpr float kCarryOffset = 0.5F;
constexpr float kCarryMeanScale = (kCarrySlope * 0.5F) + kCarryOffset;
constexpr double kDegrees = std::numbers::pi / 180.0;

// Contract 7's seed: the 32-bit FNV-1a hash of the asset word.
std::uint32_t wind_seed_of(std::string_view asset) noexcept {
  std::uint32_t hash = 2166136261U;
  for (const char c : asset) {
    hash = (hash ^ static_cast<std::uint8_t>(c)) * 16777619U;
  }
  return hash;
}

struct Reader {
  ImportFailure failure{};

  bool bad(const std::string& where) {
    if (failure.ok()) {
      failure = ImportFailure{ImportError::JsonInvalid, where};
    }
    return false;
  }
  // Exactly the keys `names`.
  bool keys(const JsonValue& value, const std::string& where,
            std::initializer_list<std::string_view> names) {
    if (!value.is_object()) {
      return bad(where);
    }
    std::string unknown;
    value.for_each_member([&](std::string_view key, const JsonValue& /*member*/) {
      if (unknown.empty() && std::find(names.begin(), names.end(), key) == names.end()) {
        unknown = std::string(key);
      }
    });
    if (!unknown.empty()) {
      return bad(where + "." + unknown);
    }
    for (const std::string_view key : names) {
      if (!value.member(key).present()) {
        return bad(where + "." + std::string(key));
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
  double num(const JsonValue& parent, std::string_view key, const std::string& where) {
    return number(parent.member(key), where + "." + std::string(key)).value_or(0.0);
  }
  std::optional<std::int64_t> integer(const JsonValue& parent, std::string_view key,
                                      const std::string& where) {
    const std::optional<std::int64_t> n = parent.member(key).as_int();
    if (!n) {
      bad(where + "." + std::string(key));
    }
    return n;
  }
  std::string text(const JsonValue& parent, std::string_view key, const std::string& where) {
    const std::optional<std::string_view> t = parent.member(key).as_string();
    if (!t) {
      bad(where + "." + std::string(key));
      return {};
    }
    return std::string(*t);
  }
  bool text_is(const JsonValue& parent, std::string_view key, const std::string& where,
               std::string_view expected) {
    const std::optional<std::string_view> t = parent.member(key).as_string();
    return (t && *t == expected) || bad(where + "." + std::string(key));
  }
  bool strings_only(const JsonValue& value, const std::string& where) {
    bool ok = value.is_object();
    value.for_each_member([&](std::string_view key, const JsonValue& member) {
      if (ok && !member.as_string()) {
        ok = bad(where + "." + std::string(key));
      }
    });
    return ok || bad(where);
  }
  template <std::size_t N>
  std::array<double, N> vec(const JsonValue& value, const std::string& where) {
    std::array<double, N> out{};
    if (!value.is_array() || value.array_size() != N) {
      bad(where);
      return out;
    }
    for (std::size_t i = 0; i < N; ++i) {
      out.at(i) = number(value.element(i), where + "." + std::to_string(i)).value_or(0.0);
    }
    return out;
  }
};

using D3 = std::array<double, 3>;
using D4 = std::array<double, 4>;

std::array<float, 3> engine_point(const D3& v) {
  const math::Vector3f e = math::to_engine_point(
      kExportBasis,
      math::Vector3f{static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])});
  return {e.x, e.y, e.z};
}

std::array<float, 3> engine_axes(const D3& v) {
  const math::Vector3f e = math::to_engine_scale(
      kExportBasis,
      math::Vector3f{static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2])});
  return {e.x, e.y, e.z};
}

D4 normalised(const D4& q) {
  const double n = std::sqrt((q[0] * q[0]) + (q[1] * q[1]) + (q[2] * q[2]) + (q[3] * q[3]));
  return {q[0] / n, q[1] / n, q[2] / n, q[3] / n};
}

D4 product(const D4& a, const D4& b) {
  return {(a[3] * b[0]) + (a[0] * b[3]) + (a[1] * b[2]) - (a[2] * b[1]),
          (a[3] * b[1]) - (a[0] * b[2]) + (a[1] * b[3]) + (a[2] * b[0]),
          (a[3] * b[2]) + (a[0] * b[1]) - (a[1] * b[0]) + (a[2] * b[3]),
          (a[3] * b[3]) - (a[0] * b[0]) - (a[1] * b[1]) - (a[2] * b[2])};
}

D3 rotate(const D4& q, const D3& v) {
  const D4 p = product(product(q, D4{v[0], v[1], v[2], 0.0}), D4{-q[0], -q[1], -q[2], q[3]});
  return {p[0], p[1], p[2]};
}

// A rotation stated in the export's frame, in the engine's.
D4 engine_rotation(const D4& q) {
  const D4 u = normalised(q);
  const math::Vector3d axis = math::to_engine_axial(kExportBasis, math::Vector3d{u[0], u[1], u[2]});
  return {axis.x, axis.y, axis.z, u[3]};
}

std::array<float, 4> as_float(const D4& q) {
  return {static_cast<float>(q[0]), static_cast<float>(q[1]), static_cast<float>(q[2]),
          static_cast<float>(q[3])};
}

// Contract 2: the export frame's axes x, y, z land on the engine's local
// y, z and -x under the reflection; the turn q * C, C taking the engine's
// local x, y, z to y, z, x, puts the twist axis back on local x and the
// swing axes on y and z (the second reversed).
// C's matrix has columns (0,1,0), (0,0,1), (1,0,0): a turn of 120 degrees
// about (1,1,1), quaternion (1/2, 1/2, 1/2, 1/2).
D4 joint_rotation(const D4& q) { return product(engine_rotation(q), D4{0.5, 0.5, 0.5, 0.5}); }

physics::SecondaryFrameRecord frame(Reader& r, const JsonValue& value, const std::string& where) {
  physics::SecondaryFrameRecord out{};
  if (!r.keys(value, where, {"position", "rotation_xyzw"})) {
    return out;
  }
  out.position = engine_point(r.vec<3>(value.member("position"), where + ".position"));
  const D4 q = r.vec<4>(value.member("rotation_xyzw"), where + ".rotation_xyzw");
  if (r.failure.ok() &&
      std::abs(std::sqrt((q[0] * q[0]) + (q[1] * q[1]) + (q[2] * q[2]) + (q[3] * q[3])) - 1.0) >
          1.0e-4) {
    r.bad(where + ".rotation_xyzw");
    return out;
  }
  if (r.failure.ok()) {
    out.rotation = as_float(engine_rotation(q));
  }
  return out;
}

physics::SecondaryFrameRecord joint_frame(Reader& r, const JsonValue& value,
                                          const std::string& where) {
  physics::SecondaryFrameRecord out = frame(r, value, where);
  if (r.failure.ok()) {
    out.rotation =
        as_float(joint_rotation(r.vec<4>(value.member("rotation_xyzw"), where + ".rotation_xyzw")));
  }
  return out;
}

struct Names {
  std::map<std::string, std::uint32_t, std::less<>> bones{};
  std::map<std::string, std::uint32_t, std::less<>> bodies{};
  std::map<std::string, std::uint32_t, std::less<>> colliders{};
};

bool read_header(Reader& r, const JsonValue& root, std::string_view asset) {
  const std::string w(kRoot);
  if (!r.keys(root, w, {"schema",    "version",   "asset",       "units",   "basis",
                        "source",    "notes",     "counts",      "nodes",   "output_bones",
                        "bodies",    "colliders", "attachments", "omitted", "dropped_attachments",
                        "collision", "gravity",   "wind",        "carry",   "damping",
                        "solver",    "reset"}) ||
      !r.text_is(root, "schema", w, "bw.secondary") || !r.text_is(root, "asset", w, asset)) {
    return false;
  }
  if (r.integer(root, "version", w).value_or(0) != 1) {
    return r.bad(w + ".version");
  }
  const JsonValue units = root.member("units");
  if (!r.keys(units, w + ".units", {"length", "mass", "time", "angle"}) ||
      !r.text_is(units, "length", w + ".units", "m") ||
      !r.text_is(units, "mass", w + ".units", "kg") ||
      !r.text_is(units, "time", w + ".units", "s") ||
      !r.text_is(units, "angle", w + ".units", "deg")) {
    return false;
  }
  const std::string basis = r.text(root, "basis", w);
  if (!r.failure.ok() || !basis.starts_with(kBasisPrefix)) {
    return r.bad(w + ".basis");
  }
  return r.keys(root.member("source"), w + ".source",
                {"unreal_physics_asset", "preview_mesh", "preview_skeleton", "tables", "graph"}) &&
         r.strings_only(root.member("source"), w + ".source") &&
         r.keys(
             root.member("notes"), w + ".notes",
             {"bodies", "min_bone_size", "min_prim_size", "vertex_assignment", "rest_response"}) &&
         r.strings_only(root.member("notes"), w + ".notes");
}

// The nodes: schema only; the bodies carry what the payload needs.
bool read_nodes(Reader& r, const JsonValue& nodes, const Names& names) {
  const std::string w = std::string(kRoot) + ".nodes";
  if (!nodes.is_array()) {
    return r.bad(w);
  }
  for (std::size_t i = 0; i < nodes.array_size(); ++i) {
    const JsonValue n = nodes.element(i);
    const std::string at = w + "." + std::to_string(i);
    if (!r.keys(n, at,
                {"node", "name", "map", "render_bone", "root", "control_point", "bodied",
                 "node_frame"})) {
      return false;
    }
    if (r.integer(n, "node", at).value_or(-1) != static_cast<std::int64_t>(i) ||
        !n.member("root").as_bool() || !n.member("bodied").as_bool()) {
      return r.bad(at);
    }
    const std::string map = r.text(n, "map", at);
    const std::optional<std::string_view> bone = n.member("render_bone").as_string();
    if (map == "render_bone") {
      if (!bone || !names.bones.contains(*bone)) {
        return r.bad(at + ".render_bone");
      }
    } else if (map != "helper" || !n.member("render_bone").is_null()) {
      return r.bad(at + ".map");
    }
    if (!n.member("control_point").is_null() && !n.member("control_point").as_int()) {
      return r.bad(at + ".control_point");
    }
    static_cast<void>(r.text(n, "name", at));
    static_cast<void>(frame(r, n.member("node_frame"), at + ".node_frame"));
  }
  return r.failure.ok();
}

// The body's own mask, kept as given, and the colliders its contact sphere
// meets: those of its contact mask (its upstream node's), named in full.
// A root has neither.
bool read_collision_entry(Reader& r, const JsonValue& c, const std::string& at, const Names& names,
                          bool root, physics::SecondaryBodyRecord& out) {
  if (!r.keys(c, at, {"mask", "contact_mask", "contact_mask_source_node", "colliders"})) {
    return false;
  }
  const auto mask_of = [&](std::string_view key) -> std::optional<std::uint32_t> {
    const std::optional<std::int64_t> mask = r.integer(c, key, at);
    if (!mask || *mask < 0 || *mask > 0xFFFFFFFF) {
      r.bad(at + "." + std::string(key));
      return std::nullopt;
    }
    return static_cast<std::uint32_t>(*mask);
  };
  const std::optional<std::uint32_t> mask = mask_of("mask");
  if (!mask) {
    return false;
  }
  out.collision_mask = *mask;
  const JsonValue list = c.member("colliders");
  if (!list.is_array()) {
    return r.bad(at + ".colliders");
  }
  for (std::size_t k = 0; k < list.array_size(); ++k) {
    const std::optional<std::string_view> name = list.element(k).as_string();
    const auto found = name ? names.colliders.find(*name) : names.colliders.end();
    if (found == names.colliders.end() || (out.collider_bits & (1U << found->second)) != 0U) {
      return r.bad(at + ".colliders." + std::to_string(k));
    }
    out.collider_bits |= 1U << found->second;
  }
  if (root) {
    return (c.member("contact_mask").is_null() && c.member("contact_mask_source_node").is_null() &&
            out.collider_bits == 0U) ||
           r.bad(at + ".contact_mask");
  }
  const std::optional<std::uint32_t> contact = mask_of("contact_mask");
  const std::optional<std::int64_t> source = r.integer(c, "contact_mask_source_node", at);
  if (!contact || !source || *source < 0) {
    return r.bad(at + ".contact_mask_source_node");
  }
  const auto count = static_cast<std::uint32_t>(names.colliders.size());
  const std::uint32_t known = count >= 32U ? 0xFFFFFFFFU : ((1U << count) - 1U);
  return (*contact & known) == out.collider_bits || r.bad(at + ".colliders");
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool read_dynamic(Reader& r, const JsonValue& b, const std::string& at, const Names& names,
                  std::uint32_t index, physics::SecondaryBodyRecord& out, double& longitudinal) {
  // The mass primitive: the fitted capsule, which gives mass, centre of
  // mass and inertia and never collides.
  const std::string name = r.text(b, "name", at);
  const JsonValue shape = b.member("mass_shape");
  const std::string sw = at + ".mass_shape";
  if (!r.keys(shape, sw,
              {"type", "name", "role", "contributes_mass", "collision", "centre_in_body",
               "axis_in_body", "half_height_m", "radius_m", "fitted_by", "at_unreal_min_prim_size",
               "assigned_vertices"}) ||
      !r.text_is(shape, "type", sw, "capsule") || !r.text_is(shape, "name", sw, "mass_" + name) ||
      !r.text_is(shape, "role", sw, "mass") || !r.text_is(shape, "collision", sw, "none") ||
      shape.member("contributes_mass").as_bool() != std::optional<bool>(true) ||
      r.text(shape, "fitted_by", sw).empty() ||
      !shape.member("at_unreal_min_prim_size").as_bool() ||
      !shape.member("assigned_vertices").as_int()) {
    return r.bad(sw);
  }
  // The contact primitive: one sphere at the node's link point, no mass.
  const JsonValue contacts = b.member("contact_shapes");
  const std::string cw = at + ".contact_shapes";
  if (!contacts.is_array() || contacts.array_size() != 1U) {
    return r.bad(cw);
  }
  const JsonValue contact = contacts.element(0);
  const std::string kw = cw + ".0";
  if (!r.keys(contact, kw,
              {"type", "name", "role", "centre_in_body", "radius_m", "contributes_mass",
               "collision", "link_point"}) ||
      !r.text_is(contact, "type", kw, "sphere") ||
      !r.text_is(contact, "name", kw, "contact_" + name) ||
      !r.text_is(contact, "role", kw, "contact") ||
      !r.text_is(contact, "collision", kw, "query and physics") ||
      contact.member("contributes_mass").as_bool() != std::optional<bool>(false) ||
      r.text(contact, "link_point", kw).empty()) {
    return r.bad(kw);
  }
  out.contact_centre =
      engine_point(r.vec<3>(contact.member("centre_in_body"), kw + ".centre_in_body"));
  out.contact_radius = static_cast<float>(r.num(contact, "radius_m", kw));
  out.capsule_centre =
      engine_point(r.vec<3>(shape.member("centre_in_body"), sw + ".centre_in_body"));
  out.capsule_axis = engine_point(r.vec<3>(shape.member("axis_in_body"), sw + ".axis_in_body"));
  out.half_height = static_cast<float>(r.num(shape, "half_height_m", sw));
  out.radius = static_cast<float>(r.num(shape, "radius_m", sw));
  out.mass = static_cast<float>(r.num(b, "mass_kg", at));
  static_cast<void>(r.num(b, "density_kg_m3", at));
  static_cast<void>(r.num(b, "volume_m3", at));
  const JsonValue inertia = b.member("inertia");
  const std::string iw = at + ".inertia";
  if (!r.keys(inertia, iw, {"about", "diagonal_kg_m2", "capsule_frame_in_body"}) ||
      r.text(inertia, "about", iw).empty()) {
    return r.bad(iw);
  }
  out.inertia = engine_axes(r.vec<3>(inertia.member("diagonal_kg_m2"), iw + ".diagonal_kg_m2"));
  out.inertia_rotation = as_float(engine_rotation(
      r.vec<4>(inertia.member("capsule_frame_in_body"), iw + ".capsule_frame_in_body")));
  const JsonValue joint = b.member("joint");
  const std::string jw = at + ".joint";
  if (!r.keys(joint, jw,
              {"parent", "parent_node", "bridged_over", "frame_in_parent", "frame_in_child",
               "frame_axes", "rest_length_m", "swing1_limit_deg", "swing2_limit_deg",
               "swing_motion", "twist_motion", "linear_motion", "motor_damping",
               "drives_enabled"}) ||
      !r.text_is(joint, "swing_motion", jw, "limited") ||
      !r.text_is(joint, "twist_motion", jw, "locked") ||
      !r.text_is(joint, "linear_motion", jw, "locked") ||
      !r.text_is(joint, "frame_axes", jw,
                 "x twist (rest segment direction at bind), y swing1 axis, z swing2 axis") ||
      joint.member("drives_enabled").as_bool() != std::optional<bool>(false) ||
      r.num(joint, "motor_damping", jw) != 0.0 || !joint.member("bridged_over").is_array()) {
    return r.bad(jw);
  }
  const std::string parent = r.text(joint, "parent", jw);
  const auto found = names.bodies.find(parent);
  if (found == names.bodies.end() || found->second >= index) {
    return r.bad(jw + ".parent");
  }
  static_cast<void>(r.integer(joint, "parent_node", jw));
  out.parent = static_cast<std::int32_t>(found->second);
  out.frame_in_parent = joint_frame(r, joint.member("frame_in_parent"), jw + ".frame_in_parent");
  out.frame_in_child = joint_frame(r, joint.member("frame_in_child"), jw + ".frame_in_child");
  out.swing_limits = {static_cast<float>(r.num(joint, "swing1_limit_deg", jw) * kDegrees),
                      static_cast<float>(r.num(joint, "swing2_limit_deg", jw) * kDegrees)};
  static_cast<void>(r.num(joint, "rest_length_m", jw));
  const JsonValue response = b.member("response");
  const std::string rw = at + ".response";
  if (!r.keys(response, rw,
              {"rest_positional_stiffness_s2", "cumulative_reach_m", "lever_arm_m",
               "inertia_about_pivot_kg_m2", "rest_angular_stiffness_s2", "rest_angular_expression",
               "linear_damping_s1", "angular_damping_s1", "longitudinal_bias_m_s2",
               "segment_length_m", "wind_exposure_scale_m"}) ||
      r.text(response, "rest_angular_expression", rw).empty()) {
    return r.bad(rw);
  }
  out.rest_stiffness = {0.0F, 0.0F};
  const JsonValue angular = response.member("rest_angular_stiffness_s2");
  if (!angular.is_array() || angular.array_size() != 2U) {
    return r.bad(rw + ".rest_angular_stiffness_s2");
  }
  for (std::size_t k = 0; k < 2U; ++k) {
    out.rest_stiffness.at(k) = static_cast<float>(
        r.number(angular.element(k), rw + ".rest_angular_stiffness_s2." + std::to_string(k))
            .value_or(0.0));
  }
  const JsonValue pivot = response.member("inertia_about_pivot_kg_m2");
  if (!pivot.is_array() || pivot.array_size() != 2U) {
    return r.bad(rw + ".inertia_about_pivot_kg_m2");
  }
  static_cast<void>(r.num(response, "rest_positional_stiffness_s2", rw));
  static_cast<void>(r.num(response, "cumulative_reach_m", rw));
  static_cast<void>(r.num(response, "lever_arm_m", rw));
  static_cast<void>(r.num(response, "linear_damping_s1", rw));
  static_cast<void>(r.num(response, "angular_damping_s1", rw));
  // The longitudinal bias's magnitude, m s^-2; read_bodies states it in the
  // body's frame (contract 9).
  longitudinal = r.num(response, "longitudinal_bias_m_s2", rw);
  out.segment_length = static_cast<float>(r.num(response, "segment_length_m", rw));
  // The exposure scale, metres, until read_forces turns it into the wind
  // scale (contract 7); every dynamic body takes the wind.
  out.wind_scale = static_cast<float>(r.num(response, "wind_exposure_scale_m", rw));
  out.flags |= physics::kSecondaryWindEnabled;
  out.kind = static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic);
  out.control_point = physics::kNoControlPoint;
  return r.failure.ok();
}

// Contract 9: the longitudinal bias as the body's applied acceleration, its
// magnitude along the unit segment from its parent's origin to its own at
// bind, in the body's bind frame. Each joint sits at its parent's origin, so
// the segment is fixed in the body's frame and the body carries the push's
// direction as it swings.
// Source: research/animation/reads/original-exe-chains.md, 2026, lines 360 and 374-377 (the
// per-link bias along the segment over its length, times the link's coefficient)
// Source: pipeline review codex/p45-probe-addendum.md, 2026, "Longitudinal bias" (30 k as a
// per-body applied force along the measured segment, the two magnitudes kept)
// Omitted: the original's update of the bias from the moving segment each step, the order of that
// update against its solve, and its zero first value; the push here is the constant adapter the
// review admitted, and it follows the segment through the body's own rotation instead.
bool longitudinal_acceleration(Reader& r, const std::vector<SecondaryBodyData>& bodies,
                               const std::string& at, double magnitude,
                               physics::SecondaryBodyRecord& out) {
  const physics::SecondaryFrameRecord& own = out.bind;
  const physics::SecondaryFrameRecord& parent =
      bodies[static_cast<std::size_t>(out.parent)].record.bind;
  D3 segment{};
  for (std::size_t k = 0; k < 3U; ++k) {
    segment.at(k) =
        static_cast<double>(own.position.at(k)) - static_cast<double>(parent.position.at(k));
  }
  const double length =
      std::sqrt((segment[0] * segment[0]) + (segment[1] * segment[1]) + (segment[2] * segment[2]));
  out.applied_acceleration_frame = static_cast<std::uint32_t>(physics::SecondaryForceFrame::Body);
  out.applied_acceleration = {0.0F, 0.0F, 0.0F};
  if (magnitude == 0.0) {
    return true;
  }
  if (!(length > 0.0)) {
    return r.bad(at + ".response.longitudinal_bias_m_s2");
  }
  const D4 q = normalised(D4{own.rotation[0], own.rotation[1], own.rotation[2], own.rotation[3]});
  const double scale = magnitude / length;
  const D3 local = rotate(D4{-q[0], -q[1], -q[2], q[3]},
                          D3{segment[0] * scale, segment[1] * scale, segment[2] * scale});
  out.applied_acceleration = {static_cast<float>(local[0]), static_cast<float>(local[1]),
                              static_cast<float>(local[2])};
  return true;
}

// The colliders: each bone of the skeleton, its index its place.
bool read_colliders(Reader& r, const JsonValue& list, Names& names, SecondaryAssetData& data) {
  const std::string w = std::string(kRoot) + ".colliders";
  if (!list.is_array() || list.array_size() > physics::kMaxSecondaryColliders) {
    return r.bad(w);
  }
  for (std::size_t i = 0; i < list.array_size(); ++i) {
    const JsonValue c = list.element(i);
    const std::string at = w + "." + std::to_string(i);
    if (!r.keys(c, at,
                {"index", "bone", "motion", "body_frame", "centre_in_body", "axis_in_body",
                 "half_length_m", "segment_length_m", "radius_m", "source_radius_m", "contact_name",
                 "radius_rule"}) ||
        !r.text_is(c, "motion", at, "kinematic") || r.text(c, "radius_rule", at).empty() ||
        r.integer(c, "index", at).value_or(-1) != static_cast<std::int64_t>(i)) {
      return r.bad(at);
    }
    SecondaryColliderData collider;
    collider.name = r.text(c, "bone", at);
    if (!names.bones.contains(collider.name) || names.colliders.contains(collider.name)) {
      return r.bad(at + ".bone");
    }
    if (!r.text_is(c, "contact_name", at, "contact_" + collider.name)) {
      return false;
    }
    collider.record.source_radius = static_cast<float>(r.num(c, "source_radius_m", at));
    collider.record.bind = frame(r, c.member("body_frame"), at + ".body_frame");
    collider.record.centre =
        engine_point(r.vec<3>(c.member("centre_in_body"), at + ".centre_in_body"));
    collider.record.axis = engine_point(r.vec<3>(c.member("axis_in_body"), at + ".axis_in_body"));
    const double half = r.num(c, "half_length_m", at);
    if (r.failure.ok() && std::abs(r.num(c, "segment_length_m", at) - (2.0 * half)) > 1.0e-6) {
      return r.bad(at + ".segment_length_m");
    }
    collider.record.half_length = static_cast<float>(half);
    collider.record.radius = static_cast<float>(r.num(c, "radius_m", at));
    names.colliders.emplace(collider.name, static_cast<std::uint32_t>(i));
    data.colliders.push_back(std::move(collider));
  }
  return r.failure.ok();
}

// The control point's first point at bind (every skin matrix identity),
// weighted by the sum of its influences.
std::optional<D3> point_at_bind(const SkeletonAssetData& skeleton, std::int64_t index) {
  if (index < 0 || static_cast<std::size_t>(index) >= skeleton.control_points.size()) {
    return std::nullopt;
  }
  const ControlPointAssetData& point = skeleton.control_points[static_cast<std::size_t>(index)];
  if (!point.present) {
    return std::nullopt;
  }
  double sum = 0.0;
  for (const float w : point.weights) {
    sum += w;
  }
  return D3{point.points[0] * sum, point.points[1] * sum, point.points[2] * sum};
}

bool read_bodies(Reader& r, const JsonValue& list, const SkeletonAssetData& skeleton, Names& names,
                 SecondaryAssetData& data) {
  const std::string w = std::string(kRoot) + ".bodies";
  if (!list.is_array() || list.array_size() == 0U ||
      list.array_size() > physics::kMaxSecondaryBodies) {
    return r.bad(w);
  }
  for (std::size_t i = 0; i < list.array_size(); ++i) {
    const JsonValue b = list.element(i);
    const std::string at = w + "." + std::to_string(i);
    const std::string kind = r.text(b, "kind", at);
    const bool root = kind == "kinematic_root";
    if (!root && kind != "dynamic") {
      return r.bad(at + ".kind");
    }
    if (root ? !r.keys(b, at,
                       {"node", "name", "bone", "map", "kind", "motion", "body_frame",
                        "control_point", "node_offset_in_body", "mass_shape", "contact_shapes",
                        "mass_kg", "inertia", "collision"})
             : !r.keys(b, at,
                       {"node", "name", "bone", "map", "kind", "motion", "body_frame", "mass_shape",
                        "contact_shapes", "mass_kg", "density_kg_m3", "inertia", "volume_m3",
                        "joint", "response", "collision"})) {
      return false;
    }
    SecondaryBodyData body;
    body.name = r.text(b, "name", at);
    if (body.name.empty() || body.name.size() > physics::kMaxSecondaryNameBytes ||
        r.text(b, "bone", at) != body.name || names.bodies.contains(body.name)) {
      return r.bad(at + ".name");
    }
    const std::optional<std::int64_t> node = r.integer(b, "node", at);
    if (!node || *node < 0 ||
        (!data.bodies.empty() &&
         *node <= static_cast<std::int64_t>(data.bodies.back().record.node))) {
      return r.bad(at + ".node");
    }
    body.record.node = static_cast<std::uint32_t>(*node);
    const std::string map = r.text(b, "map", at);
    if (map == "render_bone") {
      if (!names.bones.contains(body.name)) {
        return r.bad(at + ".bone");
      }
      body.record.flags |= physics::kSecondaryRenderBone;
    } else if (map != "helper") {
      return r.bad(at + ".map");
    }
    if (!r.text_is(b, "motion", at, root ? "kinematic" : "dynamic")) {
      return false;
    }
    body.record.bind = frame(r, b.member("body_frame"), at + ".body_frame");
    if (!read_collision_entry(r, b.member("collision"), at + ".collision", names, root,
                              body.record)) {
      return false;
    }
    const auto index = static_cast<std::uint32_t>(i);
    if (root) {
      const JsonValue contacts = b.member("contact_shapes");
      if (!b.member("mass_shape").is_null() || !contacts.is_array() ||
          contacts.array_size() != 0U || !b.member("mass_kg").is_null() ||
          !b.member("inertia").is_null()) {
        return r.bad(at + ".mass_shape");
      }
      body.record.kind = static_cast<std::uint32_t>(physics::SecondaryBodyKind::Root);
      body.record.node_offset =
          frame(r, b.member("node_offset_in_body"), at + ".node_offset_in_body");
      const std::optional<std::int64_t> point = r.integer(b, "control_point", at);
      const std::optional<D3> stands = point ? point_at_bind(skeleton, *point) : std::nullopt;
      if (!stands) {
        return r.bad(at + ".control_point");
      }
      body.record.control_point = static_cast<std::uint32_t>(*point);
      // Contract 3: the root's node at bind stands on the point.
      const D4 q{body.record.bind.rotation[0], body.record.bind.rotation[1],
                 body.record.bind.rotation[2], body.record.bind.rotation[3]};
      const D3 offset =
          rotate(q, D3{body.record.node_offset.position[0], body.record.node_offset.position[1],
                       body.record.node_offset.position[2]});
      const D3 node_at{body.record.bind.position[0] + offset[0],
                       body.record.bind.position[1] + offset[1],
                       body.record.bind.position[2] + offset[2]};
      const double dx = node_at[0] - (*stands)[0];
      const double dy = node_at[1] - (*stands)[1];
      const double dz = node_at[2] - (*stands)[2];
      if (std::sqrt((dx * dx) + (dy * dy) + (dz * dz)) > kRootBindTolerance) {
        return r.bad(at + ".control_point");
      }
    } else {
      double longitudinal = 0.0;
      if (!read_dynamic(r, b, at, names, index, body.record, longitudinal) ||
          !longitudinal_acceleration(r, data.bodies, at, longitudinal, body.record)) {
        return false;
      }
    }
    names.bodies.emplace(body.name, index);
    data.bodies.push_back(std::move(body));
  }
  return r.failure.ok();
}

bool read_output_bones(Reader& r, const JsonValue& list, const Names& names,
                       SecondaryAssetData& data) {
  const std::string w = std::string(kRoot) + ".output_bones";
  if (!list.is_array()) {
    return r.bad(w);
  }
  for (std::size_t i = 0; i < list.array_size(); ++i) {
    const std::optional<std::string_view> name = list.element(i).as_string();
    if (!name || !names.bones.contains(*name)) {
      return r.bad(w + "." + std::to_string(i));
    }
    const auto body = names.bodies.find(*name);
    if (body != names.bodies.end()) {
      physics::SecondaryBodyRecord& record = data.bodies[body->second].record;
      if ((record.flags & physics::kSecondaryRenderBone) == 0U) {
        return r.bad(w + "." + std::to_string(i));
      }
      record.flags |= physics::kSecondaryOutputBone;
    }
  }
  return true;
}

// A place of the joint index space by name: a body, or a collider after
// the bodies.
std::optional<std::uint32_t> place_of(const Names& names, std::uint32_t body_count,
                                      std::string_view name) {
  if (const auto b = names.bodies.find(name); b != names.bodies.end()) {
    return b->second;
  }
  if (const auto c = names.colliders.find(name); c != names.colliders.end()) {
    return body_count + c->second;
  }
  return std::nullopt;
}

bool read_pairs(Reader& r, const JsonValue& list, const std::string& w, const Names& names,
                std::uint32_t body_count, std::vector<physics::SecondaryPairRecord>& out) {
  if (!list.is_array()) {
    return r.bad(w);
  }
  for (std::size_t i = 0; i < list.array_size(); ++i) {
    const JsonValue pair = list.element(i);
    const std::string at = w + "." + std::to_string(i);
    if (!pair.is_array() || pair.array_size() != 2U) {
      return r.bad(at);
    }
    const std::optional<std::string_view> a = pair.element(0).as_string();
    const std::optional<std::string_view> b = pair.element(1).as_string();
    const std::optional<std::uint32_t> pa = a ? place_of(names, body_count, *a) : std::nullopt;
    const std::optional<std::uint32_t> pb = b ? place_of(names, body_count, *b) : std::nullopt;
    if (!pa || !pb || *pa == *pb) {
      return r.bad(at);
    }
    out.push_back({std::min(*pa, *pb), std::max(*pa, *pb)});
  }
  const auto order = [](const physics::SecondaryPairRecord& x,
                        const physics::SecondaryPairRecord& y) {
    return x.a != y.a ? x.a < y.a : x.b < y.b;
  };
  const auto same = [](const physics::SecondaryPairRecord& x,
                       const physics::SecondaryPairRecord& y) { return x.a == y.a && x.b == y.b; };
  std::sort(out.begin(), out.end(), order);
  out.erase(std::unique(out.begin(), out.end(), same), out.end());
  return true;
}

bool read_attachments(Reader& r, const JsonValue& list, const Names& names,
                      SecondaryAssetData& data) {
  const std::string w = std::string(kRoot) + ".attachments";
  if (!list.is_array()) {
    return r.bad(w);
  }
  for (std::size_t i = 0; i < list.array_size(); ++i) {
    const JsonValue a = list.element(i);
    const std::string at = w + "." + std::to_string(i);
    if (!r.keys(a, at,
                {"a", "b", "a_node", "b_node", "endpoints", "type", "rest_length_m", "stiffness_s2",
                 "unreal_record"}) ||
        !r.text_is(a, "endpoints", at, "body origins") ||
        !r.text_is(a, "type", at, "distance_spring") || r.text(a, "unreal_record", at).empty()) {
      return r.bad(at);
    }
    const auto ia = names.bodies.find(r.text(a, "a", at));
    const auto ib = names.bodies.find(r.text(a, "b", at));
    if (ia == names.bodies.end() || ib == names.bodies.end() || ia->second == ib->second ||
        r.integer(a, "a_node", at).value_or(-1) != data.bodies[ia->second].record.node ||
        r.integer(a, "b_node", at).value_or(-1) != data.bodies[ib->second].record.node) {
      return r.bad(at);
    }
    data.attachments.push_back({ia->second, ib->second,
                                static_cast<float>(r.num(a, "rest_length_m", at)),
                                static_cast<float>(r.num(a, "stiffness_s2", at))});
  }
  return r.failure.ok();
}

// The records the payload does not keep, checked for their schema.
bool read_omissions(Reader& r, const JsonValue& root) {
  const std::string w(kRoot);
  const JsonValue omitted = root.member("omitted");
  if (!omitted.is_array()) {
    return r.bad(w + ".omitted");
  }
  for (std::size_t i = 0; i < omitted.array_size(); ++i) {
    const JsonValue o = omitted.element(i);
    const std::string at = w + ".omitted." + std::to_string(i);
    if (!r.keys(o, at, {"node", "name", "reason", "assigned_vertices", "bridged_by"}) ||
        !o.member("node").as_int() || r.text(o, "name", at).empty() ||
        r.text(o, "reason", at).empty() || !o.member("assigned_vertices").as_int() ||
        !o.member("bridged_by").is_array()) {
      return r.bad(at);
    }
    const JsonValue bridged = o.member("bridged_by");
    for (std::size_t k = 0; k < bridged.array_size(); ++k) {
      const std::string bt = at + ".bridged_by." + std::to_string(k);
      if (!r.keys(bridged.element(k), bt, {"parent", "child"}) ||
          !bridged.element(k).member("parent").as_int() ||
          !bridged.element(k).member("child").as_int()) {
        return r.bad(bt);
      }
    }
  }
  const JsonValue dropped = root.member("dropped_attachments");
  if (!dropped.is_array()) {
    return r.bad(w + ".dropped_attachments");
  }
  for (std::size_t i = 0; i < dropped.array_size(); ++i) {
    const std::string at = w + ".dropped_attachments." + std::to_string(i);
    if (!r.keys(dropped.element(i), at, {"a", "b", "reason"}) ||
        !r.strings_only(dropped.element(i), at)) {
      return false;
    }
  }
  return true;
}

bool read_counts(Reader& r, const JsonValue& root, const SecondaryAssetData& data) {
  const std::string w = std::string(kRoot) + ".counts";
  const JsonValue c = root.member("counts");
  if (!r.keys(c, w,
              {"nodes", "bodied", "omitted", "roots", "dynamic_bodies", "colliders", "joints",
               "bridged_joints", "attachments", "dropped_attachments", "output_bones",
               "helpers"})) {
    return false;
  }
  std::size_t roots = 0;
  for (const SecondaryBodyData& body : data.bodies) {
    roots +=
        body.record.kind == static_cast<std::uint32_t>(physics::SecondaryBodyKind::Root) ? 1U : 0U;
  }
  const std::size_t dynamic = data.bodies.size() - roots;
  const std::array<std::pair<std::string_view, std::size_t>, 9> stated{{
      {"nodes", root.member("nodes").array_size()},
      {"bodied", data.bodies.size()},
      {"omitted", root.member("omitted").array_size()},
      {"roots", roots},
      {"dynamic_bodies", dynamic},
      {"joints", dynamic},
      {"colliders", data.colliders.size()},
      {"attachments", data.attachments.size()},
      {"output_bones", root.member("output_bones").array_size()},
  }};
  for (const auto& [key, value] : stated) {
    if (r.integer(c, key, w).value_or(-1) != static_cast<std::int64_t>(value)) {
      return r.bad(w + "." + std::string(key));
    }
  }
  if (r.integer(c, "dropped_attachments", w).value_or(-1) !=
      static_cast<std::int64_t>(root.member("dropped_attachments").array_size())) {
    return r.bad(w + ".dropped_attachments");
  }
  return r.integer(c, "bridged_joints", w).has_value() && r.integer(c, "helpers", w).has_value();
}

// A point of a body frame in model space at bind, from the cooked floats.
D3 at_bind(const physics::SecondaryFrameRecord& frame, const std::array<float, 3>& local) {
  const D3 turned =
      rotate(D4{frame.rotation[0], frame.rotation[1], frame.rotation[2], frame.rotation[3]},
             D3{local[0], local[1], local[2]});
  return {frame.position[0] + turned[0], frame.position[1] + turned[1],
          frame.position[2] + turned[2]};
}

// The gap at bind between a body's contact sphere and a collider's capsule.
double bind_clearance(const physics::SecondaryBodyRecord& body,
                      const physics::SecondaryColliderRecord& collider) {
  const D3 p = at_bind(body.bind, body.contact_centre);
  std::array<float, 3> end{};
  for (std::size_t i = 0; i < 3U; ++i) {
    end.at(i) = collider.centre.at(i) + (collider.axis.at(i) * collider.half_length);
  }
  const D3 a = at_bind(collider.bind, end);
  for (std::size_t i = 0; i < 3U; ++i) {
    end.at(i) = collider.centre.at(i) - (collider.axis.at(i) * collider.half_length);
  }
  const D3 b = at_bind(collider.bind, end);
  const D3 ab{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
  const D3 ap{p[0] - a[0], p[1] - a[1], p[2] - a[2]};
  const double along = (ab[0] * ab[0]) + (ab[1] * ab[1]) + (ab[2] * ab[2]);
  const double t =
      along > 0.0
          ? std::clamp(((ap[0] * ab[0]) + (ap[1] * ab[1]) + (ap[2] * ab[2])) / along, 0.0, 1.0)
          : 0.0;
  const D3 d{ap[0] - (t * ab[0]), ap[1] - (t * ab[1]), ap[2] - (t * ab[2])};
  return std::sqrt((d[0] * d[0]) + (d[1] * d[1]) + (d[2] * d[2])) - body.contact_radius -
         collider.radius;
}

// Contract 4: the pair table is read back whole. The enabled pairs are
// exactly the dynamic bodies with the colliders of their contact masks, the
// disabled pairs every other pair of places, and each enabled pair stands
// clear at bind by the stated clearance on the cooked floats.
bool read_collision(Reader& r, const JsonValue& c, const Names& names, SecondaryAssetData& data) {
  const std::string w = std::string(kRoot) + ".collision";
  if (!r.keys(c, w,
              {"disabled_pairs", "enabled_pairs", "constrained_pairs",
               "enabled_bind_clearance_min_m", "enabled_bind_clearance_witness",
               "contact_sphere_radius_m", "bind_clearance_m", "friction", "restitution", "combine",
               "rule", "floor_offset_m"}) ||
      r.text(c, "combine", w).empty() || r.text(c, "rule", w).empty()) {
    return r.bad(w);
  }
  const auto bodies = static_cast<std::uint32_t>(data.bodies.size());
  const auto places = bodies + static_cast<std::uint32_t>(data.colliders.size());
  std::vector<physics::SecondaryPairRecord> enabled;
  std::vector<physics::SecondaryPairRecord> constrained;
  if (!read_pairs(r, c.member("disabled_pairs"), w + ".disabled_pairs", names, bodies,
                  data.disabled_pairs) ||
      !read_pairs(r, c.member("enabled_pairs"), w + ".enabled_pairs", names, bodies, enabled) ||
      !read_pairs(r, c.member("constrained_pairs"), w + ".constrained_pairs", names, bodies,
                  constrained)) {
    return false;
  }
  const auto listed = [](const std::vector<physics::SecondaryPairRecord>& list, std::uint32_t a,
                         std::uint32_t b) {
    return std::binary_search(
        list.begin(), list.end(), physics::SecondaryPairRecord{a, b},
        [](const physics::SecondaryPairRecord& x, const physics::SecondaryPairRecord& y) {
          return x.a != y.a ? x.a < y.a : x.b < y.b;
        });
  };
  std::size_t derived = 0;
  for (std::uint32_t a = 0; a < places; ++a) {
    for (std::uint32_t b = a + 1U; b < places; ++b) {
      const bool collide = a < bodies && b >= bodies &&
                           data.bodies[a].record.kind ==
                               static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic) &&
                           (data.bodies[a].record.collider_bits & (1U << (b - bodies))) != 0U;
      derived += collide ? 1U : 0U;
      if (collide != listed(enabled, a, b) || collide == listed(data.disabled_pairs, a, b)) {
        return r.bad(w + (collide ? ".enabled_pairs" : ".disabled_pairs"));
      }
    }
  }
  if (derived != enabled.size()) {
    return r.bad(w + ".enabled_pairs");
  }
  for (const physics::SecondaryPairRecord& pair : constrained) {
    if (!listed(data.disabled_pairs, pair.a, pair.b)) {
      return r.bad(w + ".constrained_pairs");
    }
  }
  const auto sphere = static_cast<float>(r.num(c, "contact_sphere_radius_m", w));
  const double clearance = r.num(c, "bind_clearance_m", w);
  const double stated = r.num(c, "enabled_bind_clearance_min_m", w);
  const JsonValue named = c.member("enabled_bind_clearance_witness");
  if (!r.failure.ok() || !named.is_array() || named.array_size() != 2U ||
      stated < clearance - kClearanceTolerance) {
    return r.bad(w + ".enabled_bind_clearance_min_m");
  }
  const std::optional<std::string_view> one = named.element(0).as_string();
  const std::optional<std::string_view> two = named.element(1).as_string();
  const std::optional<std::uint32_t> p1 = one ? place_of(names, bodies, *one) : std::nullopt;
  const std::optional<std::uint32_t> p2 = two ? place_of(names, bodies, *two) : std::nullopt;
  if (!p1 || !p2 || !listed(enabled, std::min(*p1, *p2), std::max(*p1, *p2))) {
    return r.bad(w + ".enabled_bind_clearance_witness");
  }
  for (const SecondaryBodyData& body : data.bodies) {
    if (body.record.kind == static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic) &&
        body.record.contact_radius != sphere) {
      return r.bad(w + ".contact_sphere_radius_m");
    }
  }
  double least = 0.0;
  bool first = true;
  for (const physics::SecondaryPairRecord& pair : enabled) {
    const double gap =
        bind_clearance(data.bodies[pair.a].record, data.colliders[pair.b - bodies].record);
    if (gap < clearance - kClearanceTolerance) {
      return r.bad(w + ".enabled_pairs");
    }
    least = first ? gap : std::min(least, gap);
    first = false;
  }
  if (!enabled.empty() && std::abs(least - stated) > kClearanceTolerance) {
    return r.bad(w + ".enabled_bind_clearance_min_m");
  }
  data.parameters.friction = static_cast<float>(r.num(c, "friction", w));
  data.parameters.restitution = static_cast<float>(r.num(c, "restitution", w));
  data.parameters.floor_offset = static_cast<float>(r.num(c, "floor_offset_m", w));
  return r.failure.ok();
}

bool read_forces(Reader& r, const JsonValue& root, SecondaryAssetData& data) {
  const std::string w(kRoot);
  physics::SecondaryPayloadHeader& p = data.parameters;
  const JsonValue gravity = root.member("gravity");
  if (!r.keys(gravity, w + ".gravity", {"acceleration_m_s2", "magnitude_m_s2"})) {
    return false;
  }
  const D3 g = r.vec<3>(gravity.member("acceleration_m_s2"), w + ".gravity.acceleration_m_s2");
  if (std::abs(std::sqrt((g[0] * g[0]) + (g[1] * g[1]) + (g[2] * g[2])) -
               r.num(gravity, "magnitude_m_s2", w + ".gravity")) > 1.0e-6) {
    return r.bad(w + ".gravity.magnitude_m_s2");
  }
  p.gravity = engine_point(g);
  const JsonValue wind = root.member("wind");
  const std::string ww = w + ".wind";
  if (!r.keys(wind, ww,
              {"idle_direction", "idle_strength", "gust_strengths", "velocity_to_acceleration_s1",
               "gust_duration_s", "gust_strength_scale", "gust_ramp", "gain", "magnitude_octaves",
               "noise_octaves", "octave_frequency_multiplier", "octave_weight_multiplier",
               "exposure", "mapping"}) ||
      !r.text_is(wind, "exposure", ww, kExposureText) ||
      !r.text_is(wind, "mapping", ww, kMappingText)) {
    return false;
  }
  physics::SecondaryWindRecord& out = p.wind;
  out.idle_direction =
      engine_point(r.vec<3>(wind.member("idle_direction"), ww + ".idle_direction"));
  out.idle_strength = static_cast<float>(r.num(wind, "idle_strength", ww));
  const std::array<double, 2> gusts =
      r.vec<2>(wind.member("gust_strengths"), ww + ".gust_strengths");
  out.gust_strengths = {static_cast<float>(gusts[0]), static_cast<float>(gusts[1])};
  out.velocity_to_acceleration = static_cast<float>(r.num(wind, "velocity_to_acceleration_s1", ww));
  out.gust_duration_seconds = static_cast<float>(r.num(wind, "gust_duration_s", ww));
  out.gust_strength_scale = static_cast<float>(r.num(wind, "gust_strength_scale", ww));
  const JsonValue ramp = wind.member("gust_ramp");
  if (!r.keys(ramp, ww + ".gust_ramp", {"slope", "offset"})) {
    return false;
  }
  out.gust_ramp_slope = static_cast<float>(r.num(ramp, "slope", ww + ".gust_ramp"));
  out.gust_ramp_offset = static_cast<float>(r.num(ramp, "offset", ww + ".gust_ramp"));
  out.gain = static_cast<float>(r.num(wind, "gain", ww));
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  const auto octaves = [&](std::string_view key, std::uint32_t& count, float& frequency) {
    const JsonValue o = wind.member(key);
    const std::string ow = ww + "." + std::string(key);
    if (!r.keys(o, ow, {"count", "base_frequency_rad_s"})) {
      return false;
    }
    const std::optional<std::int64_t> n = r.integer(o, "count", ow);
    if (!n || *n < 1 || *n > physics::kMaxWindOctaves) {
      return r.bad(ow + ".count");
    }
    count = static_cast<std::uint32_t>(*n);
    frequency = static_cast<float>(r.num(o, "base_frequency_rad_s", ow));
    return true;
  };
  if (!octaves("magnitude_octaves", out.magnitude_octaves, out.magnitude_frequency) ||
      !octaves("noise_octaves", out.noise_octaves, out.noise_frequency)) {
    return false;
  }
  out.octave_frequency_multiplier =
      static_cast<float>(r.num(wind, "octave_frequency_multiplier", ww));
  out.octave_weight_multiplier = static_cast<float>(r.num(wind, "octave_weight_multiplier", ww));
  // Contract 7: each dynamic body's wind scale from its exposure scale.
  for (SecondaryBodyData& body : data.bodies) {
    if (body.record.kind == static_cast<std::uint32_t>(physics::SecondaryBodyKind::Dynamic)) {
      body.record.wind_scale = static_cast<float>(
          static_cast<double>(out.velocity_to_acceleration) *
          static_cast<double>(body.record.wind_scale) * static_cast<double>(body.record.mass) /
          static_cast<double>(physics::kWindUnitScale));
    }
  }
  // Contract 8: the carry's mean adapter. The file's carry moves a chain's
  // history by the retained fraction r = 1 - q i of the head's move while
  // the head moves by all of it, so every update injects -(1 - r) of the
  // head's displacement relative to the head: at constant speed that is
  // still a displacement each update, settling to a lag against the
  // restoring joints, never zero because the acceleration is. Its
  // continuous surrogate, with u = P' - r H' the carried velocity, w = P' - H'
  // the relative one, c = 1 - r and u' = F - d u, is
  // w' = F - d w - d c H' - c H'', whose last two terms are the rig's space
  // push with acceleration scale A = c and velocity scale V = d c: a
  // sustained relative-motion drive, a continuous mean approximation of
  // the retained-displacement carry and not an exact translation of it.
  // Omitted: q varying with the noise (q = 0.7 f + 0.5), and with it the
  // -c' H' term; q is taken at the noise's mean.
  // Omitted: each chain's own head; the file carries by its control point or
  // head translation, and the space push takes the character's single
  // component motion for every chain.
  // Omitted: the file's carry is per world axis; the space push scales along
  // the component's axes, which differ from the world's when the component
  // tilts away from world up.
  // Omitted: the file's first update after a start, which bypasses the carry;
  // the space push's first drive after a reset measures its velocity from
  // the reset's place.
  // Omitted: the file's geometric correction and its velocity feedback (the
  // persisted velocity updated by 0.375 times the old velocity plus the
  // corrected displacement over the step), its stitch and its helpers; no
  // constant pair expresses them.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:733-775
  // (the space push: -V v - A a in the component's axes, clamped)
  // The rig's wind is a different driver (contract 7), never a stand-in for
  // the carry.
  // Source: Unreal Engine, f45729c0b6f0,
  // Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_AnimDynamics.cpp:1406-1428
  const JsonValue carry = root.member("carry");
  const std::string cw = w + ".carry";
  if (!r.keys(carry, cw, {"influence", "influence_engine_axes", "scale", "form"}) ||
      !r.text_is(carry, "scale", cw, kCarryScaleText) || r.text(carry, "form", cw).empty()) {
    return false;
  }
  const std::array<float, 3> influence =
      engine_axes(r.vec<3>(carry.member("influence"), cw + ".influence"));
  const D3 stated = r.vec<3>(carry.member("influence_engine_axes"), cw + ".influence_engine_axes");
  for (std::size_t k = 0; k < 3U; ++k) {
    if (static_cast<float>(stated.at(k)) != influence.at(k)) {
      return r.bad(cw + ".influence_engine_axes");
    }
    // Contract 8: A = c = q i, the complement of the retained fraction at
    // the noise's mean; the velocity scale V = d c is finished once the
    // decay rate is read.
    p.linear_acceleration_scale.at(k) = influence.at(k) * kCarryMeanScale;
  }
  return r.failure.ok();
}

bool read_stepping(Reader& r, const JsonValue& root, SecondaryAssetData& data) {
  const std::string w(kRoot);
  physics::SecondaryPayloadHeader& p = data.parameters;
  const JsonValue solver = root.member("solver");
  const std::string sw = w + ".solver";
  if (!r.keys(solver, sw,
              {"step_s", "velocity_iterations", "position_iterations",
               "scene_updates_per_world_step", "kinematic_targets"}) ||
      !r.text_is(solver, "kinematic_targets", sw, "interpolated per substep") ||
      r.integer(solver, "scene_updates_per_world_step", sw).value_or(0) != 1) {
    return r.bad(sw);
  }
  p.step_seconds = static_cast<float>(r.num(solver, "step_s", sw));
  const std::int64_t velocity = r.integer(solver, "velocity_iterations", sw).value_or(0);
  const std::int64_t position = r.integer(solver, "position_iterations", sw).value_or(0);
  if (velocity < 1 || velocity > 1000 || position < 1 || position > 1000) {
    return r.bad(sw);
  }
  p.velocity_iterations = static_cast<std::uint32_t>(velocity);
  p.position_iterations = static_cast<std::uint32_t>(position);
  const JsonValue damping = root.member("damping");
  const std::string dw = w + ".damping";
  if (!r.keys(damping, dw,
              {"decay_rate_s1", "linear_s1", "angular_s1", "motor_damping", "step_s"}) ||
      r.num(damping, "motor_damping", dw) != 0.0) {
    return r.bad(dw);
  }
  const double d = r.num(damping, "decay_rate_s1", dw);
  const double h = r.num(damping, "step_s", dw);
  // Contract 5.
  const double coefficient = h > 0.0 ? -std::expm1(-d * h) / h : 0.0;
  for (const std::string_view key : {"linear_s1", "angular_s1"}) {
    const double stated = r.num(damping, key, dw);
    if (!r.failure.ok() ||
        std::abs(stated - coefficient) > kCoefficientTolerance * std::abs(coefficient)) {
      return r.bad(dw + "." + std::string(key));
    }
  }
  p.decay_rate = static_cast<float>(d);
  const JsonValue reset = root.member("reset");
  const std::string rw = w + ".reset";
  if (!r.keys(reset, rw, {"on", "action"}) || r.text(reset, "action", rw).empty()) {
    return r.bad(rw);
  }
  const JsonValue on = reset.member("on");
  constexpr std::array<std::string_view, 3> kEvents{"spawn", "teleport", "costume replacement"};
  if (!on.is_array() || on.array_size() != kEvents.size()) {
    return r.bad(rw + ".on");
  }
  for (std::size_t k = 0; k < kEvents.size(); ++k) {
    if (on.element(k).as_string() != std::optional<std::string_view>(kEvents.at(k))) {
      return r.bad(rw + ".on." + std::to_string(k));
    }
  }
  return r.failure.ok();
}

// Payload building: sections at 16-byte boundaries, records by memcpy.
class Builder {
public:
  std::size_t reserve(std::size_t bytes) {
    pad();
    const std::size_t at = data_.size();
    data_.resize(at + bytes);
    return at;
  }
  template <class Record> std::size_t append(const std::vector<Record>& records) {
    static_assert(std::is_trivially_copyable_v<Record>);
    const std::size_t at = reserve(records.size() * sizeof(Record));
    if (!records.empty()) {
      std::memcpy(data_.data() + at, records.data(), records.size() * sizeof(Record));
    }
    return at;
  }
  void pad() { data_.resize((data_.size() + 15U) / 16U * 16U); }
  std::vector<std::byte>& bytes() { return data_; }

private:
  std::vector<std::byte> data_{};
};

} // namespace

SecondaryImport import_secondary(std::span<const std::byte> json, std::string_view asset,
                                 const SkeletonAssetData& skeleton) {
  SecondaryImport out;
  Reader r;
  const JsonDocument document(json);
  if (!document.ok()) {
    out.failure = ImportFailure{ImportError::JsonInvalid, std::string(kRoot)};
    return out;
  }
  const JsonValue root = document.root();
  Names names;
  for (std::size_t b = 0; b < skeleton.bones.size(); ++b) {
    names.bones.emplace(skeleton.bones[b].name, static_cast<std::uint32_t>(b));
  }
  SecondaryAssetData& data = out.data;
  const bool read = read_header(r, root, asset) && read_nodes(r, root.member("nodes"), names) &&
                    read_colliders(r, root.member("colliders"), names, data) &&
                    read_bodies(r, root.member("bodies"), skeleton, names, data) &&
                    read_output_bones(r, root.member("output_bones"), names, data) &&
                    read_attachments(r, root.member("attachments"), names, data) &&
                    read_omissions(r, root) && read_counts(r, root, data) &&
                    read_collision(r, root.member("collision"), names, data) &&
                    read_forces(r, root, data) && read_stepping(r, root, data);
  if (!read || !r.failure.ok()) {
    out.failure =
        r.failure.ok() ? ImportFailure{ImportError::JsonInvalid, std::string(kRoot)} : r.failure;
    out.data = SecondaryAssetData{};
    return out;
  }
  data.parameters.wind_seed = wind_seed_of(asset);
  // Contract 8: the character's space, its motion felt through the carry's
  // mean adapter: V = d c per axis beside A = c, so a character at constant
  // speed v still feels -V v (a sustained drive, not one that ends with its
  // acceleration); no external force.
  physics::SecondaryPayloadHeader& p = data.parameters;
  p.simulation_space = static_cast<std::uint32_t>(physics::SecondarySpace::Component);
  p.external_force = {0.0F, 0.0F, 0.0F};
  for (std::size_t k = 0; k < 3U; ++k) {
    p.linear_velocity_scale.at(k) = static_cast<float>(
        static_cast<double>(p.decay_rate) * static_cast<double>(p.linear_acceleration_scale.at(k)));
    p.applied_acceleration_clamp.at(k) = kAppliedAccelerationClamp;
  }
  return out;
}

std::vector<std::byte> encode_secondary_asset(const SecondaryAssetData& data,
                                              EncodeFailure& failure) {
  failure = {};
  physics::SecondaryPayloadHeader h = data.parameters;
  std::vector<physics::SecondaryBodyRecord> bodies;
  std::vector<physics::SecondaryColliderRecord> colliders;
  std::vector<std::byte> strings;
  // NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
  const auto add = [&strings](std::string_view text, std::uint32_t& offset, std::uint32_t& length) {
    offset = static_cast<std::uint32_t>(strings.size());
    length = static_cast<std::uint32_t>(text.size());
    for (const char c : text) {
      strings.push_back(static_cast<std::byte>(c));
    }
  };
  for (const SecondaryBodyData& body : data.bodies) {
    physics::SecondaryBodyRecord record = body.record;
    add(body.name, record.name_offset, record.name_length);
    bodies.push_back(record);
  }
  for (const SecondaryColliderData& collider : data.colliders) {
    physics::SecondaryColliderRecord record = collider.record;
    add(collider.name, record.name_offset, record.name_length);
    colliders.push_back(record);
  }
  h.base_bone_offset = 0U;
  h.base_bone_length = 0U;
  if (!data.base_bone.empty()) {
    add(data.base_bone, h.base_bone_offset, h.base_bone_length);
  }
  h.body_count = static_cast<std::uint32_t>(bodies.size());
  h.collider_count = static_cast<std::uint32_t>(colliders.size());
  h.attachment_count = static_cast<std::uint32_t>(data.attachments.size());
  h.disabled_pair_count = static_cast<std::uint32_t>(data.disabled_pairs.size());
  h.string_bytes = static_cast<std::uint32_t>(strings.size());
  Builder out;
  const std::size_t header_at = out.reserve(sizeof(h));
  h.bodies_offset = static_cast<std::uint32_t>(out.append(bodies));
  h.colliders_offset = static_cast<std::uint32_t>(out.append(colliders));
  h.attachments_offset = static_cast<std::uint32_t>(out.append(data.attachments));
  h.disabled_pairs_offset = static_cast<std::uint32_t>(out.append(data.disabled_pairs));
  h.strings_offset = static_cast<std::uint32_t>(out.append(strings));
  out.pad();
  std::memcpy(out.bytes().data() + header_at, &h, sizeof(h));
  std::vector<std::byte> payload = std::move(out.bytes());
  physics::SecondaryAssetView view;
  const physics::SecondaryAssetFailure decoded = physics::decode_secondary_asset(payload, view);
  if (!decoded.ok()) {
    failure = {static_cast<std::uint32_t>(decoded.error), decoded.index, 0};
    return {};
  }
  return payload;
}

} // namespace bw::content_converter

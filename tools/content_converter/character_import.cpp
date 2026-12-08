#include "bw/content_converter/character_import.hpp"

#include "bw/animation/skeleton_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/clusters.hpp"
#include "bw/content_converter/material_mapping.hpp"
#include "bw/content_converter/source_bases.hpp"
#include "bw/content_converter/texture_reader.hpp"
#include "bw/math/frame/basis.hpp"
#include "bw/rendering/geometry/deformation_shaders.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/texture_asset.hpp"

#include "character_import_parsers.hpp"
#include "deformable_mesh.hpp"
#include "half_float.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of character_import.hpp: the model,
// skeleton, material and texture import over the two parsers.
//
// Readings of the header that the code encodes:
//   The checks run in this order, the first failure named: the clip
//   table's bone list, the material file, the GLB's parse, its external
//   URIs, its validation, the skeleton, then each primitive in source draw
//   order, then the textures, then the clusters.
//   A source draw number is the decimal digits after the last "draw_" of
//   the glTF material's name.
//   A normal or a carried tangent is invalid when a component is not finite
//   or its length is under 1e-12.
//   Arithmetic for bounds and tangents is in double over the stored floats.
//   Every coordinate is changed to the engine's frame where it is read, once
//   (source_bases.hpp): positions, normals, rest transforms, inverse binds
//   and clip keys by kExportBasis, the carried tangent by kOriginalBasis;
//   the bounds and the radius are taken from the changed positions.
namespace bw::content_converter {

namespace {

namespace g = geometry;
using parsers::GltfModel;
using parsers::JsonValue;

constexpr std::uint32_t kWholeWeight = 65535;
// Contract 4: every tangent's w, -1 as a short4n.
constexpr std::int16_t kBitangentSign = -32767;
constexpr double kDegenerate = 1.0e-12;
constexpr std::string_view kDrawPrefix = "draw_";
constexpr std::string_view kTextureIdInfix = ".texture.dds.";

struct Vec3 {
  double x{};
  double y{};
  double z{};
};
Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3 operator*(const Vec3& a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double dot(const Vec3& a, const Vec3& b) { return (a.x * b.x) + (a.y * b.y) + (a.z * b.z); }
std::array<float, 3> engine_point(const math::AxisBasis& basis, const std::array<float, 3>& v) {
  const math::Vector3f e = math::to_engine_point(basis, math::Vector3f{v[0], v[1], v[2]});
  return {e.x, e.y, e.z};
}
std::array<float, 3> engine_scale(const std::array<float, 3>& v) {
  const math::Vector3f e = math::to_engine_scale(kExportBasis, math::Vector3f{v[0], v[1], v[2]});
  return {e.x, e.y, e.z};
}
std::array<float, 4> engine_rotation(const std::array<float, 4>& q) {
  const math::Quaternion4f e =
      math::to_engine_rotation(kExportBasis, math::Quaternion4f{q[0], q[1], q[2], q[3]});
  return {e.x, e.y, e.z, e.w};
}
// A column-vector transform's three rows of four, changed as basis.hpp's
// contract 5 changes its transpose.
std::array<float, 12> engine_rows(const std::array<float, 12>& rows) {
  math::Matrix4f::Rows transposed{};
  for (std::size_t r = 0; r < 3U; ++r) {
    for (std::size_t c = 0; c < 4U; ++c) {
      transposed.at(c).at(r) = rows.at((r * 4U) + c);
    }
  }
  transposed.at(3).at(3) = 1.0F;
  const math::Matrix4f changed = math::to_engine_matrix(kExportBasis, math::Matrix4f{transposed});
  std::array<float, 12> out{};
  for (std::size_t r = 0; r < 3U; ++r) {
    for (std::size_t c = 0; c < 4U; ++c) {
      out.at((r * 4U) + c) = changed.m.at(c).at(r);
    }
  }
  return out;
}

bool vector_valid(const std::array<float, 3>& v) {
  const double length =
      std::sqrt((static_cast<double>(v[0]) * v[0]) + (static_cast<double>(v[1]) * v[1]) +
                (static_cast<double>(v[2]) * v[2]));
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]) &&
         std::isfinite(length) && length >= kDegenerate;
}

// The first member of `value` whose key `allowed` does not hold, or none.
std::optional<std::string> unknown_key(const JsonValue& value,
                                       std::initializer_list<std::string_view> allowed) {
  std::optional<std::string> found;
  value.for_each_member([&](std::string_view key, const JsonValue& /*member*/) {
    if (!found && std::find(allowed.begin(), allowed.end(), key) == allowed.end()) {
      found = std::string(key);
    }
  });
  return found;
}

ImportFailure failure_of(ImportError error, std::string where) {
  return ImportFailure{error, std::move(where)};
}

std::string draw_name(std::uint32_t draw) {
  std::string digits = std::to_string(draw);
  if (digits.size() < 2U) {
    digits.insert(0, 2U - digits.size(), '0');
  }
  return std::string(kDrawPrefix) + digits;
}

std::string lower_ascii(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return out;
}

std::optional<std::uint32_t> source_draw_of(std::string_view material_name) {
  const std::size_t at = material_name.rfind(kDrawPrefix);
  if (at == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view digits = material_name.substr(at + kDrawPrefix.size());
  if (digits.empty() || digits.size() > 6U) {
    return std::nullopt;
  }
  std::uint32_t value = 0;
  for (const char c : digits) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    value = (value * 10U) + static_cast<std::uint32_t>(c - '0');
  }
  return value;
}

std::int16_t snorm16(double value) {
  const double clamped = std::clamp(value, -1.0, 1.0);
  return static_cast<std::int16_t>(std::lround(clamped * 32767.0));
}

void put_bytes(std::vector<std::byte>& out, std::size_t at, const void* source, std::size_t size) {
  std::memcpy(out.data() + at, source, size);
}

// ---- material records ------------------------------------------------------

struct SlotRecord {
  std::string image{};
  // BTX1 only: the image file exported beside the material file.
  std::string exported_file{};
};

// One stage of a draw's material animation: its two curves and the
// parameters they drive.
struct StageAnimation {
  std::uint32_t stage{};
  std::array<std::string, 2> curves{};
  std::array<std::string, 2> parameters{};
};

struct MaterialRecord {
  std::uint32_t draw{};
  bool hidden{};
  std::uint32_t group_word{};
  std::optional<SlotRecord> btx0{};
  std::optional<SlotRecord> btx1{};
  std::optional<SlotRecord> nmap{};
  std::optional<SlotRecord> amoc{};
  std::array<std::array<float, 4>, kMaterialConstantCount> constants{};
  std::vector<std::uint32_t> feature{};
  std::vector<std::uint32_t> feature_effective{};
  bool blend_state{};
  std::vector<StageAnimation> animation{};
  bool vertex_colour{};
  bool second_uv{};
  bool stored_tangents{};
  ExportedAlphaMode alpha{ExportedAlphaMode::Cutout};
  std::uint32_t alpha_reference{};
  std::uint32_t alpha_of{};
};

// The material file's keys at each level; the provenance and note fields
// (contract 7) are read for nothing but their presence and type.
constexpr std::initializer_list<std::string_view> kMaterialRootKeys{
    "asset", "source", "layers", "notes", "draws", "stored_tangent_channels"};
constexpr std::initializer_list<std::string_view> kDrawKeys{"id",           "layer",
                                                            "hidden",       "group",
                                                            "group_word",   "vertices",
                                                            "triangles",    "textures",
                                                            "constants",    "feature",
                                                            "states",       "vertex_colour",
                                                            "second_uv",    "stored_tangents",
                                                            "alpha",        "feature_effective",
                                                            "blend_state",  "material_animation",
                                                            "source_chunk", "draw_list",
                                                            "alpha_test"};
constexpr std::initializer_list<std::string_view> kSlotKeys{"image", "game_file", "standard_file"};
constexpr std::initializer_list<std::string_view> kExportedSlotKeys{
    "image",         "game_file", "standard_file", "exported_file",
    "exported_from", "encoding",  "sha256",        "authoritative"};
constexpr std::initializer_list<std::string_view> kCutoutKeys{"mode", "reference", "of",
                                                              "function"};
// A blend or an opaque record: the mode and its provenance basis.
constexpr std::initializer_list<std::string_view> kBlendKeys{"mode", "basis"};
constexpr std::initializer_list<std::string_view> kBlendStateKeys{
    "record",    "enabled",        "source",   "destination",
    "operation", "separate_alpha", "resolver", "stored"};
constexpr std::initializer_list<std::string_view> kStageKeys{"stage", "channel", "anim_mat",
                                                             "curves", "parameters"};
constexpr std::initializer_list<std::string_view> kChannelKeys{"tangent_x",
                                                               "tangent_y",
                                                               "tangent_z",
                                                               "unused",
                                                               "frame",
                                                               "value",
                                                               "draws_without_stored_tangents",
                                                               "decode",
                                                               "precision",
                                                               "texcoord_1",
                                                               "tangent_attribute"};

// A path below the material file's directory: not empty, relative, with no
// "." or ".." component and no backslash.
bool relative_file(std::string_view path) {
  if (path.empty() || path.front() == '/' || path.find('\\') != std::string_view::npos) {
    return false;
  }
  std::size_t start = 0;
  while (start <= path.size()) {
    const std::size_t end = std::min(path.find('/', start), path.size());
    const std::string_view part = path.substr(start, end - start);
    if (part.empty() || part == "." || part == "..") {
      return false;
    }
    start = end + 1U;
  }
  return true;
}

// Contract 7's blend state: null, or the one blend the engine draws (the
// stored BTNO record resolved to source alpha over inverse source alpha,
// added, alpha not separate). Empty on success, else the failing field.
std::string read_blend_state(const JsonValue& state, MaterialRecord& record) {
  if (!state.present()) {
    return "blend_state";
  }
  if (state.is_null()) {
    record.blend_state = false;
    return {};
  }
  if (!state.is_object()) {
    return "blend_state";
  }
  if (const std::optional<std::string> key = unknown_key(state, kBlendStateKeys)) {
    return "blend_state." + *key;
  }
  struct Expected {
    std::string_view key;
    std::string_view text;
  };
  for (const Expected& e : {Expected{"record", "BTNO"}, Expected{"source", "SRCALPHA"},
                            Expected{"destination", "INVSRCALPHA"}, Expected{"operation", "ADD"}}) {
    if (state.member(e.key).as_string() != std::optional<std::string_view>{e.text}) {
      return "blend_state." + std::string(e.key);
    }
  }
  if (state.member("enabled").as_bool() != std::optional<bool>{true}) {
    return "blend_state.enabled";
  }
  if (state.member("separate_alpha").as_bool() != std::optional<bool>{false}) {
    return "blend_state.separate_alpha";
  }
  if (!state.member("resolver").as_string()) {
    return "blend_state.resolver";
  }
  if (!state.member("stored").is_array()) {
    return "blend_state.stored";
  }
  record.blend_state = true;
  return {};
}

// Contract 7's material animation: absent, or one entry a texture stage,
// stage 0 or 1, whose curves are its channel's components c0 and c1 and
// whose parameters are that stage's texture coordinate offsets, u then v.
std::string read_animation(const JsonValue& list, MaterialRecord& record) {
  if (!list.present()) {
    return {};
  }
  if (!list.is_array() || list.array_size() == 0U) {
    return "material_animation";
  }
  for (std::size_t e = 0; e < list.array_size(); ++e) {
    const JsonValue entry = list.element(e);
    std::string at = "material_animation." + std::to_string(e);
    if (!entry.is_object()) {
      return at;
    }
    if (const std::optional<std::string> key = unknown_key(entry, kStageKeys)) {
      return at + "." + *key;
    }
    const std::optional<std::uint64_t> stage = entry.member("stage").as_uint();
    if (!stage || *stage > 1U) {
      return at + ".stage";
    }
    if (!entry.member("anim_mat").as_uint()) {
      return at + ".anim_mat";
    }
    const std::optional<std::string_view> channel = entry.member("channel").as_string();
    if (!channel || channel->empty()) {
      return at + ".channel";
    }
    StageAnimation stage_animation;
    stage_animation.stage = static_cast<std::uint32_t>(*stage);
    const std::string prefix = "texcoord" + std::to_string(*stage) + "_offset_";
    for (std::size_t c = 0; c < 2U; ++c) {
      const std::string curve = std::string(*channel) + ".c" + std::to_string(c);
      const std::string parameter = prefix + (c == 0U ? "u" : "v");
      const JsonValue curves = entry.member("curves");
      const JsonValue parameters = entry.member("parameters");
      if (curves.array_size() != 2U ||
          curves.element(c).as_string() != std::optional<std::string_view>{curve}) {
        return at + ".curves";
      }
      if (parameters.array_size() != 2U ||
          parameters.element(c).as_string() != std::optional<std::string_view>{parameter}) {
        return at + ".parameters";
      }
      stage_animation.curves.at(c) = curve;
      stage_animation.parameters.at(c) = parameter;
    }
    record.animation.push_back(std::move(stage_animation));
  }
  return {};
}

// Contract 4's channel statement: exactly the decode this import reads.
ImportFailure check_tangent_channels(const JsonValue& root) {
  const JsonValue channels = root.member("stored_tangent_channels");
  const auto bad = [](std::string_view field) {
    return failure_of(ImportError::TangentChannelsInvalid,
                      "materials.stored_tangent_channels" +
                          (field.empty() ? std::string() : "." + std::string(field)));
  };
  if (!channels.is_object()) {
    return bad("");
  }
  if (const std::optional<std::string> key = unknown_key(channels, kChannelKeys)) {
    return bad(*key);
  }
  struct Expected {
    std::string_view name;
    std::string_view attribute;
    std::uint64_t component;
  };
  for (const Expected& e :
       {Expected{"tangent_x", "TEXCOORD_2", 0}, Expected{"tangent_y", "TEXCOORD_2", 1},
        Expected{"tangent_z", "TEXCOORD_3", 0}, Expected{"unused", "TEXCOORD_3", 1}}) {
    const JsonValue entry = channels.member(e.name);
    const bool unused = e.name == "unused";
    if (entry.is_object()) {
      if (const std::optional<std::string> key = unknown_key(
              entry,
              unused ? std::initializer_list<std::string_view>{"attribute", "component", "value"}
                     : std::initializer_list<std::string_view>{"attribute", "component"})) {
        return bad(std::string(e.name) + "." + *key);
      }
    }
    if (!entry.is_object()) {
      return bad(e.name);
    }
    const std::string at = std::string(e.name) + ".";
    if (entry.member("attribute").as_string() != std::optional<std::string_view>{e.attribute}) {
      return bad(at + "attribute");
    }
    if (entry.member("component").as_uint() != std::optional<std::uint64_t>{e.component}) {
      return bad(at + "component");
    }
    if (unused && entry.member("value").as_number() != std::optional<double>{0.0}) {
      return bad(at + "value");
    }
  }
  for (const std::string_view note : {"frame", "value", "draws_without_stored_tangents", "decode",
                                      "precision", "texcoord_1", "tangent_attribute"}) {
    const JsonValue text = channels.member(note);
    if (text.present() && !text.as_string()) {
      return bad(note);
    }
  }
  return {};
}

ImportFailure read_material_records(const JsonValue& root,
                                    std::map<std::uint32_t, MaterialRecord>& out) {
  if (const std::optional<std::string> key = unknown_key(root, kMaterialRootKeys)) {
    return failure_of(ImportError::JsonInvalid, "materials." + *key);
  }
  for (const std::string_view text : {"asset", "source"}) {
    if (!root.member(text).as_string()) {
      return failure_of(ImportError::JsonInvalid, "materials." + std::string(text));
    }
  }
  for (const std::string_view list : {"layers", "notes"}) {
    if (!root.member(list).is_array()) {
      return failure_of(ImportError::JsonInvalid, "materials." + std::string(list));
    }
  }
  if (ImportFailure f = check_tangent_channels(root); !f.ok()) {
    return f;
  }
  const JsonValue draws = root.member("draws");
  if (!draws.is_object()) {
    return failure_of(ImportError::JsonInvalid, "materials.draws");
  }
  ImportFailure failure;
  draws.for_each_member([&](std::string_view key, const JsonValue& value) {
    if (!failure.ok()) {
      return;
    }
    const std::string where = "materials.draws." + std::string(key);
    const auto bad = [&](std::string_view field) {
      failure = failure_of(ImportError::MaterialRecordInvalid, where + "." + std::string(field));
    };
    MaterialRecord record;
    if (!value.is_object()) {
      bad("");
      return;
    }
    if (const std::optional<std::string> key = unknown_key(value, kDrawKeys)) {
      bad(*key);
      return;
    }
    if (!value.member("states").is_object()) {
      bad("states");
      return;
    }
    for (const std::string_view count : {"layer", "group", "vertices", "triangles"}) {
      if (!value.member(count).as_uint()) {
        bad(count);
        return;
      }
    }
    const std::optional<std::uint64_t> id = value.member("id").as_uint();
    if (!id || *id > 999999U || draw_name(static_cast<std::uint32_t>(*id)) != key) {
      bad("id");
      return;
    }
    record.draw = static_cast<std::uint32_t>(*id);
    const std::optional<bool> hidden = value.member("hidden").as_bool();
    if (!hidden) {
      bad("hidden");
      return;
    }
    record.hidden = *hidden;
    const std::optional<std::uint64_t> group_word = value.member("group_word").as_uint();
    if (!group_word || *group_word >= g::kVisibilityNumbers) {
      bad("group_word");
      return;
    }
    record.group_word = static_cast<std::uint32_t>(*group_word);
    const JsonValue textures = value.member("textures");
    if (!textures.is_object()) {
      bad("textures");
      return;
    }
    std::string bad_slot;
    textures.for_each_member([&](std::string_view slot, const JsonValue& entry) {
      if (!bad_slot.empty()) {
        return;
      }
      const std::optional<std::string_view> image = entry.member("image").as_string();
      const bool exported = slot == "BTX1";
      if (entry.is_object()) {
        if (const std::optional<std::string> key =
                unknown_key(entry, exported ? kExportedSlotKeys : kSlotKeys)) {
          bad_slot = "textures." + std::string(slot) + "." + *key;
          return;
        }
      }
      if (!entry.is_object() || !image || image->empty()) {
        bad_slot = "textures." + std::string(slot) + ".image";
        return;
      }
      for (const std::string_view file :
           exported ? std::initializer_list<std::string_view>{"game_file", "standard_file",
                                                              "exported_file", "exported_from",
                                                              "sha256", "authoritative"}
                    : std::initializer_list<std::string_view>{"game_file", "standard_file"}) {
        if (!entry.member(file).as_string()) {
          bad_slot = "textures." + std::string(slot) + "." + std::string(file);
          return;
        }
      }
      SlotRecord r{std::string(*image), {}};
      if (exported) {
        const std::string_view file = *entry.member("exported_file").as_string();
        if (!relative_file(file)) {
          bad_slot = "textures." + std::string(slot) + ".exported_file";
          return;
        }
        r.exported_file = std::string(file);
        // The cook decodes the exported image as sRGB.
        if (entry.member("encoding").as_string() != std::optional<std::string_view>("sRGB")) {
          bad_slot = "textures." + std::string(slot) + ".encoding";
          return;
        }
      }
      if (slot == "BTX0") {
        record.btx0 = r;
      } else if (slot == "BTX1") {
        record.btx1 = r;
      } else if (slot == "NMAP") {
        record.nmap = r;
      } else if (slot == "AMOC") {
        record.amoc = r;
      } else {
        bad_slot = "textures." + std::string(slot);
      }
    });
    if (!bad_slot.empty()) {
      bad(bad_slot);
      return;
    }
    const JsonValue constants = value.member("constants");
    if (!constants.is_object()) {
      bad("constants");
      return;
    }
    if (const std::optional<std::string> key = unknown_key(
            constants, {"PARF", "CCOL", "FRSA", "FRSB", "FRSR", "LUMI", "REFP", "SPCC", "ENVP"})) {
      bad("constants." + *key);
      return;
    }
    for (std::size_t k = 0; k < kMaterialConstantCount; ++k) {
      const JsonValue vector = constants.member(kMaterialConstantNames.at(k));
      if (vector.array_size() != 4U) {
        bad("constants." + std::string(kMaterialConstantNames.at(k)));
        return;
      }
      for (std::size_t c = 0; c < 4U; ++c) {
        const std::optional<double> number = vector.element(c).as_number();
        if (!number || !std::isfinite(*number)) {
          bad("constants." + std::string(kMaterialConstantNames.at(k)));
          return;
        }
        record.constants.at(k).at(c) = static_cast<float>(*number);
      }
    }
    for (const std::string_view name : {"feature", "feature_effective"}) {
      const JsonValue feature = value.member(name);
      std::vector<std::uint32_t>& words =
          name == "feature" ? record.feature : record.feature_effective;
      if (!feature.is_array() || (feature.array_size() != 0U && feature.array_size() != 2U)) {
        bad(name);
        return;
      }
      for (std::size_t c = 0; c < feature.array_size(); ++c) {
        const std::optional<std::uint64_t> word = feature.element(c).as_uint();
        if (!word || *word > 0xFFFFFFFFULL) {
          bad(name);
          return;
        }
        words.push_back(static_cast<std::uint32_t>(*word));
      }
    }
    if (const std::string field = read_blend_state(value.member("blend_state"), record);
        !field.empty()) {
      bad(field);
      return;
    }
    if (const std::string field = read_animation(value.member("material_animation"), record);
        !field.empty()) {
      bad(field);
      return;
    }
    const std::optional<bool> vertex_colour = value.member("vertex_colour").as_bool();
    if (!vertex_colour) {
      bad("vertex_colour");
      return;
    }
    record.vertex_colour = *vertex_colour;
    const std::optional<bool> second_uv = value.member("second_uv").as_bool();
    if (!second_uv) {
      bad("second_uv");
      return;
    }
    record.second_uv = *second_uv;
    const std::optional<bool> stored_tangents = value.member("stored_tangents").as_bool();
    if (!stored_tangents) {
      bad("stored_tangents");
      return;
    }
    record.stored_tangents = *stored_tangents;
    const JsonValue alpha = value.member("alpha");
    if (!alpha.is_object()) {
      bad("alpha");
      return;
    }
    // The draw's chunk, list and alpha test are provenance: the alpha mode
    // states the test (contract 7).
    if (value.member("source_chunk").present() && !value.member("source_chunk").as_uint()) {
      bad("source_chunk");
      return;
    }
    if (value.member("draw_list").present() && !value.member("draw_list").is_object()) {
      bad("draw_list");
      return;
    }
    if (value.member("alpha_test").present() && !value.member("alpha_test").is_object()) {
      bad("alpha_test");
      return;
    }
    const std::optional<std::string_view> mode = alpha.member("mode").as_string();
    const bool blend = mode && *mode == "blend";
    const bool opaque = mode && *mode == "opaque";
    if (const std::optional<std::string> key =
            unknown_key(alpha, blend || opaque ? kBlendKeys : kCutoutKeys)) {
      bad("alpha." + *key);
      return;
    }
    if (blend != record.blend_state) {
      bad("blend_state");
      return;
    }
    if (blend || opaque) {
      if (alpha.member("basis").present() && !alpha.member("basis").as_string()) {
        bad("alpha.basis");
        return;
      }
      record.alpha = blend ? ExportedAlphaMode::Blend : ExportedAlphaMode::Opaque;
    } else if (mode && *mode == "cutout") {
      // The masked path keeps a pixel whose alpha is at least the
      // reference; a cutout naming another comparison has no counterpart.
      if (alpha.member("function").present() &&
          alpha.member("function").as_string() !=
              std::optional<std::string_view>{"GREATER_EQUAL"}) {
        bad("alpha.function");
        return;
      }
      record.alpha = ExportedAlphaMode::Cutout;
      const std::optional<std::uint64_t> reference = alpha.member("reference").as_uint();
      const std::optional<std::uint64_t> of = alpha.member("of").as_uint();
      if (!of || *of == 0U || *of > 0xFFFFU) {
        bad("alpha.of");
        return;
      }
      if (!reference || *reference > *of) {
        bad("alpha.reference");
        return;
      }
      record.alpha_reference = static_cast<std::uint32_t>(*reference);
      record.alpha_of = static_cast<std::uint32_t>(*of);
    } else {
      bad("alpha.mode");
      return;
    }
    if (!out.emplace(record.draw, std::move(record)).second) {
      bad("id");
    }
  });
  return failure;
}

// ---- bones -----------------------------------------------------------------

ImportFailure read_bone_order(const JsonValue& root, std::vector<std::string>& out) {
  const JsonValue bones = root.member("bones");
  const std::size_t count = bones.array_size();
  if (count == 0U || count > animation::kMaxBones) {
    return failure_of(ImportError::JsonInvalid, "clips.bones");
  }
  for (std::size_t b = 0; b < count; ++b) {
    const std::optional<std::string_view> name = bones.element(b).as_string();
    if (!name || name->empty() || name->size() > animation::kMaxBoneNameBytes) {
      return failure_of(ImportError::JsonInvalid, "clips.bones." + std::to_string(b));
    }
    out.emplace_back(*name);
  }
  return {};
}

// The skeleton from the skin, in `order`; `joint_bone` maps each skin joint
// to its canonical bone.
ImportFailure build_skeleton(const GltfModel& model, const std::vector<std::string>& order,
                             SkeletonAssetData& skeleton, std::vector<std::uint32_t>& joint_bone) {
  const std::size_t joint_count = model.joint_count();
  if (joint_count != order.size()) {
    return failure_of(ImportError::BoneOrderInvalid, "skin joints " + std::to_string(joint_count) +
                                                         ", bones " + std::to_string(order.size()));
  }
  std::map<std::string, std::uint32_t, std::less<>> by_name;
  for (std::uint32_t b = 0; b < order.size(); ++b) {
    if (!by_name.emplace(order[b], b).second) {
      return failure_of(ImportError::BoneOrderInvalid, "bone " + order[b]);
    }
  }
  std::vector<std::int32_t> joint_of_bone(order.size(), -1);
  joint_bone.assign(joint_count, 0U);
  for (std::size_t j = 0; j < joint_count; ++j) {
    const std::string_view name = model.joint_name(j);
    const auto found = by_name.find(name);
    if (found == by_name.end() || joint_of_bone[found->second] != -1) {
      return failure_of(ImportError::JointUnmatched, "joint " + std::string(name));
    }
    joint_of_bone[found->second] = static_cast<std::int32_t>(j);
    joint_bone[j] = found->second;
  }
  skeleton = SkeletonAssetData{};
  std::uint32_t roots = 0;
  for (std::uint32_t b = 0; b < order.size(); ++b) {
    const auto j = static_cast<std::size_t>(joint_of_bone[b]);
    BoneData bone;
    bone.name = order[b];
    const std::optional<std::size_t> parent_joint = model.joint_parent(j);
    if (!parent_joint) {
      bone.parent = animation::kNoParent;
      ++roots;
    } else {
      const std::uint32_t parent = joint_bone[*parent_joint];
      if (parent >= b) {
        return failure_of(ImportError::BoneOrderInvalid, "bone " + order[b]);
      }
      bone.parent = static_cast<std::int32_t>(parent);
    }
    const parsers::NodeTransform rest = model.joint_rest(j);
    bone.local_rest.rotation = engine_rotation(rest.rotation);
    bone.local_rest.translation = engine_point(kExportBasis, rest.translation);
    bone.local_rest.scale = engine_scale(rest.scale);
    const std::optional<std::array<float, 16>> matrix = model.inverse_bind(j);
    if (!matrix || (*matrix)[3] != 0.0F || (*matrix)[7] != 0.0F || (*matrix)[11] != 0.0F ||
        (*matrix)[15] != 1.0F) {
      return failure_of(ImportError::InverseBindInvalid, "bone " + order[b]);
    }
    // Column-major: element (row r, column c) is matrix[c * 4 + r].
    std::array<float, 12> rows{};
    for (std::size_t r = 0; r < 3U; ++r) {
      for (std::size_t c = 0; c < 4U; ++c) {
        rows.at((r * 4U) + c) = (*matrix).at((c * 4U) + r);
      }
    }
    bone.inverse_bind = engine_rows(rows);
    skeleton.bones.push_back(std::move(bone));
  }
  if (roots != 1U) {
    return failure_of(ImportError::BoneOrderInvalid, "roots " + std::to_string(roots));
  }
  return {};
}

// ---- primitives ------------------------------------------------------------

struct VertexData {
  std::vector<std::array<float, 3>> positions{};
  std::vector<std::array<float, 3>> normals{};
  std::vector<std::array<float, 3>> tangents{};
  std::vector<std::array<float, 2>> uv0{};
  std::vector<std::array<float, 2>> uv1{};
  std::vector<std::array<std::uint32_t, 4>> colors{};
  std::vector<std::array<std::uint32_t, 4>> joints{};
  std::vector<std::array<std::uint32_t, 4>> weights{};
  std::vector<std::uint32_t> indices{};
  bool has_tangent{};
  bool has_uv1{};
  bool has_color{};
};

struct DrawBuild {
  MeshGroupData group{};
  g::MeshDrawRecord draw{};
  std::vector<std::uint32_t> bone_map{};
};

ImportFailure build_draw(const VertexData& v, const std::vector<std::uint32_t>& joint_bone,
                         const std::string& where, DrawBuild& out) {
  const std::size_t count = v.positions.size();
  // Bone map: the distinct canonical bones weighted above zero, ascending.
  std::vector<std::uint32_t> bones;
  for (std::size_t i = 0; i < count; ++i) {
    std::uint32_t sum = 0;
    for (std::size_t k = 0; k < 4U; ++k) {
      sum += v.weights[i][k];
      if (v.weights[i][k] == 0U) {
        continue;
      }
      if (v.joints[i][k] >= joint_bone.size()) {
        return failure_of(ImportError::AttributeUnsupported, where + " JOINTS_0");
      }
      bones.push_back(joint_bone[v.joints[i][k]]);
    }
    if (sum != kWholeWeight) {
      return failure_of(ImportError::WeightsInvalid, where + " vertex " + std::to_string(i));
    }
  }
  std::sort(bones.begin(), bones.end());
  bones.erase(std::unique(bones.begin(), bones.end()), bones.end());
  if (bones.size() > kMaxDrawBones) {
    return failure_of(ImportError::PaletteTooLarge,
                      where + " bones " + std::to_string(bones.size()));
  }

  g::VertexStreamLayout layout{};
  std::uint8_t a = 0;
  std::uint32_t offset0 = 0;
  const auto add0 = [&](g::VertexAttribute attribute, g::VertexElementType type) {
    layout.attributes.at(a++) = {attribute, type, 0, offset0};
    offset0 += g::element_bytes(type);
  };
  std::uint32_t offset1 = 0;
  const auto add1 = [&](g::VertexAttribute attribute, g::VertexElementType type) {
    layout.attributes.at(a++) = {attribute, type, 1, offset1};
    offset1 += g::element_bytes(type);
  };
  add0(g::VertexAttribute::Position, g::VertexElementType::Float3);
  add0(g::VertexAttribute::Normal, g::VertexElementType::Short4Norm);
  if (v.has_tangent) {
    add0(g::VertexAttribute::Tangent, g::VertexElementType::Short4Norm);
  }
  add1(g::VertexAttribute::TexCoord0, g::VertexElementType::Half2);
  if (v.has_uv1) {
    add1(g::VertexAttribute::TexCoord1, g::VertexElementType::Half2);
  }
  if (v.has_color) {
    add1(g::VertexAttribute::Color0, g::VertexElementType::UByte4Norm);
  }
  add1(g::VertexAttribute::BoneSlots, g::VertexElementType::UByte4);
  add1(g::VertexAttribute::BoneWeights, g::VertexElementType::UShort4Norm);
  layout.attribute_count = a;
  layout.stream_count = 2;
  layout.streams[0].stride = offset0;
  layout.streams[1].stride = offset1;

  MeshGroupData& group = out.group;
  group.layout = layout;
  group.vertex_count = static_cast<std::uint32_t>(count);
  group.stream0.assign(count * offset0, std::byte{0});
  group.stream1.assign(count * offset1, std::byte{0});
  for (std::size_t i = 0; i < count; ++i) {
    std::size_t at = i * offset0;
    put_bytes(group.stream0, at, v.positions[i].data(), 12);
    at += 12U;
    const std::array<std::int16_t, 4> normal{snorm16(v.normals[i][0]), snorm16(v.normals[i][1]),
                                             snorm16(v.normals[i][2]), 0};
    put_bytes(group.stream0, at, normal.data(), 8);
    at += 8U;
    if (v.has_tangent) {
      const std::array<std::int16_t, 4> tangent{snorm16(v.tangents[i][0]),
                                                snorm16(v.tangents[i][1]),
                                                snorm16(v.tangents[i][2]), kBitangentSign};
      put_bytes(group.stream0, at, tangent.data(), 8);
    }
    at = i * offset1;
    const std::array<std::uint16_t, 2> uv0{half::from_float(v.uv0[i][0]),
                                           half::from_float(v.uv0[i][1])};
    put_bytes(group.stream1, at, uv0.data(), 4);
    at += 4U;
    if (v.has_uv1) {
      const std::array<std::uint16_t, 2> uv1{half::from_float(v.uv1[i][0]),
                                             half::from_float(v.uv1[i][1])};
      put_bytes(group.stream1, at, uv1.data(), 4);
      at += 4U;
    }
    if (v.has_color) {
      const std::array<std::uint8_t, 4> color{
          static_cast<std::uint8_t>(v.colors[i][0]), static_cast<std::uint8_t>(v.colors[i][1]),
          static_cast<std::uint8_t>(v.colors[i][2]), static_cast<std::uint8_t>(v.colors[i][3])};
      put_bytes(group.stream1, at, color.data(), 4);
      at += 4U;
    }
    std::array<std::uint8_t, 4> slots{};
    std::array<std::uint16_t, 4> weights{};
    for (std::size_t k = 0; k < 4U; ++k) {
      weights.at(k) = static_cast<std::uint16_t>(v.weights[i][k]);
      if (v.weights[i][k] == 0U) {
        continue;
      }
      const std::uint32_t bone = joint_bone[v.joints[i][k]];
      slots.at(k) = static_cast<std::uint8_t>(std::lower_bound(bones.begin(), bones.end(), bone) -
                                              bones.begin());
    }
    put_bytes(group.stream1, at, slots.data(), 4);
    at += 4U;
    put_bytes(group.stream1, at, weights.data(), 8);
  }
  group.indices.reserve(v.indices.size());
  for (const std::uint32_t index : v.indices) {
    if (index >= count) {
      return failure_of(ImportError::IndexOutOfRange, where + " index " + std::to_string(index));
    }
    group.indices.push_back(static_cast<std::uint16_t>(index));
  }
  group.draw_count = 1;
  out.draw.base_vertex = 0;
  out.draw.min_index = 0;
  out.draw.vertex_count = static_cast<std::uint32_t>(count);
  out.draw.first_index = 0;
  out.draw.index_count = static_cast<std::uint32_t>(v.indices.size());
  out.bone_map = std::move(bones);
  return {};
}

ImportFailure read_primitive(const GltfModel& model, std::size_t primitive,
                             const MaterialRecord& record, const std::string& where,
                             VertexData& v) {
  using parsers::Attribute;
  if (!model.primitive_is_triangles(primitive)) {
    return failure_of(ImportError::PrimitiveInvalid, where);
  }
  if (const std::optional<std::string> extra = model.primitive_unknown_attribute(primitive)) {
    return failure_of(ImportError::AttributeUnsupported, where + " " + *extra);
  }
  const auto require = [&](Attribute attribute, std::string_view name) -> ImportFailure {
    if (!model.has_attribute(primitive, attribute)) {
      return failure_of(ImportError::AttributeMissing, where + " " + std::string(name));
    }
    return {};
  };
  for (const auto& [attribute, name] :
       std::array<std::pair<Attribute, std::string_view>, 5>{{{Attribute::Position, "POSITION"},
                                                              {Attribute::Normal, "NORMAL"},
                                                              {Attribute::TexCoord0, "TEXCOORD_0"},
                                                              {Attribute::Joints, "JOINTS_0"},
                                                              {Attribute::Weights, "WEIGHTS_0"}}}) {
    if (ImportFailure f = require(attribute, name); !f.ok()) {
      return f;
    }
  }
  const auto unsupported = [&](std::string_view name) {
    return failure_of(ImportError::AttributeUnsupported, where + " " + std::string(name));
  };
  if (!model.read_floats(primitive, Attribute::Position, v.positions)) {
    return unsupported("POSITION");
  }
  const std::size_t count = v.positions.size();
  if (count == 0U || count > 65536U) {
    return unsupported("POSITION");
  }
  if (!model.read_floats(primitive, Attribute::Normal, v.normals) || v.normals.size() != count) {
    return unsupported("NORMAL");
  }
  if (!model.read_floats(primitive, Attribute::TexCoord0, v.uv0) || v.uv0.size() != count) {
    return unsupported("TEXCOORD_0");
  }
  if (!model.read_joints(primitive, v.joints) || v.joints.size() != count) {
    return unsupported("JOINTS_0");
  }
  if (!model.read_weights(primitive, v.weights) || v.weights.size() != count) {
    return unsupported("WEIGHTS_0");
  }
  for (std::array<float, 3>& n : v.normals) {
    if (!vector_valid(n)) {
      return failure_of(ImportError::VectorInvalid, where + " NORMAL");
    }
    n = engine_point(kExportBasis, n);
  }
  for (std::array<float, 3>& p : v.positions) {
    p = engine_point(kExportBasis, p);
  }
  if (record.second_uv) {
    v.has_uv1 = true;
    if (!model.has_attribute(primitive, Attribute::TexCoord1)) {
      return failure_of(ImportError::AttributeMissing, where + " TEXCOORD_1");
    }
    if (!model.read_floats(primitive, Attribute::TexCoord1, v.uv1) || v.uv1.size() != count) {
      return unsupported("TEXCOORD_1");
    }
  }
  if (record.stored_tangents) {
    std::vector<std::array<float, 2>> t2;
    std::vector<std::array<float, 2>> t3;
    if (!model.has_attribute(primitive, Attribute::TexCoord2) ||
        !model.has_attribute(primitive, Attribute::TexCoord3)) {
      return failure_of(ImportError::AttributeMissing, where + " TEXCOORD_2/TEXCOORD_3");
    }
    if (!model.read_floats(primitive, Attribute::TexCoord2, t2) || t2.size() != count ||
        !model.read_floats(primitive, Attribute::TexCoord3, t3) || t3.size() != count) {
      return unsupported("TEXCOORD_2/TEXCOORD_3");
    }
    v.has_tangent = true;
    v.tangents.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
      // The game's own numbers, changed by the original's basis.
      const std::array<float, 3> stored{t2[i][0], t2[i][1], t3[i][0]};
      if (!vector_valid(stored)) {
        return failure_of(ImportError::VectorInvalid,
                          where + " stored tangent of vertex " + std::to_string(i));
      }
      v.tangents[i] = engine_point(kOriginalBasis, stored);
    }
  } else if (record.nmap) {
    return failure_of(ImportError::TangentMissing, where);
  }
  v.has_color = model.has_attribute(primitive, Attribute::Color0);
  if (v.has_color && (!model.read_colors(primitive, v.colors) || v.colors.size() != count)) {
    return unsupported("COLOR_0");
  }
  if (!model.read_indices(primitive, v.indices) || v.indices.empty() ||
      v.indices.size() % 3U != 0U) {
    return failure_of(ImportError::PrimitiveInvalid, where + " indices");
  }
  return {};
}

// Contract 14: the primitive's morph targets, each its POSITION deltas
// changed to the engine's frame as directions; `out` holds them when any
// delta is not zero and is left empty when every one is.
ImportFailure read_targets(const GltfModel& model, std::size_t primitive,
                           const std::vector<std::string>& names, const std::string& where,
                           std::size_t vertices, MorphTargetsData& out) {
  const std::size_t count = model.target_count(primitive);
  out = MorphTargetsData{};
  if (count == 0U) {
    return {};
  }
  if (count > g::kMaxShapeTargets || names.size() != count) {
    return failure_of(ImportError::GlbInvalid, where + " morph targets " + std::to_string(count) +
                                                   ", names " + std::to_string(names.size()));
  }
  bool any = false;
  MorphTargetsData set;
  set.vertex_count = static_cast<std::uint32_t>(vertices);
  for (std::size_t t = 0; t < count; ++t) {
    const std::string at = where + " morph target " + names[t];
    if (names[t].empty() || std::find(names.begin(), names.begin() + static_cast<std::ptrdiff_t>(t),
                                      names[t]) != names.begin() + static_cast<std::ptrdiff_t>(t)) {
      return failure_of(ImportError::GlbInvalid, at + " name");
    }
    std::vector<std::array<float, 3>> deltas;
    if (!model.read_target_positions(primitive, t, deltas) || deltas.size() != vertices) {
      return failure_of(ImportError::AttributeUnsupported, at + " POSITION");
    }
    MorphTargetData target;
    target.name = names[t];
    target.deltas.assign(vertices * g::kMorphDeltaBytes, std::byte{0});
    for (std::size_t v = 0; v < vertices; ++v) {
      const std::array<float, 3>& d = deltas[v];
      if (!std::isfinite(d[0]) || !std::isfinite(d[1]) || !std::isfinite(d[2])) {
        return failure_of(ImportError::VectorInvalid, at + " vertex " + std::to_string(v));
      }
      any = any || d[0] != 0.0F || d[1] != 0.0F || d[2] != 0.0F;
      const std::array<float, 3> e = engine_point(kExportBasis, d);
      put_bytes(target.deltas, v * g::kMorphDeltaBytes, e.data(), sizeof(e));
    }
    set.targets.push_back(std::move(target));
  }
  if (any) {
    out = std::move(set);
  }
  return {};
}

// ---- textures --------------------------------------------------------------

struct TextureSlotUse {
  std::string_view image{};
  TextureRole role{TextureRole::Color};
  std::span<const std::byte> bytes{};
};

} // namespace

std::string_view import_error_name(ImportError error) noexcept {
  static constexpr std::array<std::string_view, 28> kNames{"None",
                                                           "GlbInvalid",
                                                           "ExternalUri",
                                                           "JsonInvalid",
                                                           "BoneOrderInvalid",
                                                           "JointUnmatched",
                                                           "InverseBindInvalid",
                                                           "DrawUnmatched",
                                                           "PrimitiveInvalid",
                                                           "AttributeMissing",
                                                           "AttributeUnsupported",
                                                           "IndexOutOfRange",
                                                           "PaletteTooLarge",
                                                           "WeightsInvalid",
                                                           "MaterialRecordInvalid",
                                                           "ImageMissing",
                                                           "ImageNameInvalid",
                                                           "ImageConflict",
                                                           "ClustersInvalid",
                                                           "ClipChannelInvalid",
                                                           "ClipTimesInvalid",
                                                           "TangentMissing",
                                                           "TangentChannelsInvalid",
                                                           "VectorInvalid",
                                                           "ClipMaskInvalid",
                                                           "SocketsInvalid",
                                                           "ControlPointInvalid",
                                                           "CurveInvalid"};
  const auto index = static_cast<std::size_t>(error);
  return index < kNames.size() ? kNames.at(index) : std::string_view("Unknown");
}

CharacterImport import_character(std::string_view costume, const CharacterExportBytes& files) {
  CharacterImport result;
  const auto fail = [&result](ImportFailure failure) {
    CharacterImport failed;
    failed.failure = std::move(failure);
    result = std::move(failed);
    return result;
  };

  const parsers::JsonDocument clips(files.clips_json);
  if (!clips.ok()) {
    return fail(failure_of(ImportError::JsonInvalid, "clips"));
  }
  std::vector<std::string> order;
  if (ImportFailure f = read_bone_order(clips.root(), order); !f.ok()) {
    return fail(std::move(f));
  }
  const parsers::JsonDocument materials(files.materials_json);
  if (!materials.ok()) {
    return fail(failure_of(ImportError::JsonInvalid, "materials"));
  }
  std::map<std::uint32_t, MaterialRecord> records;
  if (ImportFailure f = read_material_records(materials.root(), records); !f.ok()) {
    return fail(std::move(f));
  }

  GltfModel model;
  const parsers::GltfLoad loaded = model.load(files.model_glb);
  if (loaded == parsers::GltfLoad::ExternalUri) {
    return fail(failure_of(ImportError::ExternalUri, model.detail()));
  }
  if (loaded != parsers::GltfLoad::Ok) {
    return fail(failure_of(ImportError::GlbInvalid, model.detail()));
  }

  result.generator = model.generator();
  std::vector<std::uint32_t> joint_bone;
  if (ImportFailure f = build_skeleton(model, order, result.skeleton, joint_bone); !f.ok()) {
    return fail(std::move(f));
  }

  // Primitives by source draw number.
  std::map<std::uint32_t, std::size_t> primitives;
  for (std::size_t p = 0; p < model.primitive_count(); ++p) {
    const std::optional<std::uint32_t> draw = source_draw_of(model.primitive_material_name(p));
    if (!draw) {
      return fail(failure_of(ImportError::DrawUnmatched,
                             "primitive " + std::to_string(p) + " material " +
                                 std::string(model.primitive_material_name(p))));
    }
    if (!primitives.emplace(*draw, p).second) {
      return fail(failure_of(ImportError::DrawUnmatched, draw_name(*draw)));
    }
  }
  for (const auto& [draw, record] : records) {
    const bool has_primitive = primitives.contains(draw);
    if (record.hidden == has_primitive) {
      return fail(failure_of(ImportError::DrawUnmatched, draw_name(draw)));
    }
    if (record.hidden) {
      result.hidden_draws.push_back(draw);
    }
  }
  for (const auto& [draw, primitive] : primitives) {
    if (!records.contains(draw)) {
      return fail(failure_of(ImportError::DrawUnmatched, draw_name(draw)));
    }
  }

  const std::string mesh_id = "model." + std::string(costume) + ".mesh";
  const std::string texture_prefix = "model." + std::string(costume) + std::string(kTextureIdInfix);
  MeshAssetData& mesh = result.mesh;
  const std::vector<std::string> target_names = model.target_names();
  std::vector<TextureSlotUse> slot_uses;
  bool any_position = false;
  Vec3 lo{};
  Vec3 hi{};
  for (const auto& [draw, primitive] : primitives) {
    const MaterialRecord& record = records.at(draw);
    const std::string where = draw_name(draw);
    VertexData v;
    if (ImportFailure f = read_primitive(model, primitive, record, where, v); !f.ok()) {
      return fail(std::move(f));
    }
    if (record.vertex_colour && !v.has_color) {
      return fail(failure_of(ImportError::AttributeMissing, where + " COLOR_0"));
    }
    if (record.btx1 && !v.has_uv1) {
      return fail(failure_of(ImportError::AttributeMissing, where + " TEXCOORD_1"));
    }
    for (const StageAnimation& stage : record.animation) {
      if (stage.stage == 1U && !v.has_uv1) {
        return fail(failure_of(ImportError::AttributeMissing, where + " TEXCOORD_1"));
      }
    }
    DrawBuild built;
    if (ImportFailure f = build_draw(v, joint_bone, where, built); !f.ok()) {
      return fail(std::move(f));
    }
    const auto n = static_cast<std::uint32_t>(mesh.draws.size());
    MorphTargetsData morph;
    if (ImportFailure f =
            read_targets(model, primitive, target_names, where, v.positions.size(), morph);
        !f.ok()) {
      return fail(std::move(f));
    }
    if (!morph.targets.empty()) {
      morph.group = static_cast<std::uint32_t>(mesh.groups.size());
      built.group.morph_set = static_cast<std::uint32_t>(result.morph_sets.size());
      result.morph_sets.push_back(std::move(morph));
    }
    for (const StageAnimation& stage : record.animation) {
      for (std::size_t c = 0; c < 2U; ++c) {
        mesh.track_bindings.push_back({stage.curves.at(c), stage.parameters.at(c), n});
      }
    }
    built.group.first_draw = n;
    built.draw.material = n;
    built.draw.bone_map = static_cast<std::uint32_t>(mesh.bone_maps.size());
    built.draw.visibility = record.group_word;
    mesh.groups.push_back(std::move(built.group));
    mesh.draws.push_back(built.draw);
    mesh.bone_maps.push_back(std::move(built.bone_map));
    for (const std::array<float, 3>& p : v.positions) {
      const Vec3 q{p[0], p[1], p[2]};
      if (!any_position) {
        lo = q;
        hi = q;
        any_position = true;
      }
      lo = {std::min(lo.x, q.x), std::min(lo.y, q.y), std::min(lo.z, q.z)};
      hi = {std::max(hi.x, q.x), std::max(hi.y, q.y), std::max(hi.z, q.z)};
    }
    result.source_draws.push_back(draw);

    // Material and its textures.
    ExportedMaterial material;
    material.constants = record.constants;
    material.vertex_color = record.vertex_colour;
    material.alpha = record.alpha;
    material.alpha_reference = record.alpha_reference;
    material.alpha_of = record.alpha_of;
    material.feature = record.feature_effective;
    const auto use = [&](const std::optional<SlotRecord>& slot, parsers::MaterialTexture which,
                         TextureRole role, std::string& id) -> ImportFailure {
      if (!slot) {
        return {};
      }
      const std::optional<std::span<const std::byte>> bytes =
          model.material_image(primitive, which);
      if (!bytes) {
        return failure_of(ImportError::ImageMissing, where + " " + slot->image);
      }
      id = texture_prefix + lower_ascii(slot->image);
      if (content::validate_asset_id(id) != content::AssetIdError::None) {
        return failure_of(ImportError::ImageNameInvalid, where + " " + slot->image);
      }
      slot_uses.push_back({slot->image, role, *bytes});
      return {};
    };
    if (ImportFailure f = use(record.btx0, parsers::MaterialTexture::BaseColor, TextureRole::Color,
                              material.base_color);
        !f.ok()) {
      return fail(std::move(f));
    }
    if (ImportFailure f = use(record.nmap, parsers::MaterialTexture::Normal, TextureRole::Normal,
                              material.normal);
        !f.ok()) {
      return fail(std::move(f));
    }
    if (ImportFailure f = use(record.amoc, parsers::MaterialTexture::Occlusion, TextureRole::Packed,
                              material.occlusion_reflectance);
        !f.ok()) {
      return fail(std::move(f));
    }
    if (record.btx1 && record.btx0 && record.btx0->image == record.btx1->image) {
      material.base_color_1 = material.base_color;
    } else if (record.btx1) {
      const auto file =
          std::find_if(files.images.begin(), files.images.end(), [&](const ExportedImageFile& f) {
            return f.path == record.btx1->exported_file;
          });
      if (file == files.images.end()) {
        return fail(
            failure_of(ImportError::ImageMissing, where + " BTX1 " + record.btx1->exported_file));
      }
      material.base_color_1 = texture_prefix + lower_ascii(record.btx1->image);
      if (content::validate_asset_id(material.base_color_1) != content::AssetIdError::None) {
        return fail(failure_of(ImportError::ImageNameInvalid, where + " " + record.btx1->image));
      }
      slot_uses.push_back({record.btx1->image, TextureRole::Color, file->bytes});
    }
    result.materials.push_back(std::move(material));
  }

  // Textures, one per image name.
  std::map<std::string, ImportedTexture> textures;
  for (const TextureSlotUse& slot : slot_uses) {
    const std::string id = texture_prefix + lower_ascii(slot.image);
    const auto [it, inserted] = textures.try_emplace(id);
    if (inserted) {
      it->second.id = id;
      it->second.role = slot.role;
      it->second.png.assign(slot.bytes.begin(), slot.bytes.end());
      continue;
    }
    if (it->second.role != slot.role || !std::equal(it->second.png.begin(), it->second.png.end(),
                                                    slot.bytes.begin(), slot.bytes.end())) {
      return fail(failure_of(ImportError::ImageConflict, std::string(slot.image)));
    }
  }
  for (auto& [id, texture] : textures) {
    result.textures.push_back(std::move(texture));
  }

  mesh.material_count = static_cast<std::uint32_t>(mesh.draws.size());
  mesh.skeleton_id = mesh_id + ".skeleton";
  mesh.bounds_min = {static_cast<float>(lo.x), static_cast<float>(lo.y), static_cast<float>(lo.z)};
  mesh.bounds_max = {static_cast<float>(hi.x), static_cast<float>(hi.y), static_cast<float>(hi.z)};
  const Vec3 center = (lo + hi) * 0.5;
  mesh.center = {static_cast<float>(center.x), static_cast<float>(center.y),
                 static_cast<float>(center.z)};
  double radius = 0.0;
  for (const MeshGroupData& group : mesh.groups) {
    for (std::size_t i = 0; i < group.vertex_count; ++i) {
      std::array<float, 3> p{};
      std::memcpy(p.data(), group.stream0.data() + (i * group.layout.streams[0].stride), 12);
      const Vec3 d = Vec3{p[0], p[1], p[2]} - center;
      radius = std::max(radius, std::sqrt(dot(d, d)));
    }
  }
  mesh.radius = static_cast<float>(radius);
  if (const ClusterFailure clustered = build_clusters(mesh); !clustered.ok()) {
    return fail(failure_of(ImportError::ClustersInvalid,
                           "error " + std::to_string(static_cast<unsigned>(clustered.error)) +
                               " draw " + std::to_string(clustered.draw)));
  }
  write_morph_normal_deltas(mesh, result.morph_sets);
  return result;
}

std::vector<std::string> exported_image_files(std::span<const std::byte> materials_json) {
  std::vector<std::string> files;
  const parsers::JsonDocument materials(materials_json);
  std::map<std::uint32_t, MaterialRecord> records;
  if (!materials.ok() || !read_material_records(materials.root(), records).ok()) {
    return files;
  }
  for (const auto& [draw, record] : records) {
    if (!record.hidden && record.btx1 &&
        (!record.btx0 || record.btx0->image != record.btx1->image)) {
      files.push_back(record.btx1->exported_file);
    }
  }
  std::sort(files.begin(), files.end());
  files.erase(std::unique(files.begin(), files.end()), files.end());
  return files;
}

TextureImportFailure import_texture(std::span<const std::byte> png, TextureRole role,
                                    TextureAssetData& out) {
  out = TextureAssetData{};
  TextureImportFailure failure;
  Rgba8Image image;
  failure.png = decode_png(png, image);
  if (!failure.png.ok()) {
    return failure;
  }
  if (image.width == 0U || image.height == 0U || image.width > rendering::kMaxTextureExtent ||
      image.height > rendering::kMaxTextureExtent) {
    failure.extent_invalid = true;
    return failure;
  }
  const bool normal = role == TextureRole::Normal;
  const rendering::TextureFormat format = normal ? rendering::TextureFormat::R8G8B8A8Unorm
                                                 : rendering::TextureFormat::R16G16B16A16Float;
  const WorkingSpace space = normal                       ? WorkingSpace::Bytes
                             : role == TextureRole::Color ? WorkingSpace::Srgb
                                                          : WorkingSpace::Linear;
  const std::vector<WorkingImage> chain = working_mips(working_image(image, space));
  TextureAssetData built;
  built.width = image.width;
  built.height = image.height;
  built.faces = 1;
  built.format = format;
  built.dimension = rendering::TextureAssetDimension::Texture2D;
  built.flags = 0U;
  built.mip_levels = static_cast<std::uint32_t>(chain.size());
  built.subresources.resize(chain.size());
  const rhi::Format rhi_format = rendering::to_rhi_format(format);
  for (std::size_t level = 0; level < chain.size(); ++level) {
    SubresourceData& sub = built.subresources[level];
    sub.row_pitch = rhi::row_bytes(rhi_format, chain[level].width);
    sub.bytes = normal ? byte_texels(chain[level]) : half_texels(chain[level]);
  }
  out = std::move(built);
  return failure;
}

// ---- clips ------------------------------------------------------------------

namespace {

constexpr double kKeyTimeTolerance = 0.000002;
constexpr double kPi = 3.14159265358979323846;
constexpr std::uint64_t kFnvOffsetBasis = 0xcbf29ce484222325ULL;
constexpr std::uint64_t kFnvPrime = 0x100000001b3ULL;

struct EventKindName {
  std::string_view name{};
  animation::ClipEventKind kind{};
};
constexpr std::array<EventKindName, 6> kEventKinds{{
    {"SE", animation::ClipEventKind::Se},
    {"VO", animation::ClipEventKind::Vo},
    {"FACE", animation::ClipEventKind::Fac},
    {"CANCEL", animation::ClipEventKind::Can},
    {"KAKUTO", animation::ClipEventKind::Kak},
    {"VIS", animation::ClipEventKind::Vis},
}};

std::optional<std::uint64_t> hex_key(std::string_view key) {
  if (!key.starts_with("0x") || key.size() <= 2U || key.size() > 10U) {
    return std::nullopt;
  }
  std::uint64_t value = 0;
  for (const char c : key.substr(2)) {
    std::uint64_t digit = 0;
    if (c >= '0' && c <= '9') {
      digit = static_cast<std::uint64_t>(c - '0');
    } else if (c >= 'a' && c <= 'f') {
      digit = static_cast<std::uint64_t>(c - 'a') + 10U;
    } else if (c >= 'A' && c <= 'F') {
      digit = static_cast<std::uint64_t>(c - 'A') + 10U;
    } else {
      return std::nullopt;
    }
    value = (value * 16U) + digit;
  }
  return value;
}

ImportFailure read_event(const JsonValue& value, const std::string& where,
                         animation::ClipEventRecord& out) {
  const auto bad = [&](std::string_view field) {
    return failure_of(ImportError::JsonInvalid, where + "." + std::string(field));
  };
  if (!value.is_object()) {
    return bad("");
  }
  if (const std::optional<std::string> key =
          unknown_key(value, {"kind", "time", "end_time", "words"})) {
    return bad(*key);
  }
  const std::optional<std::string_view> kind = value.member("kind").as_string();
  const auto found = std::find_if(kEventKinds.begin(), kEventKinds.end(),
                                  [&](const EventKindName& k) { return kind && k.name == *kind; });
  if (found == kEventKinds.end()) {
    return bad("kind");
  }
  out = animation::ClipEventRecord{};
  out.kind = static_cast<std::uint32_t>(found->kind);
  const std::optional<std::int64_t> time = value.member("time").as_int();
  if (!time || *time < 0 || *time > INT32_MAX) {
    return bad("time");
  }
  out.start = static_cast<std::int32_t>(*time);
  const JsonValue end = value.member("end_time");
  if (end.present() && !end.is_null()) {
    const std::optional<std::int64_t> end_time = end.as_int();
    if (!end_time || *end_time < -1 || *end_time > INT32_MAX) {
      return bad("end_time");
    }
    out.end = static_cast<std::int32_t>(*end_time);
  } else {
    out.end = -1;
  }
  std::vector<std::pair<std::uint64_t, std::uint32_t>> words;
  const JsonValue word_object = value.member("words");
  bool words_ok = !word_object.present() || word_object.is_object();
  word_object.for_each_member([&](std::string_view key, const JsonValue& word) {
    const std::optional<std::uint64_t> offset = hex_key(key);
    const std::optional<std::int64_t> number = word.as_int();
    if (!offset || !number || *number < INT32_MIN ||
        *number > static_cast<std::int64_t>(UINT32_MAX)) {
      words_ok = false;
      return;
    }
    words.emplace_back(*offset, static_cast<std::uint32_t>(*number));
  });
  if (!words_ok || words.size() > animation::kClipEventWords) {
    return bad("words");
  }
  std::sort(words.begin(), words.end());
  for (std::size_t w = 0; w < words.size(); ++w) {
    if (w > 0U && words[w].first == words[w - 1U].first) {
      return bad("words");
    }
    out.words.at(w) = words[w].second;
  }
  out.word_count = static_cast<std::uint32_t>(words.size());
  return {};
}

std::optional<std::optional<std::uint32_t>> optional_frames(const JsonValue& value) {
  if (!value.present() || value.is_null()) {
    return std::optional<std::uint32_t>{};
  }
  const std::optional<std::uint64_t> frames = value.as_uint();
  if (!frames || *frames > UINT32_MAX) {
    return std::nullopt;
  }
  return std::optional<std::uint32_t>{static_cast<std::uint32_t>(*frames)};
}

using Quat = std::array<double, 4>;

Quat product(const Quat& a, const Quat& b) {
  return {(a[3] * b[0]) + (a[0] * b[3]) + (a[1] * b[2]) - (a[2] * b[1]),
          (a[3] * b[1]) - (a[0] * b[2]) + (a[1] * b[3]) + (a[2] * b[0]),
          (a[3] * b[2]) + (a[0] * b[1]) - (a[1] * b[0]) + (a[2] * b[3]),
          (a[3] * b[3]) - (a[0] * b[0]) - (a[1] * b[1]) - (a[2] * b[2])};
}

Quat inverse(const Quat& q) {
  const double n = (q[0] * q[0]) + (q[1] * q[1]) + (q[2] * q[2]) + (q[3] * q[3]);
  return {-q[0] / n, -q[1] / n, -q[2] / n, q[3] / n};
}

Quat normalized(const Quat& q) {
  const double n = std::sqrt((q[0] * q[0]) + (q[1] * q[1]) + (q[2] * q[2]) + (q[3] * q[3]));
  return {q[0] / n, q[1] / n, q[2] / n, q[3] / n};
}

void append_floats(std::vector<std::byte>& out, std::span<const float> values) {
  const std::size_t at = out.size();
  out.resize(at + (values.size() * sizeof(float)));
  std::memcpy(out.data() + at, values.data(), values.size() * sizeof(float));
}

// Contract 11's list form: a table with no root `rate`, every clip stating
// its own; every bone animated, no mask, no event, no offsets, a clip
// looping when its stored repeat word is 1.
ImportFailure read_list_table(const JsonValue& root, ClipTable& out) {
  if (const std::optional<std::string> key =
          unknown_key(root, {"rig", "source", "bones", "note", "clips"})) {
    return failure_of(ImportError::JsonInvalid, "clips." + *key);
  }
  for (const std::string_view text : {"rig", "source", "note"}) {
    if (!root.member(text).as_string()) {
      return failure_of(ImportError::JsonInvalid, "clips." + std::string(text));
    }
  }
  ClipTable table;
  if (ImportFailure f = read_bone_order(root, table.bones); !f.ok()) {
    return f;
  }
  table.animated = table.bones;
  const JsonValue clips = root.member("clips");
  if (!clips.is_array() || clips.array_size() == 0U) {
    return failure_of(ImportError::JsonInvalid, "clips.clips");
  }
  for (std::size_t c = 0; c < clips.array_size(); ++c) {
    const JsonValue value = clips.element(c);
    const std::string where = "clips.clips." + std::to_string(c);
    const auto bad = [&](std::string_view field) {
      return failure_of(ImportError::JsonInvalid, where + "." + std::string(field));
    };
    if (const std::optional<std::string> key =
            unknown_key(value, {"name", "file", "frames", "rate", "word_0x10", "source_repeat_word",
                                "loop_policy", "keys", "last_key_s", "error_mm"})) {
      return bad(*key);
    }
    const std::optional<std::string_view> name = value.member("name").as_string();
    const std::optional<std::string_view> file = value.member("file").as_string();
    const std::optional<std::uint64_t> frames = value.member("frames").as_uint();
    const std::optional<double> rate = value.member("rate").as_number();
    if (!value.is_object() || !name || name->empty()) {
      return bad("name");
    }
    if (!file || file->empty() || file->find('/') != std::string_view::npos ||
        file->find('\\') != std::string_view::npos || *file == "." || *file == "..") {
      return bad("file");
    }
    if (!frames || *frames == 0U || *frames > 1000000U) {
      return bad("frames");
    }
    if (!rate || !(*rate > 0.0) || *rate > 1000.0 || *rate != std::floor(*rate) ||
        (table.rate != 0U && static_cast<std::uint32_t>(*rate) != table.rate)) {
      return bad("rate");
    }
    if (value.member("keys").as_uint() != frames) {
      return bad("keys");
    }
    for (const std::string_view number : {"last_key_s", "error_mm"}) {
      if (!value.member(number).as_number()) {
        return bad(number);
      }
    }
    // The stored repeat word: 1 wraps at the end, 0 holds the last key.
    const std::optional<std::uint64_t> word = value.member("source_repeat_word").as_uint();
    if (!word || *word > 1U) {
      return bad("source_repeat_word");
    }
    if (value.member("word_0x10").as_uint() != word) {
      return bad("word_0x10");
    }
    const JsonValue policy = value.member("loop_policy");
    if (!policy.is_object()) {
      return bad("loop_policy");
    }
    if (const std::optional<std::string> key =
            unknown_key(policy, {"resolved", "rule", "source", "untraced"})) {
      return bad("loop_policy." + *key);
    }
    for (const std::string_view text : {"rule", "source"}) {
      if (!policy.member(text).as_string()) {
        return bad("loop_policy." + std::string(text));
      }
    }
    if (policy.member("untraced").present() && !policy.member("untraced").as_string()) {
      return bad("loop_policy.untraced");
    }
    if (policy.member("resolved").as_string() !=
        std::optional<std::string_view>(*word == 1U ? "loop" : "once")) {
      return bad("loop_policy.resolved");
    }
    table.rate = static_cast<std::uint32_t>(*rate);
    ExportedClip clip;
    clip.name = std::string(*name);
    clip.file = std::string(*file);
    clip.frames = static_cast<std::uint32_t>(*frames);
    clip.loops = *word == 1U;
    table.clips.push_back(std::move(clip));
  }
  out = std::move(table);
  return {};
}

} // namespace

ImportFailure read_clip_table(std::span<const std::byte> clips_json, ClipTable& out) {
  out = ClipTable{};
  const parsers::JsonDocument document(clips_json);
  if (!document.ok()) {
    return failure_of(ImportError::JsonInvalid, "clips");
  }
  const JsonValue root = document.root();
  if (!root.is_object()) {
    return failure_of(ImportError::JsonInvalid, "clips");
  }
  if (!root.member("rate").present()) {
    return read_list_table(root, out);
  }
  if (const std::optional<std::string> key =
          unknown_key(root, {"rig", "rate", "bones", "animated", "notes", "clips"})) {
    return failure_of(ImportError::JsonInvalid, "clips." + *key);
  }
  const std::optional<std::uint64_t> rate = root.member("rate").as_uint();
  if (!rate || *rate == 0U || *rate > 1000U) {
    return failure_of(ImportError::JsonInvalid, "clips.rate");
  }
  ClipTable table;
  table.rate = static_cast<std::uint32_t>(*rate);
  if (ImportFailure f = read_bone_order(root, table.bones); !f.ok()) {
    return f;
  }
  const JsonValue animated = root.member("animated");
  if (!animated.is_array()) {
    return failure_of(ImportError::JsonInvalid, "clips.animated");
  }
  for (std::size_t a = 0; a < animated.array_size(); ++a) {
    const std::optional<std::string_view> name = animated.element(a).as_string();
    if (!name || std::find(table.bones.begin(), table.bones.end(), *name) == table.bones.end()) {
      return failure_of(ImportError::JsonInvalid, "clips.animated." + std::to_string(a));
    }
    table.animated.emplace_back(*name);
  }
  const JsonValue clips = root.member("clips");
  if (!clips.is_array()) {
    return failure_of(ImportError::JsonInvalid, "clips.clips");
  }
  for (std::size_t c = 0; c < clips.array_size(); ++c) {
    const JsonValue value = clips.element(c);
    const std::string where = "clips.clips." + std::to_string(c);
    const auto bad = [&](std::string_view field) {
      return failure_of(ImportError::JsonInvalid, where + "." + std::string(field));
    };
    if (!value.is_object()) {
      return bad("");
    }
    if (const std::optional<std::string> key =
            unknown_key(value, {"name", "file", "frames", "offsets", "mask", "loop", "blend_in",
                                "blend_out", "events", "error_mm"})) {
      return bad(*key);
    }
    ExportedClip clip;
    const JsonValue mask = value.member("mask");
    if (!mask.is_array() || mask.array_size() != table.bones.size()) {
      return failure_of(ImportError::ClipMaskInvalid, where + ".mask");
    }
    for (std::size_t b = 0; b < mask.array_size(); ++b) {
      const std::optional<std::uint64_t> word = mask.element(b).as_uint();
      if (!word || *word > UINT32_MAX) {
        return failure_of(ImportError::ClipMaskInvalid, where + ".mask." + std::to_string(b));
      }
      clip.mask.push_back(static_cast<std::uint32_t>(*word));
    }
    const std::optional<std::string_view> name = value.member("name").as_string();
    const std::optional<std::string_view> file = value.member("file").as_string();
    const std::optional<std::uint64_t> frames = value.member("frames").as_uint();
    const std::optional<bool> offsets = value.member("offsets").as_bool();
    if (!name || name->empty()) {
      return bad("name");
    }
    if (!file || file->empty() || file->find('/') != std::string_view::npos ||
        file->find('\\') != std::string_view::npos || *file == "." || *file == "..") {
      return bad("file");
    }
    if (!frames || *frames == 0U || *frames > 1000000U) {
      return bad("frames");
    }
    if (!offsets) {
      return bad("offsets");
    }
    clip.name = std::string(*name);
    clip.file = std::string(*file);
    clip.frames = static_cast<std::uint32_t>(*frames);
    clip.offsets = *offsets;
    const JsonValue loop = value.member("loop");
    if (loop.is_null()) {
      clip.loops = std::nullopt;
    } else if (loop.as_bool().has_value()) {
      clip.loops = loop.as_bool();
    } else {
      return bad("loop");
    }
    const auto blend_in = optional_frames(value.member("blend_in"));
    const auto blend_out = optional_frames(value.member("blend_out"));
    if (!blend_in) {
      return bad("blend_in");
    }
    if (!blend_out) {
      return bad("blend_out");
    }
    clip.blend_in_frames = *blend_in;
    clip.blend_out_frames = *blend_out;
    const JsonValue events = value.member("events");
    if (!events.is_array()) {
      return bad("events");
    }
    for (std::size_t e = 0; e < events.array_size(); ++e) {
      animation::ClipEventRecord event{};
      if (ImportFailure f =
              read_event(events.element(e), where + ".events." + std::to_string(e), event);
          !f.ok()) {
        return f;
      }
      clip.events.push_back(event);
    }
    std::stable_sort(clip.events.begin(), clip.events.end(),
                     [](const animation::ClipEventRecord& x, const animation::ClipEventRecord& y) {
                       return x.start < y.start;
                     });
    table.clips.push_back(std::move(clip));
  }
  out = std::move(table);
  return {};
}

std::uint64_t bone_order_hash(std::span<const std::string> bones) noexcept {
  std::uint64_t hash = kFnvOffsetBasis;
  for (const std::string& name : bones) {
    for (const char c : name) {
      hash ^= static_cast<std::uint8_t>(c);
      hash *= kFnvPrime;
    }
    hash *= kFnvPrime; // the zero byte: hash ^= 0, then the multiply
  }
  return hash;
}

ClipImport import_clip(const ClipTable& table, const ExportedClip& record,
                       std::span<const std::byte> clip_glb) {
  ClipImport result;
  const auto fail = [&result](ImportFailure failure) {
    ClipImport failed;
    failed.failure = std::move(failure);
    result = std::move(failed);
    return result;
  };
  GltfModel model;
  const parsers::GltfLoad loaded = model.load(clip_glb, false);
  if (loaded == parsers::GltfLoad::ExternalUri) {
    return fail(failure_of(ImportError::ExternalUri, record.file + " " + model.detail()));
  }
  if (loaded != parsers::GltfLoad::Ok) {
    return fail(failure_of(ImportError::GlbInvalid, record.file + " " + model.detail()));
  }
  std::vector<parsers::AnimationChannel> channels;
  if (!model.animation_channels(channels)) {
    return fail(failure_of(ImportError::ClipChannelInvalid, record.file + " " + model.detail()));
  }
  std::map<std::string, parsers::NodeTransform, std::less<>> rests;
  for (const GltfModel::NamedNode& node : model.named_nodes()) {
    rests.emplace(node.name, node.rest);
  }
  ClipAssetData& clip = result.clip;
  clip.bone_count = static_cast<std::uint32_t>(table.bones.size());
  clip.skeleton_names_hash = bone_order_hash(table.bones);
  clip.rate = static_cast<float>(table.rate);
  clip.end = static_cast<float>(record.frames - 1U);
  clip.interpolation = animation::ClipInterpolation::Linear;
  clip.loops = record.loops;
  if (record.blend_in_frames) {
    clip.blend_in_seconds =
        static_cast<float>(static_cast<double>(*record.blend_in_frames) / table.rate);
  }
  if (record.blend_out_frames) {
    clip.blend_out_seconds =
        static_cast<float>(static_cast<double>(*record.blend_out_frames) / table.rate);
  }
  clip.events = record.events;
  std::vector<float> frames(record.frames);
  for (std::uint32_t k = 0; k < record.frames; ++k) {
    frames[k] = static_cast<float>(k);
  }
  for (std::uint32_t bone = 0; bone < table.bones.size(); ++bone) {
    const std::string& name = table.bones[bone];
    if (std::find(table.animated.begin(), table.animated.end(), name) == table.animated.end()) {
      continue;
    }
    const std::string where = record.file + " bone " + name;
    const auto rest_found = rests.find(name);
    if (rest_found == rests.end()) {
      return fail(failure_of(ImportError::ClipChannelInvalid, where + " has no node"));
    }
    const parsers::NodeTransform& rest = rest_found->second;
    ClipTrackData track;
    track.bone = bone;
    track.rotation.encoding = animation::ClipKeyEncoding::Float4;
    track.translation.encoding = animation::ClipKeyEncoding::Float3;
    track.scale.encoding = animation::ClipKeyEncoding::Float3;
    if (record.offsets) {
      track.rotation.constant = {0.0F, 0.0F, 0.0F, 1.0F};
      track.scale.constant = {1.0F, 1.0F, 1.0F, 0.0F};
    } else {
      const std::array<float, 3> translation = engine_point(kExportBasis, rest.translation);
      const std::array<float, 3> scale = engine_scale(rest.scale);
      track.rotation.constant = engine_rotation(rest.rotation);
      track.translation.constant = {translation[0], translation[1], translation[2], 0.0F};
      track.scale.constant = {scale[0], scale[1], scale[2], 0.0F};
    }
    for (const parsers::AnimationChannel& channel : channels) {
      if (channel.node != name) {
        continue;
      }
      if (!channel.linear) {
        return fail(failure_of(ImportError::ClipChannelInvalid, where + " not linear"));
      }
      if (channel.times.size() != record.frames) {
        return fail(failure_of(ImportError::ClipTimesInvalid, where + " key count"));
      }
      for (std::size_t k = 0; k < channel.times.size(); ++k) {
        const double expected = static_cast<double>(k) / table.rate;
        if (!std::isfinite(channel.times[k]) ||
            std::abs(static_cast<double>(channel.times[k]) - expected) >
                std::max(kKeyTimeTolerance,
                         2.0 *
                             static_cast<double>(std::nextafter(static_cast<float>(expected),
                                                                std::numeric_limits<float>::max()) -
                                                 static_cast<float>(expected)))) {
          return fail(
              failure_of(ImportError::ClipTimesInvalid, where + " key " + std::to_string(k)));
        }
      }
      ClipChannelData* target = nullptr;
      std::vector<float> values = channel.values;
      switch (channel.path) {
      case parsers::ChannelPath::Rotation:
        target = &track.rotation;
        if (record.offsets) {
          const Quat rest_inverse =
              inverse({rest.rotation[0], rest.rotation[1], rest.rotation[2], rest.rotation[3]});
          for (std::size_t k = 0; k + 3U < values.size(); k += 4U) {
            const Quat delta = normalized(
                product({values[k], values[k + 1U], values[k + 2U], values[k + 3U]}, rest_inverse));
            for (std::size_t c = 0; c < 4U; ++c) {
              values[k + c] = static_cast<float>(delta.at(c));
            }
          }
        }
        break;
      case parsers::ChannelPath::Translation:
        target = &track.translation;
        if (record.offsets) {
          for (std::size_t k = 0; k + 2U < values.size(); k += 3U) {
            for (std::size_t c = 0; c < 3U; ++c) {
              values[k + c] -= rest.translation.at(c);
            }
          }
        }
        break;
      case parsers::ChannelPath::Scale:
        target = &track.scale;
        if (record.offsets) {
          for (std::size_t c = 0; c < 3U; ++c) {
            if (rest.scale.at(c) == 0.0F) {
              return fail(failure_of(ImportError::ClipChannelInvalid, where + " zero rest scale"));
            }
          }
          for (std::size_t k = 0; k + 2U < values.size(); k += 3U) {
            for (std::size_t c = 0; c < 3U; ++c) {
              values[k + c] /= rest.scale.at(c);
            }
          }
        }
        break;
      }
      // The keys in the engine's frame; a delta changes as its pose and
      // rest do, the change commuting with the product and the difference.
      const std::size_t width = channel.path == parsers::ChannelPath::Rotation ? 4U : 3U;
      for (std::size_t k = 0; k + width - 1U < values.size(); k += width) {
        if (channel.path == parsers::ChannelPath::Rotation) {
          const std::array<float, 4> q =
              engine_rotation({values[k], values[k + 1U], values[k + 2U], values[k + 3U]});
          std::copy(q.begin(), q.end(), values.begin() + static_cast<std::ptrdiff_t>(k));
        } else {
          const std::array<float, 3> in{values[k], values[k + 1U], values[k + 2U]};
          const std::array<float, 3> e = channel.path == parsers::ChannelPath::Scale
                                             ? engine_scale(in)
                                             : engine_point(kExportBasis, in);
          std::copy(e.begin(), e.end(), values.begin() + static_cast<std::ptrdiff_t>(k));
        }
      }
      target->times = frames;
      target->values.clear();
      append_floats(target->values, values);
    }
    if (name == kDirectionLabelBone) {
      for (std::size_t k = 0; k + 3U < track.rotation.values.size() / sizeof(float); k += 4U) {
        std::array<float, 4> q{};
        std::memcpy(q.data(), track.rotation.values.data() + (k * sizeof(float)), sizeof(q));
        const double length =
            std::sqrt((static_cast<double>(q[0]) * q[0]) + (static_cast<double>(q[1]) * q[1]) +
                      (static_cast<double>(q[2]) * q[2]) + (static_cast<double>(q[3]) * q[3]));
        const double w = std::min(1.0, std::abs(static_cast<double>(q[3])) / length);
        result.direction_label_degrees =
            std::max(result.direction_label_degrees, 2.0 * std::acos(w) * 180.0 / kPi);
      }
      track.rotation.times.clear();
      track.rotation.values.clear();
      track.rotation.constant = {0.0F, 0.0F, 0.0F, 1.0F};
    }
    clip.tracks.push_back(std::move(track));
  }
  return result;
}

ImportFailure check_clip_mask(const ExportedClip& record, std::span<const float> upper) {
  if (record.mask.size() != upper.size()) {
    return failure_of(ImportError::ClipMaskInvalid, record.name + " mask length");
  }
  for (std::size_t b = 0; b < upper.size(); ++b) {
    const bool present = (record.mask[b] & 1U) != 0U;
    const bool upper_bit = (record.mask[b] & 2U) != 0U;
    if (!present || (upper[b] != 0.0F && upper[b] != 1.0F) || upper_bit != (upper[b] == 1.0F)) {
      return failure_of(ImportError::ClipMaskInvalid, record.name + " bone " + std::to_string(b));
    }
  }
  return {};
}

} // namespace bw::content_converter

#include "bw/content_converter/curve_clip.hpp"

#include "bw/animation/clip_asset.hpp"
#include "bw/content_converter/asset_data.hpp"

#include "character_import_parsers.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of curve_clip.hpp.
//
// Readings of the header that the code encodes: the root's keys and
// values are checked before any curve, curves in file order; a key's
// frame is computed in double and rounded to float once.
namespace bw::content_converter {

namespace {

using parsers::JsonValue;

constexpr double kEndTolerance = 0.0001;
constexpr double kKeyTimeTolerance = 0.000002;

ImportFailure bad(const std::string& where) {
  return ImportFailure{ImportError::CurveInvalid, "curves." + where};
}

std::optional<std::string> unknown(const JsonValue& value,
                                   std::initializer_list<std::string_view> keys) {
  std::optional<std::string> found;
  value.for_each_member([&](std::string_view key, const JsonValue& /*member*/) {
    if (!found && std::find(keys.begin(), keys.end(), key) == keys.end()) {
      found = std::string(key);
    }
  });
  return found;
}

// The keys `keys` exactly; empty on success, else the failing key.
std::string exact(const JsonValue& value, std::initializer_list<std::string_view> keys) {
  if (!value.is_object()) {
    return "object";
  }
  if (const std::optional<std::string> key = unknown(value, keys)) {
    return *key;
  }
  for (const std::string_view key : keys) {
    if (!value.member(key).present()) {
      return std::string(key);
    }
  }
  return {};
}

// The path of a nested object's failing key: `at` + "." + the key, or
// `at` alone when the value is not an object.
std::string nested(const JsonValue& value, const std::string& at,
                   std::initializer_list<std::string_view> keys) {
  const std::string key = exact(value, keys);
  if (key.empty()) {
    return {};
  }
  return key == "object" ? at : at + "." + key;
}

ImportFailure read_track(const JsonValue& curve, const std::string& name, CurveClipKind kind,
                         double rate, float end, CurveClip& out) {
  const std::string at = "curves." + name + ".";
  const bool shape = kind == CurveClipKind::Shape;
  const std::string key =
      shape ? exact(curve, {"kind", "target", "interpolation", "flags", "times_s", "values"})
            : exact(curve,
                    {"kind", "target", "parameter", "interpolation", "flags", "times_s", "values"});
  if (!key.empty()) {
    return bad(at + key);
  }
  if (curve.member("kind").as_string() !=
      std::optional<std::string_view>{shape ? "morph_target" : "material_parameter"}) {
    return bad(at + "kind");
  }
  if (curve.member("interpolation").as_string() != std::optional<std::string_view>{"LINEAR"}) {
    return bad(at + "interpolation");
  }
  const JsonValue flags = curve.member("flags");
  if (const std::string failing =
          nested(flags, at + "flags", {"morph_target", "material", "type_flags"});
      !failing.empty()) {
    return bad(failing);
  }
  if (flags.member("morph_target").as_bool() != std::optional<bool>{shape}) {
    return bad(at + "flags.morph_target");
  }
  if (!flags.member("material").as_bool()) {
    return bad(at + "flags.material");
  }
  if (!flags.member("type_flags").as_uint()) {
    return bad(at + "flags.type_flags");
  }
  CurveTrack track;
  track.name = name;
  if (shape) {
    if (curve.member("target").as_string() != std::optional<std::string_view>{name}) {
      return bad(at + "target");
    }
    track.target = name;
  } else {
    const JsonValue target = curve.member("target");
    if (const std::string failing =
            nested(target, at + "target", {"channel", "component", "stage"});
        !failing.empty()) {
      return bad(failing);
    }
    const std::optional<std::string_view> channel = target.member("channel").as_string();
    const std::optional<std::string_view> component = target.member("component").as_string();
    const std::optional<std::uint64_t> stage = target.member("stage").as_uint();
    if (!channel || channel->empty()) {
      return bad(at + "target.channel");
    }
    if (!component || (*component != "c0" && *component != "c1")) {
      return bad(at + "target.component");
    }
    if (!stage || *stage > 1U) {
      return bad(at + "target.stage");
    }
    if (name != std::string(*channel) + "." + std::string(*component)) {
      return bad(at + "target");
    }
    track.stage = static_cast<std::uint32_t>(*stage);
    track.component = *component == "c0" ? 0U : 1U;
    track.parameter =
        "texcoord" + std::to_string(track.stage) + "_offset_" + (track.component == 0U ? "u" : "v");
    if (curve.member("parameter").as_string() != std::optional<std::string_view>{track.parameter}) {
      return bad(at + "parameter");
    }
  }
  const JsonValue times = curve.member("times_s");
  const JsonValue values = curve.member("values");
  if (!times.is_array() || times.array_size() == 0U || values.array_size() != times.array_size()) {
    return bad(at + "times_s");
  }
  ClipWeightTrackData weights;
  weights.name = name;
  weights.channel.encoding = animation::ClipKeyEncoding::Float1;
  double previous = -1.0;
  for (std::size_t k = 0; k < times.array_size(); ++k) {
    const std::optional<double> t = times.element(k).as_number();
    const std::optional<double> v = values.element(k).as_number();
    if (!t || !std::isfinite(*t) || *t < 0.0 || *t <= previous) {
      return bad(at + "times_s." + std::to_string(k));
    }
    if (!v || !std::isfinite(*v)) {
      return bad(at + "values." + std::to_string(k));
    }
    previous = *t;
    // The frame nearest the stored time; a key the file's float seconds
    // carry just past the end is the end's.
    auto frame = static_cast<float>(*t * rate);
    if (frame > end && (*t * rate) - static_cast<double>(end) <= kKeyTimeTolerance * rate) {
      frame = end;
    }
    if (frame > end || (!weights.channel.times.empty() && frame <= weights.channel.times.back())) {
      return bad(at + "times_s." + std::to_string(k));
    }
    weights.channel.times.push_back(frame);
    const auto value = static_cast<float>(*v);
    const std::size_t offset = weights.channel.values.size();
    weights.channel.values.resize(offset + sizeof(float));
    std::memcpy(weights.channel.values.data() + offset, &value, sizeof(float));
  }
  out.clip.weight_tracks.push_back(std::move(weights));
  out.tracks.push_back(std::move(track));
  return {};
}

} // namespace

CurveClip import_curve_clip(std::span<const std::byte> curves_json) {
  CurveClip out;
  const auto fail = [](ImportFailure failure) {
    CurveClip failed;
    failed.failure = std::move(failure);
    return failed;
  };
  const parsers::JsonDocument document(curves_json);
  if (!document.ok()) {
    return fail(bad("json"));
  }
  const JsonValue root = document.root();
  if (const std::string key = exact(root, {"schema",
                                           "schema_version",
                                           "clip",
                                           "asset",
                                           "kind",
                                           "rate",
                                           "frames",
                                           "source_end_frame",
                                           "source_rate",
                                           "runtime_duration_s",
                                           "unreal_play_length_s",
                                           "play_length_s",
                                           "source_repeat_word",
                                           "repeat_policy",
                                           "interpolation",
                                           "keys_note",
                                           "units",
                                           "dropped_untracked",
                                           "source_sha256",
                                           "meshes_checked",
                                           "curves"});
      !key.empty()) {
    return fail(bad(key));
  }
  for (const std::string_view key : {"schema", "schema_version"}) {
    if (root.member(key).as_uint() != std::optional<std::uint64_t>{1U}) {
      return fail(bad(std::string(key)));
    }
  }
  for (const std::string_view key : {"clip", "asset", "keys_note", "units", "source_sha256"}) {
    if (!root.member(key).as_string()) {
      return fail(bad(std::string(key)));
    }
  }
  const std::optional<std::string_view> kind = root.member("kind").as_string();
  if (kind != std::optional<std::string_view>{"shape"} &&
      kind != std::optional<std::string_view>{"material"}) {
    return fail(bad("kind"));
  }
  out.kind = *kind == "shape" ? CurveClipKind::Shape : CurveClipKind::Material;
  const std::optional<double> rate = root.member("rate").as_number();
  if (!rate || !std::isfinite(*rate) || !(*rate > 0.0) ||
      root.member("source_rate").as_number() != rate) {
    return fail(bad("rate"));
  }
  const std::optional<std::uint64_t> end_frame = root.member("source_end_frame").as_uint();
  if (!end_frame ||
      root.member("frames").as_uint() != std::optional<std::uint64_t>{*end_frame + 1U}) {
    return fail(bad("frames"));
  }
  const std::optional<double> duration = root.member("runtime_duration_s").as_number();
  if (!duration || !std::isfinite(*duration) ||
      std::abs((*duration * *rate) - static_cast<double>(*end_frame)) > kEndTolerance) {
    return fail(bad("runtime_duration_s"));
  }
  for (const std::string_view key : {"unreal_play_length_s", "play_length_s"}) {
    const std::optional<double> number = root.member(key).as_number();
    if (!number || !std::isfinite(*number)) {
      return fail(bad(std::string(key)));
    }
  }
  const std::optional<std::uint64_t> word = root.member("source_repeat_word").as_uint();
  if (!word) {
    return fail(bad("source_repeat_word"));
  }
  out.source_repeat_word = *word;
  const JsonValue policy = root.member("repeat_policy");
  const std::optional<std::string_view> resolved = policy.member("resolved").as_string();
  if (const std::string failing = nested(policy, "repeat_policy", {"rig", "resolved", "rule"});
      !failing.empty()) {
    return fail(bad(failing));
  }
  for (const std::string_view key : {"rig", "rule"}) {
    if (!policy.member(key).as_string()) {
      return fail(bad("repeat_policy." + std::string(key)));
    }
  }
  if (resolved != std::optional<std::string_view>{"once"} &&
      resolved != std::optional<std::string_view>{"repeat"}) {
    return fail(bad("repeat_policy.resolved"));
  }
  if (root.member("interpolation").as_string() != std::optional<std::string_view>{"LINEAR"}) {
    return fail(bad("interpolation"));
  }
  const JsonValue dropped = root.member("dropped_untracked");
  if (!dropped.is_object() || unknown(dropped, {})) {
    return fail(bad("dropped_untracked"));
  }
  const JsonValue meshes = root.member("meshes_checked");
  for (std::size_t m = 0; m < meshes.array_size(); ++m) {
    if (!meshes.element(m).as_string()) {
      return fail(bad("meshes_checked." + std::to_string(m)));
    }
  }
  if (!meshes.is_array()) {
    return fail(bad("meshes_checked"));
  }
  out.clip.bone_count = 0;
  out.clip.skeleton_names_hash = 0;
  out.clip.rate = static_cast<float>(*rate);
  out.clip.end = static_cast<float>(*duration * *rate);
  out.clip.interpolation = animation::ClipInterpolation::Linear;
  out.clip.loops = *resolved == "repeat";
  const JsonValue curves = root.member("curves");
  if (!curves.is_object()) {
    return fail(bad("curves"));
  }
  ImportFailure failure;
  curves.for_each_member([&](std::string_view name, const JsonValue& curve) {
    if (failure.ok()) {
      failure = name.empty()
                    ? bad("curves")
                    : read_track(curve, std::string(name), out.kind, *rate, out.clip.end, out);
    }
  });
  if (!failure.ok()) {
    return fail(std::move(failure));
  }
  if (out.tracks.empty()) {
    return fail(bad("curves"));
  }
  return out;
}

ImportFailure bind_curve_clip(const CurveClip& clip, const MeshAssetData& mesh,
                              std::span<const MorphTargetsData> morph_sets) {
  for (const CurveTrack& track : clip.tracks) {
    if (clip.kind == CurveClipKind::Shape) {
      const bool found =
          std::any_of(morph_sets.begin(), morph_sets.end(), [&](const MorphTargetsData& set) {
            return std::any_of(set.targets.begin(), set.targets.end(),
                               [&](const MorphTargetData& t) { return t.name == track.target; });
          });
      if (!found) {
        return ImportFailure{ImportError::CurveInvalid, track.name + " target in no morph set"};
      }
      continue;
    }
    bool bound = false;
    for (const MeshTrackBindingData& binding : mesh.track_bindings) {
      if (binding.track != track.name) {
        continue;
      }
      if (binding.parameter != track.parameter) {
        return ImportFailure{ImportError::CurveInvalid,
                             track.name + " bound to " + binding.parameter};
      }
      bound = true;
    }
    if (!bound) {
      return ImportFailure{ImportError::CurveInvalid, track.name + " bound to no draw"};
    }
  }
  return {};
}

} // namespace bw::content_converter

#ifndef BW_CONTENT_CONVERTER_CURVE_CLIP_HPP
#define BW_CONTENT_CONVERTER_CURVE_CLIP_HPP
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/character_import.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// Responsibility: the import of an exported curve clip
// (docs/architecture/content.md, "Sources"): a face or shape clip's morph
// target weights, or a material clip's texture coordinate offsets, each a
// named scalar curve of the clip's curve file (`A_*.curves.json`, schema
// 1), into an animation clip of weight tracks (clip_asset.hpp); and the
// binding of its curves by name to the model they play on. Pure: bytes
// in, data and named failures out.
//
// Contract, import_curve_clip(curves_json). Every failure is CurveInvalid
// naming the field by its full path from the file's root (`curves.<path>`,
// so a curve's field is `curves.curves.<name>.<field>` and a nested key
// `curves.curves.<name>.flags.<key>`).
//   1. Keys. The root holds `schema` and `schema_version` (each the integer
//      1), `kind` ("shape" or "material"), `rate`, `source_rate` (equal,
//      above 0), `frames` and `source_end_frame` (integers, frames being
//      source_end_frame + 1), `runtime_duration_s`, `unreal_play_length_s`
//      and `play_length_s` (numbers), `source_repeat_word` (an integer),
//      `repeat_policy` {rig, resolved, rule} (strings, resolved "once" or
//      "repeat"), `interpolation` ("LINEAR"), `clip`, `asset`, `keys_note`,
//      `units`, `source_sha256` (strings), `dropped_untracked` (an empty
//      object), `meshes_checked` (an array of strings) and `curves` (an
//      object, at least one); nothing else.
//   2. Clock. The clip's rate is `rate`; its end, in frames, is
//      runtime_duration_s * rate, which equals source_end_frame within
//      0.0001 frames; whether it loops is the resolved repeat policy
//      ("repeat" loops). Neither the key count nor unreal_play_length_s
//      sets either. Interpolation Linear; no bone track, bone_count 0 and
//      skeleton_names_hash 0; no event; no blend time.
//   3. Curves. Each curve, in file order, is one weight track named by its
//      key: {kind, target, interpolation ("LINEAR"), flags {morph_target,
//      material (booleans), type_flags (an integer)}, times_s, values}
//      and, in a material clip, `parameter`. A shape clip's curve is kind
//      "morph_target", flags.morph_target true, and `target` its own name
//      (a weight track binds the morph target of its name). A material
//      clip's curve is kind "material_parameter", flags.morph_target false,
//      `target` {channel, component ("c0" or "c1"), stage (0 or 1)}, its
//      name `<channel>.<component>` and `parameter`
//      texcoord<stage>_offset_u for c0, _v for c1. times_s and values are
//      arrays of one length, at least 1, finite, the times increasing from
//      at least 0. Every key is kept: key k at times_s[k] * rate frames,
//      rounded once to float, a time up to 0.000002 s past the end stored
//      at the end and a later one refused; its value as stored, Float1.
//
// Contract, bind_curve_clip(clip, mesh, morph_sets). The curves resolve by
// name on the model they play on, or the first that does not is
// CurveInvalid naming the curve: a shape curve's target is a target of one
// of `morph_sets` (the model's, character_import.hpp contract 14); a
// material curve is the track of at least one of the mesh's track bindings
// and every binding of that track names the curve's parameter.
//
// Core guidelines read: I.1, Con.5, E.27, R.1.
namespace bw::content_converter {

enum class CurveClipKind : std::uint8_t {
  Shape,
  Material,
};

struct CurveTrack {
  std::string name{};
  // Shape: the morph target. Material: empty.
  std::string target{};
  // Material: the bound parameter, its stage and component.
  std::string parameter{};
  std::uint32_t stage{};
  std::uint32_t component{};
};

struct CurveClip {
  CurveClipKind kind{CurveClipKind::Shape};
  ClipAssetData clip{};
  // One per weight track, in the clip's order.
  std::vector<CurveTrack> tracks{};
  // The file's source_repeat_word, for the report.
  std::uint64_t source_repeat_word{};
  ImportFailure failure{};
};

[[nodiscard]] CurveClip import_curve_clip(std::span<const std::byte> curves_json);

[[nodiscard]] ImportFailure bind_curve_clip(const CurveClip& clip, const MeshAssetData& mesh,
                                            std::span<const MorphTargetsData> morph_sets);

} // namespace bw::content_converter

#endif

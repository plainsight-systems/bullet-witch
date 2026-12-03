#ifndef BW_CONTENT_CONVERTER_EXPORTED_RIG_HPP
#define BW_CONTENT_CONVERTER_EXPORTED_RIG_HPP
#include "bw/animation/rig_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/character_import.hpp"
#include "bw/content_converter/rig_text.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the import of a model's exported rig
// (docs/architecture/content.md, "Sources"): its rig file (`rig.json`,
// schema 1) and, for a model with control points or an aim, its sockets
// file (`SK_<asset>_sockets.glb`, nodes only), into the skeleton's control
// points and the parts of the rig asset playback reads; and the cook of a
// rig asset from an authored description and that import. Pure: bytes in,
// data and named failures out.
//
// Frame. Both files are stated in kExportBasis (source_bases.hpp). A
// socket's place is a point and an aim's axis a direction, each changed
// once by that basis as it is read; an axis stays in its bone's own space.
//
// Contract, import_rig(rig_json, sockets_glb, bones).
//   1. Keys. The rig file's keys, each with its type, are those below and
//      no other at any level; a missing one, one of another type or an
//      unknown one is JsonInvalid naming its path (`rig.<path>`). Every
//      rig file holds `schema` (the integer 1), `asset`, `units`
//      ("metres"), `basis` and `source` (strings), `bones`, `layers`,
//      `secondary` and `absent`; a model with control points or an aim
//      also holds `masks`, `aims`, `controller`, `control_points`, `face`,
//      `checks`, `sockets` and `chain_source`, all eight or none.
//      `secondary` is {status}: the secondary-motion asset is not part of
//      this rig and nothing here refers to one. `chain_source` is the
//      secondary motion's authoring tables: it is read for its keys and
//      their types at every level (`tables`, `capsule_units`,
//      `field_meanings` strings; `nodes` [{node, type, mask, a, b, c, d, e,
//      f integers, k a number, bone a string or null}], `roots` [{node,
//      control_point integers, control_point_present a boolean}],
//      `capsules` [{index an integer, bone a string, center_bone_local and
//      axis_bone_local three numbers each, half_length, radius numbers}])
//      and nothing of it is cooked. An optional key, wherever it is, is
//      refused when present with another type.
//   2. Bones. `bones` is [{name, parent}], parent null or a name earlier
//      in the list, and equals `bones` given (the imported skeleton's
//      names in order) name for name (BoneOrderInvalid otherwise).
//   3. Layers. `layers` is {source, stack}; each stack entry {name, kind}
//      with kind "base", "override" (and `mask`, a string, present on an
//      override layer and on no other) or "additive", and
//      optionally `source_bank` (1 or 2) and `plays` (a string). A
//      source_bank entry is a face layer: source bank b plays in engine
//      face pool b - 1, kFaceLayerNames[b - 1]; bank 0, the game's own
//      face owner, is never a layer (JsonInvalid at the entry).
//   4. Mask. `masks` is {upper: {source, clips, clips_sha256, rule,
//      bones}}: `bones` the bones whose upper weight is 1, each a name of
//      the skeleton (JointUnmatched); every other bone weighs 0.
//   5. Aims. Each of `aims` is {name, rotated_bones, end_bone,
//      share_per_bone, end_axis, end_axis_local_game, end_axis_model_at_bind,
//      end_axis_in_end_bone_frame, blend_seconds, blend, decomposition,
//      reset_each_tick, unresolved_names_dropped, source}; each rotated
//      bone turns share_per_bone, the shares summing to 1 within 0.0001; no
//      clamp (the pitch limits are the controller's, rule 8). Its sockets
//      entry names a node under the end bone (JsonInvalid at the aim
//      otherwise). The aim's axis is `end_axis_local_game`, the end bone's
//      own local axis the rig states (its -z: the gun's bore runs opposite
//      its +z), changed once into the engine's frame by kExportBasis and
//      normalized; `end_axis` and the other two axes are provenance, read
//      for their types.
//   6. Control points. `control_points` is {record, count, points}: per
//      index a null (absent) or {index, points, bones, weights}, `index`
//      its place, 1 to 3 bones of the skeleton with weights above 0
//      (ControlPointInvalid otherwise). Each of its three points is the
//      mean of the bind places of the sockets the `sockets.entries` name
//      for that point, weighted by their weights over their sum; those
//      entries name exactly the point's bones with its weights. A socket's
//      bind place is its node's local translation and rotation under its
//      bone node, through every ancestor node's local transform to the
//      root, in the sockets file. `points` in the rig file is the same
//      point before Unreal and is read for its type only.
//   7. Sockets file. A GLB of nodes alone (no mesh, skin or animation
//      read), each node named: the bones of rule 2 with the parents rule
//      2 states, the sockets `sockets.entries` names, each under the bone
//      its entry names, one `Marker_<socket>` child per socket, and one
//      root above the skeleton's root; none stores a matrix or holds
//      content (SocketsInvalid naming the node). `sockets` is {file, kind,
//      rule, entries, checks}; an entry is {name, bone, control_point,
//      point, weight} or {name, bone, aim, x_axis}, x_axis provenance.
//   8. Controller. `controller` is {pitch_limits: {source, member,
//      member_sha256, node, node_offset, payload_offset, degrees, index,
//      no_clamp_above_degrees, owner}}: the four pitch limits in degrees
//      and the angle above which none applies, carried for the player's
//      controller; the rig asset holds neither.
//   9. Face. `face` is {slots, shape_source, shape_source_sha256, pools,
//      fac_value, runtime_layers, fac_events, fac_source,
//      fac_source_sha256, tables}; a slot {slot, name, resolved,
//      repeating, clip}, slot k at place k, its clip a name or null for a
//      slot the game leaves empty; `pools` {count 3, controllers_each 4,
//      bank0, bank1, bank2}; `runtime_layers` {face1, face2, bank0}; a
//      FAC event {clip, time_frames, end_frames, value, expression,
//      slot_clip, weight_percent, duration_frames, bank}. The bank rule:
//      expressions 0 and 1 play in source bank 2, every other in source
//      bank 1; each slot carries its bank, and an event whose bank is not
//      its expression's, or whose slot_clip is not that slot's clip, is
//      JsonInvalid.
//   10. `checks` is {poses (strings), worst_point_mm, worst_frame_deg,
//      worst_aim_axis_deg, note}; `sockets.checks` {poses (strings), sockets,
//      worst_socket_mm, worst_weighted_point_mm, worst_frame_deg,
//      worst_aim_axis_deg, aim_axis, bone_rest_trs_worst, note}: provenance, read
//      for their types.
//
// Contract, cook_exported_rig(authored, exported, out).
//   The rig asset of a model played with an authored description
//   (rig_text.hpp) and its exported rig: the description's layers and
//   groups, cooked by cook_rig, each layer's name, kind and mask equal to
//   the exported stack's in order (LayersDiffer otherwise); the exported
//   upper mask in place of the description's masks, one Bone entry of
//   weight 1 per bone; the description's aims, each naming the exported
//   aim's end bone, turned bones, shares and blend within 0.0001
//   (AimsDiffer otherwise), cooked by cook_rig with the exported aim's axis
//   (rule 5) in place of the description's; the exported face slots, each with a clip on
//   the layer kFaceLayerNames[bank - 1] of the description (LayersDiffer
//   when it has none); the exported pitch limits; no root (the roots
//   stand under the secondary motion, which this rig does not hold).
//
// Core guidelines read: I.1 and Con.5 (pure over bytes), E.27 (named
// failures with their place), R.1.
namespace bw::content_converter {

// Rule 3: the layer of engine face pool p is kFaceLayerNames[p]; source
// bank b plays in pool b - 1.
inline constexpr std::array<std::string_view, 2> kFaceLayerNames{"face1", "face2"};

struct ExportedRigLayer {
  std::string name{};
  animation::LayerKind kind{animation::LayerKind::Base};
  std::string mask{};
  // Rule 3: the face pool of a face layer.
  std::optional<std::uint32_t> face_pool{};
};

struct ExportedFaceSlot {
  std::uint32_t slot{};
  // Empty for a slot the game leaves empty.
  std::string clip{};
  // Rule 9: the source bank its expression plays in.
  std::uint32_t bank{};
};

struct ExportedRig {
  std::vector<ExportedRigLayer> layers{};
  // Rule 4, empty for a model with none.
  std::vector<std::string> upper_mask{};
  // Rule 5: each axis in the engine's frame, in its end bone's space.
  std::vector<RigAimData> aims{};
  // Rule 6, by index; empty for a model with none.
  std::vector<ControlPointAssetData> control_points{};
  // Rule 8.
  std::optional<std::array<float, 4>> pitch_limits_degrees{};
  float no_clamp_above_degrees{};
  std::vector<ExportedFaceSlot> face_slots{};
  ImportFailure failure{};
};

// `sockets_glb` may be empty for a rig file with no control point or aim.
[[nodiscard]] ExportedRig import_rig(std::span<const std::byte> rig_json,
                                     std::span<const std::byte> sockets_glb,
                                     std::span<const std::string> bones);

[[nodiscard]] RigCookFailure cook_exported_rig(const RigDescription& authored,
                                               const ExportedRig& exported, RigData& out);

} // namespace bw::content_converter

#endif

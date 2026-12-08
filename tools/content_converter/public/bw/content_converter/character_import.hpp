#ifndef BW_CONTENT_CONVERTER_CHARACTER_IMPORT_HPP
#define BW_CONTENT_CONVERTER_CHARACTER_IMPORT_HPP
#include "bw/animation/clip_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/material_mapping.hpp"
#include "bw/content_converter/rig_text.hpp"
#include "bw/content_converter/source_bases.hpp"
#include "bw/content_converter/texture_reader.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the import of an exported character into the converter's
// in-memory assets (docs/architecture/content.md, "Sources"): a binary glTF
// model with its skin, the export's per-draw material records (a JSON file)
// and the rig's clip table (a JSON file whose bone list is the canonical
// bone order), with the image files the material records name. Pure:
// bytes in, assets and named failures out; nothing here opens a file. conversion.hpp reads the
// files, hashes, encodes and writes. No parser type crosses this header.
//
// Frame. The export is stated in kExportBasis (source_bases.hpp: right-
// handed, +y up, metres, a character's front along -z); everything this
// import writes is in the engine's frame (bw/math/frame/basis.hpp:
// left-handed, +x forward, +y right, +z up), so the character faces +x
// (bw/world/object.hpp). Each coordinate is changed once, as it is read:
// positions and normals by to_engine_point, rest rotations and rotation
// keys by to_engine_rotation, rest translations and translation keys by
// to_engine_point, scales and scale keys by to_engine_scale, inverse binds
// by to_engine_matrix, each of kExportBasis; morph target deltas, which
// are directions, by to_engine_point of kExportBasis; the carried tangent
// by kOriginalBasis (contract 4). Triangle indices are kept: the change's
// reflection and the view's (bw/math/matrix/matrix4.hpp, look_at) cancel,
// so a front face stays counter-clockwise on screen. No texture
// coordinate and no normal map's green is flipped.
//
// Contract.
//   1. Bones. The clip table's `bones` list is the skeleton's order, its
//      parents first. Every skin joint is matched to it by node name; the
//      names are unique, the parent of each joint node is the joint node
//      the list's parent names, exactly one bone has no joint parent, and
//      the list holds every joint and nothing else (BoneOrderInvalid,
//      JointUnmatched). The node holding the mesh and the skin, which has
//      no name, is not a bone. Bone k's local rest is its node's local
//      translation, rotation and scale (absent ones identity), changed to
//      the engine's frame; its inverse bind is the skin's matrix for that
//      joint, the glTF column-major four-by-four read as three rows of
//      four, its fourth row checked to be 0 0 0 1 exactly
//      (InverseBindInvalid) and dropped, changed to the engine's frame by
//      the same basis; no value is rebuilt from the rest. The skeleton has
//      no control points and an empty rig id.
//   2. Draws. Each model primitive is one group and one draw, in ascending
//      order of the source draw number its material's name ends with
//      (`draw_NN`); the material record of that number in the material
//      file supplies its material (DrawUnmatched when either side has no
//      partner; a record marked hidden must have no primitive). Hidden
//      records are omitted and named in the report. Draw n has material n:
//      the visible draws are numbered densely in source order, and the
//      report lists the source number of each.
//   3. Streams. A primitive is a triangle list (PrimitiveInvalid) with the
//      attributes POSITION (float3), NORMAL (float3), TEXCOORD_0, JOINTS_0
//      and WEIGHTS_0 (normalized 16-bit), and optionally TANGENT (not
//      read), TEXCOORD_1 to TEXCOORD_3 and COLOR_0, and morph targets of
//      POSITION alone (contract 14) (AttributeMissing, AttributeUnsupported
//      for another attribute, target attribute or component type).
//      Every normal is finite and of nonzero length (VectorInvalid).
//      Positions and normals are written in the engine's frame.
//      TEXCOORD_1 is the second texture coordinate set only where the
//      record's `second_uv` is true, and is then required; elsewhere it is
//      not cooked. Stream 0: Position float3, Normal
//      short4n with w 0, Tangent short4n when the draw has one; stream 1:
//      TexCoord0 half2, TexCoord1 half2, Color0 ubyte4n (its bytes as
//      stored), BoneSlots ubyte4, BoneWeights ushort4n, those present in
//      this order. A short4n component is round(clamp(x, -1, 1) * 32767).
//      Indices are copied as 16-bit; each is below the primitive's vertex
//      count (IndexOutOfRange). Every draw: base_vertex 0, min_index 0, the
//      primitive's vertex and index counts.
//   4. Tangents. The material file's `stored_tangent_channels` states the
//      decode, and must state exactly this one (TangentChannelsInvalid,
//      naming the entry's `.attribute`, `.component` or `.value`, or the
//      entry when it is not an object):
//      the game's stored tangent, in the game's frame, is (TEXCOORD_2.x,
//      TEXCOORD_2.y, TEXCOORD_3.x), with TEXCOORD_3.y unused at 0. A draw
//      whose record's `stored_tangents` is true has a Tangent: that
//      direction changed by kOriginalBasis, (-z, -x, y) of the game's
//      numbers, stored as is (no orthogonalisation, no renormalisation
//      beyond the stream's packing); each finite and of nonzero length,
//      zero included (VectorInvalid), with nothing put in its place. The
//      primitive's own TANGENT is not read. A draw whose material has a
//      normal map and whose record's `stored_tangents` is false fails
//      TangentMissing; a draw with neither has no Tangent. Every tangent
//      is written with w = -32767: kOriginalBasis is a rotation, so the
//      game's bitangent cross(tangent, normal) changes to cross(T, N) of
//      the engine's T and N, which the engine's bitangent w * cross(normal,
//      tangent) (lit_template.hpp) is at w = -1; the normal map's green is
//      read as stored.
//   5. Skin. JOINTS_0 indexes the skin's joints, mapped to canonical bones
//      by name. A draw's bone map is the ascending list of the distinct
//      bones its vertices weight above 0; at most kMaxDrawBones
//      (PaletteTooLarge). A vertex's slot is its bone's place in the map;
//      a slot of weight 0 is written as slot 0. The weights are copied as
//      stored; each vertex's four sum to 65535 (WeightsInvalid).
//   6. Visibility, bounds, clusters. A draw's visibility is its record's
//      group word, below kVisibilityNumbers (MaterialRecordInvalid). The
//      mesh's bounds are the minimum and maximum of every position in the
//      engine's frame, its
//      center their midpoint and its radius the largest distance from
//      the center to a position; clusters and levels by build_clusters
//      (clusters.hpp; ClustersInvalid on its failure). The mesh names the skeleton `<mesh
//      id>.skeleton`, its morph sets (contract 14) and its track bindings
//      (contract 15).
//   7. Materials. Each visible draw's record maps to an ExportedMaterial
//      (material_mapping.hpp): its nine constants, its texture ids by
//      role, its vertex colour flag, its alpha mode with reference and
//      of, and its effective feature words (`feature_effective`, none or
//      two: the record's own `feature` words with the state they inherit
//      applied) (MaterialRecordInvalid for a
//      missing or mistyped field, or a key the levels below do not name). A
//      draw whose record enables a feature its primitive lacks fails
//      AttributeMissing: vertex colour needs COLOR_0, a second base texture
//      a record with `second_uv`. The material file's keys, each required
//      with its type at every level: at the root `draws` (object) and
//      `stored_tangent_channels` (object), and the provenance fields
//      `asset` and `source` (strings), `layers` and `notes` (arrays); per
//      draw `id`, `hidden`, `group_word`, `textures` (object of slots,
//      each `image` with the provenance `game_file` and `standard_file`,
//      strings; BTX1 also `exported_file`, a relative path below the
//      material file with no "." or ".." part, its `encoding` "sRGB" (the
//      file's colour encoding, which the cook decodes), and the provenance
//      `exported_from`, `sha256` and `authoritative`, strings),
//      `constants` (object of the nine), `feature` and `feature_effective`
//      (arrays), `states` (object, not read), `blend_state` (null, or the
//      one blend the engine draws: {record "BTNO", enabled true, source
//      "SRCALPHA", destination "INVSRCALPHA", operation "ADD",
//      separate_alpha false, resolver (string), stored (array)}, present
//      exactly when the alpha mode is "blend"), `vertex_colour`,
//      `second_uv`, `stored_tangents`, `alpha` (object: `mode` "blend" or
//      "opaque" with the provenance `basis` (string) or no other key, or
//      `mode` "cutout" with `reference` and `of`, non-negative integers,
//      `of` 1 to 65535 and `reference` at most `of`, and optionally
//      `function`, which is "GREATER_EQUAL", the comparison the masked
//      surface makes), optionally `material_animation` (contract 15), and
//      the provenance fields `layer`, `group`, `vertices` and `triangles`
//      (non-negative integers), and optionally `source_chunk`
//      (non-negative integer), `draw_list` and `alpha_test` (objects, not
//      read). Any other key, a
//      missing one or one of
//      another type is a named failure naming its full path (JsonInvalid
//      at the root, MaterialRecordInvalid within a draw).
//   8. Textures. A record's slots name their images: BTX0 is the glTF
//      material's base colour texture, NMAP its normal texture, AMOC its
//      occlusion texture, each image an embedded PNG; BTX1 takes BTX0's
//      texture when both name the same image, and otherwise is the image
//      file its `exported_file` names, given in CharacterExportBytes
//      (ImageMissing when it is not). A texture's id is
//      `model.<costume>.texture.dds.`
//      and the image name in lower case (ImageNameInvalid when that does
//      not validate). One image name is one texture: two slots naming it
//      must hold equal bytes and one role (ImageConflict). Roles: BTX0 and
//      BTX1 Color, NMAP Normal, AMOC Packed. Images of hidden records are
//      not imported.
//   9. import_texture: the PNG decoded (decode_png), at most
//      rendering::kMaxTextureExtent a side (ExtentInvalid), one face,
//      Texture2D, flags 0, the full chain (texture_reader.hpp,
//      working_mips), nothing block-encoded. Color: working_image Srgb,
//      every level half_texels, R16G16B16A16Float. Packed: working_image
//      Linear, the same. Normal: working_image Bytes, every level
//      byte_texels, R8G8B8A8Unorm, so level 0 is the exported bytes, all
//      four channels, and a mip averages all four with no normal rebuilt.
//   10. Input checks. A GLB that does not parse or validate is GlbInvalid;
//      a buffer or image naming an external URI is ExternalUri (nothing is
//      read from a path); a JSON file that does not parse, or lacks a field
//      this contract reads, is JsonInvalid. Each failure names where: the
//      draw, the accessor, the bone or the JSON field.
//   11. Clip table (read_clip_table). A table with no root `rate` is in
//      list form: the root's keys `rig`, `source` and `note` (strings),
//      `bones` (as below) and `clips`, each clip {name, file, frames, rate,
//      keys, word_0x10, source_repeat_word, loop_policy, last_key_s,
//      error_mm}: `rate` a whole number of frames a second, the same for
//      every clip, `keys` equal to `frames`, last_key_s and error_mm read
//      for their type; `word_0x10` and `source_repeat_word` the clip's
//      stored repeat word, equal, 0 or 1; `loop_policy` an object {resolved,
//      rule, source, untraced}, `resolved` "once" for a word of 0 and
//      "loop" for 1, the other three strings, `untraced` optional. The
//      clip loops when its word is 1. Every bone is animated, and a clip
//      has no mask, no event and no offsets (JsonInvalid otherwise).
//      Otherwise
//      the clip file's `rate` (above 0),
//      its `bones` (the canonical order, contract 1) and `animated` (each
//      a name of `bones`), and per clip its `name`, `file`, `frames`
//      (at least 1), `offsets`, `loop` (true, false or null), `blend_in`
//      and `blend_out` (frames or null) and `events`. An event's kind is
//      SE, VO, FACE, CANCEL, KAKUTO or VIS (Se, Vo, Fac, Can, Kak, Vis);
//      its start the `time` frame; its end the `end_time` frame, or -1
//      when absent; its words the values of `words` (none when absent)
//      ordered by their
//      hexadecimal keys' numbers, at most kClipEventWords, each kept as
//      the 32 bits of its integer (a negative one included). A clip's
//      events are ordered by start, ties in file order. A clip's `mask` is
//      an array of one word a bone (ClipMaskInvalid when absent or of
//      another length). `bones`, `animated`, `clips`, a clip's `events`
//      and `mask` are arrays and an event's `words` an object when
//      present; the keys are those named and the provenance fields `rig`
//      and `notes` at the root and `error_mm` per clip. Anything else
//      malformed, absent or of another type is JsonInvalid with its place.
//      check_clip_mask: every word has bit 0 set, and bit 1 set exactly on
//      the bones the authored upper mask weights 1, clear where it weights
//      0 (ClipMaskInvalid, the bone named).
//   12. Clips (import_clip). The clip file holds one animation over named
//      nodes (no mesh needed), each storing translation, rotation and scale
//      and none a matrix (GlbInvalid). bone_count is the table's bone count and
//      skeleton_names_hash bone_order_hash of its bones; rate the table's,
//      end frames - 1, Linear. Each animated bone gets one track, in
//      canonical bone order, from the channels whose node bears its name;
//      the other bones get none, whatever the file holds for them (base
//      sampling then takes the costume's rest). A channel is linear
//      (ClipChannelInvalid otherwise) and holds exactly `frames` keys,
//      key k at k / rate seconds within 0.000002 s or two float32
//      spacings at k / rate, whichever is larger (a long clip's float
//      times round by more), stored as frame k
//      (ClipTimesInvalid); every key is kept: rotations Float4 x y z w,
//      translations and scales Float3, each changed to the engine's frame
//      as the rest is (contract 1). A channel the file lacks is a
//      constant: the node's rest value, or the identity for an offsets
//      clip. An offsets clip stores deltas from that clip file's node
//      rest: rotation normalize(q_pose * inverse(q_rest)), translation
//      t_pose - t_rest, scale s_pose / s_rest per axis (a zero rest scale
//      is ClipChannelInvalid), changed to the engine's frame like the keys
//      (the change commutes with the product, the difference and the
//      ratio). The bone named kDirectionLabelBone has a
//      rotation constant of the identity and no rotation keys: its stored
//      yaw is a direction label, not a pose; ClipImport reports the largest
//      angle of the keys it dropped from the identity. loops is the table's loop
//      (no value for null); blend times are frames over the rate, absent
//      for null; events as the table gives them; no weight track. An
//      animated bone with no node of its name is ClipChannelInvalid.
//
//   14. Morph targets. A primitive's targets are its morph set when any
//      delta of any target is not zero, and it has none otherwise: every
//      target of the primitive, in file order, named by the mesh's
//      extras.targetNames (one a target, unique, not empty; GlbInvalid),
//      at most kMaxShapeTargets (deformation_shaders.hpp; GlbInvalid); each
//      a POSITION delta a vertex, finite (VectorInvalid), changed to the
//      engine's frame and stored as three floats, the vertex
//      mapping the primitive's own, so a vertex split in the export keeps
//      its delta. Set n is the n-th draw with one, `<mesh id>.shapes.<n>`,
//      its group that draw's group. Each target's normal delta is
//      write_morph_normal_deltas' (the conversion's rule "Morph sets,
//      normal delta", conversion.hpp).
//   15. Track bindings. A draw's `material_animation` is an array of at
//      least one stage {stage (0 or 1), channel (a string), anim_mat (an
//      integer), curves, parameters}: `curves` the channel's components
//      [`<channel>.c0`, `<channel>.c1`] and `parameters`
//      [`texcoord<stage>_offset_u`, `texcoord<stage>_offset_v`]
//      (MaterialRecordInvalid otherwise; stage 1 needs TEXCOORD_1,
//      AttributeMissing). Each curve is one track binding of the draw: the
//      track of the curve's name writes that parameter (mesh_asset.hpp,
//      rule 14), in record then stage then component order.
//
// Core guidelines read: I.1 and Con.5 (pure functions over bytes), E.27
// (every refusal is a named error with its place), R.1 (vectors own the
// results). Performance guidelines read: CDSA.32 (the export is
// transformed once into the consumer's layout).
namespace bw::content_converter {

// The bone map ceiling of docs/architecture/geometry.md.
inline constexpr std::uint32_t kMaxDrawBones = 32;

enum class ImportError : std::uint8_t {
  None,
  GlbInvalid,
  ExternalUri,
  JsonInvalid,
  BoneOrderInvalid,
  JointUnmatched,
  InverseBindInvalid,
  DrawUnmatched,
  PrimitiveInvalid,
  AttributeMissing,
  AttributeUnsupported,
  IndexOutOfRange,
  PaletteTooLarge,
  WeightsInvalid,
  MaterialRecordInvalid,
  ImageMissing,
  ImageNameInvalid,
  ImageConflict,
  // build_clusters refused the mesh (where: the ClusterError and draw).
  ClustersInvalid,
  ClipChannelInvalid,
  ClipTimesInvalid,
  TangentMissing,
  TangentChannelsInvalid,
  VectorInvalid,
  ClipMaskInvalid,
  // exported_rig.hpp, rule 7.
  SocketsInvalid,
  // exported_rig.hpp, rule 6.
  ControlPointInvalid,
  // A curve file (curve_clip.hpp) breaks a rule of its contract.
  CurveInvalid,
};
[[nodiscard]] std::string_view import_error_name(ImportError error) noexcept;

struct ImportFailure {
  ImportError error{ImportError::None};
  // Where: "draw_NN", "bone <name>", "accessor <n>", or a JSON path.
  std::string where{};
  [[nodiscard]] bool ok() const noexcept { return error == ImportError::None; }
};

enum class TextureRole : std::uint8_t {
  Color,
  Normal,
  Packed,
};

struct ImportedTexture {
  std::string id{};
  TextureRole role{TextureRole::Color};
  std::vector<std::byte> png{};
};

struct CharacterImport {
  MeshAssetData mesh{};
  SkeletonAssetData skeleton{};
  // Contract 14: morph set n is `<mesh id>.shapes.<n>`.
  std::vector<MorphTargetsData> morph_sets{};
  // One per draw, material n for draw n.
  std::vector<ExportedMaterial> materials{};
  // The source draw number of each draw.
  std::vector<std::uint32_t> source_draws{};
  // The source draw numbers of the hidden records left out.
  std::vector<std::uint32_t> hidden_draws{};
  // Sorted by id, one per image name.
  std::vector<ImportedTexture> textures{};
  // The model file's glTF generator, for the report.
  std::string generator{};
  ImportFailure failure{};
};

// An image file named by a material record (contract 8), by its path as
// the record writes it, relative to the material file's directory.
struct ExportedImageFile {
  std::string path{};
  std::span<const std::byte> bytes{};
};

// The export files of one costume, as bytes: the model, the material
// file, the clip table whose bone list orders its skeleton, and the image
// files exported_image_files names.
struct CharacterExportBytes {
  std::span<const std::byte> model_glb{};
  std::span<const std::byte> materials_json{};
  std::span<const std::byte> clips_json{};
  std::span<const ExportedImageFile> images{};
};

// Contract 8: the `exported_file` of every visible record's BTX1 slot that
// names another image than its BTX0 slot, sorted and each once; empty when
// the material file does not parse (import_character then names why).
[[nodiscard]] std::vector<std::string>
exported_image_files(std::span<const std::byte> materials_json);

// `costume` is the lower-case model name the ids carry (`pw0`); the mesh
// is `model.<costume>.mesh`.
[[nodiscard]] CharacterImport import_character(std::string_view costume,
                                               const CharacterExportBytes& files);

struct TextureImportFailure {
  PngError png{};
  bool extent_invalid{};
  [[nodiscard]] bool ok() const noexcept { return png.ok() && !extent_invalid; }
};
[[nodiscard]] TextureImportFailure import_texture(std::span<const std::byte> png, TextureRole role,
                                                  TextureAssetData& out);

// Rule 12's bone whose rotation is a direction label.
inline constexpr std::string_view kDirectionLabelBone = "Waist_direction";

struct ExportedClip {
  std::string name{};
  std::string file{};
  std::uint32_t frames{};
  bool offsets{};
  std::optional<bool> loops{};
  std::optional<std::uint32_t> blend_in_frames{};
  std::optional<std::uint32_t> blend_out_frames{};
  std::vector<animation::ClipEventRecord> events{};
  // One word a bone, as stored.
  std::vector<std::uint32_t> mask{};
};

struct ClipTable {
  std::uint32_t rate{};
  std::vector<std::string> bones{};
  std::vector<std::string> animated{};
  std::vector<ExportedClip> clips{};
};

[[nodiscard]] ImportFailure read_clip_table(std::span<const std::byte> clips_json, ClipTable& out);

// skeleton_asset.hpp's bone_names_hash of a skeleton holding these names in
// this order.
[[nodiscard]] std::uint64_t bone_order_hash(std::span<const std::string> bones) noexcept;

struct ClipImport {
  ClipAssetData clip{};
  // Rule 12: the largest angle from the identity, in degrees, of the
  // direction-label keys dropped; 0 for none.
  double direction_label_degrees{};
  ImportFailure failure{};
};

// Rule 11's mask check; `upper` is the authored upper mask's weight of each
// bone, in the table's bone order.
[[nodiscard]] ImportFailure check_clip_mask(const ExportedClip& record,
                                            std::span<const float> upper);

[[nodiscard]] ClipImport import_clip(const ClipTable& table, const ExportedClip& record,
                                     std::span<const std::byte> clip_glb);

} // namespace bw::content_converter

#endif

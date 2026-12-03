#ifndef BW_CONTENT_CONVERTER_STAGE_IMPORT_HPP
#define BW_CONTENT_CONVERTER_STAGE_IMPORT_HPP
#include "bw/content/stage_asset.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/material_mapping.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Responsibility: the exported stages (docs/architecture/content.md,
// "Stage packages") to cooked data: each stage mesh to a static mesh asset
// and its draws' materials, each stage material record to a material
// asset, each exported cube to a cube texture asset, and each stage
// variant's sidecar and instance file to a stage package
// (bw/content/stage_asset.hpp). Pure: bytes in, data or a named failure
// out; conversion.hpp's `import-slice --set stages` reads the files,
// hashes, encodes and writes.
//
// Frame. The export is in kExportBasis (source_bases.hpp); every value
// written is in the engine's frame, changed once as it is read: positions,
// normals, instance transforms, the spawn and the inspection view by
// kExportBasis; the carried stored
// tangents and the carried stored normals, which hold the original's own
// numbers, by kOriginalBasis; the sky's authored yaw and height, the
// original's own, by kOriginalBasis.
//
// Winding. The stage export winds a triangle's corners counter-clockwise
// about its normal, the reverse of the character export the engine draws
// with back faces culled (character_import.hpp, "Frame"): every cooked
// stage triangle is (corner 0, corner 2, corner 1) of the GLB's, so its
// front faces the way its normals do and its back is culled.
//
// Contract.
//   1. Mesh (import_stage_mesh). The GLB holds one static mesh
//      (GltfModel::load_static); its sidecar `schema` is "stages.mesh/1"
//      and names one primitive record per GLB primitive, in order, each
//      with its `material` id; `uv_channels` names, for each texture
//      coordinate set of the GLB, its `source`, one of the stored UV sets
//      TEXCOORD1..TEXCOORD4, NONE, or a carried pair (TANGENT.xy,
//      TANGENT.zw; NORMAL.xy, NORMAL.z0; COLOR1.rg, COLOR1.ba; COLOR2.rg,
//      COLOR2.ba), each pair whole or absent. The mesh is one group: every
//      primitive one draw, in primitive order, its vertices a run of the
//      group's (base_vertex its first), welded: corners whose encoded
//      vertex bytes are equal share one vertex, so the triangles are the
//      GLB's, in order and wound as "Winding" states, and a draw's vertex range fits the 16-bit
//      index (VertexRangeTooLarge naming the primitive otherwise). Vertex: Position float3; Normal
//      short4n from the GLB NORMAL, or, for a primitive with none, from the carried stored normal,
//      zeros kept, (CarriedNormalMissing when the mesh carries none), and the count of primitives
//      taking the carry is the result's carried_normal_primitives; Tangent short4n from the carried
//      stored tangent when the mesh carries one, w its handedness as stored, and no Tangent
//      otherwise; TexCoord0..3 half2 from the stored UV sets in `uv_channels` order (NONE gives no
//      set); Color0 ubyte4n from the GLB COLOR_0 bytes exactly as stored, whatever the
//      draw's blend or alpha test (a primitive whose material is no record of the materials
//      file is RecordInvalid; a primitive whose `alpha_test.enabled` differs from its material
//      record's is RecordInvalid: the primitive's sidecar states the test of the list it draws
//      in, and each record serves one list); Color1 and Color2 ubyte4n from their carried bytes
//      (round(x * 255)). The sidecar's `colour_0.source` (COLOR0 when `colour_0` is null)
//      names the stored element COLOR_0 holds: COLOR0, COLOR1 or COLOR2 (RecordInvalid
//      otherwise, and when it is COLOR2 and the mesh also carries a COLOR2 pair). When it is
//      COLOR2, Color2 is also written from the COLOR_0 bytes, and is zero for a primitive
//      that stores no COLOR_0. A primitive whose material has the vertex illumination
//      feature (3a) and whose record does not list COLOR2 in `elements_present`, or whose
//      mesh carries no COLOR2, is AttributeInvalid. The layout is
//      the same for every draw. Materials: a draw's material is the index of its (material id,
//      tangents carried) pair in first-use order; materials[k] is that pair's material id. Clusters
//      and the level by build_clusters; the bounds are the positions' box, its centre and the
//      largest distance from it.
//   2. Materials (read_stage_materials). The file's `schema` is
//      "stages.materials/1"; each record's `parent` is lit, constant or
//      sky; its nine constants are read by name (value as four floats);
//      its textures by semantic: BTX0 base colour, BTX1 second layer, NMAP
//      normal, AMOC occlusion and reflectance, LENV an environment cube,
//      BLDT and LUMX kept by name; a render state BTNO makes it blended;
//      its `alpha_test` is off (`enabled` false), on (`enabled` true,
//      `function` "GREATER_EQUAL" and `reference` 0 to 255, the 8-bit
//      reference a pixel's alpha must reach) or not established (`enabled`
//      null: the sky list's state, drawn without a test); a blended record
//      with the test on is RecordInvalid (no record has both); its
//      `selector` words are kept. textures maps each 2D texture id to
//      its file, cubes each cube id to its directory. An unknown parent,
//      semantic or render state is RecordInvalid naming the field.
//   2a. Texture roles. A texture named in one role is cooked once at its
//      id in that role (Color: BTX0, BTX1; Normal: NMAP; Packed: AMOC; a
//      texture no record names is Color). A texture named in several is
//      cooked in each: at its id in the first of Color, Normal, Packed it
//      is named in, and at `<id>.color`, `<id>.normal` or `<id>.packed` in
//      each other (stage_texture_id), so each material samples it in the
//      format its role reads.
//   2b. HDR 2D texture (import_stage_hdr_texture): a DDS with a DX10
//      header, R16G16B16A16_FLOAT, one 2D texture; cooked as
//      R16G16B16A16Float with level 0 its halves bit for bit and the levels
//      below by working_mips (texture_reader.hpp) in linear float.
//   2c. Selector (in read_stage_materials). The engine draws every stage
//      material in the selector variant kDrawnSelectorVariant (the feature
//      byte clear, both renderer controls enabled, the record's fog mode):
//      its `selector_resolution.disabled_variants` entry must be in the
//      embedded registry and its key must be selector_key(the selector's
//      two words, fog_mode); RecordInvalid naming the material, the variant
//      and the key otherwise. The other variants a record lists are
//      registry misses the engine never draws.
//      selector_key({w0, w1}, fog) is "%08x" of w0 with fog mode 1's bit
//      0x800000 or mode 2's 0x1000000, then "%x" of w1's low byte, then
//      "%02x" of its second byte.
//   2d. Colour decode. The export's stage PNGs hold the game's texels as
//      the game stores them (the pipeline imports them with sRGB off and
//      writes their source pixels), which are linear values: a Color
//      texture is cooked from them as linear, as a Packed one is, and
//      never sRGB-decoded.
//   3. Material mapping (map_stage_material). The record as an
//      ExportedMaterial to map_material: base colour, second layer,
//      occlusion and reflectance as stored; the normal map only on a draw
//      with carried tangents (the original draws a normal map only where
//      the mesh stores a tangent frame); alpha Blend with a BTNO state,
//      Cutout with reference / 255 when the alpha test is on (a masked
//      surface, the pixel kept where its alpha is at least the reference,
//      in every pass that draws it), and Opaque otherwise, the sky's not
//      established test included; vertex colour the record's vertex colour
//      feature (3a), whatever its blend or alpha test: with it, Color0's four
//      channels multiply the surface, its alpha the opacity or the alpha it
//      tests; vertex light the record's vertex illumination feature (3a),
//      opaque, masked and blended alike: its draws' Color2 is the
//      precomputed diffuse light (lit_template.hpp, vertex_light), and a
//      record without the feature has none. An explicit
//      LENV cube is the record's own binding,
//      mapped as the material's environment (material_mapping.hpp): it
//      must name a cube of the materials file (CubeMissing otherwise; never
//      replaced by the stage's cube, a black cube or another name), and the
//      runtime fails the stage's load when the cooked cube is missing.
//      A record with no highlight (SPCC n or k not above 0) is written
//      with reflectance and grazing_reflectance 0, right after the
//      roughness: the surface reflects nothing, as the record says, in
//      place of the lit template's default curve.
//      Unmapped, after map_material's: "parent", "selector.<k>", each
//      BLDT and LUMX binding by semantic, and "normal_map_dropped" when an
//      NMAP was not mapped for want of tangents.
//   3a. Features (stage_material_features). The record's first selector
//      word (the export's `selector[0]`) selects them: bit 0x20 the vertex
//      colour, bit 0x800 the vertex illumination; a record with no selector
//      word has neither. Neither is read from the blend, the alpha test or
//      the attributes a draw stores.
//   4. Cube (import_stage_cube). Six faces of edge e (the record's
//      `edge`, a power of two), each e * e RGBA16F texels, 8 bytes, rows
//      top to bottom, in the export's files posx, negx, posy, negy, posz,
//      negz under the standard face convention read in the export basis.
//      The asset is a Cube of R16G16B16A16Float, faces +X, -X, +Y, -Y, +Z,
//      -Z of the engine's frame (texture_asset.hpp): the texel a direction
//      d in the engine's frame selects by the standard convention holds
//      the export's texel for kExportBasis^-1 d, copied bit for bit, so
//      level 0 is the export's halves, values above 1 kept. The levels
//      below are the 2x2 means of the level above in float, rounded to
//      half. A face of another size is CubeInvalid.
//   5. Package (read_stage_package). The sidecar's `schema` is
//      "stages.stage/1"; `instances.nodes` and the instance GLB's nodes
//      are the same list in the same order, by name (InstancesMismatch);
//      each node's mesh is a package mesh, in first-use order, and its
//      transform is the GLB node's translation, rotation and scale, as a
//      matrix in double, changed once by kExportBasis; its kind is the
//      record's `kind` (terrain, part, blend, baked). The sky: state "sky"
//      draws its mesh (Local when its container's namespace is the
//      package's, Shared otherwise) at the rotation about the original's
//      up axis by the authored yaw, D3DX's convention, and the authored
//      height along it, changed by kOriginalBasis; "no sky" is None. The
//      captures and environment sets: contract 5h. The collisions: `collision.ids`, each collision
//      id with its hit container, returned in hit_containers. The preloads:
//      `dependencies.preload.meshes`. Spawn:
//      `locations.spawn.position`, export basis, and its facing as stored
//      (0 when absent); its state Unscripted when its `source` begins
//      "documented default" (no script places the player) and Script
//      otherwise; inspection: when `locations.inspection.source` does not
//      begin "documented default" (an authored location), its position and
//      look_at, export basis, with inspection_authored; otherwise none (the
//      game then frames the view of the stage's start:
//      bw/game/stage/stage_package.hpp, contract 6a). Any field missing or
//      of another type is RecordInvalid naming it.
//   5a. Material animation (in read_stage_package). Each
//      `animated_material_bindings` record names a mesh, a primitive and
//      one binding: its destination slot `anim_mat_entry` (the slot of the
//      mesh's animated-parameter name table its draw reads), its
//      `channel_name` and its `texture_stage` 0 or 1. Which source
//      channels feed a slot is the export's `material_animation` table of
//      the mesh's model: `slot_sources` lists, per destination slot, its
//      mapped source channels (`attachment_index` into `attached_clips`,
//      `ordinal` into that clip's `channels`), and each channel carries
//      `name` and `components` (`times_frames`, rows `c0` and `c1`, one
//      value per time, the times increasing from 0 and at most the clip's
//      `end_frame`); each attached clip names `container`, `clip`, `rate`
//      (above 0) and `end_frame`. A slot no source maps to holds zero: the
//      record binds nothing, its offsets stay at the material's zero, and
//      it is counted in zeroed_bindings (and in unbound_bindings when no
//      source channel of its name exists at all). A slot with sources
//      gives one curve per component: every mapped channel sampled,
//      linearly, at the union of the channels' key times and summed in
//      float in mapping order, which is the game's sum exactly between
//      keys because each channel is linear between its keys (a channel
//      holds its end values outside them); a slot of several sources is
//      counted in summed_bindings. A slot fed by several attached clips
//      has no single curve and is RecordInvalid (no stage has one). For
//      every record whose channel name has several source channels, its
//      mapped sources must equal the export's
//      `multiple_source_occurrences` entry for its mesh, primitive and
//      channel, and the package's counts of such records and of records
//      of a slot no source maps to must equal the export's `counts`
//      (RecordInvalid otherwise).
//      Each bound record gives two bindings of its mesh's draw (the
//      primitive): track `<clip id>/<slot>.<channel_name>.c0` to
//      texcoord<stage>_offset_u and `.c1` to texcoord<stage>_offset_v,
//      where the clip id is asset_id_from_container_record(container,
//      clip) and <slot> the destination slot in decimal. The clip is one
//      looping clip asset of weight tracks, the two curves of each bound
//      slot, end end_frame, rate as stored; the package plays each clip its
//      bindings name (`clips`, in first-use order). A field missing or of
//      another type is RecordInvalid naming it.
//   5b. Volumes (read_stage_volumes). A mesh sidecar's `volume_clip`, when
//      present, gives the mesh's volume records (`records`: id, centre in
//      the export basis, radius) and, for every primitive in order, its
//      `primitive_volumes` entry's dvol_id; the centres are changed once by
//      kExportBasis. A primitive without an entry, an entry whose volume
//      is not a record of the mesh, or a class above 3 is RecordInvalid.
//      A sidecar without one gives no volumes.
//   5h. Captures and environment sets (in read_stage_package). The STBL
//      rows (`environment.stbl.rows`, none when it is null) each give a
//      region (`region`), a FLAN time (`flan_key`) and, from
//      `cubemap.areas`, a cube: the entry naming the row, or the entry
//      with no row, which serves every row; a "cube" entry a Cube by id
//      (CubeMissing when the materials file lacks it), a "default black
//      cube" entry Black with its rgba. A region id selects the first
//      row whose region equals it, a negative id the id 0, and an id no
//      row holds row 0. Capture 0, the default, is what region -1
//      selects (with no rows, the entry naming row 0, else the entry with
//      no row). Then one capture
//      per `environment.area.decoded.records` record, in authored order
//      (its priority), with its region id's row: its `raw` sphere
//      (centre, radius) and oriented box (half extents, XYZ angles in
//      radians, translation, all in the game frame) must have the same
//      centre and one must contain the other; a box held by the sphere
//      (the sphere's radius at least the box's half diagonal, within
//      1e-6 of it) is a Box, a sphere held by the box (the radius at most
//      every half extent) a Sphere, and anything else RecordInvalid. A
//      Box's axes are the rows of Rx(ax) Ry(ay) Rz(az), each a D3DX
//      row-vector rotation (Ry(a) maps x to (cos a, 0, -sin a)), the
//      inverse of the record's world-to-box transform (translation, then
//      -Z, -Y and -X rotations); axes and centres are changed once by
//      kOriginalBasis. Each capture carries its source: the region id
//      (`region_id` of its record, -1 for capture 0; RecordInvalid outside
//      the 32-bit signed range) and the index of the row that id selects
//      (kNoStageSourceRow with no rows). Capture c above 0 is AREA record
//      c - 1. Environment sets: from `environment.flan.decoded`
//      (none when absent or blockless: the package has no sets and every
//      capture names kNoStageEnvironment), version at least 0x106
//      (RecordInvalid otherwise). A row's block is the last block whose
//      key is at most the row's time (the first block for a time below
//      them all) when the keys do not decrease; otherwise the first block
//      keyed exactly the time, or block 0, and
//      environment_keys_not_monotonic is set. Each block a row uses gives
//      one set, in first-use order (not key order), carrying the block's
//      index as its source_block, from its channel values (`values`,
//      by `channel`) and the CSTM fields that have no channel
//      (`environment.cstm.decoded.fields` by offset):
//        light_direction: the block's export light vector plus 0.001 on
//          z, normalised and negated (the direction the light travels),
//          changed by kExportBasis;
//        light_illuminance: pi times channels 90 to 92 (the diffuse
//          colour: a surface of albedo a facing the light then sends out
//          a times that colour, in cd/m2); the specular colour, channels
//          94 to 97, is not a field: one light, one colour;
//        sky_luminance: channels 54 to 56 (the uniform ambient);
//        fog: density channel 33 when channel 31 (distance fog on) is
//          above 0.5, else 0; start distance channel 32; cutoff distance
//          the CSTM distance end (offset 44) when above the start, else 0;
//          inscattering channels 51 to 53; height falloff 0, height 0,
//          largest opacity 1;
//        camera_far: channel 149;
//        exposure_compensation: log2(channel 1 / 0.18), the exposure key
//          against the meter's middle grey; exposure_min_ev100 and
//          exposure_max_ev100: the EV100 whose range end is the average
//          luminance L of channel 5 or 6 (the luminance limits, cd/m2):
//          log2(L / (kMiddleGrey kExposureCalibration)), the inverse of
//          average_luminance_at_ev100 (bw/rendering/postprocess/exposure.hpp);
//        the whole-scene filter, f: channels 14 to 16, each at least 0,
//          when channel 147 (the filter mode) is 2, and 1 otherwise (no
//          filter: the stages pair mode 0 with factors of 0, which would
//          leave the image black); it scales the scene's light before the
//          exposure meter reads it, so light_illuminance, sky_luminance and
//          fog inscattering are multiplied by it and content_luminance is
//          f (one content unit of light is f cd/m2);
//        colour_gamma: channel 2 / 2.2, the output gamma against the
//          display's decode; bloom_intensity: the grade's default (grade.hpp) when
//          channel 7 (bloom on) is above 0.5, else 0.
//      Every other field and channel is not consumed. A set that breaks
//      the payload's rule 14 is RecordInvalid.
//   5c. Visibility (in read_stage_package). `visibility.state` "stage
//      row" gives the three class distances `class_distances_m`, each
//      above 0 (the stage's own customizer row); a state beginning "not
//      used" gives none (no stage row and no mesh with volumes: nothing is
//      culled by class). Anything else is RecordInvalid.
//   5d. Stage number: stage_number_of(`stage`), which must equal
//      `preload.stage_number` (RecordInvalid otherwise).
//      stage_number_of(name) is 10 * (name[2] - '0') + (name[3] - '0') for
//      a name of at least four characters whose third and fourth are
//      decimal digits, and no value otherwise.
//   5e. Gimmicks: `preload.instantiated` false, then each `preload.gm`
//      record: its `name` and `gimmick_slot`; its collisions: each `hit`
//      record whose `published` is a name and whose `kind` is chit or
//      ehit, a resident collision (5g) in hit order; with a `motion`
//      object, its skeleton `model.<name>.skeleton` and each clip
//      asset_id_from_container_record(`source.container`,
//      `source.record`), kept with its file, frames and rate in
//      gimmick_motion; its parts: each
//      `export_meshes` id, which must be a preload, with the index of the
//      joint `motion.parts` names for it in `motion.skeleton.names`,
//      kStageGimmickBlendPart for a part of kind "blend" or with a null
//      joint (it follows the joints by its vertices' weights; 0 with no
//      motion). A field missing or of another type is RecordInvalid.
//   5g. Resident collisions. Each published chit or ehit hit definition
//      of a `preload.gm` record (5e) and then of a `preload.stage6_extra`
//      record (the fixed models the stage number enables), in record and
//      hit order: its id asset_id_from_qualified_name(`published`), kept
//      with its `container`, its `payload_record` and its kind in
//      resident_hits. A chit definition is cooked as a collision whose
//      parts hold only simple meshes, an ehit one as a collision whose
//      parts hold only complex meshes (hit_reader.hpp, build_collision with
//      the other record empty), so a gimmick's two pieces together answer
//      both as one piece of the terrain does. A published phit definition
//      (a physics body set, vfx.phit.create: boxes, spheres, capsules,
//      convex clouds and joints, which no collision payload holds) is not
//      cooked and no package names it: counted in unconverted_hits with
//      its id.
//   6. encode_stage_asset writes the package's payload, which
//      decode_stage_payload accepts; its failure is the decoder's error.
//      Each package mesh's volumes are those its mesh_volumes entry holds
//      (none when the entry is empty).
//   7. Gimmick motion (import_gimmick_motion). Each clip file holds the
//      gimmick's skeleton as nodes named by `motion.skeleton.names`
//      (parents before children, one root) and one animation. The
//      skeleton is the first file's joint nodes in the names' order: each
//      rest as stored and each inverse bind the inverse of the joint's
//      rest composed from the root (the joints are bound at their rest),
//      both changed to the engine's frame once as a character's are
//      (character_import.hpp, contract 1); each clip by import_clip with
//      a table of the skeleton's joints, all animated, at the clip's rate, with
//      the clip's frames; a clip's failure names the file.
//
// Core guidelines read: I.1 (pure functions of the bytes), E.27 (named
// failures with their place), R.1. Performance guidelines read: CDSA.32
// (the vertex and texel bytes are written in the GPU's layout once).
namespace bw::content_converter {

// Changes when any rule above changes; in every stage asset's input hash.
inline constexpr std::uint32_t kStageImportRevision = 9;

// Contract 2c: the selector variant the engine draws.
inline constexpr std::string_view kDrawnSelectorVariant = "feature_clear|0x0";
[[nodiscard]] std::string selector_key(const std::array<std::uint32_t, 2>& selector,
                                       std::uint32_t fog_mode);
// Contract 5d.
[[nodiscard]] std::optional<std::uint32_t> stage_number_of(std::string_view name) noexcept;

enum class StageImportError : std::uint8_t {
  None,
  GlbInvalid,
  JsonInvalid,
  RecordInvalid,
  PrimitiveMismatch,
  AttributeInvalid,
  CarriedNormalMissing,
  VertexRangeTooLarge,
  ClusterFailed,
  CubeInvalid,
  CubeMissing,
  InstancesMismatch,
  MeshEncodeFailed,
  TextureInvalid,
};
[[nodiscard]] std::string_view stage_import_error_name(StageImportError error) noexcept;

struct StageImportFailure {
  StageImportError error{StageImportError::None};
  // Where: the primitive, the JSON field, the node or the face.
  std::string where{};
  [[nodiscard]] bool ok() const noexcept { return error == StageImportError::None; }
};

struct StageMeshImport {
  MeshAssetData mesh{};
  // Contract 1: by local material index, the stage material id and whether
  // the draws of that index carry tangents.
  std::vector<std::string> materials{};
  std::vector<bool> material_tangents{};
  std::uint32_t carried_normal_primitives{};
  std::uint32_t welded_from{};
};

enum class StageMaterialParent : std::uint8_t { Lit, Constant, Sky };

struct StageMaterialRecord {
  StageMaterialParent parent{StageMaterialParent::Lit};
  std::array<std::array<float, 4>, kMaterialConstantCount> constants{};
  std::string base_color{};
  std::string base_color_1{};
  std::string normal{};
  std::string occlusion_reflectance{};
  std::string environment{};
  std::string blend_detail{};
  std::string luminance{};
  bool blended{};
  // Contract 2: the record's alpha test; nullopt when not established.
  std::optional<bool> alpha_test{false};
  std::uint32_t alpha_reference{};
  std::vector<std::uint32_t> selector{};
};

// Contract 3a: the authored features a record's selector selects.
struct StageMaterialFeatures {
  bool vertex_color{};
  bool vertex_illumination{};
};
[[nodiscard]] StageMaterialFeatures
stage_material_features(const StageMaterialRecord& record) noexcept;

// A texture's role, by the semantic that names it (contract 2).
enum class StageTextureRole : std::uint8_t { Color, Normal, Packed };

struct StageMaterials {
  std::map<std::string, StageMaterialRecord, std::less<>> records{};
  // Each texture the records name, with every role they name it in.
  std::map<std::string, std::set<StageTextureRole>, std::less<>> roles{};
  std::map<std::string, std::string, std::less<>> textures{};
  std::map<std::string, std::string, std::less<>> cubes{};
};
[[nodiscard]] StageImportFailure read_stage_materials(std::span<const std::byte> json,
                                                      StageMaterials& out);

struct StageMeshFiles {
  std::span<const std::byte> glb{};
  std::span<const std::byte> sidecar{};
  // The materials file read (contract 2): each primitive's record.
  const StageMaterials& materials;
};
[[nodiscard]] StageImportFailure import_stage_mesh(const StageMeshFiles& files,
                                                   StageMeshImport& out);

struct StageMaterialMapping {
  MaterialMapping mapping{};
  StageImportFailure failure{};
};
// Contract 2a: the asset id of `texture` in `role`.
[[nodiscard]] std::string stage_texture_id(const StageMaterials& materials,
                                           const std::string& texture, StageTextureRole role);

[[nodiscard]] StageMaterialMapping map_stage_material(const StageMaterialRecord& record,
                                                      const StageMaterials& materials,
                                                      bool tangents);

// Contract 2b: an HDR 2D texture's DDS.
[[nodiscard]] StageImportFailure import_stage_hdr_texture(std::span<const std::byte> dds,
                                                          TextureAssetData& out);

// The six faces in the export's file order posx, negx, posy, negy, posz,
// negz.
[[nodiscard]] StageImportFailure
import_stage_cube(const std::array<std::span<const std::byte>, 6>& faces, std::uint32_t edge,
                  TextureAssetData& out);

struct StageInstanceData {
  std::uint32_t mesh{};
  content::StageInstanceKind kind{content::StageInstanceKind::Terrain};
  std::array<float, content::kStageTransformFloats> transform{};
};
// Contract 5h: one capture of the package (capture 0 the default).
struct StageCaptureData {
  content::StageCaptureShape shape{content::StageCaptureShape::None};
  content::StageCubeState state{content::StageCubeState::Black};
  std::string cube{};
  std::array<float, 4> colour{};
  std::uint32_t environment{content::kNoStageEnvironment};
  // The source region id and environment row (contract 5h).
  std::int32_t source_region{-1};
  std::uint32_t source_row{content::kNoStageSourceRow};
  std::array<float, content::kStageTransformFloats> transform{};
  std::array<float, 3> extent{};
};
// Contract 5b: a mesh's visibility volumes and its draws' volume words.
struct StageMeshVolumes {
  std::vector<content::StageVolumeRecord> volumes{};
  std::vector<std::uint32_t> draw_words{};
};
[[nodiscard]] StageImportFailure read_stage_volumes(std::span<const std::byte> mesh_sidecar,
                                                    StageMeshVolumes& out);

// Contract 5a: one draw's binding of a clip track to a parameter.
struct StageTrackBinding {
  std::string mesh{};
  std::uint32_t draw{};
  std::string track{};
  std::string parameter{};
  std::string clip{};
};
// Contract 5a: a material clip, by id, as the bindings carry it.
struct StageClipData {
  float rate{};
  float end{};
  // Each weight track by name: its key frames and values.
  std::map<std::string, std::pair<std::vector<float>, std::vector<float>>, std::less<>> tracks{};
};
[[nodiscard]] ClipAssetData stage_clip_asset(const StageClipData& clip);

// Contract 5e: a gimmick as the package carries it.
struct StageGimmickData {
  std::string name{};
  // Contract 5e: its resident collisions [first_collision,
  // first_collision + collision_count).
  std::uint32_t first_collision{};
  std::uint32_t collision_count{};
  std::string skeleton{};
  std::uint32_t slot{};
  // Each part: its preload index and its joint.
  std::vector<std::pair<std::uint32_t, std::uint32_t>> parts{};
  std::vector<std::string> clips{};
};
// Contract 5e and 7: a gimmick's motion files.
struct StageGimmickClip {
  std::string id{};
  std::string name{};
  std::string file{};
  std::uint32_t frames{};
  std::uint32_t rate{};
};
struct StageGimmickMotion {
  // Empty for a gimmick with no motion.
  std::string skeleton{};
  std::vector<std::string> joints{};
  std::vector<StageGimmickClip> clips{};
};
struct GimmickMotionImport {
  SkeletonAssetData skeleton{};
  std::vector<ClipAssetData> clips{};
  StageImportFailure failure{};
};
// Contract 7: the files' bytes in the motion's clip order.
[[nodiscard]] GimmickMotionImport
import_gimmick_motion(const StageGimmickMotion& motion,
                      std::span<const std::span<const std::byte>> clip_glbs);

struct StagePackageData {
  std::vector<std::string> meshes{};
  // Contract 6: by mesh, its volumes; missing or empty entries have none.
  std::vector<StageMeshVolumes> mesh_volumes{};
  // Contract 5a: the material clips the package plays.
  std::vector<std::string> clips{};
  std::vector<StageInstanceData> instances{};
  std::vector<std::string> collisions{};
  std::vector<std::string> preloads{};
  // Contract 5h: the captures and the environment sets they give.
  std::vector<StageCaptureData> captures{};
  std::vector<content::StageEnvironmentRecord> environments{};
  content::StageSkyState sky_state{content::StageSkyState::None};
  std::uint32_t sky_mesh{content::kNoStageMesh};
  std::array<float, content::kStageTransformFloats> sky_transform{};
  bool class_distances{};
  std::array<float, 3> distances{};
  std::array<float, 3> spawn{};
  float spawn_facing_degrees{};
  bool inspection_authored{};
  std::array<float, 3> inspection_eye{};
  std::array<float, 3> inspection_target{};
  std::uint32_t stage_number{};
  content::StageSpawnState spawn_state{content::StageSpawnState::Script};
  std::vector<StageGimmickData> gimmicks{};
  // Contract 5g.
  std::vector<std::string> resident_collisions{};
};
// Contract 5g: a resident collision's source.
struct StageResidentHit {
  std::string container{};
  std::string record{};
  // True for a chit definition (simple meshes), false for ehit (complex).
  bool simple{};
};
struct StagePackageRead {
  StagePackageData package{};
  // By collision: the hit container path (below the install) it is
  // converted from.
  std::vector<std::string> hit_containers{};
  // Contract 5e and 5g: by gimmick, its motion; by resident collision,
  // its source; the phit definitions not cooked.
  std::vector<StageGimmickMotion> gimmick_motion{};
  std::vector<StageResidentHit> resident_hits{};
  std::vector<std::string> unconverted_hits{};
  // The sky state names a sky but neither yaw nor height (an authored
  // default package): it is placed at the identity.
  bool sky_placement_absent{};
  // Contract 5h: the FLAN keys are not in order; the row of time t takes the
  // first block keyed t, and the default the first block.
  bool environment_keys_not_monotonic{};
  // Contract 5a: the bindings and the clips they name.
  std::vector<StageTrackBinding> bindings{};
  std::map<std::string, StageClipData, std::less<>> clips{};
  std::uint32_t unbound_bindings{};
  std::uint32_t zeroed_bindings{};
  std::uint32_t summed_bindings{};
  StageImportFailure failure{};
};
struct StagePackageFiles {
  std::span<const std::byte> sidecar{};
  std::span<const std::byte> instances{};
};
[[nodiscard]] StagePackageRead read_stage_package(const StagePackageFiles& files,
                                                  const StageMaterials& materials);

[[nodiscard]] std::vector<std::byte> encode_stage_asset(const StagePackageData& data,
                                                        EncodeFailure& failure);

} // namespace bw::content_converter

#endif

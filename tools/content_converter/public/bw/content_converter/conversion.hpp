#ifndef BW_CONTENT_CONVERTER_CONVERSION_HPP
#define BW_CONTENT_CONVERTER_CONVERSION_HPP
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/install.hpp"
#include "bw/content_converter/texture_reader.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the converted-originals cache (docs/architecture/content.md,
// invariants 4, 6 and 7: written on the player's machine into a local cache
// that records the install; deterministic; every asset carries its input
// hash and format version and is rewritten only when either changes) and
// the command line that drives its writers: the exported characters'
// import, the slice import of a closed set of exports and the stage
// collision conversion from the install.
//
// Command line:
//   content_converter import-characters --exports DIR --install DIR --out DIR
//       [--animations] [--threads N]
//   content_converter import-slice --exports DIR --install DIR --out DIR
//       --set animation|secondary|stages|all|stage-fixture [--threads N]
//   content_converter convert [--install DIR] --out DIR [--only PREFIX]
//       [--threads N]
//   content_converter --dev-viewer-assets --output DIR
//   --exports is the export root, holding out/PW0 .. out/PW5 and
//   out/clips/PW0; --install the game's install, validated by signature
//   (content install.hpp; convert without it searches Steam); --out the
//   converted layer's directory, created if absent; --threads 0 (default)
//   is the hardware concurrency; --only limits convert's assets to ids with
//   that prefix; --animations, a flag with no value, adds the clips, the
//   rigs, the control points and the clip set; --set names the slice's
//   set (BadSet for another word). Exit 0 when nothing failed, 1 when any
//   asset failed (the report still names every one), 2 on a usage error, an
//   install that does not locate or validate, an export file missing, a
//   clip table that does not read, a set with no manifest or a manifest the
//   export's locator does not meet, an output directory
//   that cannot be written, a catalog that cannot be read, or a CrossOver
//   bottle listing the OS refuses during Steam discovery. When the jobs ran
//   before the error (the cache record's write failed), the report is
//   printed first, then the error, and the exit is 2.
//
// Contract, import-characters.
//   Inputs, all checked to exist before anything is written
//   (ExportsIncomplete, naming the first missing file), read in this
//   fixed list and nothing else: for each costume N in 0..5,
//   out/PW<N>/export/SK_PW<N>.glb and out/PW<N>/export/materials.json, with
//   --animations also out/PW<N>/export/rig.json and
//   out/PW<N>/export/SK_PW<N>_sockets.glb, and
//   out/clips/PW0/export/clips.json, the bone order every costume shares.
//   Nothing walks the export root; the one path a JSON file names that is
//   opened is a material record's BTX1 `exported_file`
//   (exported_image_files, character_import.hpp), relative to its
//   material file and below it; a missing one fails its costume.
//   Per costume (lower-case `pw<N>`), import_character (character_import.hpp)
//   gives the assets: `model.pw<N>.mesh` (Mesh), `model.pw<N>.mesh.skeleton`
//   (Skeleton), `model.pw<N>.mesh.material.<n>` for each draw n (Material,
//   map_material of its record, material_mapping.hpp, with its unmapped
//   fields file) and one `model.pw<N>.texture.dds.<image>` per image name
//   (Texture, import_texture), and `model.pw<N>.mesh.shapes.<n>` for each
//   morph set n (MorphTargets, encode_morph_targets). A costume whose import
//   fails writes none of its assets and fails its mesh id with the error's
//   name and its place.
//   Input hash (content::Hash, BLAKE3, InputHasher framing below), items in
//   this order: the text "character-import <kCharacterImportRevision>",
//   then for a mesh, a skeleton, a material or a morph set the costume's GLB
//   bytes, its materials.json bytes, clips.json's bytes and, for each image
//   file it names, the path as text and its bytes; a material also the text
//   "material-mapping <kMaterialMappingRevision>", a morph set the text
//   "morph-set"; a skeleton read with its rig the text "exported-rig
//   <kExportedRigRevision>", the rig file's bytes and the sockets file's;
//   for a texture the text
//   "texture-conversion <kTextureConversionRevision>", the role ("color",
//   "normal" or "packed") and the PNG's bytes; no encoder setting, since
//   no imported texture is block-encoded.
//   Every input that changes the output bytes is in the hash, so a skip
//   never keeps stale bytes; no absolute path, time or worker order is.
//   Morph sets, normal delta (morph_targets_asset.hpp): for each target,
//   the vertex normals are computed from the target's positions (rest plus
//   delta) and from the rest positions by one function, the normalized sum
//   of the outward unit normals of the triangles that use the vertex or a
//   vertex at the same rest position, over the group's triangles; the
//   delta is the first less the second, and zero for a vertex no triangle
//   uses (write_morph_normal_deltas). The import writes every set with its
//   group, so none is written with a zero normal delta in its place.
//   Report: besides the counts, a note per costume naming each draw's
//   source draw number and material number, the hidden draws left out, the
//   count of draws with stored tangents, of morph sets and of track
//   bindings and the model file's glTF generator; with animations a note
//   per rig naming its lead model and what it leaves out, a note per clip
//   with its file, its offsets flag, its count of upper-mask bones, the
//   largest direction-label angle dropped and its mask words as stored, and
//   a note per curve clip with its file, its track count, its loop and its
//   stored repeat word.
//   Record: the import removes the cache record before any other step,
//   its checks of the inputs included, and writes it last, only when no
//   asset failed, so a failed or partial import leaves a cache the game
//   refuses (bw/content/layers.hpp, open_layers). Its transaction is
//   `import-characters`: the small character fixture, admitted as such.
//   Animations (--animations): the clip table is read (read_clip_table)
//   before anything is written (ClipTableInvalid), and each of its clips'
//   files, out/clips/PW0/export/<file>, must exist (ExportsIncomplete).
//   Each clip is `model.pw0.motion.compress.<name>` (AnimationClip,
//   import_clip). Each costume's rig file and sockets file are imported
//   (import_rig, exported_rig.hpp; a failure fails the costume) and its
//   skeleton holds their control points. Each authored rig description
//   (`authored/chara/<name>/rig.txt`) whose `character` line names an
//   imported costume, compared without regard to case, is
//   `remaster.chara.<name>.rig` (Rig), cooked by cook_exported_rig of it
//   and the exported rig of the first costume it names, its lead; the
//   skeleton of every costume it names is written with that rig id, the
//   converter's knowledge of which models share a rig. A description naming
//   no imported costume is left out and noted. Each authored clip set
//   (`authored/chara/<name>/set/<set>.txt`) is `remaster.chara.<name>.set.<set>` (ClipSet), parsed
//   by parse_clip_set_text; a sample naming a clip the table does not hold fails the set by name.
//   Each clip's mask is checked (check_clip_mask) against the PW0 rig's `upper` mask, that rig
//   bound to PW0's imported skeleton as the runtime binds it; a mismatch, or a PW0 rig or skeleton
//   that cannot be bound, fails the clip by name. Without
//   --animations no clip, rig or set is written, no rig file is read,
//   every skeleton has no control point and its rig id is empty.
//   Animation input hash, after the "character-import" text: a clip, the
//   text "clip", its table's bytes and the clip file's bytes; a curve clip,
//   the text "curve-clip" and the curve file's bytes; a rig, the
//   description's bytes, the text "exported-rig <kExportedRigRevision>" and
//   its lead's rig file's and sockets file's bytes; a set,
//   the description's bytes and every table's bytes; a skeleton written
//   with a rig id adds the text "rig <id>" after its items. Each
//   clip whose dropped direction-label keys turn more than
//   kDirectionLabelDegrees from the identity (character_import.hpp, rule
//   12) adds one to the unmapped count `clip.direction_label_dropped`, and
//   one whose keys turn less but not zero to
//   `clip.direction_label_residual`; whether the clip is rewritten or
//   skipped.
//   Authored descriptions. The rig and clip set descriptions under
//   `tools/content_converter/authored/` are compiled into the converter
//   with the ids above; nothing at run time derives a rig from a model's
//   name.
//
// Contract, import-slice.
//   The set's closed manifest, `authored/slice/<set>.txt`
//   (slice_manifest.hpp), names every model, clip table, curve clip and
//   secondary rig; a set with none is refused (SetIncomplete: `all` needs
//   the stage packages, which no export holds, and `stages` has none
//   yet). Before anything is written: the export's
//   locator (the manifest's `locator` path) and each table are read, and
//   the locator must hold exactly the manifest's clips (check_locator;
//   ManifestRefused naming the error and the id); then every file is
//   checked to exist (ExportsIncomplete). The run is import-characters'
//   with --animations over the manifest's models in its order (`model.<name>
//   .mesh` and its assets, each model's skeleton ordered by its table's
//   bones, its rig file and, where named, its sockets file), each table's
//   clips (`<prefix>.<name in lower case>`, masks checked against the rig
//   of the prefix's model when the table says `mask`), and each curve clip
//   at its id (import_curve_clip, curve_clip.hpp) bound to its model
//   (bind_curve_clip); a model with a track binding no curve clip of the
//   run plays fails its mesh id. A model the manifest names a secondary rig
//   for has it read against its skeleton and control points
//   (import_secondary, secondary_import.hpp; a refusal fails its mesh id)
//   and written at `model.<name>.secondary`, stamped with the skeleton's
//   bone_names_hash, and its skeleton names that id (skeleton_asset.hpp,
//   rule 8); a model with none, and every model of import-characters,
//   names none. Ids, hashes, notes and records as above.
//   Transaction: the cache record, removed before any other step and
//   written last as above, only when no asset failed, names the
//   transaction `import-slice <set> <hash>`, the hash the BLAKE3 (hex) of
//   InputHasher frames (kind Rig, id `import.slice.<set>`): the manifest
//   text, the locator's bytes, then every file the import read (each
//   model, materials, bones, rig, sockets and secondary file, each image a
//   material
//   file names, each table and each table clip's file, each curve file),
//   sorted by its path below the export root, its path and its bytes'
//   BLAKE3. A run that fails anywhere leaves no record, so no cache an
//   earlier or a failed generation left is admitted as this one's.
//
//   Space. Every asset written is in the engine's frame
//   (bw/math/frame/basis.hpp). Each input is changed once by the basis of
//   what it was read from (source_bases.hpp): the exported characters by
//   kExportBasis (character_import.hpp); the authored descriptions' places
//   and directions, which hold the original's numbers, by kOriginalBasis
//   in cook_rig (rig_text.hpp, contract 2d); the exported rigs' sockets by
//   kExportBasis (exported_rig.hpp); the stage collision records by
//   kOriginalBasis (hit_reader.hpp).
//
// Contract, --dev-viewer-assets (the development preview's overlay layer).
//   Inputs: none but what is compiled into the converter. No install is
//   located or read, no export and no original asset; the executable is
//   never read. --output is the overlay layer's directory, created if
//   absent; the run writes into it alone, and the viewer mounts it ahead
//   of the cache (its --overrides).
//   Assets, each written by the writers the other runs use, at
//   kCookedFormatVersion with its ordinary id and input hash:
//     `development.preview.floor.mesh` (Mesh): one draw of two triangles,
//       a square plane at z = 0 of side bw::development::preview::
//       kFloorExtent (200 m) centred on the origin, front faces up, every
//       normal +z, tangents along +x, the first texture coordinates
//       spanning 0 to 200 across it so the texture repeats once a metre;
//       no skeleton, no morph set, no track binding;
//     `development.preview.floor.mesh.material.0` (Material): opaque, lit,
//       rough and not metallic, its base colour the grid texture;
//     `development.preview.floor.texture.grid` (Texture): a small square
//       neutral grid, one cell a repeat, its lines a darker grey than its
//       field, repeating seamlessly, with its mips;
//     `remaster.chara.pw0.set.locomotion` (ClipSet): the authored clip set
//       `authored/chara/pw0/set/locomotion.txt` (clip_set_text.hpp), which
//       import-characters --animations also writes (above), naming the
//       stand, walk and dash clips the cache holds; its clips are not
//       written here.
//   The floor's geometry, material and texture are defined in the
//   converter in our own words: project-authored, not game content.
//   Input hash: the text "dev-viewer-assets <kDevViewerAssetsRevision>",
//   then for the set its description's bytes; framed as below.
//   Incremental and write as below. Record: none is written on failure: a
//   run that fails anywhere leaves no completion record of its own in the
//   overlay (the layer's record is written last, only when every asset
//   was written), and no file outside --output is touched. Exit 0 when
//   every asset was written, 1 when one failed, 2 on a usage error or an
//   output directory that cannot be written.
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Source/Editor/AdvancedPreviewScene/Private/AdvancedPreviewScene.cpp:93-102
//   (the advanced preview's floor mesh with a grid material),
//   Engine/Source/Editor/AdvancedPreviewScene/Public/AssetViewerSettings.h:56-59 (the
//   floor mesh, M_Grid and its scale): our plane and grid texture are local equivalents,
//   not those assets.
//
// Contract, convert (stage collision).
//   Plan: the container list is the union of the .rat files' entries
//   (rat_index.hpp), sorted bytewise by relative path. A stage piece's hit
//   container, `graphics/bg/<stage>/terrain/<piece>/hit/cpe_hit.cpr`, is a
//   Collision job, decided by plan_conversion from the path alone; every
//   other container is counted as skipped by kind. The --only prefix is
//   applied by the run, by asset id. The job reads the container's
//   `chit.bin` and `ehit.bin` records, builds the collision data and
//   writes one asset of kind Collision (hit_reader.hpp, contracts 2, 5 and
//   6). Its id is the container-record id of the container's path with the
//   record name `collision` (content asset_id.hpp,
//   asset_id_from_container_record); a later container deriving an id an
//   earlier one holds fails, naming the first. Its input hash is over the
//   text "collision-conversion <kCollisionConversionRevision>", then for
//   `chit.bin` and for `ehit.bin`, in that order, one byte saying whether
//   the record is there and its bytes when it is. A read, build or encode
//   failure fails the asset with the error's name and its shape or part.
//   The shapes the build leaves out are counted in the report under one
//   label per class, on a build failure too.
//
// Contract, both.
//   Input hash framing (InputHasher): the format version as 4
//   little-endian bytes, the kind as 4 little-endian bytes, then the id and
//   each item as an 8-byte little-endian length followed by its bytes;
//   finish() is BLAKE3 of that buffer (content cooked_asset.hpp,
//   hash_bytes).
//   Incremental: an output file that exists, parses, carries
//   kCookedFormatVersion and the same input hash is skipped unread
//   further; a material is skipped only when its unmapped fields file
//   also exists and parses, and that file is read to count its fields for
//   the report; anything else is rewritten.
//   Write: the whole file to "<path>.tmp" in the output directory, then
//   renamed over the destination, so a reader never sees a partial asset;
//   a failure removes the temporary. Directories are created as needed.
//   A material's unmapped fields file (material_mapping.hpp) is written
//   the same way, before the material's asset, at the asset's path with
//   kUnmappedFieldsSuffix appended; when that write fails the material
//   fails by name and its asset is not written. No asset id maps to that
//   path, nothing walks a layer directory, and the game never opens it.
//   Parallel: jobs run on `threads` workers; each job's output depends on
//   its inputs alone, so the cache bytes are the same for any thread count
//   and any order; the report is sorted by id before it is printed.
//   Record: after the jobs, the converted cache record (content
//   layers.hpp) is written with the install path and the graphics
//   container count the install's validation counted, last, so a cache
//   without the record is one whose run did not finish (for the import,
//   or did not succeed whole). convert's record names the transaction
//   `convert`, which the runtime does not admit alone (content layers.hpp,
//   open_layers): its collision is read through an overrides layer or by a
//   later import into the same cache.
//   Report: converted, skipped (unchanged), skipped by kind, failed with
//   id and reason, unmapped fields with counts, notes, the elapsed seconds
//   and bytes written; render_report prints it in that order, one line
//   each, each line carrying its count or its id and reason in decimal,
//   the seconds line last but one; the label wording is the tool's own and
//   no caller parses it. Deterministic but for the time line.
//   Determinism: two runs over the same inputs produce byte-identical
//   caches, record included.
//
// Core guidelines read: CP.3 and CP.31 (jobs share nothing writable and
// carry their results by value), CP.23 (workers are joined before the
// report), E.27 (every failure is a named row, never a stop), I.1 (every
// path and option is an argument). Performance guidelines read: GDSA.8
// and GDSA.13 (work is partitioned by asset and grouped by kind),
// CACHE.1 (per-job state is per thread, nothing shared is written during
// the run), TLM.5 was read; the report is formatted once at the end.
namespace bw::content_converter {

enum class JobKind : std::uint8_t {
  Other,
  // A stage piece's hit container.
  Collision,
};

struct ConversionJob {
  // Relative to the data root, '/' separators.
  std::string container{};
  JobKind kind{JobKind::Other};
};

struct ConvertOptions {
  std::optional<std::filesystem::path> install{};
  std::filesystem::path output{};
  std::string only_prefix{};
  std::uint32_t threads{};
};

struct ImportOptions {
  std::filesystem::path exports{};
  std::filesystem::path install{};
  std::filesystem::path output{};
  bool animations{};
  // import-slice: the set.
  std::string set{};
  std::uint32_t threads{};
};

enum class Command : std::uint8_t {
  Convert,
  ImportCharacters,
  ImportSlice,
  // --dev-viewer-assets.
  DevViewerAssets,
};

// --dev-viewer-assets: the overlay layer's directory.
struct DevViewerAssetsOptions {
  std::filesystem::path output{};
};

enum class UsageError : std::uint8_t {
  None,
  UnknownCommand,
  UnknownOption,
  MissingValue,
  DuplicateOption,
  OutputMissing,
  BadNumber,
  // import-characters or import-slice without --exports or --install, or
  // import-slice without --set.
  InputMissing,
  // --set of another word than the four.
  BadSet,
};
struct ConvertParse {
  Command command{Command::Convert};
  ConvertOptions options{};
  ImportOptions import{};
  UsageError error{UsageError::None};
  // Command::DevViewerAssets.
  DevViewerAssetsOptions dev_viewer{};
  // The argument concerned, or empty when none is (no arguments,
  // OutputMissing, InputMissing).
  std::string_view argument{};
  [[nodiscard]] bool ok() const noexcept { return error == UsageError::None; }
};
[[nodiscard]] ConvertParse parse_convert_arguments(std::span<const std::string_view> arguments);
inline constexpr std::string_view kConvertUsage =
    "content_converter import-characters --exports DIR --install DIR --out DIR [--animations] "
    "[--threads N]\n"
    "       content_converter import-slice --exports DIR --install DIR --out DIR "
    "--set animation|secondary|stages|all|stage-fixture [--threads N]\n"
    "       content_converter convert [--install DIR] --out DIR [--only PREFIX] [--threads N]\n"
    "       content_converter --dev-viewer-assets --output DIR";

// Numbers the import rules above and of character_import.hpp: any change
// to them changes the number, and the number is in every imported asset's
// input hash, so a rule change rewrites the import's assets.
// 2: stored tangents from the carried channels, second UV by record.
// 3: every coordinate changed to the engine's frame (source_bases.hpp).
// 4: morph sets, track bindings, the effective feature words, BTX1 images
// of their own, list-form clip tables and curve clips.
inline constexpr std::uint32_t kCharacterImportRevision = 5;
// Numbers the rules of exported_rig.hpp the same way: it is in every
// skeleton's input hash that holds control points.
inline constexpr std::uint32_t kExportedRigRevision = 1;
// The angle, in degrees, above which a dropped direction label counts as
// one rather than as a residual of the identity.
inline constexpr double kDirectionLabelDegrees = 1.0e-3;
// Numbers the texture rules of texture_reader.hpp and import_texture the
// same way. 2: imported PNGs, colour decoded from sRGB. 3: uncompressed,
// half-float Color and Packed and 8-bit Normal, mips filtered in the
// working space, so no block-encoded texture is kept by a skip.
inline constexpr std::uint32_t kTextureConversionRevision = 3;
// Numbers the collision rules of hit_reader.hpp the same way: it is in
// every collision asset's input hash. 2: positions changed to the engine's
// frame (source_bases.hpp, kOriginalBasis).
inline constexpr std::uint32_t kCollisionConversionRevision = 2;

// Numbers the rules of the --dev-viewer-assets contract the same way: it is
// in every asset that run writes. 2: the floor's triangles wound as the
// engine's front faces.
inline constexpr std::uint32_t kDevViewerAssetsRevision = 2;

// The costumes import-characters reads, in order.
inline constexpr std::uint32_t kCostumeCount = 6;

// Pure: the jobs for a sorted container list, kinds decided by the
// container's path.
[[nodiscard]] std::vector<ConversionJob>
plan_conversion(std::span<const std::string> containers_sorted);

struct FailedAsset {
  std::string id{};
  std::string reason{};
};
struct UnmappedCount {
  std::string field{};
  std::uint64_t count{};
};
struct ConversionReport {
  std::uint64_t converted{};
  std::uint64_t skipped_unchanged{};
  std::uint64_t skipped_by_kind{};
  std::vector<FailedAsset> failed{};
  std::vector<UnmappedCount> unmapped{};
  std::vector<std::string> notes{};
  std::uint64_t bytes_written{};
  double seconds{};
};
[[nodiscard]] std::string render_report(const ConversionReport& report);

enum class ConvertError : std::uint8_t {
  None,
  InstallNotLocated,
  OutputNotWritable,
  CatalogUnreadable,
  ExportsIncomplete,
  ClipTableInvalid,
  // import-slice: the set has no manifest.
  SetIncomplete,
  // import-slice: the manifest or the locator is refused (slice_manifest.hpp).
  ManifestRefused,
};
// The report is filled only after the jobs ran; an error with an empty
// report means the run stopped before them, and the executable prints the
// report first when it is not empty. The executable's stderr names the
// error enumerator (install.hpp or ConvertError) and the path concerned.
struct ConvertResult {
  ConversionReport report{};
  ConvertError error{ConvertError::None};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == ConvertError::None; }
};

// The OS-bound runs over a located install.
[[nodiscard]] ConvertResult run_conversion(const ConvertOptions& options,
                                           const content::InstallLocation& install);
[[nodiscard]] ConvertResult run_character_import(const ImportOptions& options,
                                                 const content::InstallLocation& install);
[[nodiscard]] ConvertResult run_slice_import(const ImportOptions& options,
                                             const content::InstallLocation& install);
// The --dev-viewer-assets run: no install.
[[nodiscard]] ConvertResult run_dev_viewer_assets(const DevViewerAssetsOptions& options);

// The input hash of a list of items, in order, as the contract states, so
// a test can compute the expected value.
class InputHasher {
public:
  InputHasher(content::AssetKind kind, std::string_view id);
  void add(std::span<const std::byte> bytes);
  void add_text(std::string_view text);
  [[nodiscard]] content::Hash finish() const noexcept;

private:
  // The framed bytes, held as characters: a string's storage is copied
  // and freed whole in every build configuration, where an unoptimized
  // byte vector touches each element, and each job frames a whole costume.
  std::string buffer_{};
};

} // namespace bw::content_converter

#endif

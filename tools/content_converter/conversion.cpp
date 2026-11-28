#include "bw/content_converter/conversion.hpp"

#include "bw/animation/skeleton_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/install.hpp"
#include "bw/content/layers.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/clip_reader.hpp"
#include "bw/content_converter/clip_record_reader.hpp"
#include "bw/content_converter/clip_set_text.hpp"
#include "bw/content_converter/clusters.hpp"
#include "bw/content_converter/control_point_reader.hpp"
#include "bw/content_converter/cpr_container.hpp"
#include "bw/content_converter/hit_reader.hpp"
#include "bw/content_converter/material_mapping.hpp"
#include "bw/content_converter/mesh_reader.hpp"
#include "bw/content_converter/rat_index.hpp"
#include "bw/content_converter/rig_text.hpp"
#include "bw/content_converter/skeleton_reader.hpp"
#include "bw/content_converter/texture_reader.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/morph_targets_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"

#include "authored.hpp"
#include "bytes.hpp"
#include "cloth_model.hpp"
#include "deformable_mesh.hpp"
#include "description_text.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of bw/content_converter/conversion.hpp:
// the command line parse, the plan, the input hash, the report text and the
// run over an install.
//
// Contract (the header's), with the readings it leaves open:
//   Command line: arguments[0] is the command; options are read left to
//   right, each followed by its value (the next argument, whatever it
//   holds). The first failure is returned: an option outside the six is
//   UnknownOption, a second use of one is DuplicateOption, an option with
//   no argument after it is MissingValue, then the value's own check
//   (--threads a decimal u32, --bc7-uber a decimal 0..4: BadNumber;
//   --normal-green as-stored or flip: BadNormalGreen). OutputMissing is
//   reported after the scan when --out never appeared. `argument` views the
//   offending argument (the command, the option or the value), empty for
//   OutputMissing and for no arguments at all.
//   Plan: one job per container, in the given order, so the plan's order is
//   the sorted container order. Kinds by the last two path components:
//   ".../model/mesh.cpr" is Model; ".../texture/texture.cpr" and any ".cpr"
//   directly inside a directory named shared_texture or cubemap is Textures;
//   everything else is Other. The run's index pass reads every Other
//   container and treats one that holds DDS or DDSC records as a Textures
//   job.
//   Input hash framing as the header states it; the length before every
//   item means moving bytes across the boundary of two items changes the
//   hash. add and add_text frame alike: text is its bytes.
//   Material inputs: first the text "material-mapping <revision>"; then "the
//   material's block bytes", the MaterialBlock the mesh reader read,
//   written field by field in declaration order as little-endian words
//   (floats as their bit patterns, flags as one byte): the block is parsed
//   from several chunks (the material's container and the nearest preceding
//   knsS), and these are exactly the values the mapping reads; then every
//   name of the texture table, in order; then, when the block has a BTX0
//   slot, the descriptor (the record's slot bytes) and the payload (the
//   PNG of a DDS record) of the texture record its first BTX0 slot names,
//   found by qualified name where the index saw it; last the text
//   "vertex-color 1" when the material is written with that switch. A BTX0 slot naming a
//   DDSC (cube) record fails the material: its base alpha has no stated
//   class. The record's container is read and parsed once per job, for the
//   hash; the PNG is decoded only for a material that is converted. A
//   skipped material's unmapped fields are counted from its unmapped fields
//   file, so an unchanged rerun reports the same fields. A failed write of
//   that file names it ("unmapped fields file: " and the OS message); the
//   file's bytes count in bytes_written, and the material counts once, as
//   converted, when its asset is written.
//   Mesh inputs: the text "mesh-conversion <kMeshConversionRevision>", header.bin, then every
//   buffer record a VTX, VTXS or IDX chunk names, in document order of the
//   chunks, then motion.bil and motion._bl when present, then each
//   shapeoffset record a VTXS names that exists, in document order, then
//   anim_mat.bin when present. A morph
//   set's inputs are the same revision text, its shapeoffset record (the
//   s-th of that list), header.bin and the buffer records in the order
//   above. The handedness rule runs once per model job, before the mesh and
//   its morph sets are encoded; when it fails, the mesh and every morph set
//   fail with "tangent handedness: <enumerator> group <n>". A texture's inputs are the
//   revision text "texture-conversion <kTextureConversionRevision>", the green
//   convention as its command-line spelling ("as-stored" or "flip") and the
//   BC7 uber level in decimal, for every texture whatever its format, then
//   the descriptor (the record's slot bytes), then its PNG (DDS) or its six
//   PNGs in content order (DDSC).
//   --only: an asset is written only when its id starts with the prefix.
//   An asset outside the prefix appears in no count of the report. A
//   failure before an id is known (a container that does not read or
//   parse, a record whose id does not derive) is reported whatever the
//   prefix, because the container might hold assets inside it.
//   Skipping: the existing file is read whole; it is skipped when it
//   parses, names the same id and kind (check_expectations) and carries
//   the same input hash; its payload hash is not checked.
//   The skeleton's bind block is B, as the header states: over PW0, posing
//   clip frames under each block, block B gives the smaller change in
//   length of edges between bones on 4 of 4 chosen frames and 121 of 121
//   frames of one clip. The reader leaves it Unknown and this run fills it.
//   A mesh names its skeleton id whenever the container holds either
//   skeleton record, even when the skeleton fails to read: the skeleton is
//   then a failed row and a load of the id reports it missing, rather than
//   the mesh hiding that it binds to one.
//   The model's texture table is the sibling texture/default.cpr. When that
//   file does not exist the table is empty (17 shipped meshes have none and
//   only empty TR blocks); when it exists and does not read, parse or yield
//   a table, every material with a slot fails with that reason.
//   Id collisions: the index pass derives every texture record's id and
//   every mesh id. A second asset with an id already taken, or a texture id
//   that extends a mesh id (where the mesh's split ids live), fails by name
//   with the container that holds the first; the first is kept. A model
//   whose mesh id collides still has its job run: every asset of it the
//   prefix admits (the mesh, each material, the skeleton, each morph set)
//   is a failed row with the collision, so a prefix naming a split id
//   still sees the loser's rows; nothing of it is written or counted.
//   The probe file that tests the output directory is written and removed
//   before the run; a removal the OS refuses is OutputNotWritable. The
//   cache record is removed before any job runs and written last, so an
//   interrupted run never leaves a record claiming a finished conversion.
//   The report is filled only once the jobs ran: an error returned before
//   them carries the empty report, and the one after them (the record's
//   write) carries the whole report.
//   bytes_written counts every file written, the record included.
//   Unmapped counts are gathered from every model asset the prefix admits,
//   converted or skipped alike (a material that fails adds none), so the
//   report of an unchanged rerun names the same fields: material fields as
//   "material.<name>",
//   chunks the mesh reader did not read as "mesh_chunk.<tag>", record tags
//   outside the eight known ones as "record_tag.<tag>" (bytes outside
//   printable ASCII as \xNN).
//   Report text: one line per item, "<label>: <value>"; failures as
//   "failed: <id>: <reason>" and unmapped fields as "unmapped: <field>:
//   <count>", in the report's order; seconds with three decimals.
//   Clips. A character's clip container is one whose path holds
//   "graphics/chara/" and ends "/motion/compress/bundler.cpr",
//   "/motion/nocompress/bundler.cpr", "/shape/nocompress/bundler.cpr" or
//   "/matanim/nocompress/bundler.cpr"; <dir> is the path between
//   "graphics/chara/" and that ending, so the model is
//   ".../graphics/chara/<dir>/model/mesh.cpr" spelled as the clip
//   container spells it. A motion clip is a vfx.motion.create CALL whose
//   motion.a argument names its record; a CALL without that argument, or
//   whose record the bundler lacks, fails under the CALL's id. A model
//   container that is absent or does not parse fails every clip as
//   NoSkeleton, as one without skeleton records does. The `.fp` record of
//   clip record `<stem>._ba` is `<stem>.fp`. Shape and material clips take
//   their ids from the bundler's sibling list file `nocompress.cpr`: its
//   shape.l arguments (a shape clip's record is the motion.a-like shape.a
//   argument of the bundler's CALL of that name) and its matanim.a and
//   matanim.i arguments (the `._ma` and `.cil` records by qualified name).
//   A list file that is absent or does not parse fails the container.
//   Authored descriptions: a path that is neither form names no asset and
//   fails under its path. A rig description gives one rig, the id its path
//   names; a text that does not parse, or that lists a name an earlier
//   description in path order also lists (compared lower-cased), fails
//   under that id. Under --only, an authored job reads nothing for an id
//   that lacks the prefix.
//   A model's skeleton: its model directory is the container's path less
//   "/model/mesh.cpr", and its name that directory's last component,
//   lower-cased. The rig id is the first rig description's, in path order,
//   whose `character` line lists the name, when the name resolves to this
//   directory: `graphics/chara/<name>` when any catalog container lies
//   under it, ignoring case, and `concept/<name>` otherwise. The control
//   points are the first USER record starting `_CPB` of the catalog's
//   "<directory>/controlpoint/controlpoint.cpr", matched ignoring case; a
//   container that exists and does not read or parse, or a record that
//   does not read, fails the skeleton by name. A clip's names hash is
//   taken from its skeleton as the model job encodes it.
namespace bw::content_converter {

namespace {

namespace fs = std::filesystem;
using Tag = std::array<char, 4>;

constexpr std::string_view kCommand = "convert";
constexpr std::string_view kInstallOption = "--install";
constexpr std::string_view kOutOption = "--out";
constexpr std::string_view kOnlyOption = "--only";
constexpr std::string_view kThreadsOption = "--threads";
constexpr std::string_view kNormalGreenOption = "--normal-green";
constexpr std::string_view kUberOption = "--bc7-uber";
constexpr std::uint32_t kMaxUberLevel = 4;
constexpr std::string_view kAsStored = "as-stored";
constexpr std::string_view kFlipGreen = "flip";

constexpr std::string_view kMeshCreateCall = "vfx2.mesh.create";
constexpr std::string_view kMotionCreateCall = "vfx.motion.create";
constexpr std::string_view kMotionArgument = "motion.a";
constexpr std::string_view kShapeCreateCall = "vfx.shape.create";
constexpr std::string_view kShapeArgument = "shape.a";
constexpr std::string_view kShapeListArgument = "shape.l";
constexpr std::string_view kMaterialClipArgument = "matanim.a";
constexpr std::string_view kMaterialNamesArgument = "matanim.i";
constexpr std::string_view kCharaDirectory = "graphics/chara/";
constexpr std::string_view kMotionCompressEnd = "/motion/compress/bundler.cpr";
constexpr std::string_view kMotionNocompressEnd = "/motion/nocompress/bundler.cpr";
constexpr std::string_view kShapeEnd = "/shape/nocompress/bundler.cpr";
constexpr std::string_view kMaterialClipEnd = "/matanim/nocompress/bundler.cpr";
constexpr std::string_view kListFile = "nocompress.cpr";
constexpr std::string_view kClipParameters = "Param/compressParam.cpr";
constexpr std::string_view kMotionRecordSuffix = "._ba";
constexpr std::string_view kClipRecordSuffix = ".fp";
constexpr std::string_view kWaistBone = "Waist_direction";
constexpr std::string_view kPlayerMeshPrefix = "model.pw0.";
constexpr std::array<char, 4> kControlPointMagic{'_', 'C', 'P', 'B'};
constexpr std::string_view kModelContainerEnd = "/model/mesh.cpr";
constexpr std::string_view kHeaderRecord = "header.bin";
constexpr std::string_view kBilRecord = "motion.bil";
constexpr std::string_view kBlRecord = "motion._bl";
constexpr std::string_view kRatExtension = ".rat";
constexpr std::string_view kTemporarySuffix = ".tmp";
constexpr std::size_t kCubeFaces = 6;
constexpr std::size_t kCubeTableBytes = 48;

constexpr Tag kVtxTag{'V', 'T', 'X', ' '};
constexpr Tag kVtxsTag{'V', 'T', 'X', 'S'};
constexpr Tag kIdxTag{'I', 'D', 'X', ' '};
constexpr Tag kTanmTag{'T', 'A', 'N', 'M'};
constexpr Tag kKns2Tag{'k', 'n', 's', '2'};
constexpr Tag kKnsCTag{'k', 'n', 's', 'C'};
constexpr Tag kCf1iTag{'C', 'F', '1', 'I'};
// The texture-motion name list of a model container: "TLST", a count, then
// per entry a zero word and a 32-byte NUL-padded name.
constexpr std::string_view kAnimMatRecord = "anim_mat.bin";
constexpr Tag kTlstMagic{'T', 'L', 'S', 'T'};
constexpr std::size_t kTlstHeaderBytes = 8;
constexpr std::size_t kTlstEntryBytes = 36;
constexpr std::size_t kTlstNameAt = 4;
constexpr std::size_t kTlstNameBytes = 32;
constexpr std::size_t kTanmBytes = 8;
// The lit template's parameters a texture-motion track binds to, by the
// TANM's first word: the texture coordinate set it moves.
constexpr std::array<std::string_view, 2> kOffsetU{"texcoord0_offset_u", "texcoord1_offset_u"};
constexpr std::array<std::string_view, 2> kOffsetV{"texcoord0_offset_v", "texcoord1_offset_v"};

// ---- names ----------------------------------------------------------------

template <typename Enum, std::size_t N>
std::string_view enum_name(Enum value, const std::array<std::string_view, N>& names) noexcept {
  const auto index = static_cast<std::size_t>(value);
  return index < N ? names[index] : std::string_view("Unknown");
}

std::string_view name_of(CprError e) noexcept {
  static constexpr std::array<std::string_view, 12> kNames{"None",
                                                           "TooShort",
                                                           "BadMagic",
                                                           "UnsupportedVersion",
                                                           "LayoutInconsistent",
                                                           "NameOutOfRange",
                                                           "NameUnterminated",
                                                           "PayloadOutOfRange",
                                                           "ArgumentRangeOutOfRange",
                                                           "ArgumentValueOutOfRange",
                                                           "SlotOutOfRange",
                                                           "TailOutOfRange"};
  return enum_name(e, kNames);
}
std::string_view name_of(RatError e) noexcept {
  static constexpr std::array<std::string_view, 8> kNames{"None",
                                                          "TooShort",
                                                          "BadMagic",
                                                          "SizeMismatch",
                                                          "SectionOutOfRange",
                                                          "FileTableMisaligned",
                                                          "StringOutOfRange",
                                                          "StringUnterminated"};
  return enum_name(e, kNames);
}
std::string_view name_of(MeshReadError e) noexcept {
  static constexpr std::array<std::string_view, 16> kNames{"None",
                                                           "HeaderRecordMissing",
                                                           "BadModelMagic",
                                                           "ChunkOverrun",
                                                           "DeclarationUnsupported",
                                                           "LayoutInvalid",
                                                           "BufferMissing",
                                                           "BufferSizeNotMultipleOfStride",
                                                           "IndexBufferSizeInvalid",
                                                           "DrawOutsideGroup",
                                                           "DrawRangeInvalid",
                                                           "PrimitiveTypeUnsupported",
                                                           "BoneMapMalformed",
                                                           "MaterialBlockMalformed",
                                                           "MorphSetMalformed",
                                                           "MorphSetGroupMissing"};
  return enum_name(e, kNames);
}
std::string_view name_of(SkeletonReadError e) noexcept {
  static constexpr std::array<std::string_view, 10> kNames{
      "None",          "NoSkeleton",    "RecordPairIncomplete", "BadMagic",         "SizeMismatch",
      "CountMismatch", "IndexMismatch", "ParentInvalid",        "RootCountInvalid", "NameInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(TextureTableError e) noexcept {
  static constexpr std::array<std::string_view, 3> kNames{"None", "CallMissing",
                                                          "ArgumentSlotUnexpected"};
  return enum_name(e, kNames);
}
std::string_view name_of(SlotError e) noexcept {
  static constexpr std::array<std::string_view, 4> kNames{"None", "IndexOutOfRange",
                                                          "TextureMissing", "IdInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(content::AssetIdError e) noexcept {
  static constexpr std::array<std::string_view, 6> kNames{
      "None", "Empty", "TooLong", "EmptySegment", "SegmentTooLong", "InvalidCharacter"};
  return enum_name(e, kNames);
}
std::string_view name_of(DescriptorError e) noexcept {
  static constexpr std::array<std::string_view, 2> kNames{"None", "DescriptorSizeInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(PlanError e) noexcept {
  static constexpr std::array<std::string_view, 6> kNames{
      "None",          "FormatUnsupported", "SignUnsupported", "HalfWidthMismatch",
      "ExtentInvalid", "ImageCountInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(MaterialMappingError e) noexcept {
  static constexpr std::array<std::string_view, 3> kNames{"None", "SwitchesNotAdmitted",
                                                          "BlendMarkerUnknown"};
  return enum_name(e, kNames);
}
std::string_view name_of(TangentHandednessError e) noexcept {
  static constexpr std::array<std::string_view, 6> kNames{"None",
                                                          "TangentTypeUnsupported",
                                                          "DrawOutOfRange",
                                                          "DrawRangesOverlap",
                                                          "MorphVertexCountMismatch",
                                                          "VertexCountOverflow"};
  return enum_name(e, kNames);
}
std::string_view name_of(ClusterError e) noexcept {
  static constexpr std::array<std::string_view, 4> kNames{"None", "PositionMissing",
                                                          "DrawRangeInvalid", "SlotOutOfRange"};
  return enum_name(e, kNames);
}
std::string_view name_of(ClipReadError e) noexcept {
  static constexpr std::array<std::string_view, 9> kNames{"None",
                                                          "BadMagic",
                                                          "Truncated",
                                                          "BoneCountMismatch",
                                                          "TrackMapInvalid",
                                                          "ChannelFormatUnsupported",
                                                          "KeyCountInvalid",
                                                          "NameInvalid",
                                                          "ChannelNamesDiffer"};
  return enum_name(e, kNames);
}
std::string_view name_of(ClipRecordError e) noexcept {
  static constexpr std::array<std::string_view, 5> kNames{"None", "BadMagic", "Truncated",
                                                          "TagMismatch", "FrameInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(ControlPointError e) noexcept {
  static constexpr std::array<std::string_view, 5> kNames{
      "None", "BadMagic", "Truncated", "PointCountUnsupported", "InfluenceCountInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(RigTextError e) noexcept {
  static constexpr std::array<std::string_view, 7> kNames{
      "None",           "UnknownStatement", "ArgumentCount", "InvalidNumber",
      "UnknownKeyword", "OutOfPlace",       "NodeOrder"};
  return enum_name(e, kNames);
}
std::string_view name_of(RigCookError e) noexcept {
  static constexpr std::array<std::string_view, 4> kNames{"None", "MaskUnknown", "ReferenceInvalid",
                                                          "EncodeFailed"};
  return enum_name(e, kNames);
}
std::string_view name_of(ClipSetTextError e) noexcept {
  static constexpr std::array<std::string_view, 7> kNames{
      "None",           "UnknownStatement", "ArgumentCount", "InvalidNumber",
      "UnknownKeyword", "OutOfPlace",       "ClipIdInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(EncodeError e) noexcept {
  static constexpr std::array<std::string_view, 3> kNames{"None", "FormatNotBlockCompressed",
                                                          "UberLevelOutOfRange"};
  return enum_name(e, kNames);
}
std::string_view name_of(HitReadError e) noexcept {
  static constexpr std::array<std::string_view, 7> kNames{"None",
                                                          "NoHitRecord",
                                                          "RecordTruncated",
                                                          "ShapeOutOfBounds",
                                                          "VertexLayoutUnread",
                                                          "IndexOutOfRange",
                                                          "NameInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(CollisionBuildError e) noexcept {
  static constexpr std::array<std::string_view, 2> kNames{"None", "NoQueriedShape"};
  return enum_name(e, kNames);
}
std::string_view name_of(content::CollisionPayloadError e) noexcept {
  static constexpr std::array<std::string_view, 8> kNames{"None",
                                                          "PayloadMisaligned",
                                                          "HeaderTruncated",
                                                          "SectionMisaligned",
                                                          "SectionOutOfBounds",
                                                          "PartCountInvalid",
                                                          "RangeOutOfBounds",
                                                          "FieldInvalid"};
  return enum_name(e, kNames);
}

std::string tag_text(const Tag& tag) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string text;
  for (const char c : tag) {
    const auto byte = static_cast<unsigned char>(c);
    if (byte >= 0x20U && byte < 0x7FU) {
      text += c;
    } else {
      text += "\\x";
      text += kHex[byte >> 4U];
      text += kHex[byte & 0xFU];
    }
  }
  return text;
}

std::string decimal(std::uint64_t value) { return std::to_string(value); }

// The command line's spelling of the convention, the text a texture's hash
// carries.
std::string_view normal_green_text(NormalMapConvention convention) noexcept {
  return convention == NormalMapConvention::FlipGreen ? kFlipGreen : kAsStored;
}

// ---- small parsing --------------------------------------------------------

std::optional<std::uint32_t> parse_u32(std::string_view text) noexcept {
  if (text.empty()) {
    return std::nullopt;
  }
  std::uint32_t value = 0;
  const char* const begin = text.data();
  const char* const end = begin + text.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc() || ptr != end) {
    return std::nullopt;
  }
  return value;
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

// ---- files ----------------------------------------------------------------

struct FileBytes {
  std::vector<std::byte> bytes{};
  // The OS message when the read failed; empty on success.
  std::string error{};
};

std::string errno_text() { return std::generic_category().message(errno); }

FileBytes read_file(const fs::path& path) {
  FileBytes result;
  const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(path.c_str(), "rb"),
                                                             &std::fclose);
  if (!file) {
    result.error = errno_text();
    return result;
  }
  std::array<std::byte, 1U << 16U> chunk{};
  while (std::feof(file.get()) == 0 && std::ferror(file.get()) == 0) {
    const std::size_t read = std::fread(chunk.data(), 1, chunk.size(), file.get());
    result.bytes.insert(result.bytes.end(), chunk.begin(),
                        chunk.begin() + static_cast<std::ptrdiff_t>(read));
  }
  if (std::ferror(file.get()) != 0) {
    result.error = errno_text();
    result.bytes.clear();
  }
  return result;
}

// Creates the parent directories, writes "<path>.tmp" whole and renames it
// over `path`; on any failure the temporary is removed and the OS message
// returned. Empty on success.
std::string write_file_atomically(const fs::path& path, std::span<const std::byte> bytes) {
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  if (ec) {
    // Another worker may have created it between the probe and the call.
    std::error_code probe;
    if (!fs::is_directory(path.parent_path(), probe)) {
      return "create directory " + path.parent_path().generic_string() + ": " + ec.message();
    }
  }
  fs::path temporary = path;
  temporary += kTemporarySuffix;
  std::string error;
  {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file(std::fopen(temporary.c_str(), "wb"),
                                                               &std::fclose);
    if (!file) {
      return "open " + temporary.generic_string() + ": " + errno_text();
    }
    if (!bytes.empty() && std::fwrite(bytes.data(), 1, bytes.size(), file.get()) != bytes.size()) {
      error = "write " + temporary.generic_string() + ": " + errno_text();
    }
    if (error.empty() && std::fflush(file.get()) != 0) {
      error = "flush " + temporary.generic_string() + ": " + errno_text();
    }
  }
  if (error.empty()) {
    fs::rename(temporary, path, ec);
    if (ec) {
      error = "rename " + temporary.generic_string() + ": " + ec.message();
    }
  }
  if (!error.empty()) {
    std::error_code ignored;
    fs::remove(temporary, ignored);
  }
  return error;
}

// ---- plan -----------------------------------------------------------------

// The last two '/'-separated components of a relative path.
struct PathTail {
  std::string_view directory{};
  std::string_view file{};
};
PathTail path_tail(std::string_view path) {
  PathTail tail;
  const std::size_t slash = path.rfind('/');
  if (slash == std::string_view::npos) {
    tail.file = path;
    return tail;
  }
  tail.file = path.substr(slash + 1);
  const std::string_view rest = path.substr(0, slash);
  const std::size_t previous = rest.rfind('/');
  tail.directory = previous == std::string_view::npos ? rest : rest.substr(previous + 1);
  return tail;
}

// The <dir> of a character's clip container, or no value.
std::optional<std::string_view> chara_directory(std::string_view container,
                                                std::string_view ending) {
  const std::size_t chara = container.find(kCharaDirectory);
  if (chara == std::string_view::npos || !container.ends_with(ending) ||
      container.size() < chara + kCharaDirectory.size() + ending.size() + 1U) {
    return std::nullopt;
  }
  const std::size_t first = chara + kCharaDirectory.size();
  return container.substr(first, container.size() - ending.size() - first);
}

// A stage piece's hit container: ".../graphics/bg/<stage>/terrain/<piece>/hit/cpe_hit.cpr"
// (conversion.hpp, Collision). The hit containers of objects (graphics/bgobj)
// and characters (graphics/chara) stay Other and count as skipped by kind.
bool is_terrain_hit_container(std::string_view container) {
  constexpr std::array<std::string_view, 7> kShape{"graphics", "bg",  {},           "terrain",
                                                   {},         "hit", "cpe_hit.cpr"};
  std::array<std::string_view, kShape.size()> tail{};
  std::string_view rest = container;
  for (std::size_t from_end = 0; from_end < kShape.size(); ++from_end) {
    const std::size_t slash = rest.rfind('/');
    const bool first = from_end + 1U == kShape.size();
    if (slash == std::string_view::npos) {
      // A path that is exactly the pattern has nothing before its first
      // component.
      if (!first) {
        return false;
      }
      tail[0] = rest;
      break;
    }
    tail[kShape.size() - 1U - from_end] = rest.substr(slash + 1U);
    rest = rest.substr(0, slash);
  }
  for (std::size_t index = 0; index < kShape.size(); ++index) {
    if (tail[index].empty() || (!kShape[index].empty() && tail[index] != kShape[index])) {
      return false;
    }
  }
  return true;
}

JobKind kind_by_name(std::string_view container) {
  if (chara_directory(container, kMotionCompressEnd) ||
      chara_directory(container, kMotionNocompressEnd)) {
    return JobKind::Motion;
  }
  if (chara_directory(container, kShapeEnd)) {
    return JobKind::Shapes;
  }
  if (chara_directory(container, kMaterialClipEnd)) {
    return JobKind::MaterialClips;
  }
  const PathTail tail = path_tail(container);
  if (tail.directory == "model" && tail.file == "mesh.cpr") {
    return JobKind::Model;
  }
  if (tail.directory == "texture" && tail.file == "texture.cpr") {
    return JobKind::Textures;
  }
  if ((tail.directory == "shared_texture" || tail.directory == "cubemap") &&
      tail.file.ends_with(".cpr") && tail.file.size() > 4U) {
    return JobKind::Textures;
  }
  if (is_terrain_hit_container(container)) {
    return JobKind::Collision;
  }
  return JobKind::Other;
}

// ---- catalog --------------------------------------------------------------

struct Catalog {
  std::vector<std::string> containers{};
  ConvertError error{ConvertError::None};
  std::string detail{};
};

Catalog read_catalog(const fs::path& install) {
  Catalog catalog;
  const fs::path data = install / "data";
  std::vector<fs::path> rats;
  std::error_code ec;
  fs::recursive_directory_iterator it(data, ec);
  const fs::recursive_directory_iterator end;
  while (!ec && it != end) {
    std::error_code type_ec;
    if (it->is_regular_file(type_ec) && !type_ec &&
        it->path().extension().generic_string() == kRatExtension) {
      rats.push_back(it->path());
    }
    if (type_ec) {
      ec = type_ec;
      break;
    }
    it.increment(ec);
  }
  if (ec) {
    catalog.error = ConvertError::CatalogUnreadable;
    catalog.detail = "listing " + data.generic_string() + ": " + ec.message();
    return catalog;
  }
  if (rats.empty()) {
    catalog.error = ConvertError::CatalogUnreadable;
    catalog.detail = "no .rat catalog under " + data.generic_string();
    return catalog;
  }
  std::sort(rats.begin(), rats.end(), [](const fs::path& a, const fs::path& b) {
    return a.generic_string() < b.generic_string();
  });
  for (const fs::path& rat : rats) {
    const FileBytes file = read_file(rat);
    if (!file.error.empty()) {
      catalog.error = ConvertError::CatalogUnreadable;
      catalog.detail = rat.generic_string() + ": " + file.error;
      return catalog;
    }
    RatIndex index;
    const RatError rat_error = parse_rat(file.bytes, index);
    if (rat_error != RatError::None) {
      catalog.error = ConvertError::CatalogUnreadable;
      catalog.detail = rat.generic_string() + ": " + std::string(name_of(rat_error));
      return catalog;
    }
    const std::string directory = rat.parent_path().lexically_relative(install).generic_string();
    for (const RatEntry& entry : index.files()) {
      catalog.containers.push_back(directory + "/" + relative_path(entry));
    }
  }
  std::sort(catalog.containers.begin(), catalog.containers.end());
  catalog.containers.erase(std::unique(catalog.containers.begin(), catalog.containers.end()),
                           catalog.containers.end());
  return catalog;
}

// ---- index pass -----------------------------------------------------------

struct TextureEntry {
  std::uint32_t record{};
  std::string id{};
};

struct IndexedContainer {
  JobKind kind{JobKind::Other};
  // A read or parse failure; empty when the container indexed.
  std::string error{};
  std::string mesh_id{};
  // A Collision job's asset id, entered in the id collision check like a
  // mesh id (conversion.hpp, Ids: the first container keeps an id).
  std::string collision_id{};
  // Set when an earlier container holds mesh_id: the reason every asset of
  // this model fails with.
  std::string collision{};
  std::vector<TextureEntry> textures{};
  // Lower-cased qualified names of the DDS and DDSC records, and each
  // one's record index in the container.
  std::vector<std::string> texture_names{};
  std::vector<std::uint32_t> texture_name_records{};
  std::vector<FailedAsset> failed{};
};

bool is_texture_tag(RecordTag tag) noexcept {
  return tag == RecordTag::Dds || tag == RecordTag::Ddsc;
}

const CprRecord* mesh_create_call(const CprContainer& container) noexcept {
  for (const CprRecord& record : container.records()) {
    if (record.tag == RecordTag::Call && record.short_name == kMeshCreateCall &&
        !record.qualified_name.empty()) {
      return &record;
    }
  }
  return nullptr;
}

IndexedContainer index_container(const fs::path& install, const ConversionJob& job) {
  IndexedContainer out;
  out.kind = job.kind;
  if (job.kind == JobKind::Authored) {
    return out; // a description of the tree, not a container of the install
  }
  const FileBytes file = read_file(install / job.container);
  if (!file.error.empty()) {
    out.error = "container unreadable: " + file.error;
    return out;
  }
  CprContainer container;
  const CprError cpr_error = parse_cpr(file.bytes, container);
  if (cpr_error != CprError::None) {
    out.error = "container does not parse: " + std::string(name_of(cpr_error));
    return out;
  }
  const auto& records = container.records();
  for (std::size_t r = 0; r < records.size(); ++r) {
    const CprRecord& record = records[r];
    if (!is_texture_tag(record.tag)) {
      continue;
    }
    if (out.kind == JobKind::Other) {
      out.kind = JobKind::Textures;
    }
    if (out.kind != JobKind::Textures) {
      continue;
    }
    content::AssetIdResult id =
        record.qualified_name.empty()
            ? content::asset_id_from_container_record(job.container, record.short_name)
            : content::asset_id_from_qualified_name(record.qualified_name);
    // The name is resolvable whether or not its id validates, so a slot
    // naming it fails with the id error rather than as missing.
    if (!record.qualified_name.empty()) {
      out.texture_names.push_back(lower_ascii(record.qualified_name));
      out.texture_name_records.push_back(static_cast<std::uint32_t>(r));
    }
    if (!id.ok()) {
      out.failed.push_back({job.container + ":" + std::string(record.short_name),
                            "texture id: " + std::string(name_of(id.error))});
      continue;
    }
    out.textures.push_back({static_cast<std::uint32_t>(r), std::string(id.id.view())});
  }
  if (out.kind == JobKind::Collision) {
    const content::AssetIdResult id =
        content::asset_id_from_container_record(job.container, "collision");
    if (id.ok()) {
      out.collision_id = std::string(id.id.view());
    }
  }
  if (out.kind == JobKind::Model) {
    const CprRecord* call = mesh_create_call(container);
    if (call == nullptr) {
      out.failed.push_back(
          {job.container, "mesh id: no vfx2.mesh.create CALL with a qualified name"});
    } else {
      content::AssetIdResult id = content::asset_id_from_qualified_name(call->qualified_name);
      if (!id.ok()) {
        out.failed.push_back({job.container + ":" + std::string(call->qualified_name),
                              "mesh id: " + std::string(name_of(id.error))});
      } else {
        out.mesh_id = std::string(id.id.view());
      }
    }
  }
  return out;
}

// A texture record the index saw, by its lower-cased qualified name: the
// container that holds it and its record index there.
struct TextureLocation {
  std::string name{};
  std::string container{};
  std::uint32_t record{};
};

// Every lower-cased qualified name of a texture record the index saw, with
// where the first container in catalog order holds it.
class IndexedResolver final : public RecordResolver {
public:
  explicit IndexedResolver(std::vector<TextureLocation> locations)
      : locations_(std::move(locations)) {
    std::stable_sort(
        locations_.begin(), locations_.end(),
        [](const TextureLocation& a, const TextureLocation& b) { return a.name < b.name; });
    locations_.erase(std::unique(locations_.begin(), locations_.end(),
                                 [](const TextureLocation& a, const TextureLocation& b) {
                                   return a.name == b.name;
                                 }),
                     locations_.end());
  }
  [[nodiscard]] bool exists(std::string_view qualified_name) const override {
    return locate(qualified_name) != nullptr;
  }
  [[nodiscard]] const TextureLocation* locate(std::string_view qualified_name) const {
    const std::string name = lower_ascii(qualified_name);
    const auto it = std::lower_bound(
        locations_.begin(), locations_.end(), name,
        [](const TextureLocation& location, const std::string& n) { return location.name < n; });
    return it != locations_.end() && it->name == name ? &*it : nullptr;
  }

private:
  std::vector<TextureLocation> locations_;
};

// ---- jobs -----------------------------------------------------------------

struct JobResult {
  std::uint64_t converted{};
  std::uint64_t skipped_unchanged{};
  std::uint64_t bytes_written{};
  std::vector<FailedAsset> failed{};
  std::map<std::string, std::uint64_t> unmapped{};
};

struct JobContext {
  const fs::path* install{};
  const ConvertOptions* options{};
  const IndexedResolver* resolver{};
  // The catalog's containers, sorted.
  const std::vector<std::string>* containers{};
};

bool wanted(std::string_view id, const ConvertOptions& options) noexcept {
  return id.starts_with(options.only_prefix);
}

// The existing file when it is the asset unchanged (it parses, names the
// id and kind and carries the input hash), else no value.
std::optional<std::vector<std::byte>> unchanged_file(const fs::path& path,
                                                     const content::AssetId& id,
                                                     content::AssetKind kind,
                                                     const content::Hash& input_hash) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) {
    return std::nullopt;
  }
  FileBytes existing = read_file(path);
  if (!existing.error.empty()) {
    return std::nullopt;
  }
  const content::CookedParse parse = content::parse_cooked_header(existing.bytes);
  if (parse.ok() &&
      content::check_expectations(existing.bytes, parse.header, id.view(), kind) ==
          content::CookedError::None &&
      parse.header.input_hash == input_hash) {
    return std::move(existing.bytes);
  }
  return std::nullopt;
}

using Encoder = std::function<std::vector<std::byte>(std::string& failure)>;

void write_asset(const JobContext& context, JobResult& result, content::AssetKind kind,
                 const content::AssetId& id, const content::Hash& input_hash,
                 const Encoder& encode);

// One asset: skipped when unchanged, else encoded and written atomically.
void emit(const JobContext& context, JobResult& result, content::AssetKind kind,
          const content::AssetId& id, const content::Hash& input_hash, const Encoder& encode) {
  const fs::path path = context.options->output / content::asset_relative_path(id);
  if (unchanged_file(path, id, kind, input_hash).has_value()) {
    ++result.skipped_unchanged;
    return;
  }
  write_asset(context, result, kind, id, input_hash, encode);
}

// Encodes and writes one asset atomically, counting it or its failure.
void write_asset(const JobContext& context, JobResult& result, content::AssetKind kind,
                 const content::AssetId& id, const content::Hash& input_hash,
                 const Encoder& encode) {
  const fs::path path = context.options->output / content::asset_relative_path(id);
  std::string failure;
  const std::vector<std::byte> payload = encode(failure);
  if (!failure.empty()) {
    result.failed.push_back({std::string(id.view()), failure});
    return;
  }
  const std::vector<std::byte> file = encode_cooked_asset(kind, id, input_hash, payload);
  const std::string error = write_file_atomically(path, file);
  if (!error.empty()) {
    result.failed.push_back({std::string(id.view()), error});
    return;
  }
  ++result.converted;
  result.bytes_written += file.size();
}

std::string encode_failure_text(std::string_view layout, const EncodeFailure& failure) {
  return std::string(layout) + " payload rejected by its decoder: error " + decimal(failure.error) +
         ", index " + decimal(failure.index);
}

void count_unknown_tags(const CprContainer& container, JobResult& result) {
  for (const CprRecord& record : container.records()) {
    if (record.tag == RecordTag::Unknown) {
      ++result.unmapped["record_tag." + tag_text(record.tag_bytes)];
    }
  }
}

// ---- textures -------------------------------------------------------------

struct CubeFaces {
  std::array<std::span<const std::byte>, kCubeFaces> faces{};
  bool ok{};
};
CubeFaces split_cube_payload(std::span<const std::byte> payload) noexcept {
  CubeFaces out;
  if (payload.size() < kCubeTableBytes) {
    return out;
  }
  for (std::size_t f = 0; f < kCubeFaces; ++f) {
    const std::uint32_t offset = bytes::u32(payload, 4U * f);
    const std::uint32_t size = bytes::u32(payload, (4U * kCubeFaces) + (4U * f));
    if (!bytes::within(offset, size, payload.size())) {
      return out;
    }
    out.faces[f] = payload.subspan(offset, size);
  }
  out.ok = true;
  return out;
}

std::string texture_failure_text(const TextureConvertFailure& failure) {
  std::string text = "texture";
  if (failure.descriptor != DescriptorError::None) {
    text += " descriptor: " + std::string(name_of(failure.descriptor));
  } else if (!failure.png.ok()) {
    text += " png: code " + decimal(failure.png.code) + " " + std::string(failure.png.text);
  } else if (failure.plan != PlanError::None) {
    text += " plan: " + std::string(name_of(failure.plan));
  } else {
    text += " encode: " + std::string(name_of(failure.encode));
  }
  return text + ", face " + decimal(failure.face);
}

void run_textures_job(const JobContext& context, const IndexedContainer& index,
                      const CprContainer& container, JobResult& result) {
  const auto& records = container.records();
  bool any_wanted = false;
  for (const TextureEntry& entry : index.textures) {
    if (!wanted(entry.id, *context.options)) {
      continue;
    }
    any_wanted = true;
    const CprRecord& record = records[entry.record];
    content::AssetIdResult id = content::make_asset_id(entry.id);
    std::vector<std::span<const std::byte>> pngs;
    if (record.tag == RecordTag::Ddsc) {
      const CubeFaces cube = split_cube_payload(record.payload);
      if (!cube.ok) {
        result.failed.push_back({entry.id, "cube payload: face table outside the record"});
        continue;
      }
      pngs.assign(cube.faces.begin(), cube.faces.end());
    } else {
      pngs.push_back(record.payload);
    }
    InputHasher hasher(content::AssetKind::Texture, entry.id);
    hasher.add_text("texture-conversion " + decimal(kTextureConversionRevision));
    hasher.add_text(normal_green_text(context.options->texture.normal_green));
    hasher.add_text(decimal(context.options->texture.bc7_uber_level));
    hasher.add(record.slot);
    for (const std::span<const std::byte> png : pngs) {
      hasher.add(png);
    }
    emit(context, result, content::AssetKind::Texture, id.id, hasher.finish(),
         [&](std::string& failure) {
           TextureAssetData data;
           const TextureConvertFailure converted =
               convert_texture(record.slot, pngs, context.options->texture, data);
           if (!converted.ok()) {
             failure = texture_failure_text(converted);
             return std::vector<std::byte>{};
           }
           EncodeFailure encode{};
           std::vector<std::byte> payload = encode_texture_asset(data, encode);
           if (!encode.ok()) {
             failure = encode_failure_text("texture", encode);
           }
           return payload;
         });
  }
  if (any_wanted) {
    count_unknown_tags(container, result);
  }
}

// ---- models ---------------------------------------------------------------

std::string buffer_record_name(std::string_view stem, std::uint32_t number) {
  std::string digits = decimal(number);
  if (digits.size() < 3U) {
    digits.insert(0, 3U - digits.size(), '0');
  }
  return std::string(stem) + "_" + digits + ".bin";
}

const CprRecord* find_tagged(const CprContainer& container, std::string_view name,
                             RecordTag tag) noexcept {
  const CprRecord* record = container.find_record(name);
  return record != nullptr && record->tag == tag ? record : nullptr;
}

// The records a model's hashes name: the buffers its VTX, VTXS and IDX
// chunks name in document order, and the shapeoffset records its VTXS
// chunks name that exist, in the same order.
struct ModelRecords {
  std::vector<const CprRecord*> buffers{};
  std::vector<const CprRecord*> shape_offsets{};
  std::string error{};
};
ModelRecords model_records(const CprContainer& container, std::span<const std::byte> header) {
  ModelRecords out;
  std::vector<Chunk> chunks;
  const MeshReadFailure walk = walk_chunks(header, chunks);
  if (!walk.ok()) {
    out.error = "mesh chunk walk: " + std::string(name_of(walk.error));
    return out;
  }
  for (const Chunk& chunk : chunks) {
    const bool vtx = chunk.tag == kVtxTag;
    const bool vtxs = chunk.tag == kVtxsTag;
    const bool idx = chunk.tag == kIdxTag;
    if (!vtx && !vtxs && !idx) {
      continue;
    }
    const std::size_t number_at = idx ? 0U : 4U;
    if (chunk.data.size() < number_at + 4U) {
      out.error = "mesh hash: buffer chunk " + tag_text(chunk.tag) + " too short at " +
                  decimal(chunk.offset);
      return out;
    }
    const std::uint32_t number = bytes::u32(chunk.data, number_at);
    const CprRecord* record =
        idx ? find_tagged(container, buffer_record_name("index", number), RecordTag::Dxib)
            : find_tagged(container, buffer_record_name(vtx ? "vertex" : "shapevertex", number),
                          RecordTag::Dxvb);
    if (record == nullptr) {
      out.error = "mesh hash: buffer record of " + tag_text(chunk.tag) + " at " +
                  decimal(chunk.offset) + " missing";
      return out;
    }
    out.buffers.push_back(record);
    if (vtxs) {
      const CprRecord* shape =
          find_tagged(container, buffer_record_name("shapeoffset", number), RecordTag::User);
      if (shape != nullptr) {
        out.shape_offsets.push_back(shape);
      }
    }
  }
  return out;
}

// The names of an anim_mat.bin list, or the reason it does not read.
std::string read_texture_motion_names(std::span<const std::byte> list,
                                      std::vector<std::string>& names) {
  if (list.size() < kTlstHeaderBytes || bytes::tag(list, 0) != kTlstMagic) {
    return "anim_mat.bin is not a TLST list";
  }
  const std::uint32_t count = bytes::u32(list, 4);
  if (list.size() != kTlstHeaderBytes + (std::size_t{count} * kTlstEntryBytes)) {
    return "anim_mat.bin holds " + decimal(list.size()) + " bytes for " + decimal(count) +
           " entries";
  }
  for (std::uint32_t k = 0; k < count; ++k) {
    const std::span<const std::byte> field = list.subspan(
        kTlstHeaderBytes + (std::size_t{k} * kTlstEntryBytes) + kTlstNameAt, kTlstNameBytes);
    std::string name;
    for (const std::byte b : field) {
      if (b == std::byte{0}) {
        break;
      }
      name.push_back(std::to_integer<char>(b));
    }
    if (name.empty()) {
      return "anim_mat.bin entry " + decimal(k) + " has no name";
    }
    names.push_back(std::move(name));
  }
  return {};
}

// A character mesh's track bindings (conversion.hpp, "Meshes, track
// bindings"). A TANM is a sibling that follows its material's kns2 or knsC;
// materials are numbered as the mesh reader numbers them, a kns2 or knsC
// that holds a CF1I taking the next index when it closes, so the material a
// TANM follows is the last one closed before it.
struct TrackBindingRead {
  std::vector<MeshTrackBindingData> bindings{};
  // A TANM whose first word is above 1 was seen.
  bool unbound{};
  std::string error{};
};
TrackBindingRead read_track_bindings(std::span<const std::byte> header, const CprRecord* list,
                                     const MeshAssetData& mesh) {
  TrackBindingRead out;
  std::vector<Chunk> chunks;
  const MeshReadFailure walk = walk_chunks(header, chunks);
  if (!walk.ok()) {
    out.error = "mesh chunk walk: " + std::string(name_of(walk.error));
    return out;
  }
  struct Open {
    std::uint64_t end{};
    bool material{};
  };
  std::vector<Open> open;
  std::uint32_t material_count = 0;
  std::uint32_t current = geometry::kNoMaterial;
  std::vector<std::string> names;
  bool names_read = false;
  for (const Chunk& chunk : chunks) {
    while (!open.empty() && open.back().end <= chunk.offset) {
      if (open.back().material) {
        current = material_count++;
      }
      open.pop_back();
    }
    if (chunk.tag == kKns2Tag || chunk.tag == kKnsCTag) {
      open.push_back(Open{std::uint64_t{chunk.offset} + 8U + chunk.data.size(), false});
    } else if (chunk.tag == kCf1iTag && !open.empty()) {
      open.back().material = true;
    } else if (chunk.tag == kTanmTag) {
      if (chunk.data.size() < kTanmBytes) {
        out.error = "TANM at " + decimal(chunk.offset) + " is shorter than two words";
        return out;
      }
      const std::uint32_t set = bytes::u32(chunk.data, 0);
      if (set >= kOffsetU.size()) {
        out.unbound = true;
        continue;
      }
      if (current == geometry::kNoMaterial) {
        out.error = "TANM at " + decimal(chunk.offset) + " follows no material";
        return out;
      }
      if (!names_read) {
        if (list == nullptr) {
          out.error = "TANM at " + decimal(chunk.offset) + " and no anim_mat.bin";
          return out;
        }
        out.error = read_texture_motion_names(list->payload, names);
        if (!out.error.empty()) {
          return out;
        }
        names_read = true;
      }
      const std::uint32_t entry = bytes::u32(chunk.data, 4);
      if (entry >= names.size()) {
        out.error = "TANM at " + decimal(chunk.offset) + " names entry " + decimal(entry) + " of " +
                    decimal(names.size()) + " in anim_mat.bin";
        return out;
      }
      for (std::uint32_t d = 0; d < mesh.draws.size(); ++d) {
        if (mesh.draws[d].material != current) {
          continue;
        }
        out.bindings.push_back({names[entry] + ".u", std::string(kOffsetU[set]), d});
        out.bindings.push_back({names[entry] + ".v", std::string(kOffsetV[set]), d});
      }
    }
  }
  return out;
}

// Whether a character mesh's material is drawn with a vertex colour
// (conversion.hpp, "Materials, vertex colour"): All when every draw that
// uses it comes from a group whose layout has Color0, Mixed when some do
// and some do not. A material no draw uses is None: nothing is drawn with
// it, so no draw carries a colour for it.
enum class VertexColorUse : std::uint8_t { None, All, Mixed };
VertexColorUse vertex_color_use(const MeshAssetData& mesh, std::uint32_t material) {
  bool with = false;
  bool without = false;
  for (const MeshGroupData& group : mesh.groups) {
    const bool color = std::any_of(group.layout.attributes.begin(),
                                   group.layout.attributes.begin() + group.layout.attribute_count,
                                   [](const geometry::VertexAttributeDescription& a) {
                                     return a.attribute == geometry::VertexAttribute::Color0;
                                   });
    for (std::uint32_t d = group.first_draw;
         d < group.first_draw + group.draw_count && d < mesh.draws.size(); ++d) {
      if (mesh.draws[d].material == material) {
        with = with || color;
        without = without || !color;
      }
    }
  }
  if (with && without) {
    return VertexColorUse::Mixed;
  }
  return with ? VertexColorUse::All : VertexColorUse::None;
}

void append_u32(std::vector<std::byte>& out, std::uint32_t value) {
  for (std::size_t i = 0; i < 4; ++i) {
    out.push_back(static_cast<std::byte>((value >> (8U * i)) & 0xFFU));
  }
}

// The material block as the reader read it, field by field.
std::vector<std::byte> material_block_bytes(const MaterialBlock& block) {
  std::vector<std::byte> out;
  const auto append_tag = [&out](const Tag& tag) {
    for (const char c : tag) {
      out.push_back(static_cast<std::byte>(c));
    }
  };
  append_u32(out, block.knss_feature);
  append_u32(out, block.knss_second);
  for (const Cf1iRecord& record : block.cf1i) {
    append_tag(record.tag);
    for (const float value : record.value) {
      append_u32(out, std::bit_cast<std::uint32_t>(value));
    }
  }
  append_u32(out, static_cast<std::uint32_t>(block.slots.size()));
  for (const TrSlot& slot : block.slots) {
    append_tag(slot.tag);
    append_u32(out, slot.index);
  }
  out.push_back(static_cast<std::byte>(block.has_sssm ? 1U : 0U));
  for (const std::uint32_t word : block.sssm_lenv) {
    append_u32(out, word);
  }
  out.push_back(static_cast<std::byte>(block.has_srs ? 1U : 0U));
  append_tag(block.srs_tag);
  for (const std::uint32_t word : block.srs_value) {
    append_u32(out, word);
  }
  return out;
}

// The sibling texture table of a model container, or the reason it could
// not be read; an absent file is an empty table.
struct ModelTable {
  std::vector<std::byte> bytes{};
  CprContainer container{};
  TextureTable table{};
  std::string error{};
};
void read_model_table(const fs::path& install, std::string_view model_container, ModelTable& out) {
  const fs::path default_path =
      (install / model_container).parent_path().parent_path() / "texture" / "default.cpr";
  std::error_code ec;
  const bool exists = fs::exists(default_path, ec);
  if (ec) {
    out.error = "texture table: probe " + default_path.generic_string() + ": " + ec.message();
    return;
  }
  if (!exists) {
    return;
  }
  FileBytes file = read_file(default_path);
  if (!file.error.empty()) {
    out.error = "texture table unreadable: " + file.error;
    return;
  }
  out.bytes = std::move(file.bytes);
  const CprError cpr_error = parse_cpr(out.bytes, out.container);
  if (cpr_error != CprError::None) {
    out.error = "texture table does not parse: " + std::string(name_of(cpr_error));
    return;
  }
  const TextureTableError table_error = texture_table_from_default(out.container, out.table);
  if (table_error != TextureTableError::None) {
    out.error = "texture table: " + std::string(name_of(table_error));
  }
}

content::AssetId split_id(const content::AssetId& mesh, content::SplitKind kind,
                          std::uint32_t index) {
  return content::split_asset_id(mesh, kind, index).id;
}

// The containers a model job reads for its materials' base color records,
// each read and parsed once per job.
class TextureContainers {
public:
  explicit TextureContainers(const fs::path& install) : install_(&install) {}

  // The record at `location`, or null with the reason in `error`.
  const CprRecord* record(const TextureLocation& location, std::string& error) {
    const auto [it, inserted] = entries_.try_emplace(location.container);
    Entry& entry = it->second;
    if (inserted) {
      FileBytes file = read_file(*install_ / location.container);
      if (!file.error.empty()) {
        entry.error = "base color container unreadable: " + file.error;
      } else {
        entry.bytes = std::move(file.bytes);
        const CprError parsed = parse_cpr(entry.bytes, entry.container);
        if (parsed != CprError::None) {
          entry.error = "base color container does not parse: " + std::string(name_of(parsed));
        }
      }
    }
    if (!entry.error.empty()) {
      error = entry.error;
      return nullptr;
    }
    return &entry.container.records()[location.record];
  }

private:
  struct Entry {
    std::vector<std::byte> bytes{};
    CprContainer container{};
    std::string error{};
  };
  const fs::path* install_;
  std::map<std::string, Entry> entries_{};
};

// The record of a material's first BTX0 slot, null when it has none; the
// reason in `error` when the record cannot be found or read.
const CprRecord* base_color_record(const MaterialBlock& block, const TextureTable& table,
                                   const IndexedResolver& resolver, TextureContainers& containers,
                                   std::string& error) {
  constexpr Tag kBtx0{'B', 'T', 'X', '0'};
  for (const TrSlot& slot : block.slots) {
    if (slot.tag != kBtx0) {
      continue;
    }
    // resolve_slot accepted this index and name before.
    const TextureLocation* location = resolver.locate(table.names[slot.index]);
    if (location == nullptr) {
      error = "base color record not indexed";
      return nullptr;
    }
    const CprRecord* record = containers.record(*location, error);
    if (record != nullptr && record->tag != RecordTag::Dds) {
      error = "base color record is not a 2D texture";
      return nullptr;
    }
    return record;
  }
  return nullptr;
}

// The base alpha class of a base color record (conversion.hpp, Materials),
// or the reason it cannot be had.
std::string base_alpha_of(const CprRecord& record, BaseAlpha& out) {
  Rgba8Image image;
  const PngError png = decode_png(record.payload, image);
  if (!png.ok()) {
    return "base color png: code " + decimal(png.code) + " " + std::string(png.text);
  }
  TextureDescriptor descriptor;
  const DescriptorError described = decode_descriptor(record.slot, descriptor);
  if (described != DescriptorError::None) {
    return "base color descriptor: " + std::string(name_of(described));
  }
  TexturePlan plan;
  const PlanError planned = plan_texture(descriptor, image.width, image.height, plan);
  if (planned != PlanError::None) {
    return "base color plan: " + std::string(name_of(planned));
  }
  out = plan.half_texels ? BaseAlpha::Opaque : classify_base_alpha(image);
  return {};
}

// The unmapped fields file of a material whose cooked file is at `path`.
fs::path unmapped_fields_path(const fs::path& path) {
  fs::path out = path;
  out += kUnmappedFieldsSuffix;
  return out;
}

// The fields of an existing unmapped fields file; no value when it is
// absent, unreadable or does not parse, and the material is then rewritten.
std::optional<std::vector<UnmappedField>> cached_unmapped(const fs::path& path) {
  std::error_code ec;
  if (!fs::is_regular_file(path, ec)) {
    return std::nullopt;
  }
  const FileBytes file = read_file(path);
  if (!file.error.empty()) {
    return std::nullopt;
  }
  // Viewing bytes as characters is the one cast the language allows for
  // this (char may alias any object).
  const std::string_view text(reinterpret_cast<const char*>(file.bytes.data()), file.bytes.size());
  std::vector<UnmappedField> fields;
  if (!parse_unmapped_fields(text, fields)) {
    return std::nullopt;
  }
  return fields;
}

// A model whose mesh id an earlier container holds: every asset of it the
// prefix admits is a failed row with the collision, and nothing is written.
void fail_collided_model(const ConvertOptions& options, const content::AssetId& mesh_id,
                         const CprContainer& container, const MeshSource& source,
                         const std::string& reason, JobResult& result) {
  std::vector<content::AssetId> ids{mesh_id};
  for (std::size_t k = 0; k < source.materials.size(); ++k) {
    ids.push_back(split_id(mesh_id, content::SplitKind::Material, static_cast<std::uint32_t>(k)));
  }
  SkeletonAssetData skeleton;
  if (read_skeleton(container, skeleton).error != SkeletonReadError::NoSkeleton) {
    ids.push_back(split_id(mesh_id, content::SplitKind::Skeleton, 0));
  }
  for (std::size_t s = 0; s < source.morph_sets.size(); ++s) {
    ids.push_back(split_id(mesh_id, content::SplitKind::Shapes, static_cast<std::uint32_t>(s)));
  }
  for (const content::AssetId& id : ids) {
    if (wanted(id.view(), options)) {
      result.failed.push_back({std::string(id.view()), reason});
    }
  }
}

// The failure text of the first morph set whose deltas the normal delta
// rule cannot read (conversion.hpp, "Morph sets, normal delta"): its
// group's position is not float3, its vertex count is not its group's, or
// a target does not hold one delta a vertex. Empty when every set reads.
// A set whose group is not one of the mesh's is left to the encoder.
std::string invalid_morph_set(const MeshAssetData& mesh,
                              const std::vector<MorphTargetsData>& morph_sets) {
  for (std::size_t s = 0; s < morph_sets.size(); ++s) {
    const MorphTargetsData& set = morph_sets[s];
    if (set.group >= mesh.groups.size()) {
      continue;
    }
    const MeshGroupData& group = mesh.groups[set.group];
    bool float3_position = false;
    for (std::uint8_t a = 0; a < group.layout.attribute_count; ++a) {
      if (group.layout.attributes[a].attribute == geometry::VertexAttribute::Position) {
        float3_position = group.layout.attributes[a].type == geometry::VertexElementType::Float3;
      }
    }
    const bool deltas_whole =
        std::all_of(set.targets.begin(), set.targets.end(), [&](const MorphTargetData& target) {
          return target.deltas.size() == std::size_t{set.vertex_count} * geometry::kMorphDeltaBytes;
        });
    if (!float3_position || set.vertex_count != group.vertex_count || !deltas_whole) {
      return "MorphDeltaInvalid morph set " + decimal(s);
    }
  }
  return {};
}

// ---- a model's rig and control points ---------------------------------------

// A container of the install, read and parsed; `error` empty when it did.
struct OpenContainer {
  FileBytes file{};
  CprContainer container{};
  std::string error{};
};
OpenContainer open_container(const fs::path& path) {
  OpenContainer out;
  out.file = read_file(path);
  if (!out.file.error.empty()) {
    out.error = "container unreadable: " + out.file.error;
    return out;
  }
  const CprError error = parse_cpr(out.file.bytes, out.container);
  if (error != CprError::None) {
    out.error = "container does not parse: " + std::string(name_of(error));
  }
  return out;
}

// The asset id a description's path names, or no value.
std::optional<std::string> authored_id(std::string_view path) {
  constexpr std::string_view kChara = "chara/";
  constexpr std::string_view kRig = "/rig.txt";
  constexpr std::string_view kSet = "/set/";
  constexpr std::string_view kText = ".txt";
  if (!path.starts_with(kChara) || !path.ends_with(kText)) {
    return std::nullopt;
  }
  const std::string_view rest = path.substr(kChara.size());
  const std::size_t slash = rest.find('/');
  if (slash == std::string_view::npos || slash == 0U) {
    return std::nullopt;
  }
  const std::string_view name = rest.substr(0, slash);
  const std::string_view tail = rest.substr(slash);
  if (tail == kRig) {
    return "remaster.chara." + std::string(name) + ".rig";
  }
  if (tail.starts_with(kSet) && tail.size() > kSet.size() + kText.size() &&
      tail.find('/', kSet.size()) == std::string_view::npos) {
    return "remaster.chara." + std::string(name) + ".set." +
           std::string(tail.substr(kSet.size(), tail.size() - kSet.size() - kText.size()));
  }
  return std::nullopt;
}

// The catalog's container whose path, lower-cased, ends with `tail`.
const std::string* container_ending(const std::vector<std::string>& containers,
                                    std::string_view tail) {
  for (const std::string& container : containers) {
    if (lower_ascii(container).ends_with(tail)) {
      return &container;
    }
  }
  return nullptr;
}

// The directory a rig's character is read from (conversion.hpp,
// "Authored descriptions"): `graphics/chara/<name>` when the catalog holds
// any container under it, `concept/<name>` otherwise, lower-cased; and the
// text a missing record's failure names.
struct CharacterDirectory {
  std::string path{};
  std::string named{};
};

CharacterDirectory character_directory(const std::vector<std::string>& containers,
                                       std::string_view name) {
  const std::string lowered = lower_ascii(name);
  const std::string chara = "graphics/chara/" + lowered;
  const std::string inside = "/" + chara + "/";
  const bool present = std::any_of(containers.begin(), containers.end(), [&](const std::string& c) {
    return lower_ascii(c).find(inside) != std::string::npos;
  });
  if (present) {
    return {chara, chara};
  }
  const std::string concept_path = "concept/" + lowered;
  return {concept_path, chara + " or " + concept_path};
}

// The rig the descriptions name a model for: its id.
struct ModelRig {
  std::string id{};
};

// The rig the descriptions name a model for (conversion.hpp, "Authored
// descriptions"): the first rig description, in path order, whose
// `character` line lists the model directory's name, when that name
// resolves to this directory; an empty id otherwise.
// `model_directory` is the container path less "/model/mesh.cpr".
ModelRig rig_for(const std::vector<std::string>& containers, std::string_view model_directory) {
  const std::string directory = lower_ascii(model_directory);
  const std::size_t slash = directory.rfind('/');
  const std::string name = directory.substr(slash == std::string::npos ? 0U : slash + 1U);
  for (const AuthoredDescription& description : authored_descriptions()) {
    const std::optional<std::string> id = authored_id(description.path);
    if (!id || !id->ends_with(".rig")) {
      continue;
    }
    const RigTextParse parse = parse_rig_text(description.text);
    const bool lists =
        std::any_of(parse.description.characters.begin(), parse.description.characters.end(),
                    [&](const std::string& listed) { return lower_ascii(listed) == name; });
    if (!parse.ok() || !lists) {
      continue;
    }
    const std::string resolved = character_directory(containers, name).path;
    if (directory != resolved && !directory.ends_with("/" + resolved)) {
      return {};
    }
    return {*id};
  }
  return {};
}

// The description whose `character` line lists a model for its cloth and
// bodies (conversion.hpp, "Cloth and bodies"): the first rig description,
// in path order, that lists the model directory's name, parsed or not, when
// that name resolves to this directory. `lines` are its `garment`
// statements with the statements of their blocks, `body_min_size` and
// `cloth_wind`, each as its words joined by one space, in file order.
struct ClothDescription {
  bool listed{};
  RigTextParse parse{};
  std::vector<std::string> lines{};
  [[nodiscard]] bool has_garment() const noexcept {
    return std::any_of(lines.begin(), lines.end(),
                       [](const std::string& l) { return l.starts_with("garment "); });
  }
};

ClothDescription cloth_description_for(const std::vector<std::string>& containers,
                                       std::string_view model_directory) {
  const std::string directory = lower_ascii(model_directory);
  const std::size_t slash = directory.rfind('/');
  const std::string name = directory.substr(slash == std::string::npos ? 0U : slash + 1U);
  for (const AuthoredDescription& description : authored_descriptions()) {
    const std::optional<std::string> id = authored_id(description.path);
    if (!id || !id->ends_with(".rig")) {
      continue;
    }
    RigTextParse parse = parse_rig_text(description.text);
    const bool lists =
        std::any_of(parse.description.characters.begin(), parse.description.characters.end(),
                    [&](const std::string& listed) { return lower_ascii(listed) == name; });
    if (!lists) {
      continue;
    }
    const std::string resolved = character_directory(containers, name).path;
    if (directory != resolved && !directory.ends_with("/" + resolved)) {
      return {};
    }
    ClothDescription out;
    out.listed = true;
    out.parse = std::move(parse);
    // A garment's block runs to the next statement that starts a block.
    bool in_garment = false;
    for (const description::Statement& statement : description::statements(description.text)) {
      const std::string_view first = statement.words.front();
      if (first == "mask" || first == "chain" || first == "aim" || first == "garment") {
        in_garment = first == "garment";
      }
      const bool block_value =
          in_garment && (first == "gravity" || first == "damping" || first == "world_damping");
      if (first != "garment" && first != "body_min_size" && first != "cloth_wind" && !block_value) {
        continue;
      }
      std::string line;
      for (const std::string_view word : statement.words) {
        line += (line.empty() ? "" : " ") + std::string(word);
      }
      out.lines.push_back(std::move(line));
    }
    return out;
  }
  return {};
}

// The skeleton's names hash (skeleton_asset.hpp, bone_names_hash), from the
// skeleton as encoded; no value when it does not encode.
std::optional<std::uint64_t> names_hash_of(const SkeletonAssetData& skeleton) {
  EncodeFailure encode{};
  const std::vector<std::byte> payload = encode_skeleton_asset(skeleton, encode);
  animation::SkeletonAssetView view;
  if (!encode.ok() || animation::decode_skeleton_asset(payload, view).error !=
                          animation::SkeletonAssetError::None) {
    return std::nullopt;
  }
  return animation::bone_names_hash(view);
}

// A model's control points: the `_CPB` record of the catalog's
// `<directory>/controlpoint/controlpoint.cpr`, when it has one. `record`
// stays null and `points` empty for a model with none; `error` names a
// container that does not read or a record that does not parse.
struct ModelControlPoints {
  OpenContainer container{};
  const CprRecord* record{};
  std::vector<ControlPointData> points{};
  std::string error{};
};

void read_model_control_points(const JobContext& context, std::string_view model_directory,
                               ModelControlPoints& out) {
  const std::string* path = container_ending(
      *context.containers, lower_ascii(model_directory) + "/controlpoint/controlpoint.cpr");
  if (path == nullptr) {
    return;
  }
  out.container = open_container(*context.install / *path);
  if (!out.container.error.empty()) {
    out.error = out.container.error;
    return;
  }
  for (const CprRecord& record : out.container.container.records()) {
    if (out.record == nullptr && record.tag == RecordTag::User && record.payload.size() >= 4U &&
        bytes::tag(record.payload, 0) == kControlPointMagic) {
      out.record = &record;
    }
  }
  if (out.record == nullptr) {
    return;
  }
  const ControlPointFailure read = read_control_points(out.record->payload, out.points);
  if (!read.ok()) {
    out.error =
        "control points: " + std::string(name_of(read.error)) + " point " + decimal(read.index);
  }
}

// The model's skeleton asset (conversion.hpp, input hash of a skeleton):
// its two records, its model's control points when the install has them,
// and the rig a description names it for.
void write_skeleton(const JobContext& context, const ConversionJob& job,
                    const content::AssetId& skeleton_id, const CprRecord& bil, const CprRecord& bl,
                    SkeletonAssetData& skeleton, JobResult& result) {
  skeleton.bind_block = animation::BindBlock::B;
  const std::string_view model_directory =
      std::string_view(job.container).substr(0, job.container.size() - kModelContainerEnd.size());
  ModelControlPoints control;
  read_model_control_points(context, model_directory, control);
  if (!control.error.empty()) {
    result.failed.push_back({std::string(skeleton_id.view()), control.error});
    return;
  }
  for (const ControlPointData& point : control.points) {
    skeleton.control_points.push_back({point.present, point.points, point.bones, point.weights});
  }
  const ModelRig rig = rig_for(*context.containers, model_directory);
  skeleton.rig_id = rig.id;
  InputHasher hasher(content::AssetKind::Skeleton, skeleton_id.view());
  hasher.add_text("skeleton-conversion " + decimal(kSkeletonConversionRevision));
  hasher.add(bil.payload);
  hasher.add(bl.payload);
  if (control.record != nullptr) {
    hasher.add(control.record->payload);
  }
  if (!skeleton.rig_id.empty()) {
    hasher.add_text(skeleton.rig_id);
  }
  emit(context, result, content::AssetKind::Skeleton, skeleton_id, hasher.finish(),
       [&](std::string& failure) {
         EncodeFailure encode{};
         std::vector<std::byte> payload = encode_skeleton_asset(skeleton, encode);
         if (!encode.ok()) {
           failure = encode_failure_text("skeleton", encode);
         }
         return payload;
       });
}

void run_model_job(const JobContext& context, const ConversionJob& job,
                   const IndexedContainer& index, const CprContainer& container,
                   JobResult& result) {
  const ConvertOptions& options = *context.options;
  const std::string& mesh_text = index.mesh_id;
  if (mesh_text.empty()) {
    return; // The index pass reported why.
  }
  if (!mesh_text.starts_with(options.only_prefix) && !options.only_prefix.starts_with(mesh_text)) {
    return;
  }
  const content::AssetId mesh_id = content::make_asset_id(mesh_text).id;

  MeshSource source;
  const MeshReadFailure read = read_mesh_container(container, source);
  if (!read.ok()) {
    // A colliding model whose mesh does not read has no split ids to name;
    // its one row carries both reasons.
    const std::string prefix = index.collision.empty() ? "" : index.collision + "; ";
    result.failed.push_back({mesh_text, prefix + "mesh read: " + std::string(name_of(read.error)) +
                                            " at " + decimal(read.offset) + " (" +
                                            tag_text(read.tag) + ")"});
    return;
  }
  if (!index.collision.empty()) {
    fail_collided_model(options, mesh_id, container, source, index.collision, result);
    return;
  }
  count_unknown_tags(container, result);
  const CprRecord* header = find_tagged(container, kHeaderRecord, RecordTag::User);
  const ModelRecords records = header != nullptr ? model_records(container, header->payload)
                                                 : ModelRecords{{}, {}, "header.bin missing"};
  if (!records.error.empty()) {
    result.failed.push_back({mesh_text, records.error});
    return;
  }
  const CprRecord* bil = container.find_record(kBilRecord);
  const CprRecord* bl = container.find_record(kBlRecord);
  const CprRecord* anim_mat = container.find_record(kAnimMatRecord);
  // A character mesh's TANM chunks become track bindings; one that moves a
  // set the lit template does not read stays unmapped.
  const bool character = job.container.find(kCharaDirectory) != std::string::npos;
  TrackBindingRead track_bindings;
  if (character) {
    track_bindings = read_track_bindings(header->payload, anim_mat, source.mesh);
  }
  for (const std::array<char, 4>& tag : source.unread_chunks) {
    if (character && tag == kTanmTag && !track_bindings.unbound) {
      continue;
    }
    ++result.unmapped["mesh_chunk." + tag_text(tag)];
  }

  SkeletonAssetData skeleton;
  const SkeletonReadFailure skeleton_read = read_skeleton(container, skeleton);
  const bool has_skeleton = skeleton_read.error != SkeletonReadError::NoSkeleton;
  const content::AssetId skeleton_id = split_id(mesh_id, content::SplitKind::Skeleton, 0);

  // The handedness rule over the mesh and its morph sets, once for both.
  MeshAssetData mesh = source.mesh;
  mesh.track_bindings = track_bindings.bindings;
  std::vector<MorphTargetsData> morph_sets = source.morph_sets;
  const TangentHandednessResult handedness = write_tangent_handedness(mesh, morph_sets);
  // The morph sets' normal deltas over the final triangles, then the
  // deformable groups' streams split and the bone weights rescaled
  // (deformable_mesh.hpp). A set the
  // normal delta rule cannot read fails the mesh and its sets; none is
  // written with a zero normal delta in its place.
  const std::string morph_failure = handedness.ok() ? invalid_morph_set(mesh, morph_sets) : "";
  if (handedness.ok() && morph_failure.empty()) {
    write_morph_normal_deltas(mesh, morph_sets);
    split_deformable_streams(mesh);
    rescale_bone_weights(mesh);
  }
  const std::string mesh_rule_failure =
      !handedness.ok() ? "tangent handedness: " + std::string(name_of(handedness.error)) +
                             " group " + decimal(handedness.group)
                       : morph_failure;
  const std::string revision_text = "mesh-conversion " + decimal(kMeshConversionRevision);

  // Cloth and bodies (conversion.hpp): for a model a rig description lists
  // that states `body_min_size`, before the mesh is encoded, since they
  // write its garment's bindings and name its cloth.
  const std::string_view model_directory =
      std::string_view(job.container).substr(0, job.container.size() - kModelContainerEnd.size());
  const ClothDescription cloth_description =
      cloth_description_for(*context.containers, model_directory);
  const bool cloth_applies =
      cloth_description.listed && (!cloth_description.parse.ok() ||
                                   cloth_description.parse.description.body_min_size.has_value());
  const std::string cloth_text = mesh_text + ".cloth";
  const std::string bodies_text = mesh_text + ".bodies";
  ModelCloth model_cloth;
  if (cloth_applies &&
      (wanted(mesh_text, options) || wanted(cloth_text, options) || wanted(bodies_text, options))) {
    if (!cloth_description.parse.ok()) {
      model_cloth.failure = "rig text: " + std::string(name_of(cloth_description.parse.error)) +
                            " line " + decimal(cloth_description.parse.line) + " (" +
                            std::string(cloth_description.parse.word) + ")";
    } else if (!mesh_rule_failure.empty()) {
      model_cloth.failure = mesh_rule_failure;
    } else if (!has_skeleton || !skeleton_read.ok()) {
      model_cloth.failure = "cloth: the model's skeleton does not read";
    } else if (const std::optional<float> min_size =
                   cloth_description.parse.description.body_min_size) {
      model_cloth = convert_model_cloth(cloth_description.parse.description, *min_size, skeleton,
                                        mesh_text, mesh);
    }
  }
  const auto add_cloth_items = [&](InputHasher& hasher) {
    hasher.add_text("cloth-conversion " + decimal(kClothConversionRevision));
    hasher.add(header->payload);
    for (const CprRecord* buffer : records.buffers) {
      hasher.add(buffer->payload);
    }
    for (const CprRecord* record : {bil, bl}) {
      if (record != nullptr) {
        hasher.add(record->payload);
      }
    }
    for (const std::string& line : cloth_description.lines) {
      hasher.add_text(line);
    }
  };

  // Mesh.
  if (wanted(mesh_text, options) && !mesh_rule_failure.empty()) {
    result.failed.push_back({mesh_text, mesh_rule_failure});
  } else if (wanted(mesh_text, options) && !model_cloth.failure.empty()) {
    result.failed.push_back({mesh_text, model_cloth.failure});
  } else if (wanted(mesh_text, options) && !track_bindings.error.empty()) {
    result.failed.push_back({mesh_text, "track bindings: " + track_bindings.error});
  } else if (wanted(mesh_text, options)) {
    InputHasher hasher(content::AssetKind::Mesh, mesh_text);
    hasher.add_text(revision_text);
    hasher.add(header->payload);
    for (const CprRecord* buffer : records.buffers) {
      hasher.add(buffer->payload);
    }
    for (const CprRecord* record : {bil, bl}) {
      if (record != nullptr) {
        hasher.add(record->payload);
      }
    }
    for (const CprRecord* shape : records.shape_offsets) {
      hasher.add(shape->payload);
    }
    if (anim_mat != nullptr) {
      hasher.add(anim_mat->payload);
    }
    if (cloth_description.listed && cloth_description.has_garment()) {
      add_cloth_items(hasher);
    }
    emit(context, result, content::AssetKind::Mesh, mesh_id, hasher.finish(),
         [&](std::string& failure) {
           if (has_skeleton) {
             mesh.skeleton_id = std::string(skeleton_id.view());
           }
           // The cluster and level tables, over the indices the handedness
           // rule above may have remapped (clusters.hpp).
           if (const ClusterFailure clusters = build_clusters(mesh); !clusters.ok()) {
             failure = "clusters: " + std::string(name_of(clusters.error)) + " draw " +
                       decimal(clusters.draw);
             return std::vector<std::byte>{};
           }
           EncodeFailure encode{};
           std::vector<std::byte> payload = encode_mesh_asset(mesh, encode);
           if (!encode.ok()) {
             failure = encode_failure_text("mesh", encode);
           }
           return payload;
         });
  }

  // The cloth and the bodies.
  if (cloth_applies) {
    for (const auto& [text, kind] :
         {std::pair{std::string_view(cloth_text), content::AssetKind::Cloth},
          std::pair{std::string_view(bodies_text), content::AssetKind::Bodies}}) {
      if (!wanted(text, options)) {
        continue;
      }
      if (!model_cloth.failure.empty()) {
        result.failed.push_back({std::string(text), model_cloth.failure});
        continue;
      }
      if (!model_cloth.cloth.has_value() || !model_cloth.bodies.has_value()) {
        continue; // No garment triangle: no cloth, no bodies, and no failure.
      }
      const content::AssetId id = content::make_asset_id(text).id;
      InputHasher hasher(kind, text);
      add_cloth_items(hasher);
      emit(context, result, kind, id, hasher.finish(), [&](std::string& failure) {
        EncodeFailure encode{};
        std::vector<std::byte> payload = kind == content::AssetKind::Cloth
                                             ? encode_cloth_asset(*model_cloth.cloth, encode)
                                             : encode_bodies_asset(*model_cloth.bodies, encode);
        if (!encode.ok()) {
          failure =
              encode_failure_text(kind == content::AssetKind::Cloth ? "cloth" : "bodies", encode);
        }
        return payload;
      });
    }
  }

  // Materials.
  ModelTable table;
  if (!source.materials.empty()) {
    read_model_table(*context.install, job.container, table);
  }
  TextureContainers containers(*context.install);
  for (std::size_t k = 0; k < source.materials.size(); ++k) {
    const content::AssetId material_id =
        split_id(mesh_id, content::SplitKind::Material, static_cast<std::uint32_t>(k));
    if (!wanted(material_id.view(), options)) {
      continue;
    }
    const MaterialBlock& block = source.materials[k];
    if (!block.slots.empty() && !table.error.empty()) {
      result.failed.push_back({std::string(material_id.view()), table.error});
      continue;
    }
    std::vector<ResolvedSlot> slots;
    std::string slot_failure;
    for (std::size_t s = 0; s < block.slots.size() && slot_failure.empty(); ++s) {
      SlotResolution resolution =
          resolve_slot(table.table, block.slots[s].index, *context.resolver);
      if (resolution.error != SlotError::None) {
        slot_failure = "slot " + decimal(s) + " (" + tag_text(block.slots[s].tag) + ", index " +
                       decimal(block.slots[s].index) +
                       "): " + std::string(name_of(resolution.error));
      } else {
        slots.push_back({block.slots[s].tag, std::move(resolution.id)});
      }
    }
    if (!slot_failure.empty()) {
      result.failed.push_back({std::string(material_id.view()), slot_failure});
      continue;
    }
    std::string base_failure;
    const CprRecord* base =
        base_color_record(block, table.table, *context.resolver, containers, base_failure);
    if (!base_failure.empty()) {
      result.failed.push_back({std::string(material_id.view()), base_failure});
      continue;
    }
    const VertexColorUse vertex_color =
        character ? vertex_color_use(source.mesh, static_cast<std::uint32_t>(k))
                  : VertexColorUse::None;
    if (vertex_color == VertexColorUse::Mixed) {
      result.failed.push_back({std::string(material_id.view()), "vertex colour: VertexColorMixed"});
      continue;
    }
    InputHasher hasher(content::AssetKind::Material, material_id.view());
    hasher.add_text("material-mapping " + decimal(kMaterialMappingRevision));
    hasher.add(material_block_bytes(block));
    for (const std::string_view name : table.table.names) {
      hasher.add_text(name);
    }
    if (base != nullptr) {
      hasher.add(base->slot);
      hasher.add(base->payload);
    }
    if (vertex_color == VertexColorUse::All) {
      hasher.add_text("vertex-color 1");
    }
    const content::Hash input_hash = hasher.finish();
    const fs::path path = options.output / content::asset_relative_path(material_id);
    const fs::path unmapped_path = unmapped_fields_path(path);
    if (unchanged_file(path, material_id, content::AssetKind::Material, input_hash).has_value()) {
      if (const std::optional<std::vector<UnmappedField>> unmapped =
              cached_unmapped(unmapped_path)) {
        ++result.skipped_unchanged;
        for (const UnmappedField& field : *unmapped) {
          ++result.unmapped["material." + field.name];
        }
        continue;
      }
    }
    // Converted: only now is the base color decoded.
    BaseAlpha base_alpha = BaseAlpha::NoTexture;
    if (base != nullptr) {
      const std::string alpha_failure = base_alpha_of(*base, base_alpha);
      if (!alpha_failure.empty()) {
        result.failed.push_back({std::string(material_id.view()), alpha_failure});
        continue;
      }
    }
    const MaterialMapping mapped =
        map_material(block, slots, base_alpha, vertex_color == VertexColorUse::All);
    if (!mapped.ok()) {
      result.failed.push_back(
          {std::string(material_id.view()),
           "material mapping: " + std::string(name_of(mapped.error)) + " " + mapped.name});
      continue;
    }
    const std::string text = render_unmapped_fields(mapped.unmapped);
    const std::string unmapped_error =
        write_file_atomically(unmapped_path, std::as_bytes(std::span(text)));
    if (!unmapped_error.empty()) {
      result.failed.push_back(
          {std::string(material_id.view()), "unmapped fields file: " + unmapped_error});
      continue;
    }
    result.bytes_written += text.size();
    const std::size_t failed_before = result.failed.size();
    write_asset(context, result, content::AssetKind::Material, material_id, input_hash,
                [&](std::string& failure) {
                  EncodeFailure encode{};
                  std::vector<std::byte> payload = encode_material_asset(mapped.asset, encode);
                  if (!encode.ok()) {
                    failure = encode_failure_text("material", encode);
                  }
                  return payload;
                });
    if (result.failed.size() == failed_before) {
      for (const UnmappedField& field : mapped.unmapped) {
        ++result.unmapped["material." + field.name];
      }
    }
  }

  // Skeleton.
  if (has_skeleton && wanted(skeleton_id.view(), options)) {
    if (!skeleton_read.ok()) {
      result.failed.push_back({std::string(skeleton_id.view()),
                               "skeleton read: " + std::string(name_of(skeleton_read.error)) +
                                   " at bone " + decimal(skeleton_read.index)});
    } else {
      write_skeleton(context, job, skeleton_id, *bil, *bl, skeleton, result);
    }
  }

  // Morph sets.
  for (std::size_t s = 0; s < source.morph_sets.size(); ++s) {
    const content::AssetId shapes_id =
        split_id(mesh_id, content::SplitKind::Shapes, static_cast<std::uint32_t>(s));
    if (!wanted(shapes_id.view(), options)) {
      continue;
    }
    if (s >= records.shape_offsets.size()) {
      result.failed.push_back({std::string(shapes_id.view()), "morph set without its record"});
      continue;
    }
    if (!mesh_rule_failure.empty()) {
      result.failed.push_back({std::string(shapes_id.view()), mesh_rule_failure});
      continue;
    }
    InputHasher hasher(content::AssetKind::MorphTargets, shapes_id.view());
    hasher.add_text(revision_text);
    hasher.add(records.shape_offsets[s]->payload);
    hasher.add(header->payload);
    for (const CprRecord* buffer : records.buffers) {
      hasher.add(buffer->payload);
    }
    emit(context, result, content::AssetKind::MorphTargets, shapes_id, hasher.finish(),
         [&](std::string& failure) {
           EncodeFailure encode{};
           std::vector<std::byte> payload = encode_morph_targets(morph_sets[s], encode);
           if (!encode.ok()) {
             failure = encode_failure_text("morph targets", encode);
           }
           return payload;
         });
  }
}

// ---- clips ----------------------------------------------------------------

const CprArgument* argument_named(const CprContainer& container, const CprRecord& record,
                                  std::string_view slot) noexcept {
  for (const CprArgument& argument : container.arguments_of(record)) {
    if (argument.slot_name == slot && argument.kind == kCprArgumentKindName) {
      return &argument;
    }
  }
  return nullptr;
}

std::string clip_read_text(const ClipReadFailure& failure) {
  return "clip read: " + std::string(name_of(failure.error)) + " track " + decimal(failure.index);
}

void emit_clip(const JobContext& context, JobResult& result, const content::AssetId& id,
               const content::Hash& input_hash, const ClipAssetData& clip) {
  emit(context, result, content::AssetKind::AnimationClip, id, input_hash,
       [&](std::string& failure) {
         EncodeFailure encode{};
         std::vector<std::byte> payload = encode_clip_asset(clip, encode);
         if (!encode.ok()) {
           failure = encode_failure_text("clip", encode);
         }
         return payload;
       });
}

// The clip conversion's hash framing (conversion.hpp, "Clip input hash").
InputHasher clip_hasher(const content::AssetId& id) {
  InputHasher hasher(content::AssetKind::AnimationClip, id.view());
  hasher.add_text("clip-conversion " + decimal(kClipConversionRevision));
  return hasher;
}

// The player character's rule: the Waist_direction track's rotation is the
// identity, with no keys.
void hold_waist(const SkeletonAssetData& skeleton, ClipAssetData& clip) {
  for (std::uint32_t b = 0; b < skeleton.bones.size(); ++b) {
    if (skeleton.bones[b].name != kWaistBone) {
      continue;
    }
    for (ClipTrackData& track : clip.tracks) {
      if (track.bone == b) {
        track.rotation = ClipChannelData{};
        track.rotation.encoding = animation::ClipKeyEncoding::Float4;
        track.rotation.constant = {0.0F, 0.0F, 0.0F, 1.0F};
      }
    }
  }
}

void run_motion_job(const JobContext& context, const ConversionJob& job,
                    const CprContainer& container, JobResult& result) {
  const ConvertOptions& options = *context.options;
  // The wanted clips first, so a run whose prefix admits none reads no
  // other container.
  std::vector<std::pair<const CprRecord*, content::AssetId>> wanted_calls;
  for (const CprRecord& call : container.records()) {
    if (call.tag != RecordTag::Call || call.short_name != kMotionCreateCall ||
        call.qualified_name.empty()) {
      continue;
    }
    content::AssetIdResult made = content::make_asset_id(lower_ascii(call.qualified_name));
    if (!made.ok()) {
      if (lower_ascii(call.qualified_name).starts_with(options.only_prefix)) {
        result.failed.push_back({job.container + ":" + std::string(call.qualified_name),
                                 "clip id: " + std::string(name_of(made.error))});
      }
      continue;
    }
    if (wanted(made.id.view(), options)) {
      wanted_calls.emplace_back(&call, std::move(made.id));
    }
  }
  if (wanted_calls.empty()) {
    return;
  }
  const bool compress = job.container.ends_with(kMotionCompressEnd);
  const std::string_view ending = compress ? kMotionCompressEnd : kMotionNocompressEnd;
  const std::string base(job.container.substr(0, job.container.size() - ending.size()));
  // The skeleton, read once for every clip.
  const OpenContainer model = open_container(*context.install / (base + "/model/mesh.cpr"));
  SkeletonAssetData skeleton;
  SkeletonReadFailure skeleton_read{SkeletonReadError::NoSkeleton, 0};
  const CprRecord* bil = nullptr;
  const CprRecord* bl = nullptr;
  if (model.error.empty()) {
    skeleton_read = read_skeleton(model.container, skeleton);
    bil = model.container.find_record(kBilRecord);
    bl = model.container.find_record(kBlRecord);
  }
  const std::optional<std::uint64_t> names_hash =
      skeleton_read.ok() ? names_hash_of(skeleton) : std::nullopt;
  // The parameter records, when the set has them.
  std::optional<OpenContainer> parameters;
  if (compress) {
    const fs::path path =
        *context.install / (std::string(job.container.substr(
                                0, job.container.size() - std::string_view("bundler.cpr").size())) +
                            std::string(kClipParameters));
    // A record file that is absent gives no parameters; one that exists
    // and cannot be read or parsed fails every compress clip below.
    std::error_code ec;
    const fs::file_status status = fs::status(path, ec);
    if (status.type() != fs::file_type::not_found) {
      if (ec) {
        parameters = OpenContainer{};
        parameters->error = "container unreadable: " + ec.message();
      } else {
        parameters = open_container(path);
      }
    }
  }
  for (const auto& [call_record, id] : wanted_calls) {
    const CprRecord& call = *call_record;
    const std::string id_text(id.view());
    const CprArgument* argument = argument_named(container, call, kMotionArgument);
    const CprRecord* record =
        argument != nullptr ? container.find_record(argument->value) : nullptr;
    if (record == nullptr || record->tag != RecordTag::User) {
      result.failed.push_back({id_text, "clip record missing"});
      continue;
    }
    if (!model.error.empty()) {
      result.failed.push_back({id_text, "model: " + model.error});
      continue;
    }
    if (!skeleton_read.ok()) {
      result.failed.push_back(
          {id_text, skeleton_read.error == SkeletonReadError::NoSkeleton
                        ? std::string("NoSkeleton")
                        : "skeleton read: " + std::string(name_of(skeleton_read.error))});
      continue;
    }
    ClipAssetData clip;
    const ClipReadFailure read =
        read_motion_clip(record->payload, static_cast<std::uint32_t>(skeleton.bones.size()), clip);
    if (!read.ok()) {
      result.failed.push_back({id_text, clip_read_text(read)});
      continue;
    }
    if (parameters && !parameters->error.empty()) {
      result.failed.push_back({id_text, "clip parameters: " + parameters->error});
      continue;
    }
    const CprRecord* fp = nullptr;
    if (parameters && record->short_name.ends_with(kMotionRecordSuffix)) {
      const std::string_view stem =
          record->short_name.substr(0, record->short_name.size() - kMotionRecordSuffix.size());
      fp = parameters->container.find_record(std::string(stem) + std::string(kClipRecordSuffix));
    }
    if (fp != nullptr) {
      ClipRecordData data;
      const ClipRecordFailure parsed = read_clip_record(fp->payload, data);
      if (!parsed.ok()) {
        result.failed.push_back({id_text, "clip record: " + std::string(name_of(parsed.error)) +
                                              " slot " + decimal(parsed.slot)});
        continue;
      }
      clip.events = std::move(data.events);
      clip.blend_in_seconds = data.blend_in_seconds;
      clip.blend_out_seconds = data.blend_out_seconds;
      for (const std::array<char, 4>& tag : data.unread) {
        ++result.unmapped["clip_record." + tag_text(tag)];
      }
    }
    if (id_text.starts_with(kPlayerMeshPrefix)) {
      hold_waist(skeleton, clip);
    }
    if (!names_hash) {
      result.failed.push_back({id_text, "skeleton: does not encode"});
      continue;
    }
    // A clip with bone tracks states its skeleton's names hash.
    clip.skeleton_names_hash = clip.tracks.empty() ? 0U : *names_hash;
    InputHasher hasher = clip_hasher(id);
    hasher.add(record->payload);
    if (fp != nullptr) {
      hasher.add(fp->payload);
    }
    hasher.add(bil->payload);
    hasher.add(bl->payload);
    emit_clip(context, result, id, hasher.finish(), clip);
  }
}

// Whether a shape or material clip loops (conversion.hpp, Clips): the files
// do not say. The game asks for a character's numbered shape clips, and for
// `shape_m20_make`, by a name that clears the loop flag, so a shape clip
// whose own name (the id's last component) is `<directory>_<n>`, n a decimal
// number and directory the character's, or is `shape_m20_make`, does not
// loop; every other shape clip and every material clip loops.
constexpr std::string_view kShapeOnceName = "shape_m20_make";
struct ListedWeightClip {
  bool shapes{};
  // The character's directory and the clip's id, lower-cased.
  std::string_view directory{};
  std::string_view id{};
};
bool weight_clip_loops(const ListedWeightClip& clip) {
  if (!clip.shapes) {
    return true;
  }
  const std::string_view directory = clip.directory;
  const std::size_t dot = clip.id.rfind('.');
  const std::string_view name = dot == std::string_view::npos ? clip.id : clip.id.substr(dot + 1U);
  if (name == kShapeOnceName) {
    return false;
  }
  const std::string prefix = lower_ascii(directory) + "_";
  if (!name.starts_with(prefix) || name.size() == prefix.size()) {
    return true;
  }
  const std::string_view number = name.substr(prefix.size());
  return !std::all_of(number.begin(), number.end(), [](char c) { return c >= '0' && c <= '9'; });
}

void run_weight_clip_job(const JobContext& context, const ConversionJob& job,
                         const CprContainer& container, JobResult& result) {
  const ConvertOptions& options = *context.options;
  const bool shapes = job.kind == JobKind::Shapes;
  const std::string_view directory =
      chara_directory(job.container, shapes ? kShapeEnd : kMaterialClipEnd).value_or("");
  const std::string list_path(
      job.container.substr(0, job.container.size() - std::string_view("bundler.cpr").size()));
  const OpenContainer list =
      open_container(*context.install / (list_path + std::string(kListFile)));
  if (!list.error.empty()) {
    result.failed.push_back({job.container, "clip list: " + list.error});
    return;
  }
  for (const CprRecord& call : list.container.records()) {
    if (call.tag != RecordTag::Call) {
      continue;
    }
    const std::span<const CprArgument> arguments = list.container.arguments_of(call);
    for (const CprArgument& argument : arguments) {
      if (argument.kind != kCprArgumentKindName ||
          argument.slot_name != (shapes ? kShapeListArgument : kMaterialClipArgument)) {
        continue;
      }
      const std::string listed_id = lower_ascii(argument.value);
      const bool loops = weight_clip_loops(ListedWeightClip{shapes, directory, listed_id});
      const content::AssetIdResult made = content::make_asset_id(listed_id);
      if (!made.ok()) {
        if (listed_id.starts_with(options.only_prefix)) {
          result.failed.push_back(
              {job.container + ":" + listed_id, "clip id: " + std::string(name_of(made.error))});
        }
        continue;
      }
      if (!wanted(made.id.view(), options)) {
        continue;
      }
      const std::string id_text(made.id.view());
      ClipAssetData clip;
      InputHasher hasher = clip_hasher(made.id);
      if (shapes) {
        const CprRecord* record = nullptr;
        for (const CprRecord& create : container.records()) {
          if (create.tag == RecordTag::Call && create.short_name == kShapeCreateCall &&
              equals_ignoring_ascii_case(create.qualified_name, listed_id)) {
            const CprArgument* named = argument_named(container, create, kShapeArgument);
            record = named != nullptr ? container.find_record(named->value) : nullptr;
          }
        }
        if (record == nullptr || record->tag != RecordTag::User) {
          result.failed.push_back({id_text, "clip record missing"});
          continue;
        }
        const ClipReadFailure read = read_shape_clip(record->payload, loops, clip);
        if (!read.ok()) {
          result.failed.push_back({id_text, clip_read_text(read)});
          continue;
        }
        hasher.add(record->payload);
      } else {
        const CprArgument* names_argument =
            argument_named(list.container, call, kMaterialNamesArgument);
        const CprRecord* record = container.find_by_qualified_name(listed_id);
        const CprRecord* names = names_argument != nullptr
                                     ? container.find_by_qualified_name(names_argument->value)
                                     : nullptr;
        if (record == nullptr || names == nullptr) {
          result.failed.push_back({id_text, "clip record missing"});
          continue;
        }
        const ClipReadFailure read =
            read_material_clip(record->payload, names->payload, loops, clip);
        if (!read.ok()) {
          result.failed.push_back({id_text, clip_read_text(read)});
          continue;
        }
        hasher.add(record->payload);
        hasher.add(names->payload);
      }
      emit_clip(context, result, made.id, hasher.finish(), clip);
    }
  }
}

// ---- authored descriptions ------------------------------------------------

// A rig: cooked from its description alone (conversion.hpp, "Authored
// descriptions"); the models it names take its id in their skeletons.
void run_rig(const JobContext& context, const content::AssetId& id, const RigTextParse& parse,
             std::string_view text, JobResult& result) {
  InputHasher hasher(content::AssetKind::Rig, id.view());
  hasher.add_text("authored-conversion " + decimal(kAuthoredConversionRevision));
  hasher.add_text(text);
  emit(context, result, content::AssetKind::Rig, id, hasher.finish(), [&](std::string& failure) {
    RigData data;
    const RigCookFailure cooked = cook_rig(parse.description, data);
    if (!cooked.ok()) {
      failure = "rig cook: " + std::string(name_of(cooked.error)) + " line " + decimal(cooked.line);
      if (cooked.error == RigCookError::EncodeFailed) {
        failure += ": " + encode_failure_text("rig", cooked.encode);
      }
      return std::vector<std::byte>{};
    }
    EncodeFailure encode{};
    std::vector<std::byte> payload = encode_rig_asset(data, encode);
    if (!encode.ok()) {
      failure = encode_failure_text("rig", encode);
    }
    return payload;
  });
}

void run_clip_set(const JobContext& context, const content::AssetId& id, std::string_view text,
                  JobResult& result) {
  const ClipSetTextParse parse = parse_clip_set_text(text);
  if (!parse.ok()) {
    result.failed.push_back(
        {std::string(id.view()), "clip set text: " + std::string(name_of(parse.error)) + " line " +
                                     decimal(parse.line) + " (" + std::string(parse.word) + ")"});
    return;
  }
  InputHasher hasher(content::AssetKind::ClipSet, id.view());
  hasher.add_text("authored-conversion " + decimal(kAuthoredConversionRevision));
  hasher.add_text(text);
  emit(context, result, content::AssetKind::ClipSet, id, hasher.finish(),
       [&](std::string& failure) {
         EncodeFailure encode{};
         std::vector<std::byte> payload = encode_clip_set_asset(parse.set, encode);
         if (!encode.ok()) {
           failure = encode_failure_text("clip set", encode);
         }
         return payload;
       });
}

// A stage piece's hit container (conversion.hpp, Collision): its two records
// read, the collision data built and written as one asset of kind
// Collision. The shapes the build leaves out are counted under one label a
// class whether the asset is written or skipped unchanged, so an unchanged
// rerun reports the same counts.
void run_collision_job(const JobContext& context, const ConversionJob& job,
                       const IndexedContainer& index, const CprContainer& container,
                       JobResult& result) {
  const content::AssetIdResult id =
      content::asset_id_from_container_record(job.container, "collision");
  if (!id.ok()) {
    result.failed.push_back({job.container, "collision id: " + std::string(name_of(id.error))});
    return;
  }
  if (!wanted(id.id.view(), *context.options)) {
    return;
  }
  if (!index.collision.empty()) {
    result.failed.push_back({std::string(id.id.view()), index.collision});
    return;
  }
  HitRecord chit;
  HitRecord ehit;
  const HitReadFailure read = read_hit_container(container, chit, ehit);
  if (!read.ok()) {
    result.failed.push_back(
        {std::string(id.id.view()), "hit read: " + std::string(name_of(read.error)) + " record " +
                                        decimal(read.record) + " shape " + decimal(read.shape)});
    return;
  }
  CollisionAssetData data;
  SkippedShapes skipped;
  const CollisionBuildError built = build_collision(chit, ehit, data, skipped);
  result.unmapped["collision_skipped.region"] += skipped.region;
  result.unmapped["collision_skipped.other_set"] += skipped.other_set;
  if (built != CollisionBuildError::None) {
    result.failed.push_back(
        {std::string(id.id.view()), "collision build: " + std::string(name_of(built))});
    return;
  }
  InputHasher hasher(content::AssetKind::Collision, id.id.view());
  hasher.add_text("collision-conversion " + decimal(kCollisionConversionRevision));
  // For each record in order: one byte saying whether it is there, then
  // its bytes when it is, so a record moved from one name to the other
  // changes the hash.
  for (const std::string_view name : {std::string_view("chit.bin"), std::string_view("ehit.bin")}) {
    const CprRecord* found = nullptr;
    for (const CprRecord& record : container.records()) {
      if (record.tag == RecordTag::User && lower_ascii(record.short_name) == name) {
        found = &record;
        break;
      }
    }
    const std::array<std::byte, 1> present{
        std::byte{found != nullptr ? std::uint8_t{1} : std::uint8_t{0}}};
    hasher.add(present);
    if (found != nullptr) {
      hasher.add(found->payload);
    }
  }
  emit(context, result, content::AssetKind::Collision, id.id, hasher.finish(),
       [&](std::string& failure) {
         content::CollisionPayloadFailure encoded{};
         std::vector<std::byte> payload = encode_collision_payload(data, encoded);
         if (!encoded.ok()) {
           failure = "collision payload: " + std::string(name_of(encoded.error)) + " part " +
                     decimal(encoded.part);
         }
         return payload;
       });
}

// The path of the description before `description`, in path order, whose
// `character` line gives `name`; no value when none does.
std::optional<std::string_view>
earlier_rig_giving(std::span<const AuthoredDescription> descriptions,
                   std::span<const AuthoredDescription>::iterator description,
                   std::string_view name) {
  for (auto earlier = descriptions.begin(); earlier != description; ++earlier) {
    const std::optional<std::string> earlier_id = authored_id(earlier->path);
    if (!earlier_id || !earlier_id->ends_with(".rig")) {
      continue;
    }
    const RigTextParse parse = parse_rig_text(earlier->text);
    for (const std::string& listed : parse.description.characters) {
      if (lower_ascii(listed) == lower_ascii(name)) {
        return earlier->path;
      }
    }
  }
  return std::nullopt;
}

// A rig description: one rig asset, the id its path names. A text that
// does not parse, or whose `character` line lists a name an earlier
// description lists, fails under that id.
void run_rig_description(const JobContext& context,
                         std::span<const AuthoredDescription> descriptions,
                         std::span<const AuthoredDescription>::iterator description,
                         const std::string& path_id, JobResult& result) {
  if (!wanted(path_id, *context.options)) {
    return;
  }
  const RigTextParse parse = parse_rig_text(description->text);
  if (!parse.ok()) {
    result.failed.push_back({path_id, "rig text: " + std::string(name_of(parse.error)) + " line " +
                                          decimal(parse.line) + " (" + std::string(parse.word) +
                                          ")"});
    return;
  }
  for (const std::string& name : parse.description.characters) {
    if (const std::optional<std::string_view> earlier =
            earlier_rig_giving(descriptions, description, name)) {
      result.failed.push_back({path_id, "rig: the character " + name + " is given by authored/" +
                                            std::string(*earlier) + " already"});
      return;
    }
  }
  const content::AssetIdResult made = content::make_asset_id(path_id);
  if (!made.ok()) {
    result.failed.push_back({path_id, "authored id: " + std::string(name_of(made.error))});
    return;
  }
  run_rig(context, made.id, parse, description->text, result);
}

void run_authored_job(const JobContext& context, const ConversionJob& job, JobResult& result) {
  const std::span<const AuthoredDescription> descriptions = authored_descriptions();
  const auto description =
      std::find_if(descriptions.begin(), descriptions.end(),
                   [&](const AuthoredDescription& d) { return d.path == job.container; });
  const std::optional<std::string> id_text = authored_id(job.container);
  if (description == descriptions.end() || !id_text) {
    result.failed.push_back({"authored/" + job.container, "authored: the path names no asset"});
    return;
  }
  if (id_text->ends_with(".rig")) {
    run_rig_description(context, descriptions, description, *id_text, result);
    return;
  }
  if (!wanted(*id_text, *context.options)) {
    return;
  }
  const content::AssetIdResult made = content::make_asset_id(*id_text);
  if (!made.ok()) {
    result.failed.push_back({*id_text, "authored id: " + std::string(name_of(made.error))});
    return;
  }
  run_clip_set(context, made.id, description->text, result);
}

JobResult run_job(const JobContext& context, const ConversionJob& job,
                  const IndexedContainer& index) {
  JobResult result;
  if (index.kind == JobKind::Authored) {
    run_authored_job(context, job, result);
    return result;
  }
  const FileBytes file = read_file(*context.install / job.container);
  if (!file.error.empty()) {
    result.failed.push_back({job.container, "container unreadable: " + file.error});
    return result;
  }
  CprContainer container;
  const CprError cpr_error = parse_cpr(file.bytes, container);
  if (cpr_error != CprError::None) {
    result.failed.push_back(
        {job.container, "container does not parse: " + std::string(name_of(cpr_error))});
    return result;
  }
  switch (index.kind) {
  case JobKind::Collision:
    run_collision_job(context, job, index, container, result);
    break;
  case JobKind::Model:
    run_model_job(context, job, index, container, result);
    break;
  case JobKind::Motion:
    run_motion_job(context, job, container, result);
    break;
  case JobKind::Shapes:
  case JobKind::MaterialClips:
    run_weight_clip_job(context, job, container, result);
    break;
  case JobKind::Textures:
  case JobKind::Other:
  case JobKind::Authored:
    run_textures_job(context, index, container, result);
    break;
  }
  return result;
}

// Runs work(i) for every i below count on `threads` workers; each call
// writes only its own slot, so nothing shared is written.
void run_parallel(std::size_t count, std::uint32_t threads,
                  const std::function<void(std::size_t)>& work) {
  std::atomic<std::size_t> next{0};
  const auto worker = [&] {
    for (std::size_t i = next.fetch_add(1); i < count; i = next.fetch_add(1)) {
      work(i);
    }
  };
  const std::size_t worker_count = std::min<std::size_t>(threads, count);
  std::vector<std::thread> pool;
  pool.reserve(worker_count > 0 ? worker_count - 1 : 0);
  for (std::size_t t = 1; t < worker_count; ++t) {
    pool.emplace_back(worker);
  }
  worker();
  for (std::thread& thread : pool) {
    thread.join();
  }
}

std::uint32_t worker_count(std::uint32_t requested) noexcept {
  if (requested != 0U) {
    return requested;
  }
  const unsigned hardware = std::thread::hardware_concurrency();
  return hardware == 0U ? 1U : hardware;
}

} // namespace

// ---- public ---------------------------------------------------------------

ConvertParse parse_convert_arguments(std::span<const std::string_view> arguments) {
  ConvertParse parse;
  const auto fail = [&parse](UsageError error, std::string_view argument) {
    parse.error = error;
    parse.argument = argument;
    return parse;
  };
  if (arguments.empty()) {
    return fail(UsageError::UnknownCommand, {});
  }
  if (arguments[0] != kCommand) {
    return fail(UsageError::UnknownCommand, arguments[0]);
  }
  constexpr std::array<std::string_view, 6> kOptions{
      kInstallOption, kOutOption, kOnlyOption, kThreadsOption, kNormalGreenOption, kUberOption};
  std::array<bool, kOptions.size()> seen{};
  ConvertOptions& options = parse.options;
  for (std::size_t i = 1; i < arguments.size(); i += 2) {
    const std::string_view option = arguments[i];
    const auto found = std::find(kOptions.begin(), kOptions.end(), option);
    if (found == kOptions.end()) {
      return fail(UsageError::UnknownOption, option);
    }
    const auto which = static_cast<std::size_t>(found - kOptions.begin());
    if (seen[which]) {
      return fail(UsageError::DuplicateOption, option);
    }
    seen[which] = true;
    if (i + 1 >= arguments.size()) {
      return fail(UsageError::MissingValue, option);
    }
    const std::string_view value = arguments[i + 1];
    if (option == kInstallOption) {
      options.install = std::filesystem::path(value);
    } else if (option == kOutOption) {
      options.output = std::filesystem::path(value);
    } else if (option == kOnlyOption) {
      options.only_prefix = std::string(value);
    } else if (option == kThreadsOption) {
      const std::optional<std::uint32_t> threads = parse_u32(value);
      if (!threads.has_value()) {
        return fail(UsageError::BadNumber, value);
      }
      options.threads = *threads;
    } else if (option == kNormalGreenOption) {
      if (value == kAsStored) {
        options.texture.normal_green = NormalMapConvention::AsStored;
      } else if (value == kFlipGreen) {
        options.texture.normal_green = NormalMapConvention::FlipGreen;
      } else {
        return fail(UsageError::BadNormalGreen, value);
      }
    } else {
      const std::optional<std::uint32_t> level = parse_u32(value);
      if (!level.has_value() || *level > kMaxUberLevel) {
        return fail(UsageError::BadNumber, value);
      }
      options.texture.bc7_uber_level = *level;
    }
  }
  if (!seen[1]) {
    return fail(UsageError::OutputMissing, {});
  }
  return parse;
}

std::vector<ConversionJob> plan_conversion(std::span<const std::string> containers_sorted) {
  std::vector<ConversionJob> jobs;
  jobs.reserve(containers_sorted.size());
  for (const std::string& container : containers_sorted) {
    jobs.push_back({container, kind_by_name(container)});
  }
  return jobs;
}

std::string render_report(const ConversionReport& report) {
  std::string text;
  text += "converted: " + decimal(report.converted) + "\n";
  text += "skipped unchanged: " + decimal(report.skipped_unchanged) + "\n";
  text += "skipped by kind: " + decimal(report.skipped_by_kind) + "\n";
  for (const FailedAsset& failed : report.failed) {
    text += "failed: " + failed.id + ": " + failed.reason + "\n";
  }
  for (const UnmappedCount& unmapped : report.unmapped) {
    text += "unmapped: " + unmapped.field + ": " + decimal(unmapped.count) + "\n";
  }
  std::array<char, 64> seconds{};
  const auto [end, ec] = std::to_chars(seconds.data(), seconds.data() + seconds.size(),
                                       report.seconds, std::chars_format::fixed, 3);
  text += "seconds: ";
  text += ec == std::errc() ? std::string(seconds.data(), end) : std::string("unrepresentable");
  text += "\n";
  text += "bytes written: " + decimal(report.bytes_written) + "\n";
  return text;
}

ConvertResult run_conversion(const ConvertOptions& options,
                             const content::InstallLocation& install) {
  const auto started = std::chrono::steady_clock::now();
  ConvertResult result;
  std::error_code ec;
  if (!fs::is_directory(install.path, ec)) {
    result.error = ConvertError::InstallNotLocated;
    result.detail = install.path.generic_string() + (ec ? ": " + ec.message() : "");
    return result;
  }
  fs::create_directories(options.output, ec);
  if (ec || !fs::is_directory(options.output, ec)) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = options.output.generic_string() + (ec ? ": " + ec.message() : "");
    return result;
  }
  // A probe write, so an unwritable directory is one named failure rather
  // than one failed row per asset.
  const fs::path probe = options.output / "conversion_probe";
  const std::string probe_error = write_file_atomically(probe, {});
  if (!probe_error.empty()) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = probe_error;
    return result;
  }
  fs::remove(probe, ec);
  if (ec) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = "remove " + probe.generic_string() + ": " + ec.message();
    return result;
  }
  const fs::path record_path = options.output / content::kConvertedCacheRecordFile;
  fs::remove(record_path, ec);
  if (ec) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = record_path.generic_string() + ": " + ec.message();
    return result;
  }

  Catalog catalog = read_catalog(install.path);
  if (catalog.error != ConvertError::None) {
    result.error = catalog.error;
    result.detail = std::move(catalog.detail);
    return result;
  }
  std::vector<ConversionJob> jobs = plan_conversion(catalog.containers);
  // The authored descriptions, after the containers, in id order (a path
  // that names no asset sorts by its path).
  {
    std::vector<std::pair<std::string, std::string>> authored;
    for (const AuthoredDescription& description : authored_descriptions()) {
      authored.emplace_back(authored_id(description.path).value_or(std::string(description.path)),
                            std::string(description.path));
    }
    std::sort(authored.begin(), authored.end());
    for (auto& [id, path] : authored) {
      jobs.push_back({std::move(path), JobKind::Authored});
    }
  }
  const std::uint32_t threads = worker_count(options.threads);
  ConversionReport& report = result.report;

  // Index pass.
  std::vector<IndexedContainer> indexed(jobs.size());
  run_parallel(jobs.size(), threads, [&](std::size_t i) {
    try {
      indexed[i] = index_container(install.path, jobs[i]);
    } catch (const std::exception& error) {
      indexed[i] = IndexedContainer{};
      indexed[i].error = std::string("index: ") + error.what();
    }
  });
  std::vector<TextureLocation> names;
  // Every id the index derived, with the job that holds it, for the
  // collision check; mesh ids separately for the prefix rule.
  std::map<std::string, std::size_t> owners;
  std::vector<std::string> mesh_ids;
  for (std::size_t i = 0; i < jobs.size(); ++i) {
    IndexedContainer& entry = indexed[i];
    if (!entry.error.empty()) {
      report.failed.push_back({jobs[i].container, entry.error});
      continue;
    }
    report.failed.insert(report.failed.end(), entry.failed.begin(), entry.failed.end());
    for (std::size_t t = 0; t < entry.texture_names.size(); ++t) {
      names.push_back({entry.texture_names[t], jobs[i].container, entry.texture_name_records[t]});
    }
    if (!entry.collision_id.empty()) {
      const auto [it, inserted] = owners.emplace(entry.collision_id, i);
      if (!inserted) {
        entry.collision = "id collides with " + jobs[it->second].container;
      }
    }
    if (!entry.mesh_id.empty()) {
      const auto [it, inserted] = owners.emplace(entry.mesh_id, i);
      if (!inserted) {
        // The job still runs, to name every asset of this model the prefix
        // admits (its split ids need the mesh read).
        entry.collision = "id collides with " + jobs[it->second].container;
      } else {
        mesh_ids.push_back(entry.mesh_id);
      }
    }
  }
  std::sort(mesh_ids.begin(), mesh_ids.end());
  for (std::size_t i = 0; i < jobs.size(); ++i) {
    IndexedContainer& entry = indexed[i];
    std::vector<TextureEntry> kept;
    for (TextureEntry& texture : entry.textures) {
      std::string colliding;
      const auto [it, inserted] = owners.emplace(texture.id, i);
      if (!inserted) {
        colliding = jobs[it->second].container;
      } else {
        for (std::size_t dot = texture.id.find('.'); dot != std::string::npos;
             dot = texture.id.find('.', dot + 1)) {
          if (std::binary_search(mesh_ids.begin(), mesh_ids.end(), texture.id.substr(0, dot))) {
            colliding = jobs[owners.at(texture.id.substr(0, dot))].container;
            break;
          }
        }
      }
      if (colliding.empty()) {
        kept.push_back(std::move(texture));
      } else if (texture.id.starts_with(options.only_prefix)) {
        report.failed.push_back({texture.id, "id collides with " + colliding});
      }
    }
    entry.textures = std::move(kept);
  }
  const IndexedResolver resolver(std::move(names));

  // Jobs.
  std::vector<std::size_t> work;
  for (std::size_t i = 0; i < jobs.size(); ++i) {
    if (!indexed[i].error.empty()) {
      continue;
    }
    if (indexed[i].kind == JobKind::Other) {
      ++report.skipped_by_kind;
    } else {
      work.push_back(i);
    }
  }
  const JobContext context{&install.path, &options, &resolver, &catalog.containers};
  std::vector<JobResult> results(work.size());
  run_parallel(work.size(), threads, [&](std::size_t w) {
    const std::size_t i = work[w];
    try {
      results[w] = run_job(context, jobs[i], indexed[i]);
    } catch (const std::exception& error) {
      results[w] = JobResult{};
      results[w].failed.push_back({jobs[i].container, std::string("job: ") + error.what()});
    }
  });
  std::map<std::string, std::uint64_t> unmapped;
  for (const JobResult& job : results) {
    report.converted += job.converted;
    report.skipped_unchanged += job.skipped_unchanged;
    report.bytes_written += job.bytes_written;
    report.failed.insert(report.failed.end(), job.failed.begin(), job.failed.end());
    for (const auto& [field, count] : job.unmapped) {
      unmapped[field] += count;
    }
  }
  std::sort(report.failed.begin(), report.failed.end(),
            [](const FailedAsset& a, const FailedAsset& b) {
              return a.id != b.id ? a.id < b.id : a.reason < b.reason;
            });
  for (const auto& [field, count] : unmapped) {
    report.unmapped.push_back({field, count});
  }

  // Record, last.
  const content::ConvertedCacheRecord record{content::kCookedFormatVersion, install.path.string(),
                                             install.graphics_containers};
  const std::string record_text = content::encode_converted_cache_record(record);
  const std::string record_error =
      write_file_atomically(record_path, std::as_bytes(std::span(record_text)));
  if (!record_error.empty()) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = record_error;
  } else {
    report.bytes_written += record_text.size();
  }
  report.seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  return result;
}

InputHasher::InputHasher(content::AssetKind kind, std::string_view id) {
  append_u32(buffer_, content::kCookedFormatVersion);
  append_u32(buffer_, static_cast<std::uint32_t>(kind));
  add_text(id);
}

void InputHasher::add(std::span<const std::byte> bytes) {
  const std::uint64_t size = bytes.size();
  for (std::size_t i = 0; i < 8; ++i) {
    buffer_.push_back(static_cast<std::byte>((size >> (8U * i)) & 0xFFU));
  }
  buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
}

void InputHasher::add_text(std::string_view text) { add(std::as_bytes(std::span(text))); }

content::Hash InputHasher::finish() const noexcept { return content::hash_bytes(buffer_); }

} // namespace bw::content_converter

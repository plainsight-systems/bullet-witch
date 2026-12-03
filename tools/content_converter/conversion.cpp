#include "bw/content_converter/conversion.hpp"

#include "bw/animation/bound_rig.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/install.hpp"
#include "bw/content/layers.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/character_import.hpp"
#include "bw/content_converter/clip_set_text.hpp"
#include "bw/content_converter/cpr_container.hpp"
#include "bw/content_converter/curve_clip.hpp"
#include "bw/content_converter/exported_rig.hpp"
#include "bw/content_converter/hit_reader.hpp"
#include "bw/content_converter/material_mapping.hpp"
#include "bw/content_converter/rat_index.hpp"
#include "bw/content_converter/rig_text.hpp"
#include "bw/content_converter/secondary_import.hpp"
#include "bw/content_converter/slice_manifest.hpp"
#include "bw/content_converter/stage_import.hpp"
#include "bw/content_converter/texture_reader.hpp"
#include "bw/rendering/texture_asset.hpp"

#include "authored.hpp"
#include "character_import_parsers.hpp"
#include "dev_viewer_assets.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

// Responsibility: the out-of-line part of conversion.hpp: the command line,
// the two runs (the characters' import and the stage collision conversion),
// the plan, the input hash and the report.
//
// Readings of the header that the code encodes:
//   The command is the first argument; options follow as name-value pairs,
//   and --animations alone, each at most once; an option of the other
//   command is UnknownOption.
//   Usage checks run in argument order; OutputMissing and InputMissing are
//   checked after every pair parsed, the output first.
//   import-characters: the six costumes are imported on the workers, then
//   every asset of every costume that imported is one job on the workers,
//   textures included. A costume whose import fails adds one failed row
//   (its mesh id, the import error's name and place) and no job.
//   Two costumes deriving one texture id cannot happen: the id carries the
//   costume.
//   convert: a container that cannot be read or parsed fails by its path.
//   --dev-viewer-assets: its four assets are written one after another on
//   the calling thread; the floor's are built by dev_viewer_assets.hpp.
namespace bw::content_converter {

namespace {

namespace fs = std::filesystem;

constexpr std::string_view kConvertCommand = "convert";
constexpr std::string_view kImportCommand = "import-characters";
constexpr std::string_view kSliceCommand = "import-slice";
constexpr std::string_view kSetOption = "--set";
constexpr std::string_view kInstallOption = "--install";
constexpr std::string_view kExportsOption = "--exports";
constexpr std::string_view kOutOption = "--out";
constexpr std::string_view kOnlyOption = "--only";
constexpr std::string_view kThreadsOption = "--threads";
constexpr std::string_view kAnimationsFlag = "--animations";
constexpr std::string_view kDevViewerCommand = "--dev-viewer-assets";
constexpr std::string_view kOutputOption = "--output";
constexpr std::string_view kRatExtension = ".rat";
constexpr std::string_view kTemporarySuffix = ".tmp";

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
std::string_view name_of(content::AssetIdError e) noexcept {
  static constexpr std::array<std::string_view, 6> kNames{
      "None", "Empty", "TooLong", "EmptySegment", "SegmentTooLong", "InvalidCharacter"};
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

std::string decimal(std::uint64_t value) { return std::to_string(value); }
// Three decimals, for the report.
std::string fixed(double value) {
  std::array<char, 64> text{};
  const auto [end, ec] =
      std::to_chars(text.data(), text.data() + text.size(), value, std::chars_format::fixed, 3);
  return ec == std::errc() ? std::string(text.data(), end) : std::string("?");
}

std::string_view name_of(RigTextError e) noexcept {
  static constexpr std::array<std::string_view, 9> kNames{
      "None",       "UnknownStatement", "ArgumentCount",  "InvalidNumber",     "UnknownKeyword",
      "OutOfPlace", "NodeOrder",        "GarmentInvalid", "BodyMinSizeInvalid"};
  return enum_name(e, kNames);
}
std::string_view name_of(RigCookError e) noexcept {
  static constexpr std::array<std::string_view, 6> kNames{
      "None", "MaskUnknown", "EncodeFailed", "GroupInvalid", "LayersDiffer", "AimsDiffer"};
  return enum_name(e, kNames);
}
std::string_view name_of(ClipSetTextError e) noexcept {
  static constexpr std::array<std::string_view, 7> kNames{
      "None",           "UnknownStatement", "ArgumentCount", "InvalidNumber",
      "UnknownKeyword", "OutOfPlace",       "ClipIdInvalid"};
  return enum_name(e, kNames);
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

std::string upper_ascii(std::string_view text) {
  std::string out(text);
  for (char& c : out) {
    if (c >= 'a' && c <= 'z') {
      c = static_cast<char>(c - 'a' + 'A');
    }
  }
  return out;
}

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

// ---- jobs -----------------------------------------------------------------

struct JobResult {
  std::uint64_t converted{};
  std::uint64_t skipped_unchanged{};
  std::uint64_t bytes_written{};
  std::vector<FailedAsset> failed{};
  std::map<std::string, std::uint64_t> unmapped{};
  // Report notes, in job order.
  std::vector<std::string> notes{};
  // The export files the job read, each with the hash of its bytes.
  std::vector<std::pair<fs::path, content::Hash>> opened{};
};

struct JobContext {
  fs::path output{};
  std::string only_prefix{};
};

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
  const fs::path path = context.output / content::asset_relative_path(id);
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
  const fs::path path = context.output / content::asset_relative_path(id);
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

// ---- collision ------------------------------------------------------------

void run_collision_job(const JobContext& context, const ConversionJob& job,
                       const std::string& collision, const CprContainer& container,
                       JobResult& result) {
  const content::AssetIdResult id =
      content::asset_id_from_container_record(job.container, "collision");
  if (!id.ok()) {
    result.failed.push_back({job.container, "collision id: " + std::string(name_of(id.error))});
    return;
  }
  if (!id.id.view().starts_with(context.only_prefix)) {
    return;
  }
  if (!collision.empty()) {
    result.failed.push_back({std::string(id.id.view()), collision});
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

// ---- import ---------------------------------------------------------------

constexpr std::string_view kClipIdPrefix = "model.pw0.motion.compress";

// The export files of one model, as the run reads them.
struct ModelInputs {
  std::string name{};
  fs::path directory{};
  fs::path model{};
  fs::path materials{};
  // Empty when the run reads no rig.
  fs::path rig{};
  fs::path sockets{};
  // The clip table whose bone list orders the skeleton.
  fs::path bones{};
  // The secondary motion rig (secondary_import.hpp), or empty for none.
  fs::path secondary{};
};

// A clip table the run imports clips from.
struct TableInputs {
  std::string prefix{};
  fs::path path{};
  // The model whose rig's upper mask the clips' masks are checked against,
  // or empty for none.
  std::string mask_model{};
};

struct CurveInputs {
  std::string id{};
  fs::path path{};
  std::string model{};
};

// Everything one import run reads, in a fixed order.
struct ImportInputs {
  std::vector<ModelInputs> models{};
  std::vector<TableInputs> tables{};
  std::vector<CurveInputs> curves{};
  // Rigs, sets and control points: with --animations, and always for a
  // slice.
  bool rigs{};
};

std::string costume_name(std::uint32_t costume) { return "pw" + decimal(costume); }

ImportInputs character_inputs(const fs::path& exports, bool animations) {
  ImportInputs inputs;
  const fs::path clips = exports / "out" / "clips" / "PW0" / "export" / "clips.json";
  for (std::uint32_t costume = 0; costume < kCostumeCount; ++costume) {
    const std::string upper = "PW" + decimal(costume);
    const fs::path directory = exports / "out" / upper / "export";
    ModelInputs model{costume_name(costume),
                      directory,
                      directory / ("SK_" + upper + ".glb"),
                      directory / "materials.json",
                      {},
                      {},
                      clips};
    if (animations) {
      model.rig = directory / "rig.json";
      model.sockets = directory / ("SK_" + upper + "_sockets.glb");
    }
    inputs.models.push_back(std::move(model));
  }
  if (animations) {
    inputs.tables.push_back({std::string(kClipIdPrefix), clips, "pw0"});
  }
  inputs.rigs = animations;
  return inputs;
}

std::string_view role_text(TextureRole role) noexcept {
  switch (role) {
  case TextureRole::Color:
    return "color";
  case TextureRole::Normal:
    return "normal";
  case TextureRole::Packed:
    return "packed";
  }
  return "unknown";
}

std::string_view mapping_error_name(MaterialMappingError e) noexcept {
  static constexpr std::array<std::string_view, 3> kNames{"None", "SwitchesNotAdmitted",
                                                          "AlphaReferenceInvalid"};
  return enum_name(e, kNames);
}

std::string import_failure_text(std::string_view stage, const ImportFailure& failure) {
  return std::string(stage) + ": " + std::string(import_error_name(failure.error)) + " " +
         failure.where;
}

// One model's inputs read and imported.
struct ImportedCostume {
  std::string name{};
  std::vector<std::byte> model{};
  std::vector<std::byte> materials{};
  std::vector<std::byte> bones{};
  std::vector<std::byte> rig{};
  std::vector<std::byte> sockets{};
  // The image files the material file names (character_import.hpp,
  // exported_image_files), by path.
  std::vector<std::pair<std::string, std::vector<std::byte>>> images{};
  CharacterImport import{};
  ExportedRig exported{};
  // The secondary motion rig's file and its import; empty bytes for none.
  std::vector<std::byte> secondary{};
  SecondaryImport secondary_import{};
  std::string failure{};
  // The export files read, each with the hash of its bytes.
  std::vector<std::pair<fs::path, content::Hash>> opened{};
};

// One asset to write.
struct ImportJob {
  enum class Kind : std::uint8_t {
    Mesh,
    Skeleton,
    Material,
    Texture,
    Morph,
    Clip,
    Curve,
    Rig,
    Set,
    Secondary
  };
  Kind kind{Kind::Mesh};
  // The model, or for a clip its table.
  std::size_t costume{};
  // The material, texture, morph set, clip, curve, rig or set index.
  std::size_t index{};
};

// The authored rig descriptions an imported model is played with.
struct RigEntry {
  std::string id{};
  std::string_view text{};
  RigDescription description{};
  // The imported model whose exported rig the asset is cooked with: the
  // first the `character` line names.
  std::size_t lead{};
  // The lead's rig and sockets files, which the asset is cooked from.
  std::vector<std::byte> lead_rig{};
  std::vector<std::byte> lead_sockets{};
  RigData data{};
  std::string failure{};
};
struct SetEntry {
  std::string id{};
  std::string_view text{};
  ClipSetTextParse parse{};
};
struct TablePlan {
  TableInputs inputs{};
  std::vector<std::byte> bytes{};
  ClipTable table{};
  // The mask model's upper weight per bone, or why it could not be made.
  std::vector<float> upper{};
  std::string upper_error{};
};
struct CurvePlan {
  CurveInputs inputs{};
  std::vector<std::byte> bytes{};
  CurveClip clip{};
  std::string failure{};
};
// What the rigs add: the tables, the curves, the rigs and the sets, and per
// model its rig id.
struct AnimationPlan {
  std::vector<TablePlan> tables{};
  std::vector<CurvePlan> curves{};
  std::vector<RigEntry> rigs{};
  std::vector<SetEntry> sets{};
  std::map<std::string, std::string> rig_of_costume{};
  std::vector<std::string> notes{};
};

// The asset id of an authored description's path, or no value.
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

// The rigs naming imported models and the sets, from the compiled-in
// descriptions; a failure text when one does not parse.
std::string plan_authored(const ImportInputs& inputs, AnimationPlan& plan) {
  for (const AuthoredDescription& description : authored_descriptions()) {
    const std::optional<std::string> id = authored_id(description.path);
    if (!id) {
      continue;
    }
    if (id->ends_with(".rig")) {
      RigTextParse parse = parse_rig_text(description.text);
      if (!parse.ok()) {
        return std::string(description.path) + ": " + std::string(name_of(parse.error)) + " line " +
               decimal(parse.line);
      }
      std::optional<std::size_t> lead;
      for (const std::string& character : parse.description.characters) {
        const std::string costume = lower_ascii(character);
        for (std::size_t m = 0; m < inputs.models.size(); ++m) {
          if (costume == inputs.models[m].name) {
            lead = lead.value_or(m);
            if (!plan.rig_of_costume.emplace(costume, *id).second) {
              return std::string(description.path) + ": " + costume + " named by two rigs";
            }
          }
        }
      }
      if (lead) {
        const RigDescription& full = parse.description;
        plan.notes.push_back(*id + ": cooked with " + inputs.models[*lead].name +
                             "'s exported rig; leaves out " + decimal(full.garments.size()) +
                             " garments, " + decimal(full.chains.size()) +
                             " chains and their roots" +
                             (full.body_min_size ? ", body_min_size" : "") + ", cloth_wind");
        plan.rigs.push_back(
            {*id, description.text, std::move(parse.description), *lead, {}, {}, {}, {}});
      } else {
        plan.notes.push_back(*id + ": names no imported model, left out");
      }
    } else {
      plan.sets.push_back({*id, description.text, parse_clip_set_text(description.text)});
    }
  }
  return {};
}

void add_costume_items(InputHasher& hasher, const ImportedCostume& costume) {
  hasher.add_text("character-import " + decimal(kCharacterImportRevision));
  hasher.add(costume.model);
  hasher.add(costume.materials);
  hasher.add(costume.bones);
  for (const auto& [path, bytes] : costume.images) {
    hasher.add_text(path);
    hasher.add(bytes);
  }
}

void add_rig_items(InputHasher& hasher, const ImportedCostume& costume) {
  hasher.add_text("exported-rig " + decimal(kExportedRigRevision));
  hasher.add(costume.rig);
  hasher.add(costume.sockets);
}

content::AssetId id_of(std::string_view text) {
  // Every id written here was validated where it was made.
  return content::make_asset_id(text).id;
}

std::string rig_cook_text(const RigCookFailure& cooked) {
  std::string text =
      "rig cook: " + std::string(name_of(cooked.error)) + " line " + decimal(cooked.line);
  if (cooked.error == RigCookError::EncodeFailed) {
    text += ": " + encode_failure_text("rig", cooked.encode);
  }
  return text;
}

// Each rig cooked with its lead model's exported rig.
void cook_rigs(AnimationPlan& plan, const std::vector<ImportedCostume>& costumes) {
  for (RigEntry& rig : plan.rigs) {
    const ImportedCostume& lead = costumes[rig.lead];
    if (!lead.failure.empty()) {
      rig.failure = "its model " + lead.name + " did not import";
      continue;
    }
    rig.lead_rig = lead.rig;
    rig.lead_sockets = lead.sockets;
    const RigCookFailure cooked = cook_exported_rig(rig.description, lead.exported, rig.data);
    if (!cooked.ok()) {
      rig.failure = rig_cook_text(cooked);
      continue;
    }
    std::string note = rig.id + ":";
    for (const RigAimData& aim : rig.data.aims) {
      note += " aim " + aim.name + " axis " + fixed(aim.axis[0]) + " " + fixed(aim.axis[1]) + " " +
              fixed(aim.axis[2]) + " (the exported rig's, in its end bone's space);";
    }
    std::uint32_t slots = 0;
    for (const RigFaceSlotData& slot : rig.data.face_slots) {
      slots += slot.clip.empty() ? 0U : 1U;
    }
    note += " face slots " + decimal(rig.data.face_slots.size()) + " (" + decimal(slots) +
            " with a clip); pitch limits";
    if (const std::optional<std::array<float, 4>>& limits = rig.data.pitch_limits_degrees) {
      for (const float limit : limits.value_or(std::array<float, 4>{})) {
        note += " " + fixed(limit);
      }
    } else {
      note += " none";
    }
    plan.notes.push_back(std::move(note));
  }
}

// The weights of a model's rig's upper mask over that model's imported
// skeleton, in its bone order: the rig decoded and bound as the runtime
// binds it. Empty on success, else why not.
std::string upper_mask(const AnimationPlan& plan, const std::vector<ImportedCostume>& costumes,
                       std::string_view model, std::vector<float>& out) {
  out.clear();
  const auto costume = std::find_if(costumes.begin(), costumes.end(),
                                    [&](const ImportedCostume& c) { return c.name == model; });
  const auto rig_id = plan.rig_of_costume.find(std::string(model));
  if (costume == costumes.end() || !costume->failure.empty() ||
      rig_id == plan.rig_of_costume.end()) {
    return "the " + std::string(model) + " rig or skeleton is not available";
  }
  const auto rig = std::find_if(plan.rigs.begin(), plan.rigs.end(),
                                [&](const RigEntry& entry) { return entry.id == rig_id->second; });
  if (rig == plan.rigs.end() || !rig->failure.empty()) {
    return "the " + std::string(model) + " rig does not cook";
  }
  EncodeFailure encoded{};
  SkeletonAssetData skeleton_data = costume->import.skeleton;
  skeleton_data.control_points = costume->exported.control_points;
  const std::vector<std::byte> rig_bytes = encode_rig_asset(rig->data, encoded);
  const std::vector<std::byte> skeleton_bytes = encode_skeleton_asset(skeleton_data, encoded);
  animation::RigAssetView rig_view;
  animation::SkeletonAssetView skeleton_view;
  animation::Skeleton skeleton;
  animation::BoundRig bound;
  if (rig_bytes.empty() || skeleton_bytes.empty() ||
      animation::decode_rig_asset(rig_bytes, rig_view).error != animation::RigAssetError::None ||
      animation::decode_skeleton_asset(skeleton_bytes, skeleton_view).error !=
          animation::SkeletonAssetError::None ||
      !animation::make_skeleton(skeleton_view, skeleton).ok() ||
      !animation::bind_rig(rig_view, skeleton, bound).ok()) {
    return "the " + std::string(model) + " rig does not bind to its skeleton";
  }
  const std::optional<std::uint32_t> layer = bound.view.find_layer("upper");
  if (!layer || bound.view.layer(*layer).mask == animation::kNoMask) {
    return "the " + std::string(model) + " rig has no upper mask";
  }
  for (std::uint32_t b = 0; b < skeleton.bone_count(); ++b) {
    out.push_back(bound.view.mask_weight(bound.view.layer(*layer).mask, b));
  }
  return {};
}

std::string lower_id(std::string_view prefix, std::string_view name) {
  return std::string(prefix) + "." + lower_ascii(name);
}

std::string encoded_or_failure(const ClipAssetData& clip, std::vector<std::byte>& payload) {
  EncodeFailure encoded{};
  payload = encode_clip_asset(clip, encoded);
  return encoded.ok() ? std::string() : encode_failure_text("clip", encoded);
}

// One clip, curve clip, rig or set of the animation plan.
void run_animation_job(const JobContext& context, const AnimationPlan& plan, const ImportJob& job,
                       JobResult& result) {
  switch (job.kind) {
  case ImportJob::Kind::Clip: {
    const TablePlan& table = plan.tables[job.costume];
    const ExportedClip& record = table.table.clips[job.index];
    const std::string id = lower_id(table.inputs.prefix, record.name);
    const content::AssetIdResult made = content::make_asset_id(id);
    if (!made.ok()) {
      result.failed.push_back({id, "clip id: " + std::string(name_of(made.error))});
      return;
    }
    const fs::path file = table.inputs.path.parent_path() / record.file;
    const FileBytes bytes = read_file(file);
    if (!bytes.error.empty()) {
      result.failed.push_back({id, file.generic_string() + ": " + bytes.error});
      return;
    }
    result.opened.emplace_back(file, content::hash_bytes(bytes.bytes));
    if (!table.inputs.mask_model.empty()) {
      if (!table.upper_error.empty()) {
        result.failed.push_back({id, "clip mask: " + table.upper_error});
        return;
      }
      if (const ImportFailure mask = check_clip_mask(record, table.upper); !mask.ok()) {
        result.failed.push_back({id, import_failure_text("clip mask", mask)});
        return;
      }
    }
    // Imported whether or not the file is rewritten, so the report's notes
    // and counts are the same on every run.
    const ClipImport imported = import_clip(table.table, record, bytes.bytes);
    if (!imported.failure.ok()) {
      result.failed.push_back({id, import_failure_text("clip import", imported.failure)});
      return;
    }
    if (imported.direction_label_degrees > kDirectionLabelDegrees) {
      ++result.unmapped["clip.direction_label_dropped"];
    } else if (imported.direction_label_degrees > 0.0) {
      ++result.unmapped["clip.direction_label_residual"];
    }
    std::uint32_t upper_bones = 0;
    std::string words;
    for (const std::uint32_t word : record.mask) {
      upper_bones += (word & 2U) != 0U ? 1U : 0U;
      words += (words.empty() ? "" : ",") + decimal(word);
    }
    std::array<char, 32> degrees{};
    const auto [degrees_end, degrees_ec] =
        std::to_chars(degrees.data(), degrees.data() + degrees.size(),
                      imported.direction_label_degrees, std::chars_format::general, 6);
    result.notes.push_back(
        id + ": file " + record.file + ", offsets " + (record.offsets ? "true" : "false") +
        ", upper bones " + decimal(upper_bones) + ", direction label dropped " +
        (degrees_ec == std::errc{} ? std::string(degrees.data(), degrees_end) : std::string("?")) +
        " degrees, mask " + (words.empty() ? std::string("none") : words));
    InputHasher hasher(content::AssetKind::AnimationClip, id);
    hasher.add_text("character-import " + decimal(kCharacterImportRevision));
    hasher.add_text("clip");
    hasher.add(table.bytes);
    hasher.add(bytes.bytes);
    emit(context, result, content::AssetKind::AnimationClip, made.id, hasher.finish(),
         [&](std::string& failure) {
           std::vector<std::byte> payload;
           failure = encoded_or_failure(imported.clip, payload);
           return payload;
         });
    return;
  }
  case ImportJob::Kind::Curve: {
    const CurvePlan& curve = plan.curves[job.index];
    const content::AssetIdResult made = content::make_asset_id(curve.inputs.id);
    if (!made.ok()) {
      result.failed.push_back({curve.inputs.id, "clip id: " + std::string(name_of(made.error))});
      return;
    }
    if (!curve.failure.empty()) {
      result.failed.push_back({curve.inputs.id, curve.failure});
      return;
    }
    result.notes.push_back(curve.inputs.id + ": file " + curve.inputs.path.filename().string() +
                           ", " + decimal(curve.clip.tracks.size()) + " weight tracks, " +
                           (curve.clip.clip.loops.value_or(false) ? "repeats" : "plays once") +
                           ", stored repeat word " + decimal(curve.clip.source_repeat_word));
    InputHasher hasher(content::AssetKind::AnimationClip, curve.inputs.id);
    hasher.add_text("character-import " + decimal(kCharacterImportRevision));
    hasher.add_text("curve-clip");
    hasher.add(curve.bytes);
    emit(context, result, content::AssetKind::AnimationClip, made.id, hasher.finish(),
         [&](std::string& failure) {
           std::vector<std::byte> payload;
           failure = encoded_or_failure(curve.clip.clip, payload);
           return payload;
         });
    return;
  }
  case ImportJob::Kind::Rig: {
    const RigEntry& rig = plan.rigs[job.index];
    if (!rig.failure.empty()) {
      result.failed.push_back({rig.id, rig.failure});
      return;
    }
    InputHasher hasher(content::AssetKind::Rig, rig.id);
    hasher.add_text("character-import " + decimal(kCharacterImportRevision));
    hasher.add_text(rig.text);
    hasher.add_text("exported-rig " + decimal(kExportedRigRevision));
    hasher.add(rig.lead_rig);
    hasher.add(rig.lead_sockets);
    emit(context, result, content::AssetKind::Rig, id_of(rig.id), hasher.finish(),
         [&](std::string& failure) {
           EncodeFailure encoded{};
           std::vector<std::byte> payload = encode_rig_asset(rig.data, encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("rig", encoded);
           }
           return payload;
         });
    return;
  }
  case ImportJob::Kind::Set: {
    const SetEntry& set = plan.sets[job.index];
    if (!set.parse.ok()) {
      result.failed.push_back({set.id, "clip set text: " + std::string(name_of(set.parse.error)) +
                                           " line " + decimal(set.parse.line)});
      return;
    }
    for (const ClipSetSampleData& sample : set.parse.set.samples) {
      const bool held =
          std::any_of(plan.tables.begin(), plan.tables.end(), [&](const TablePlan& table) {
            return std::any_of(table.table.clips.begin(), table.table.clips.end(),
                               [&](const ExportedClip& clip) {
                                 return lower_id(table.inputs.prefix, clip.name) == sample.clip_id;
                               });
          });
      if (!held) {
        result.failed.push_back(
            {set.id, "clip set sample names no imported clip: " + sample.clip_id});
        return;
      }
    }
    InputHasher hasher(content::AssetKind::ClipSet, set.id);
    hasher.add_text("character-import " + decimal(kCharacterImportRevision));
    hasher.add_text(set.text);
    for (const TablePlan& table : plan.tables) {
      hasher.add(table.bytes);
    }
    emit(context, result, content::AssetKind::ClipSet, id_of(set.id), hasher.finish(),
         [&](std::string& failure) {
           EncodeFailure encoded{};
           std::vector<std::byte> payload = encode_clip_set_asset(set.parse.set, encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("clip set", encoded);
           }
           return payload;
         });
    return;
  }
  case ImportJob::Kind::Mesh:
  case ImportJob::Kind::Skeleton:
  case ImportJob::Kind::Material:
  case ImportJob::Kind::Texture:
  case ImportJob::Kind::Morph:
  case ImportJob::Kind::Secondary:
    return;
  }
}

void run_import_job(const JobContext& context, const std::vector<ImportedCostume>& costumes,
                    const AnimationPlan& plan, bool rigs, const ImportJob& job, JobResult& result) {
  if (job.kind == ImportJob::Kind::Clip || job.kind == ImportJob::Kind::Curve ||
      job.kind == ImportJob::Kind::Rig || job.kind == ImportJob::Kind::Set) {
    run_animation_job(context, plan, job, result);
    return;
  }
  const ImportedCostume& costume = costumes[job.costume];
  const CharacterImport& imported = costume.import;
  const std::string mesh_id = "model." + costume.name + ".mesh";
  switch (job.kind) {
  case ImportJob::Kind::Mesh: {
    InputHasher hasher(content::AssetKind::Mesh, mesh_id);
    add_costume_items(hasher, costume);
    emit(context, result, content::AssetKind::Mesh, id_of(mesh_id), hasher.finish(),
         [&](std::string& failure) {
           EncodeFailure encoded{};
           std::vector<std::byte> payload = encode_mesh_asset(imported.mesh, encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("mesh", encoded);
           }
           return payload;
         });
    return;
  }
  case ImportJob::Kind::Morph: {
    const std::string id = mesh_id + ".shapes." + decimal(job.index);
    InputHasher hasher(content::AssetKind::MorphTargets, id);
    add_costume_items(hasher, costume);
    hasher.add_text("morph-set");
    emit(context, result, content::AssetKind::MorphTargets, id_of(id), hasher.finish(),
         [&](std::string& failure) {
           EncodeFailure encoded{};
           std::vector<std::byte> payload =
               encode_morph_targets(imported.morph_sets[job.index], encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("morph set", encoded);
           }
           return payload;
         });
    return;
  }
  case ImportJob::Kind::Skeleton: {
    const std::string id = mesh_id + ".skeleton";
    InputHasher hasher(content::AssetKind::Skeleton, id);
    add_costume_items(hasher, costume);
    SkeletonAssetData skeleton = imported.skeleton;
    if (rigs) {
      add_rig_items(hasher, costume);
      skeleton.control_points = costume.exported.control_points;
      const auto rig = plan.rig_of_costume.find(costume.name);
      if (rig != plan.rig_of_costume.end()) {
        skeleton.rig_id = rig->second;
        hasher.add_text("rig " + rig->second);
      }
      if (!costume.secondary.empty()) {
        skeleton.secondary_id = "model." + costume.name + ".secondary";
        hasher.add_text("secondary " + skeleton.secondary_id);
      }
    }
    emit(context, result, content::AssetKind::Skeleton, id_of(id), hasher.finish(),
         [&](std::string& failure) {
           EncodeFailure encoded{};
           std::vector<std::byte> payload = encode_skeleton_asset(skeleton, encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("skeleton", encoded);
           }
           return payload;
         });
    return;
  }
  case ImportJob::Kind::Material: {
    const std::string id = mesh_id + ".material." + decimal(job.index);
    InputHasher hasher(content::AssetKind::Material, id);
    add_costume_items(hasher, costume);
    hasher.add_text("material-mapping " + decimal(kMaterialMappingRevision));
    const content::Hash input_hash = hasher.finish();
    const content::AssetId material_id = id_of(id);
    const fs::path path = context.output / content::asset_relative_path(material_id);
    const fs::path unmapped_path = unmapped_fields_path(path);
    if (unchanged_file(path, material_id, content::AssetKind::Material, input_hash).has_value()) {
      if (const std::optional<std::vector<UnmappedField>> unmapped =
              cached_unmapped(unmapped_path)) {
        ++result.skipped_unchanged;
        for (const UnmappedField& field : *unmapped) {
          ++result.unmapped["material." + field.name];
        }
        return;
      }
    }
    const MaterialMapping mapped = map_material(imported.materials[job.index]);
    if (!mapped.ok()) {
      result.failed.push_back(
          {id, "material mapping: " + std::string(mapping_error_name(mapped.error)) + " " +
                   mapped.name});
      return;
    }
    const std::string text = render_unmapped_fields(mapped.unmapped);
    const std::string unmapped_error =
        write_file_atomically(unmapped_path, std::as_bytes(std::span(text)));
    if (!unmapped_error.empty()) {
      result.failed.push_back({id, "unmapped fields file: " + unmapped_error});
      return;
    }
    result.bytes_written += text.size();
    for (const UnmappedField& field : mapped.unmapped) {
      ++result.unmapped["material." + field.name];
    }
    write_asset(context, result, content::AssetKind::Material, material_id, input_hash,
                [&](std::string& failure) {
                  EncodeFailure encoded{};
                  std::vector<std::byte> payload = encode_material_asset(mapped.asset, encoded);
                  if (!encoded.ok()) {
                    failure = encode_failure_text("material", encoded);
                  }
                  return payload;
                });
    return;
  }
  case ImportJob::Kind::Secondary: {
    const std::string id = "model." + costume.name + ".secondary";
    InputHasher hasher(content::AssetKind::Secondary, id);
    add_costume_items(hasher, costume);
    add_rig_items(hasher, costume);
    hasher.add(costume.secondary);
    emit(context, result, content::AssetKind::Secondary, id_of(id), hasher.finish(),
         [&](std::string& failure) {
           EncodeFailure encoded{};
           std::vector<std::byte> payload =
               encode_secondary_asset(costume.secondary_import.data, encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("secondary", encoded);
           }
           return payload;
         });
    return;
  }
  case ImportJob::Kind::Clip:
  case ImportJob::Kind::Curve:
  case ImportJob::Kind::Rig:
  case ImportJob::Kind::Set:
    return;
  case ImportJob::Kind::Texture: {
    const ImportedTexture& texture = imported.textures[job.index];
    InputHasher hasher(content::AssetKind::Texture, texture.id);
    hasher.add_text("character-import " + decimal(kCharacterImportRevision));
    hasher.add_text("texture-conversion " + decimal(kTextureConversionRevision));
    hasher.add_text(role_text(texture.role));
    hasher.add(texture.png);
    emit(context, result, content::AssetKind::Texture, id_of(texture.id), hasher.finish(),
         [&](std::string& failure) {
           TextureAssetData data;
           const TextureImportFailure converted = import_texture(texture.png, texture.role, data);
           if (!converted.ok()) {
             failure = !converted.png.ok() ? "texture png: code " + decimal(converted.png.code) +
                                                 " " + std::string(converted.png.text)
                                           : std::string("texture extent invalid");
             return std::vector<std::byte>{};
           }
           EncodeFailure encoded{};
           std::vector<std::byte> payload = encode_texture_asset(data, encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("texture", encoded);
           }
           return payload;
         });
    return;
  }
  }
}

std::string draw_label(std::uint32_t draw) {
  return draw < 10U ? "draw_0" + decimal(draw) : "draw_" + decimal(draw);
}

std::string costume_note(const ImportedCostume& costume) {
  const CharacterImport& imported = costume.import;
  std::string note = "model." + costume.name + ".mesh: materials";
  for (std::size_t n = 0; n < imported.source_draws.size(); ++n) {
    note += " " + draw_label(imported.source_draws[n]) + "=" + decimal(n);
  }
  note += "; hidden draws left out:";
  if (imported.hidden_draws.empty()) {
    note += " none";
  }
  for (const std::uint32_t draw : imported.hidden_draws) {
    note += " " + draw_label(draw);
  }
  std::uint32_t tangent_draws = 0;
  for (const MeshGroupData& group : imported.mesh.groups) {
    for (std::size_t a = 0; a < group.layout.attribute_count; ++a) {
      tangent_draws +=
          group.layout.attributes.at(a).attribute == geometry::VertexAttribute::Tangent ? 1U : 0U;
    }
  }
  note += "; stored tangents on " + decimal(tangent_draws) + " draws; morph sets " +
          decimal(imported.morph_sets.size()) + "; track bindings " +
          decimal(imported.mesh.track_bindings.size()) + "; generator " +
          (imported.generator.empty() ? std::string("none") : imported.generator);
  return note;
}

// The output directory created and probed, and the old record removed, or
// the error.
ConvertResult prepare_output(const fs::path& output) {
  ConvertResult result;
  std::error_code ec;
  fs::create_directories(output, ec);
  if (ec || !fs::is_directory(output, ec)) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = output.generic_string() + (ec ? ": " + ec.message() : "");
    return result;
  }
  // A probe write, so an unwritable directory is one named failure rather
  // than one failed row per asset.
  const fs::path probe = output / "conversion_probe";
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
  const fs::path record_path = output / content::kConvertedCacheRecordFile;
  fs::remove(record_path, ec);
  if (ec) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = record_path.generic_string() + ": " + ec.message();
  }
  return result;
}

// Sums the jobs' results into the report, sorted.
void gather(std::vector<JobResult>& results, ConversionReport& report) {
  std::map<std::string, std::uint64_t> unmapped;
  for (const JobResult& job : results) {
    report.converted += job.converted;
    report.skipped_unchanged += job.skipped_unchanged;
    report.bytes_written += job.bytes_written;
    report.failed.insert(report.failed.end(), job.failed.begin(), job.failed.end());
    report.notes.insert(report.notes.end(), job.notes.begin(), job.notes.end());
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
}

// Writes the cache record last; an error leaves the report as it is.
void write_record(const fs::path& output, const content::InstallLocation& install,
                  ConvertResult& result, std::string transaction = {}) {
  const content::ConvertedCacheRecord record{content::kCookedFormatVersion, install.path.string(),
                                             install.graphics_containers, std::move(transaction)};
  const std::string record_text = content::encode_converted_cache_record(record);
  const std::string record_error = write_file_atomically(
      output / content::kConvertedCacheRecordFile, std::as_bytes(std::span(record_text)));
  if (!record_error.empty()) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = record_error;
  } else {
    result.report.bytes_written += record_text.size();
  }
}

// The cache record removed before any other step of an import, so a run
// that fails anywhere leaves none; an output directory that does not exist
// has none to remove.
ConvertResult invalidate_record(const fs::path& output) {
  ConvertResult result;
  std::error_code ec;
  const fs::path record_path = output / content::kConvertedCacheRecordFile;
  fs::remove(record_path, ec);
  if (ec) {
    result.error = ConvertError::OutputNotWritable;
    result.detail = record_path.generic_string() + ": " + ec.message();
  }
  return result;
}

// What a slice run's transaction names beside the files the import read:
// its set, its manifest text, the export root its files are named under
// and the locator's bytes.
struct SliceRecord {
  std::string set{};
  std::string manifest{};
  fs::path exports{};
  std::vector<std::byte> locator{};
};

std::string hex_of(const content::Hash& hash) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string text;
  for (const std::uint8_t byte : hash) {
    text += kDigits[byte >> 4U];
    text += kDigits[byte & 0x0FU];
  }
  return text;
}

// Every file of the run checked to exist, in order; the first missing
// one, or empty.
std::optional<fs::path> first_missing(const ImportInputs& inputs) {
  std::error_code ec;
  for (const ModelInputs& model : inputs.models) {
    for (const fs::path& path :
         {model.model, model.materials, model.bones, model.rig, model.sockets, model.secondary}) {
      if (!path.empty() && !fs::is_regular_file(path, ec)) {
        return path;
      }
    }
  }
  for (const TableInputs& table : inputs.tables) {
    if (!fs::is_regular_file(table.path, ec)) {
      return table.path;
    }
  }
  for (const CurveInputs& curve : inputs.curves) {
    if (!fs::is_regular_file(curve.path, ec)) {
      return curve.path;
    }
  }
  return std::nullopt;
}

// The tables read and their clip files checked, the curve files read and
// the authored descriptions planned; the run's error, or none.
ConvertResult plan_animation(const ImportInputs& inputs, AnimationPlan& plan) {
  ConvertResult result;
  std::error_code ec;
  for (const TableInputs& table : inputs.tables) {
    TablePlan read;
    read.inputs = table;
    FileBytes bytes = read_file(table.path);
    const ImportFailure parsed = bytes.error.empty()
                                     ? read_clip_table(bytes.bytes, read.table)
                                     : ImportFailure{ImportError::JsonInvalid, bytes.error};
    if (!parsed.ok()) {
      result.error = ConvertError::ClipTableInvalid;
      result.detail = table.path.generic_string() + ": " +
                      std::string(import_error_name(parsed.error)) + " " + parsed.where;
      return result;
    }
    read.bytes = std::move(bytes.bytes);
    for (const ExportedClip& clip : read.table.clips) {
      const fs::path file = table.path.parent_path() / clip.file;
      if (!fs::is_regular_file(file, ec)) {
        result.error = ConvertError::ExportsIncomplete;
        result.detail = file.generic_string() + (ec ? ": " + ec.message() : "");
        return result;
      }
    }
    plan.tables.push_back(std::move(read));
  }
  for (const CurveInputs& curve : inputs.curves) {
    CurvePlan read;
    read.inputs = curve;
    FileBytes bytes = read_file(curve.path);
    if (!bytes.error.empty()) {
      result.error = ConvertError::ExportsIncomplete;
      result.detail = curve.path.generic_string() + ": " + bytes.error;
      return result;
    }
    read.bytes = std::move(bytes.bytes);
    read.clip = import_curve_clip(read.bytes);
    if (!read.clip.failure.ok()) {
      read.failure = import_failure_text("curve import", read.clip.failure);
    }
    plan.curves.push_back(std::move(read));
  }
  if (inputs.rigs) {
    const std::string authored = plan_authored(inputs, plan);
    if (!authored.empty()) {
      result.error = ConvertError::ClipTableInvalid;
      result.detail = authored;
    }
  }
  return result;
}

// The costume's secondary rig read against its skeleton, with the
// skeleton's control points, and stamped with the hash of its bone names.
void import_costume_secondary(ImportedCostume& costume) {
  SkeletonAssetData skeleton = costume.import.skeleton;
  skeleton.control_points = costume.exported.control_points;
  costume.secondary_import =
      import_secondary(costume.secondary, upper_ascii(costume.name), skeleton);
  if (!costume.secondary_import.failure.ok()) {
    costume.failure = import_failure_text("secondary import", costume.secondary_import.failure);
    return;
  }
  EncodeFailure encoded{};
  const std::vector<std::byte> payload = encode_skeleton_asset(skeleton, encoded);
  animation::SkeletonAssetView view;
  if (!encoded.ok() || animation::decode_skeleton_asset(payload, view).error !=
                           animation::SkeletonAssetError::None) {
    costume.failure = encode_failure_text("secondary's skeleton", encoded);
    return;
  }
  costume.secondary_import.data.parameters.skeleton_names_hash = animation::bone_names_hash(view);
}

// One model's files read and imported, its rig too when the run reads
// rigs.
void import_model(const ModelInputs& inputs, bool rigs, ImportedCostume& costume) {
  costume.name = inputs.name;
  const auto read = [&](const fs::path& path, std::vector<std::byte>& out) {
    if (!costume.failure.empty() || path.empty()) {
      return;
    }
    FileBytes file = read_file(path);
    if (!file.error.empty()) {
      costume.failure = "export unreadable: " + path.generic_string() + ": " + file.error;
      return;
    }
    costume.opened.emplace_back(path, content::hash_bytes(file.bytes));
    out = std::move(file.bytes);
  };
  read(inputs.model, costume.model);
  read(inputs.materials, costume.materials);
  read(inputs.bones, costume.bones);
  if (rigs) {
    read(inputs.rig, costume.rig);
    read(inputs.sockets, costume.sockets);
    read(inputs.secondary, costume.secondary);
  }
  for (const std::string& path : exported_image_files(costume.materials)) {
    std::vector<std::byte> bytes;
    read(inputs.materials.parent_path() / path, bytes);
    costume.images.emplace_back(path, std::move(bytes));
  }
  if (!costume.failure.empty()) {
    return;
  }
  std::vector<ExportedImageFile> images;
  images.reserve(costume.images.size());
  for (const auto& [path, bytes] : costume.images) {
    images.push_back({path, bytes});
  }
  costume.import =
      import_character(costume.name, {costume.model, costume.materials, costume.bones, images});
  if (!costume.import.failure.ok()) {
    costume.failure = import_failure_text("import", costume.import.failure);
    return;
  }
  if (rigs) {
    std::vector<std::string> bones;
    bones.reserve(costume.import.skeleton.bones.size());
    for (const BoneData& bone : costume.import.skeleton.bones) {
      bones.push_back(bone.name);
    }
    costume.exported = import_rig(costume.rig, costume.sockets, bones);
    if (!costume.exported.failure.ok()) {
      costume.failure = import_failure_text("rig import", costume.exported.failure);
      return;
    }
    if (!costume.secondary.empty()) {
      import_costume_secondary(costume);
    }
  }
}

// The curve clips bound to their models (curve_clip.hpp), and every track
// binding of a model a curve of the run plays; a model with an unplayed
// binding fails. Runs after the models import.
void bind_curves(const ImportInputs& inputs, AnimationPlan& plan,
                 std::vector<ImportedCostume>& costumes) {
  std::map<std::string, std::vector<std::string>> played;
  for (CurvePlan& curve : plan.curves) {
    const auto model =
        std::find_if(costumes.begin(), costumes.end(),
                     [&](const ImportedCostume& c) { return c.name == curve.inputs.model; });
    if (!curve.failure.empty()) {
      continue;
    }
    if (model == costumes.end() || !model->failure.empty()) {
      curve.failure = "its model " + curve.inputs.model + " did not import";
      continue;
    }
    if (const ImportFailure bound =
            bind_curve_clip(curve.clip, model->import.mesh, model->import.morph_sets);
        !bound.ok()) {
      curve.failure = import_failure_text("curve binding", bound);
      continue;
    }
    for (const CurveTrack& track : curve.clip.tracks) {
      played[model->name].push_back(track.name);
    }
  }
  if (inputs.curves.empty()) {
    return;
  }
  for (ImportedCostume& costume : costumes) {
    if (!costume.failure.empty()) {
      continue;
    }
    const std::vector<std::string>& names = played[costume.name];
    for (const MeshTrackBindingData& binding : costume.import.mesh.track_bindings) {
      if (std::find(names.begin(), names.end(), binding.track) == names.end()) {
        costume.failure = "track binding " + binding.track + " is played by no curve clip";
        break;
      }
    }
  }
}

// The slice transaction: the set and the BLAKE3 (hex) over the manifest
// text, the locator's bytes and, sorted by path below the export root, each
// file the import read, its path and its bytes' hash.
using OpenedFiles = std::vector<std::pair<std::string, content::Hash>>;

// The transaction of a slice run: its set, manifest and locator, then
// every file the run read, sorted by its path below the export root.
std::string slice_transaction(const SliceRecord& record, OpenedFiles opened) {
  std::sort(opened.begin(), opened.end());
  opened.erase(std::unique(opened.begin(), opened.end()), opened.end());
  InputHasher hasher(content::AssetKind::Rig, "import.slice." + record.set);
  hasher.add_text(record.manifest);
  hasher.add(record.locator);
  for (const auto& [path, hash] : opened) {
    hasher.add_text(path);
    hasher.add(std::as_bytes(std::span(hash)));
  }
  return "import-slice " + record.set + " " + hex_of(hasher.finish());
}

OpenedFiles opened_files(const SliceRecord& record, const std::vector<ImportedCostume>& costumes,
                         const AnimationPlan& plan, const std::vector<JobResult>& results) {
  OpenedFiles opened;
  const auto add = [&](const fs::path& path, const content::Hash& hash) {
    opened.emplace_back(path.lexically_relative(record.exports).generic_string(), hash);
  };
  for (const ImportedCostume& costume : costumes) {
    for (const auto& [path, hash] : costume.opened) {
      add(path, hash);
    }
  }
  for (const TablePlan& table : plan.tables) {
    add(table.inputs.path, content::hash_bytes(table.bytes));
  }
  for (const CurvePlan& curve : plan.curves) {
    add(curve.inputs.path, content::hash_bytes(curve.bytes));
  }
  for (const JobResult& job : results) {
    for (const auto& [path, hash] : job.opened) {
      add(path, hash);
    }
  }
  return opened;
}

// `opened_out`, for a slice run whose record waits for a second part:
// the files read are given there and no record is written.
ConvertResult run_import(const ImportInputs& inputs, const ImportOptions& options,
                         const content::InstallLocation& install, const SliceRecord* record,
                         OpenedFiles* opened_out = nullptr) {
  const auto started = std::chrono::steady_clock::now();
  ConvertResult result = invalidate_record(options.output);
  if (!result.ok()) {
    return result;
  }
  std::error_code ec;
  if (!fs::is_directory(install.path, ec)) {
    result.error = ConvertError::InstallNotLocated;
    result.detail = install.path.generic_string() + (ec ? ": " + ec.message() : "");
    return result;
  }
  // Every input exists before anything is written.
  if (const std::optional<fs::path> missing = first_missing(inputs)) {
    result.error = ConvertError::ExportsIncomplete;
    result.detail = missing->generic_string();
    return result;
  }
  AnimationPlan plan;
  if (ConvertResult planned = plan_animation(inputs, plan); !planned.ok()) {
    return planned;
  }
  result = prepare_output(options.output);
  if (!result.ok()) {
    return result;
  }
  const std::uint32_t threads = worker_count(options.threads);
  ConversionReport& report = result.report;

  std::vector<ImportedCostume> costumes(inputs.models.size());
  run_parallel(inputs.models.size(), threads, [&](std::size_t c) {
    try {
      import_model(inputs.models[c], inputs.rigs, costumes[c]);
    } catch (const std::exception& error) {
      costumes[c].failure = std::string("import: ") + error.what();
    }
  });
  cook_rigs(plan, costumes);
  bind_curves(inputs, plan, costumes);
  for (TablePlan& table : plan.tables) {
    if (!table.inputs.mask_model.empty()) {
      table.upper_error = upper_mask(plan, costumes, table.inputs.mask_model, table.upper);
    }
  }
  std::vector<ImportJob> jobs;
  for (std::size_t c = 0; c < costumes.size(); ++c) {
    const ImportedCostume& costume = costumes[c];
    if (!costume.failure.empty()) {
      report.failed.push_back({"model." + costume.name + ".mesh", costume.failure});
      continue;
    }
    report.notes.push_back(costume_note(costume));
    jobs.push_back({ImportJob::Kind::Mesh, c, 0});
    jobs.push_back({ImportJob::Kind::Skeleton, c, 0});
    for (std::size_t m = 0; m < costume.import.materials.size(); ++m) {
      jobs.push_back({ImportJob::Kind::Material, c, m});
    }
    for (std::size_t t = 0; t < costume.import.textures.size(); ++t) {
      jobs.push_back({ImportJob::Kind::Texture, c, t});
    }
    for (std::size_t s = 0; s < costume.import.morph_sets.size(); ++s) {
      jobs.push_back({ImportJob::Kind::Morph, c, s});
    }
    if (!costume.secondary.empty()) {
      jobs.push_back({ImportJob::Kind::Secondary, c, 0});
    }
  }
  for (std::size_t t = 0; t < plan.tables.size(); ++t) {
    for (std::size_t c = 0; c < plan.tables[t].table.clips.size(); ++c) {
      jobs.push_back({ImportJob::Kind::Clip, t, c});
    }
  }
  for (std::size_t c = 0; c < plan.curves.size(); ++c) {
    jobs.push_back({ImportJob::Kind::Curve, 0, c});
  }
  for (std::size_t r = 0; r < plan.rigs.size(); ++r) {
    jobs.push_back({ImportJob::Kind::Rig, 0, r});
  }
  for (std::size_t t = 0; t < plan.sets.size(); ++t) {
    jobs.push_back({ImportJob::Kind::Set, 0, t});
  }
  report.notes.insert(report.notes.end(), plan.notes.begin(), plan.notes.end());
  const JobContext context{options.output, {}};
  std::vector<JobResult> results(jobs.size());
  run_parallel(jobs.size(), threads, [&](std::size_t j) {
    try {
      run_import_job(context, costumes, plan, inputs.rigs, jobs[j], results[j]);
    } catch (const std::exception& error) {
      results[j] = JobResult{};
      results[j].failed.push_back(
          {"import job " + decimal(j), std::string("job: ") + error.what()});
    }
  });
  gather(results, report);
  // A partial import leaves no record; a complete one names its
  // transaction.
  if (report.failed.empty() && opened_out != nullptr && record != nullptr) {
    *opened_out = opened_files(*record, costumes, plan, results);
  } else if (report.failed.empty()) {
    write_record(options.output, install, result,
                 record == nullptr
                     ? std::string("import-characters")
                     : slice_transaction(*record, opened_files(*record, costumes, plan, results)));
  }
  report.seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  return result;
}

// ---- stages ---------------------------------------------------------------

// A stage set's inputs as the preflight read them: the export directory
// (the materials file's), each artifact of the generation by its path
// below the export root with its size, the materials, and each package
// read whole.
struct StagePlan {
  fs::path exports{};
  fs::path directory{};
  std::map<std::string, std::uint64_t, std::less<>> artifacts{};
  std::vector<std::byte> materials_bytes{};
  content::Hash materials_hash{};
  StageMaterials materials{};
  std::vector<std::string> meshes{};
  // Each texture in each role it is cooked in (stage_import.hpp, 2a).
  std::vector<std::pair<std::string, StageTextureRole>> textures{};
  std::vector<std::string> cubes{};
  std::vector<std::string> packages{};
  std::vector<StagePackageRead> reads{};
  std::vector<std::pair<content::Hash, content::Hash>> package_hashes{};
  // Each hit container once, sorted, and its collision id; the ids of the
  // containers whose shapes all lie outside the queried sets.
  std::map<std::string, std::string, std::less<>> hits{};
  std::set<std::string, std::less<>> unqueried{};
  // Each mesh's track bindings over every package (stage_import.hpp, 5a),
  // each clip they name, and each package mesh's volumes (5b).
  std::map<std::string, std::vector<StageTrackBinding>, std::less<>> bindings{};
  std::map<std::string, StageClipData, std::less<>> clips{};
  std::vector<std::string> clip_ids{};
  std::map<std::string, StageMeshVolumes, std::less<>> volumes{};
  // Each gimmick motion once, by skeleton id (stage_import.hpp, 5e and 7).
  std::map<std::string, StageGimmickMotion, std::less<>> gimmick_motion{};
  std::vector<std::string> gimmick_motion_ids{};
  // Each resident collision once, by id, with its source; each phit
  // definition no package names (stage_import.hpp, 5g).
  std::map<std::string, StageResidentHit, std::less<>> resident_hits{};
  std::set<std::string, std::less<>> unconverted_hits{};
};

std::string relative_to(const fs::path& path, const fs::path& root) {
  return path.lexically_relative(root).generic_string();
}

// The file's bytes, refused when its size differs from the generation's.
FileBytes read_artifact(const StagePlan& plan, const fs::path& path) {
  FileBytes file = read_file(path);
  if (!file.error.empty()) {
    return file;
  }
  const auto found = plan.artifacts.find(relative_to(path, plan.exports));
  if (found == plan.artifacts.end()) {
    file.error = "not an artifact of the generation";
  } else if (found->second != file.bytes.size()) {
    file.error =
        "size " + decimal(file.bytes.size()) + ", the generation's " + decimal(found->second);
  }
  return file;
}

void note_opened(const StagePlan& plan, JobResult& result, const fs::path& path,
                 std::span<const std::byte> bytes) {
  result.opened.emplace_back(path, content::hash_bytes(bytes));
  (void)plan;
}

// The preflight of a stage set: the generation's artifacts and packages
// against the manifest, every artifact present, the materials and every
// package read. A failure is the run's error; nothing has been written.
ConvertResult plan_stages(const SliceManifest& manifest, const ImportOptions& options,
                          std::uint32_t threads, StagePlan& plan) {
  ConvertResult result;
  const auto refuse = [&](ConvertError error, std::string detail) {
    result.error = error;
    result.detail = std::move(detail);
    return result;
  };
  plan.exports = options.exports;
  const fs::path generation_path = options.exports / manifest.generation;
  const FileBytes generation = read_file(generation_path);
  if (!generation.error.empty()) {
    return refuse(ConvertError::ExportsIncomplete,
                  generation_path.generic_string() + ": " + generation.error);
  }
  std::set<std::string> published;
  {
    const parsers::JsonDocument document(generation.bytes);
    const parsers::JsonValue artifacts = document.root().member("artifacts");
    if (!document.ok() || !artifacts.is_array()) {
      return refuse(ConvertError::ManifestRefused,
                    generation_path.generic_string() + ": LocatorInvalid artifacts");
    }
    for (std::size_t a = 0; a < artifacts.array_size(); ++a) {
      const parsers::JsonValue artifact = artifacts.element(a);
      const std::optional<std::string_view> path = artifact.member("path").as_string();
      const std::optional<std::uint64_t> bytes = artifact.member("bytes").as_uint();
      const std::optional<std::string_view> kind = artifact.member("kind").as_string();
      if (!path || !bytes || !kind) {
        return refuse(ConvertError::ManifestRefused, generation_path.generic_string() +
                                                         ": LocatorInvalid artifacts." +
                                                         decimal(a));
      }
      plan.artifacts.emplace(std::string(*path), *bytes);
      const fs::path file(*path);
      if (*kind == "stage_sidecar") {
        published.insert(file.parent_path().filename().string());
      } else if (*kind == "mesh") {
        plan.meshes.push_back(file.stem().string());
      } else if (*kind == "cube_record") {
        plan.cubes.push_back(file.parent_path().filename().string());
      }
    }
  }
  std::sort(plan.meshes.begin(), plan.meshes.end());
  std::sort(plan.cubes.begin(), plan.cubes.end());
  for (const std::string& package : manifest.packages) {
    if (!published.contains(package)) {
      return refuse(ConvertError::ManifestRefused,
                    generation_path.generic_string() + ": LocatorMissing " + package);
    }
  }
  for (const std::string& package : published) {
    if (!manifest.subset && std::find(manifest.packages.begin(), manifest.packages.end(),
                                      package) == manifest.packages.end()) {
      return refuse(ConvertError::ManifestRefused,
                    generation_path.generic_string() + ": LocatorUnknown " + package);
    }
  }
  plan.packages = manifest.packages;
  // Every artifact present before anything is written.
  std::error_code ec;
  for (const auto& [path, bytes] : plan.artifacts) {
    if (!fs::is_regular_file(options.exports / path, ec)) {
      return refuse(ConvertError::ExportsIncomplete, (options.exports / path).generic_string());
    }
  }
  const fs::path materials_path = options.exports / manifest.stage_materials;
  plan.directory = materials_path.parent_path();
  FileBytes materials = read_artifact(plan, materials_path);
  if (!materials.error.empty()) {
    return refuse(ConvertError::ExportsIncomplete,
                  materials_path.generic_string() + ": " + materials.error);
  }
  if (const StageImportFailure read = read_stage_materials(materials.bytes, plan.materials);
      !read.ok()) {
    return refuse(ConvertError::ManifestRefused,
                  materials_path.generic_string() + ": " +
                      std::string(stage_import_error_name(read.error)) + " " + read.where);
  }
  plan.materials_hash = content::hash_bytes(materials.bytes);
  plan.materials_bytes = std::move(materials.bytes);
  // Each texture in every role the records name it in; a texture no
  // record names is a colour.
  for (const auto& [id, file] : plan.materials.textures) {
    const auto roles = plan.materials.roles.find(id);
    if (roles == plan.materials.roles.end()) {
      plan.textures.emplace_back(id, StageTextureRole::Color);
      continue;
    }
    for (const StageTextureRole role : roles->second) {
      plan.textures.emplace_back(id, role);
    }
  }
  plan.reads.resize(plan.packages.size());
  plan.package_hashes.resize(plan.packages.size());
  std::vector<std::string> errors(plan.packages.size());
  run_parallel(plan.packages.size(), threads, [&](std::size_t k) {
    const fs::path sidecar = plan.directory / plan.packages[k] / "stage.json";
    const fs::path instances = plan.directory / plan.packages[k] / "instances.glb";
    const FileBytes a = read_artifact(plan, sidecar);
    const FileBytes b = read_artifact(plan, instances);
    if (!a.error.empty() || !b.error.empty()) {
      errors[k] = !a.error.empty() ? sidecar.generic_string() + ": " + a.error
                                   : instances.generic_string() + ": " + b.error;
      return;
    }
    plan.reads[k] = read_stage_package({a.bytes, b.bytes}, plan.materials);
    plan.package_hashes[k] = {content::hash_bytes(a.bytes), content::hash_bytes(b.bytes)};
  });
  for (std::size_t k = 0; k < plan.packages.size(); ++k) {
    if (!errors[k].empty()) {
      return refuse(ConvertError::ExportsIncomplete, errors[k]);
    }
    const StagePackageRead& read = plan.reads[k];
    if (!read.failure.ok()) {
      continue; // The package job fails by name.
    }
    for (std::size_t c = 0; c < read.package.collisions.size(); ++c) {
      plan.hits.emplace(read.hit_containers[c], read.package.collisions[c]);
    }
    for (std::size_t r = 0; r < read.package.resident_collisions.size(); ++r) {
      const StageResidentHit& hit = read.resident_hits[r];
      const auto [at, added] = plan.resident_hits.emplace(read.package.resident_collisions[r], hit);
      if (!added && (at->second.container != hit.container || at->second.record != hit.record ||
                     at->second.simple != hit.simple)) {
        return refuse(ConvertError::ExportsIncomplete,
                      plan.packages[k] + " reads the collision " + at->first + " otherwise");
      }
    }
    plan.unconverted_hits.insert(read.unconverted_hits.begin(), read.unconverted_hits.end());
    for (std::size_t g = 0; g < read.package.gimmicks.size(); ++g) {
      const StageGimmickData& gimmick = read.package.gimmicks[g];
      const StageGimmickMotion& motion = read.gimmick_motion[g];
      if (motion.skeleton.empty()) {
        continue;
      }
      const auto [at, added] = plan.gimmick_motion.emplace(motion.skeleton, motion);
      const auto same = [](const StageGimmickClip& a, const StageGimmickClip& b) {
        return a.id == b.id && a.file == b.file && a.frames == b.frames && a.rate == b.rate;
      };
      if (!added && (at->second.joints != motion.joints ||
                     !std::equal(at->second.clips.begin(), at->second.clips.end(),
                                 motion.clips.begin(), motion.clips.end(), same))) {
        return refuse(ConvertError::ExportsIncomplete,
                      plan.packages[k] + " holds the motion of " + gimmick.name + " otherwise");
      }
    }
  }
  for (const auto& [id, motion] : plan.gimmick_motion) {
    plan.gimmick_motion_ids.push_back(id);
  }
  // Every package's bindings of a mesh are the same; a clip is the same in
  // every package that names it (stage_import.hpp, 5a).
  {
    std::map<std::string, std::string, std::less<>> first;
    for (std::size_t k = 0; k < plan.packages.size(); ++k) {
      const StagePackageRead& read = plan.reads[k];
      if (!read.failure.ok()) {
        continue;
      }
      std::map<std::string, std::vector<StageTrackBinding>, std::less<>> mine;
      for (const StageTrackBinding& binding : read.bindings) {
        mine[binding.mesh].push_back(binding);
      }
      for (auto& [mesh, list] : mine) {
        std::sort(list.begin(), list.end(),
                  [](const StageTrackBinding& a, const StageTrackBinding& b) {
                    return std::tie(a.draw, a.track) < std::tie(b.draw, b.track);
                  });
        const auto [at, added] = plan.bindings.emplace(mesh, list);
        const auto same = [](const StageTrackBinding& a, const StageTrackBinding& b) {
          return a.draw == b.draw && a.track == b.track && a.parameter == b.parameter;
        };
        if (!added &&
            !std::equal(at->second.begin(), at->second.end(), list.begin(), list.end(), same)) {
          return refuse(ConvertError::ExportsIncomplete,
                        plan.packages[k] + " binds the material tracks of " + mesh +
                            " otherwise than " + first[mesh]);
        }
        first.emplace(mesh, plan.packages[k]);
      }
      for (const auto& [id, clip] : read.clips) {
        const auto [at, added] = plan.clips.emplace(id, clip);
        if (!added) {
          for (const auto& [name, keys] : clip.tracks) {
            const auto [track, inserted] = at->second.tracks.emplace(name, keys);
            if ((!inserted && track->second != keys) || at->second.rate != clip.rate ||
                at->second.end != clip.end) {
              return refuse(ConvertError::ExportsIncomplete,
                            plan.packages[k] + " holds the clip " + id + " otherwise");
            }
          }
        }
      }
    }
    for (const auto& [id, clip] : plan.clips) {
      plan.clip_ids.push_back(id);
    }
  }
  // Each package mesh's volumes, from its sidecar (stage_import.hpp, 5b).
  {
    std::set<std::string, std::less<>> drawn;
    for (const StagePackageRead& read : plan.reads) {
      drawn.insert(read.package.meshes.begin(), read.package.meshes.end());
    }
    const std::vector<std::string> ids(drawn.begin(), drawn.end());
    std::vector<StageMeshVolumes> volumes(ids.size());
    std::vector<std::string> volume_errors(ids.size());
    run_parallel(ids.size(), threads, [&](std::size_t m) {
      const fs::path path = plan.directory / "meshes" / (ids[m] + ".json");
      const FileBytes sidecar = read_artifact(plan, path);
      if (!sidecar.error.empty()) {
        volume_errors[m] = path.generic_string() + ": " + sidecar.error;
        return;
      }
      const StageImportFailure read = read_stage_volumes(sidecar.bytes, volumes[m]);
      if (!read.ok()) {
        volume_errors[m] =
            ids[m] + ": " + std::string(stage_import_error_name(read.error)) + " " + read.where;
      }
    });
    for (std::size_t m = 0; m < ids.size(); ++m) {
      if (!volume_errors[m].empty()) {
        return refuse(ConvertError::ExportsIncomplete, volume_errors[m]);
      }
      if (!volumes[m].volumes.empty()) {
        plan.volumes.emplace(ids[m], std::move(volumes[m]));
      }
    }
  }
  // A subset cooks what its packages draw, preload and collide with: their
  // meshes, those meshes' materials' textures and cubes, and the areas'
  // cubes.
  if (manifest.subset) {
    std::set<std::string, std::less<>> meshes;
    std::set<std::string, std::less<>> cubes;
    for (const StagePackageRead& read : plan.reads) {
      meshes.insert(read.package.meshes.begin(), read.package.meshes.end());
      meshes.insert(read.package.preloads.begin(), read.package.preloads.end());
      for (const StageCaptureData& capture : read.package.captures) {
        if (!capture.cube.empty()) {
          cubes.insert(capture.cube);
        }
      }
    }
    std::set<std::string, std::less<>> textures;
    for (const std::string& mesh : meshes) {
      const FileBytes sidecar = read_artifact(plan, plan.directory / "meshes" / (mesh + ".json"));
      const parsers::JsonDocument document(sidecar.bytes);
      const parsers::JsonValue primitives = document.root().member("primitives");
      for (std::size_t p = 0; p < primitives.array_size(); ++p) {
        const std::optional<std::string_view> id =
            primitives.element(p).member("material").as_string();
        const auto record = id ? plan.materials.records.find(*id) : plan.materials.records.end();
        if (record == plan.materials.records.end()) {
          continue; // The mesh job fails by name.
        }
        for (const std::string* texture :
             {&record->second.base_color, &record->second.base_color_1, &record->second.normal,
              &record->second.occlusion_reflectance}) {
          if (!texture->empty()) {
            textures.insert(*texture);
          }
        }
        if (!record->second.environment.empty()) {
          cubes.insert(record->second.environment);
        }
      }
    }
    plan.meshes.assign(meshes.begin(), meshes.end());
    plan.cubes.assign(cubes.begin(), cubes.end());
    std::erase_if(plan.textures, [&](const std::pair<std::string, StageTextureRole>& t) {
      return !textures.contains(t.first);
    });
  }
  // A hit container whose every shape lies outside the queried sets is no
  // collision the game queries: no asset, and no package names it.
  const std::vector<std::pair<std::string, std::string>> hits(plan.hits.begin(), plan.hits.end());
  std::vector<std::uint8_t> unqueried(hits.size(), 0);
  run_parallel(hits.size(), threads, [&](std::size_t h) {
    const FileBytes file = read_file(options.install / hits[h].first);
    CprContainer container;
    if (!file.error.empty() || parse_cpr(file.bytes, container) != CprError::None) {
      return; // The collision job fails by name.
    }
    HitRecord chit;
    HitRecord ehit;
    if (!read_hit_container(container, chit, ehit).ok()) {
      return;
    }
    CollisionAssetData data;
    SkippedShapes skipped;
    if (build_collision(chit, ehit, data, skipped) == CollisionBuildError::NoQueriedShape) {
      unqueried[h] = 1;
    }
  });
  for (std::size_t h = 0; h < hits.size(); ++h) {
    if (unqueried[h] != 0U) {
      plan.unqueried.insert(hits[h].second);
      plan.hits.erase(hits[h].first);
    }
  }
  for (StagePackageRead& read : plan.reads) {
    std::vector<std::string> kept;
    for (const std::string& id : read.package.collisions) {
      if (!plan.unqueried.contains(id)) {
        kept.push_back(id);
      }
    }
    read.package.collisions = std::move(kept);
  }
  return result;
}

struct StageJob {
  enum class Kind : std::uint8_t {
    Mesh,
    Texture,
    Cube,
    Package,
    Collision,
    Resident,
    Clip,
    Motion
  };
  Kind kind{Kind::Mesh};
  std::size_t index{};
};

void run_stage_mesh(const JobContext& context, const StagePlan& plan, const std::string& id,
                    JobResult& result) {
  const fs::path glb_path = plan.directory / "meshes" / (id + ".glb");
  const fs::path json_path = plan.directory / "meshes" / (id + ".json");
  const FileBytes glb = read_artifact(plan, glb_path);
  const FileBytes json = read_artifact(plan, json_path);
  if (!glb.error.empty() || !json.error.empty()) {
    result.failed.push_back({id, !glb.error.empty()
                                     ? glb_path.generic_string() + ": " + glb.error
                                     : json_path.generic_string() + ": " + json.error});
    return;
  }
  note_opened(plan, result, glb_path, glb.bytes);
  note_opened(plan, result, json_path, json.bytes);
  const content::AssetIdResult mesh_id = content::make_asset_id(id);
  if (!mesh_id.ok()) {
    result.failed.push_back({id, "mesh id: " + std::string(name_of(mesh_id.error))});
    return;
  }
  StageMeshImport imported;
  if (const StageImportFailure f =
          import_stage_mesh({glb.bytes, json.bytes, plan.materials}, imported);
      !f.ok()) {
    result.failed.push_back(
        {id, "stage mesh: " + std::string(stage_import_error_name(f.error)) + " " + f.where});
    return;
  }
  result.unmapped["stage_mesh.carried_normal_primitives"] += imported.carried_normal_primitives;
  result.unmapped["stage_mesh.corners_welded"] +=
      imported.welded_from - imported.mesh.groups[0].vertex_count;
  // The mesh's material track bindings (stage_import.hpp, 5a).
  std::string binding_text;
  if (const auto bound = plan.bindings.find(id); bound != plan.bindings.end()) {
    for (const StageTrackBinding& binding : bound->second) {
      if (binding.draw >= imported.mesh.draws.size()) {
        result.failed.push_back({id, "stage mesh: a track binding names draw " +
                                         decimal(binding.draw) + ", past the mesh's draws"});
        return;
      }
      imported.mesh.track_bindings.push_back({binding.track, binding.parameter, binding.draw});
      binding_text += decimal(binding.draw) + " " + binding.track + " " + binding.parameter + "\n";
    }
    result.unmapped["stage_mesh.track_bindings"] += bound->second.size();
  }
  const auto add_mesh_items = [&](InputHasher& hasher) {
    hasher.add_text("stage-import " + decimal(kStageImportRevision));
    hasher.add(glb.bytes);
    hasher.add(json.bytes);
    hasher.add_text(binding_text);
  };
  InputHasher mesh_hasher(content::AssetKind::Mesh, id);
  add_mesh_items(mesh_hasher);
  emit(context, result, content::AssetKind::Mesh, mesh_id.id, mesh_hasher.finish(),
       [&](std::string& failure) {
         EncodeFailure encoded{};
         std::vector<std::byte> payload = encode_mesh_asset(imported.mesh, encoded);
         if (!encoded.ok()) {
           failure = encode_failure_text("mesh", encoded);
         }
         return payload;
       });
  for (std::size_t k = 0; k < imported.materials.size(); ++k) {
    const std::string material_id_text = id + ".material." + decimal(k);
    const auto record = plan.materials.records.find(imported.materials[k]);
    if (record == plan.materials.records.end()) {
      result.failed.push_back({material_id_text, "stage material " + imported.materials[k] +
                                                     " is not in the materials file"});
      continue;
    }
    InputHasher hasher(content::AssetKind::Material, material_id_text);
    add_mesh_items(hasher);
    hasher.add_text("material-mapping " + decimal(kMaterialMappingRevision));
    hasher.add_text(imported.materials[k]);
    hasher.add(std::as_bytes(std::span(plan.materials_hash)));
    const content::Hash input_hash = hasher.finish();
    const content::AssetId material_id = id_of(material_id_text);
    const fs::path path = context.output / content::asset_relative_path(material_id);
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
    const StageMaterialMapping mapped =
        map_stage_material(record->second, plan.materials, imported.material_tangents[k]);
    if (!mapped.failure.ok()) {
      result.failed.push_back(
          {material_id_text, "stage material " + imported.materials[k] + ": " +
                                 std::string(stage_import_error_name(mapped.failure.error)) + " " +
                                 mapped.failure.where});
      continue;
    }
    if (!mapped.mapping.ok()) {
      result.failed.push_back(
          {material_id_text,
           "material mapping: " + std::string(mapping_error_name(mapped.mapping.error)) + " " +
               mapped.mapping.name});
      continue;
    }
    std::vector<UnmappedField> unmapped = mapped.mapping.unmapped;
    unmapped.push_back({"stage_material", imported.materials[k]});
    const std::string text = render_unmapped_fields(unmapped);
    const std::string unmapped_error =
        write_file_atomically(unmapped_path, std::as_bytes(std::span(text)));
    if (!unmapped_error.empty()) {
      result.failed.push_back({material_id_text, "unmapped fields file: " + unmapped_error});
      continue;
    }
    result.bytes_written += text.size();
    for (const UnmappedField& field : unmapped) {
      ++result.unmapped["material." + field.name];
    }
    write_asset(context, result, content::AssetKind::Material, material_id, input_hash,
                [&](std::string& failure) {
                  EncodeFailure encoded{};
                  std::vector<std::byte> payload =
                      encode_material_asset(mapped.mapping.asset, encoded);
                  if (!encoded.ok()) {
                    failure = encode_failure_text("material", encoded);
                  }
                  return payload;
                });
  }
}

void run_stage_texture(const JobContext& context, const StagePlan& plan,
                       const std::pair<std::string, StageTextureRole>& entry, JobResult& result) {
  const std::string id = stage_texture_id(plan.materials, entry.first, entry.second);
  constexpr std::array<TextureRole, 3> kRoles{TextureRole::Color, TextureRole::Normal,
                                              TextureRole::Packed};
  const TextureRole role = kRoles.at(static_cast<std::size_t>(entry.second));
  if (!plan.materials.roles.contains(entry.first)) {
    ++result.unmapped["stage_texture.named_by_no_material"];
  }
  if (id != entry.first) {
    ++result.unmapped["stage_texture.second_role"];
  }
  const std::string& file = plan.materials.textures.find(entry.first)->second;
  const bool hdr = file.ends_with(".dds");
  const fs::path path = plan.directory / file;
  const FileBytes png = read_artifact(plan, path);
  if (!png.error.empty()) {
    result.failed.push_back({id, path.generic_string() + ": " + png.error});
    return;
  }
  note_opened(plan, result, path, png.bytes);
  const content::AssetIdResult texture_id = content::make_asset_id(id);
  if (!texture_id.ok()) {
    result.failed.push_back({id, "texture id: " + std::string(name_of(texture_id.error))});
    return;
  }
  InputHasher hasher(content::AssetKind::Texture, id);
  hasher.add_text("stage-import " + decimal(kStageImportRevision));
  hasher.add_text("texture-conversion " + decimal(kTextureConversionRevision));
  hasher.add_text(hdr ? std::string_view("hdr") : role_text(role));
  hasher.add(png.bytes);
  emit(context, result, content::AssetKind::Texture, texture_id.id, hasher.finish(),
       [&](std::string& failure) {
         TextureAssetData data;
         if (hdr) {
           if (role != TextureRole::Color) {
             failure = "an HDR texture named in a role other than colour";
             return std::vector<std::byte>{};
           }
           const StageImportFailure imported = import_stage_hdr_texture(png.bytes, data);
           if (!imported.ok()) {
             failure =
                 "stage hdr texture: " + std::string(stage_import_error_name(imported.error)) +
                 " " + imported.where;
             return std::vector<std::byte>{};
           }
           EncodeFailure encoded{};
           std::vector<std::byte> payload = encode_texture_asset(data, encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("texture", encoded);
           }
           return payload;
         }
         // Contract 2d: the stage's colour texels are linear as stored.
         const TextureRole decode = role == TextureRole::Color ? TextureRole::Packed : role;
         const TextureImportFailure converted = import_texture(png.bytes, decode, data);
         if (!converted.ok()) {
           failure = !converted.png.ok() ? "texture png: code " + decimal(converted.png.code) +
                                               " " + std::string(converted.png.text)
                                         : std::string("texture extent invalid");
           return std::vector<std::byte>{};
         }
         EncodeFailure encoded{};
         std::vector<std::byte> payload = encode_texture_asset(data, encoded);
         if (!encoded.ok()) {
           failure = encode_failure_text("texture", encoded);
         }
         return payload;
       });
}

void run_stage_cube(const JobContext& context, const StagePlan& plan, const std::string& id,
                    JobResult& result) {
  const fs::path directory = plan.directory / "cubes" / id;
  const FileBytes record = read_artifact(plan, directory / "cube.json");
  if (!record.error.empty()) {
    result.failed.push_back({id, (directory / "cube.json").generic_string() + ": " + record.error});
    return;
  }
  note_opened(plan, result, directory / "cube.json", record.bytes);
  const parsers::JsonDocument document(record.bytes);
  const std::optional<std::uint64_t> edge = document.root().member("edge").as_uint();
  if (!document.ok() || !edge || *edge > rendering::kMaxTextureExtent) {
    result.failed.push_back({id, "cube.json: edge"});
    return;
  }
  constexpr std::array<std::string_view, 6> kFaces{"posx", "negx", "posy", "negy", "posz", "negz"};
  std::array<FileBytes, 6> faces{};
  InputHasher hasher(content::AssetKind::Texture, id);
  hasher.add_text("stage-import " + decimal(kStageImportRevision));
  hasher.add(record.bytes);
  for (std::size_t f = 0; f < kFaces.size(); ++f) {
    const fs::path path = directory / (std::string(kFaces.at(f)) + ".bin");
    faces.at(f) = read_artifact(plan, path);
    if (!faces.at(f).error.empty()) {
      result.failed.push_back({id, path.generic_string() + ": " + faces.at(f).error});
      return;
    }
    note_opened(plan, result, path, faces.at(f).bytes);
    hasher.add(faces.at(f).bytes);
  }
  const content::AssetIdResult cube_id = content::make_asset_id(id);
  if (!cube_id.ok()) {
    result.failed.push_back({id, "cube id: " + std::string(name_of(cube_id.error))});
    return;
  }
  emit(context, result, content::AssetKind::Texture, cube_id.id, hasher.finish(),
       [&](std::string& failure) {
         TextureAssetData data;
         const StageImportFailure imported =
             import_stage_cube({faces[0].bytes, faces[1].bytes, faces[2].bytes, faces[3].bytes,
                                faces[4].bytes, faces[5].bytes},
                               static_cast<std::uint32_t>(*edge), data);
         if (!imported.ok()) {
           failure = "stage cube: " + std::string(stage_import_error_name(imported.error)) + " " +
                     imported.where;
           return std::vector<std::byte>{};
         }
         EncodeFailure encoded{};
         std::vector<std::byte> payload = encode_texture_asset(data, encoded);
         if (!encoded.ok()) {
           failure = encode_failure_text("cube", encoded);
         }
         return payload;
       });
}

void run_stage_package(const JobContext& context, const StagePlan& plan, std::size_t k,
                       JobResult& result) {
  const std::string& id = plan.packages[k];
  const StagePackageRead& read = plan.reads[k];
  result.opened.emplace_back(plan.directory / id / "stage.json", plan.package_hashes[k].first);
  result.opened.emplace_back(plan.directory / id / "instances.glb", plan.package_hashes[k].second);
  if (read.environment_keys_not_monotonic) {
    ++result.unmapped["stage_package.environment_keys_not_monotonic"];
  }
  result.unmapped["stage_package.captures"] += read.package.captures.size();
  result.unmapped["stage_package.environment_sets"] += read.package.environments.size();
  if (read.sky_placement_absent) {
    ++result.unmapped["stage_package.sky_placement_absent"];
  }
  result.unmapped["stage_package.unbound_material_bindings"] += read.unbound_bindings;
  result.unmapped["stage_package.zeroed_material_bindings"] += read.zeroed_bindings;
  result.unmapped["stage_package.summed_material_bindings"] += read.summed_bindings;
  if (!read.failure.ok()) {
    result.failed.push_back(
        {id, "stage package: " + std::string(stage_import_error_name(read.failure.error)) + " " +
                 read.failure.where});
    return;
  }
  // Every mesh the package names is one the stage set cooks.
  for (const std::string& mesh : read.package.meshes) {
    if (!std::binary_search(plan.meshes.begin(), plan.meshes.end(), mesh)) {
      result.failed.push_back({id, "stage package names mesh " + mesh + ", not an artifact"});
      return;
    }
  }
  for (const std::string& mesh : read.package.preloads) {
    if (!std::binary_search(plan.meshes.begin(), plan.meshes.end(), mesh)) {
      result.failed.push_back({id, "stage package preloads mesh " + mesh + ", not an artifact"});
      return;
    }
  }
  const content::AssetIdResult package_id = content::make_asset_id(id);
  if (!package_id.ok()) {
    result.failed.push_back({id, "package id: " + std::string(name_of(package_id.error))});
    return;
  }
  StagePackageData package = read.package;
  package.mesh_volumes.assign(package.meshes.size(), StageMeshVolumes{});
  InputHasher hasher(content::AssetKind::Stage, id);
  hasher.add_text("stage-import " + decimal(kStageImportRevision));
  hasher.add(std::as_bytes(std::span(plan.package_hashes[k].first)));
  hasher.add(std::as_bytes(std::span(plan.package_hashes[k].second)));
  hasher.add(std::as_bytes(std::span(plan.materials_hash)));
  for (std::size_t m = 0; m < package.meshes.size(); ++m) {
    if (const auto held = plan.volumes.find(package.meshes[m]); held != plan.volumes.end()) {
      package.mesh_volumes[m] = held->second;
      hasher.add(std::as_bytes(std::span(held->second.volumes)));
      hasher.add(std::as_bytes(std::span(held->second.draw_words)));
    }
  }
  emit(context, result, content::AssetKind::Stage, package_id.id, hasher.finish(),
       [&](std::string& failure) {
         EncodeFailure encoded{};
         std::vector<std::byte> payload = encode_stage_asset(package, encoded);
         if (!encoded.ok()) {
           failure = encode_failure_text("stage", encoded);
         }
         return payload;
       });
}

// A material clip the packages play (stage_import.hpp, 5a).
void run_stage_clip(const JobContext& context, const StagePlan& plan, const std::string& id,
                    JobResult& result) {
  const content::AssetIdResult clip_id = content::make_asset_id(id);
  if (!clip_id.ok()) {
    result.failed.push_back({id, "clip id: " + std::string(name_of(clip_id.error))});
    return;
  }
  const StageClipData& clip = plan.clips.find(id)->second;
  InputHasher hasher(content::AssetKind::AnimationClip, id);
  hasher.add_text("stage-import " + decimal(kStageImportRevision));
  hasher.add(std::as_bytes(std::span(&clip.rate, 1)));
  hasher.add(std::as_bytes(std::span(&clip.end, 1)));
  for (const auto& [name, keys] : clip.tracks) {
    hasher.add_text(name);
    hasher.add(std::as_bytes(std::span(keys.first)));
    hasher.add(std::as_bytes(std::span(keys.second)));
  }
  emit(context, result, content::AssetKind::AnimationClip, clip_id.id, hasher.finish(),
       [&](std::string& failure) {
         EncodeFailure encoded{};
         std::vector<std::byte> payload = encode_clip_asset(stage_clip_asset(clip), encoded);
         if (!encoded.ok()) {
           failure = encode_failure_text("clip", encoded);
         }
         return payload;
       });
}

// A gimmick's skeleton and clips (stage_import.hpp, contract 7).
void run_stage_gimmick_motion(const JobContext& context, const StagePlan& plan,
                              const std::string& id, JobResult& result) {
  const StageGimmickMotion& motion = plan.gimmick_motion.find(id)->second;
  std::vector<FileBytes> files;
  std::vector<std::span<const std::byte>> spans;
  files.reserve(motion.clips.size());
  spans.reserve(motion.clips.size());
  InputHasher skeleton_hasher(content::AssetKind::Skeleton, id);
  skeleton_hasher.add_text("stage-import " + decimal(kStageImportRevision));
  for (const StageGimmickClip& clip : motion.clips) {
    const fs::path path = plan.directory / clip.file;
    files.push_back(read_artifact(plan, path));
    if (!files.back().error.empty()) {
      result.failed.push_back({id, path.generic_string() + ": " + files.back().error});
      return;
    }
    note_opened(plan, result, path, files.back().bytes);
  }
  for (const FileBytes& file : files) {
    spans.emplace_back(file.bytes);
  }
  skeleton_hasher.add(spans.front());
  const GimmickMotionImport imported = import_gimmick_motion(motion, spans);
  if (!imported.failure.ok()) {
    result.failed.push_back(
        {id, "gimmick motion: " + std::string(stage_import_error_name(imported.failure.error)) +
                 " " + imported.failure.where});
    return;
  }
  const content::AssetIdResult skeleton_id = content::make_asset_id(id);
  if (!skeleton_id.ok()) {
    result.failed.push_back({id, "skeleton id: " + std::string(name_of(skeleton_id.error))});
    return;
  }
  emit(context, result, content::AssetKind::Skeleton, skeleton_id.id, skeleton_hasher.finish(),
       [&](std::string& failure) {
         EncodeFailure encoded{};
         std::vector<std::byte> payload = encode_skeleton_asset(imported.skeleton, encoded);
         if (!encoded.ok()) {
           failure = encode_failure_text("skeleton", encoded);
         }
         return payload;
       });
  for (std::size_t c = 0; c < motion.clips.size(); ++c) {
    const content::AssetIdResult clip_id = content::make_asset_id(motion.clips[c].id);
    if (!clip_id.ok()) {
      result.failed.push_back(
          {motion.clips[c].id, "clip id: " + std::string(name_of(clip_id.error))});
      return;
    }
    InputHasher hasher(content::AssetKind::AnimationClip, motion.clips[c].id);
    hasher.add_text("stage-import " + decimal(kStageImportRevision));
    hasher.add(spans[c]);
    emit(context, result, content::AssetKind::AnimationClip, clip_id.id, hasher.finish(),
         [&](std::string& failure) {
           EncodeFailure encoded{};
           std::vector<std::byte> payload = encode_clip_asset(imported.clips[c], encoded);
           if (!encoded.ok()) {
             failure = encode_failure_text("clip", encoded);
           }
           return payload;
         });
  }
}

void run_stage_collision(const JobContext& context, const content::InstallLocation& install,
                         const std::string& container, const std::string& collision_id,
                         JobResult& result) {
  const content::AssetIdResult derived =
      content::asset_id_from_container_record(container, "collision");
  if (!derived.ok() || derived.id.view() != collision_id) {
    result.failed.push_back(
        {collision_id, "the hit container " + container + " derives another collision id"});
    return;
  }
  const FileBytes file = read_file(install.path / container);
  if (!file.error.empty()) {
    result.failed.push_back({collision_id, container + ": container unreadable: " + file.error});
    return;
  }
  CprContainer parsed;
  if (const CprError cpr_error = parse_cpr(file.bytes, parsed); cpr_error != CprError::None) {
    result.failed.push_back({collision_id, container + ": container does not parse: " +
                                               std::string(name_of(cpr_error))});
    return;
  }
  const ConversionJob job{container, JobKind::Collision};
  run_collision_job(context, job, std::string(), parsed, result);
}

// A resident collision: one hit definition of a resident model, its one
// record cooked as the simple or the complex meshes (stage_import.hpp,
// contract 5g).
void run_stage_resident_collision(const JobContext& context,
                                  const content::InstallLocation& install, const std::string& id,
                                  const StageResidentHit& hit, JobResult& result) {
  const content::AssetIdResult asset = content::make_asset_id(id);
  if (!asset.ok()) {
    result.failed.push_back({id, "collision id: " + std::string(name_of(asset.error))});
    return;
  }
  const FileBytes file = read_file(install.path / hit.container);
  if (!file.error.empty()) {
    result.failed.push_back({id, hit.container + ": container unreadable: " + file.error});
    return;
  }
  CprContainer parsed;
  if (const CprError cpr_error = parse_cpr(file.bytes, parsed); cpr_error != CprError::None) {
    result.failed.push_back(
        {id, hit.container + ": container does not parse: " + std::string(name_of(cpr_error))});
    return;
  }
  const CprRecord* found = nullptr;
  for (const CprRecord& record : parsed.records()) {
    if (record.tag == RecordTag::User &&
        lower_ascii(record.short_name) == lower_ascii(hit.record)) {
      found = &record;
      break;
    }
  }
  if (found == nullptr) {
    result.failed.push_back({id, hit.container + ": no record " + hit.record});
    return;
  }
  HitRecord read;
  if (const HitReadFailure failure = read_hit_record(found->payload, read); !failure.ok()) {
    result.failed.push_back({id, "hit read: " + std::string(name_of(failure.error)) + " shape " +
                                     decimal(failure.shape)});
    return;
  }
  const HitRecord none;
  CollisionAssetData data;
  SkippedShapes skipped;
  const CollisionBuildError built =
      build_collision(hit.simple ? read : none, hit.simple ? none : read, data, skipped);
  result.unmapped["collision_skipped.region"] += skipped.region;
  result.unmapped["collision_skipped.other_set"] += skipped.other_set;
  if (built != CollisionBuildError::None) {
    result.failed.push_back({id, "collision build: " + std::string(name_of(built))});
    return;
  }
  InputHasher hasher(content::AssetKind::Collision, id);
  hasher.add_text("collision-conversion " + decimal(kCollisionConversionRevision));
  hasher.add_text(hit.simple ? "resident simple" : "resident complex");
  hasher.add(found->payload);
  emit(context, result, content::AssetKind::Collision, asset.id, hasher.finish(),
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

// The stage set's jobs into `options.output`, after plan_stages. Every
// stage file read is added to `opened`.
void run_stage_jobs(const StagePlan& plan, const ImportOptions& options,
                    const content::InstallLocation& install, std::uint32_t threads,
                    ConversionReport& report, OpenedFiles& opened) {
  std::vector<StageJob> jobs;
  jobs.reserve(plan.meshes.size() + plan.textures.size() + plan.cubes.size() +
               plan.packages.size() + plan.hits.size());
  for (std::size_t i = 0; i < plan.meshes.size(); ++i) {
    jobs.push_back({StageJob::Kind::Mesh, i});
  }
  for (std::size_t i = 0; i < plan.textures.size(); ++i) {
    jobs.push_back({StageJob::Kind::Texture, i});
  }
  for (std::size_t i = 0; i < plan.cubes.size(); ++i) {
    jobs.push_back({StageJob::Kind::Cube, i});
  }
  for (std::size_t i = 0; i < plan.packages.size(); ++i) {
    jobs.push_back({StageJob::Kind::Package, i});
  }
  for (std::size_t i = 0; i < plan.clip_ids.size(); ++i) {
    jobs.push_back({StageJob::Kind::Clip, i});
  }
  for (std::size_t i = 0; i < plan.gimmick_motion_ids.size(); ++i) {
    jobs.push_back({StageJob::Kind::Motion, i});
  }
  std::vector<std::pair<std::string, std::string>> hits(plan.hits.begin(), plan.hits.end());
  for (std::size_t i = 0; i < hits.size(); ++i) {
    jobs.push_back({StageJob::Kind::Collision, i});
  }
  const std::vector<std::pair<std::string, StageResidentHit>> residents(plan.resident_hits.begin(),
                                                                        plan.resident_hits.end());
  for (std::size_t i = 0; i < residents.size(); ++i) {
    jobs.push_back({StageJob::Kind::Resident, i});
  }
  const JobContext context{options.output, {}};
  std::vector<JobResult> results(jobs.size());
  run_parallel(jobs.size(), threads, [&](std::size_t j) {
    try {
      switch (jobs[j].kind) {
      case StageJob::Kind::Mesh:
        run_stage_mesh(context, plan, plan.meshes[jobs[j].index], results[j]);
        break;
      case StageJob::Kind::Texture:
        run_stage_texture(context, plan, plan.textures[jobs[j].index], results[j]);
        break;
      case StageJob::Kind::Cube:
        run_stage_cube(context, plan, plan.cubes[jobs[j].index], results[j]);
        break;
      case StageJob::Kind::Clip:
        run_stage_clip(context, plan, plan.clip_ids[jobs[j].index], results[j]);
        break;
      case StageJob::Kind::Motion:
        run_stage_gimmick_motion(context, plan, plan.gimmick_motion_ids[jobs[j].index], results[j]);
        break;
      case StageJob::Kind::Package:
        run_stage_package(context, plan, jobs[j].index, results[j]);
        break;
      case StageJob::Kind::Collision:
        run_stage_collision(context, install, hits[jobs[j].index].first, hits[jobs[j].index].second,
                            results[j]);
        break;
      case StageJob::Kind::Resident:
        run_stage_resident_collision(context, install, residents[jobs[j].index].first,
                                     residents[jobs[j].index].second, results[j]);
        break;
      }
    } catch (const std::exception& error) {
      results[j] = JobResult{};
      results[j].failed.push_back({"stage job " + decimal(j), std::string("job: ") + error.what()});
    }
  });
  for (const JobResult& job : results) {
    for (const auto& [path, hash] : job.opened) {
      opened.emplace_back(relative_to(path, plan.exports), hash);
    }
  }
  const auto materials_path = plan.directory / "materials.json";
  opened.emplace_back(relative_to(materials_path, plan.exports), plan.materials_hash);
  std::vector<JobResult> gathered = std::move(results);
  ConversionReport part;
  gather(gathered, part);
  report.converted += part.converted;
  report.skipped_unchanged += part.skipped_unchanged;
  report.bytes_written += part.bytes_written;
  report.failed.insert(report.failed.end(), part.failed.begin(), part.failed.end());
  std::map<std::string, std::uint64_t> unmapped;
  for (const UnmappedCount& count : report.unmapped) {
    unmapped[count.field] += count.count;
  }
  for (const UnmappedCount& count : part.unmapped) {
    unmapped[count.field] += count.count;
  }
  report.unmapped.clear();
  for (const auto& [field, count] : unmapped) {
    report.unmapped.push_back({field, count});
  }
  for (const std::string& id : plan.unqueried) {
    report.notes.push_back("stage collision " + id +
                           ": every shape outside the queried sets; no asset, no package names it");
  }
  for (const std::string& id : plan.unconverted_hits) {
    report.notes.push_back("stage resident hit " + id +
                           ": a phit physics body set, which no collision payload holds; not "
                           "cooked, no package names it");
  }
  report.notes.push_back(
      "stages: " + decimal(plan.packages.size()) + " packages, " + decimal(plan.meshes.size()) +
      " meshes, " + decimal(plan.materials.records.size()) + " materials, " +
      decimal(plan.textures.size()) + " textures, " + decimal(plan.cubes.size()) + " cubes, " +
      decimal(hits.size()) + " collision pieces, " + decimal(residents.size()) +
      " resident collisions");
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
  if (arguments[0] == kDevViewerCommand) {
    // --output DIR, once; nothing else.
    parse.command = Command::DevViewerAssets;
    bool output = false;
    for (std::size_t i = 1; i < arguments.size(); i += 2) {
      const std::string_view option = arguments[i];
      if (option != kOutputOption) {
        return fail(UsageError::UnknownOption, option);
      }
      if (output) {
        return fail(UsageError::DuplicateOption, option);
      }
      if (i + 1 >= arguments.size()) {
        return fail(UsageError::MissingValue, option);
      }
      output = true;
      parse.dev_viewer.output = std::filesystem::path(arguments[i + 1]);
    }
    if (!output) {
      return fail(UsageError::OutputMissing, {});
    }
    return parse;
  }
  const bool slice = arguments[0] == kSliceCommand;
  const bool import = arguments[0] == kImportCommand || slice;
  if (!import && arguments[0] != kConvertCommand) {
    return fail(UsageError::UnknownCommand, arguments[0]);
  }
  parse.command =
      slice ? Command::ImportSlice : (import ? Command::ImportCharacters : Command::Convert);
  const std::array<std::string_view, 4> convert_options{kInstallOption, kOutOption, kOnlyOption,
                                                        kThreadsOption};
  const std::array<std::string_view, 5> import_options{kExportsOption, kInstallOption, kOutOption,
                                                       kThreadsOption, kAnimationsFlag};
  const std::array<std::string_view, 5> slice_options{kExportsOption, kInstallOption, kOutOption,
                                                      kThreadsOption, kSetOption};
  const std::span<const std::string_view> known =
      slice    ? std::span<const std::string_view>(slice_options)
      : import ? std::span<const std::string_view>(import_options)
               : std::span<const std::string_view>(convert_options);
  std::array<bool, 6> seen{};
  bool output = false;
  bool exports = false;
  bool install = false;
  for (std::size_t i = 1; i < arguments.size(); i += 2) {
    const std::string_view option = arguments[i];
    const auto found = std::find(known.begin(), known.end(), option);
    if (found == known.end()) {
      return fail(UsageError::UnknownOption, option);
    }
    const auto which = static_cast<std::size_t>(found - known.begin());
    if (seen.at(which)) {
      return fail(UsageError::DuplicateOption, option);
    }
    seen.at(which) = true;
    if (option == kAnimationsFlag) {
      parse.import.animations = true;
      --i; // a flag takes no value
      continue;
    }
    if (i + 1 >= arguments.size()) {
      return fail(UsageError::MissingValue, option);
    }
    const std::string_view value = arguments[i + 1];
    if (option == kInstallOption) {
      install = true;
      parse.options.install = std::filesystem::path(value);
      parse.import.install = std::filesystem::path(value);
    } else if (option == kExportsOption) {
      exports = true;
      parse.import.exports = std::filesystem::path(value);
    } else if (option == kOutOption) {
      output = true;
      parse.options.output = std::filesystem::path(value);
      parse.import.output = std::filesystem::path(value);
    } else if (option == kSetOption) {
      if (value != "animation" && value != "secondary" && value != "stages" && value != "all" &&
          value != "stage-fixture") {
        return fail(UsageError::BadSet, value);
      }
      parse.import.set = std::string(value);
    } else if (option == kOnlyOption) {
      parse.options.only_prefix = std::string(value);
    } else if (option == kThreadsOption) {
      const std::optional<std::uint32_t> threads = parse_u32(value);
      if (!threads.has_value()) {
        return fail(UsageError::BadNumber, value);
      }
      parse.options.threads = *threads;
      parse.import.threads = *threads;
    }
  }
  if (!output) {
    return fail(UsageError::OutputMissing, {});
  }
  if (import && (!exports || !install || (slice && parse.import.set.empty()))) {
    return fail(UsageError::InputMissing, {});
  }
  if (!import) {
    parse.import = ImportOptions{};
  } else {
    parse.options = ConvertOptions{};
  }
  return parse;
}

std::vector<ConversionJob> plan_conversion(std::span<const std::string> containers_sorted) {
  std::vector<ConversionJob> jobs;
  jobs.reserve(containers_sorted.size());
  for (const std::string& container : containers_sorted) {
    jobs.push_back(
        {container, is_terrain_hit_container(container) ? JobKind::Collision : JobKind::Other});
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
  for (const std::string& note : report.notes) {
    text += "note: " + note + "\n";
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
  result = prepare_output(options.output);
  if (!result.ok()) {
    return result;
  }
  Catalog catalog = read_catalog(install.path);
  if (catalog.error != ConvertError::None) {
    result.error = catalog.error;
    result.detail = std::move(catalog.detail);
    return result;
  }
  const std::vector<ConversionJob> jobs = plan_conversion(catalog.containers);
  ConversionReport& report = result.report;
  std::vector<std::size_t> work;
  // The first container deriving an id keeps it; a later one fails with
  // the first's path.
  std::map<std::string, std::size_t> owners;
  std::vector<std::string> collisions(jobs.size());
  for (std::size_t i = 0; i < jobs.size(); ++i) {
    if (jobs[i].kind == JobKind::Other) {
      ++report.skipped_by_kind;
      continue;
    }
    work.push_back(i);
    const content::AssetIdResult id =
        content::asset_id_from_container_record(jobs[i].container, "collision");
    if (id.ok()) {
      const auto [it, inserted] = owners.emplace(std::string(id.id.view()), i);
      if (!inserted) {
        collisions[i] = "id collides with " + jobs[it->second].container;
      }
    }
  }
  const JobContext context{options.output, options.only_prefix};
  std::vector<JobResult> results(work.size());
  run_parallel(work.size(), worker_count(options.threads), [&](std::size_t w) {
    const std::size_t i = work[w];
    JobResult& job = results[w];
    try {
      const FileBytes file = read_file(install.path / jobs[i].container);
      if (!file.error.empty()) {
        job.failed.push_back({jobs[i].container, "container unreadable: " + file.error});
        return;
      }
      CprContainer container;
      const CprError cpr_error = parse_cpr(file.bytes, container);
      if (cpr_error != CprError::None) {
        job.failed.push_back(
            {jobs[i].container, "container does not parse: " + std::string(name_of(cpr_error))});
        return;
      }
      run_collision_job(context, jobs[i], collisions[i], container, job);
    } catch (const std::exception& error) {
      job = JobResult{};
      job.failed.push_back({jobs[i].container, std::string("job: ") + error.what()});
    }
  });
  gather(results, report);
  write_record(options.output, install, result, "convert");
  report.seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  return result;
}

ConvertResult run_character_import(const ImportOptions& options,
                                   const content::InstallLocation& install) {
  return run_import(character_inputs(options.exports, options.animations), options, install,
                    nullptr);
}

ConvertResult run_slice_import(const ImportOptions& options,
                               const content::InstallLocation& install) {
  ConvertResult result = invalidate_record(options.output);
  if (!result.ok()) {
    return result;
  }
  const auto refuse = [&](ConvertError error, std::string detail) {
    result.error = error;
    result.detail = std::move(detail);
    return result;
  };
  const std::string manifest_path = "slice/" + options.set + ".txt";
  const auto described =
      std::find_if(authored_descriptions().begin(), authored_descriptions().end(),
                   [&](const AuthoredDescription& d) { return d.path == manifest_path; });
  if (described == authored_descriptions().end()) {
    return refuse(ConvertError::SetIncomplete,
                  "set " + options.set + ": no manifest names its dependencies");
  }
  const ManifestParse parsed = parse_slice_manifest(described->text);
  if (!parsed.failure.ok()) {
    return refuse(ConvertError::ManifestRefused,
                  manifest_path + ": " + std::string(manifest_error_name(parsed.failure.error)) +
                      " " + parsed.failure.where);
  }
  const SliceManifest& manifest = parsed.manifest;
  const bool characters = !manifest.models.empty();
  const bool stages = !manifest.packages.empty();
  ImportInputs inputs;
  std::vector<std::byte> locator_bytes_kept;
  if (characters) {
    const fs::path locator_path = options.exports / manifest.locator;
    const FileBytes locator_bytes = read_file(locator_path);
    if (!locator_bytes.error.empty()) {
      return refuse(ConvertError::ExportsIncomplete,
                    locator_path.generic_string() + ": " + locator_bytes.error);
    }
    const LocatorRead locator = read_clip_locator(locator_bytes.bytes);
    if (!locator.failure.ok()) {
      return refuse(ConvertError::ManifestRefused,
                    locator_path.generic_string() + ": " +
                        std::string(manifest_error_name(locator.failure.error)) + " " +
                        locator.failure.where);
    }
    std::vector<TableClips> tables;
    for (const ManifestTable& table : manifest.tables) {
      const fs::path path = options.exports / table.path;
      const FileBytes bytes = read_file(path);
      ClipTable read;
      if (!bytes.error.empty()) {
        return refuse(ConvertError::ExportsIncomplete, path.generic_string() + ": " + bytes.error);
      }
      if (const ImportFailure f = read_clip_table(bytes.bytes, read); !f.ok()) {
        return refuse(ConvertError::ClipTableInvalid, path.generic_string() + ": " +
                                                          std::string(import_error_name(f.error)) +
                                                          " " + f.where);
      }
      TableClips clips;
      for (const ExportedClip& clip : read.clips) {
        clips.names.push_back(clip.name);
        clips.files.push_back(clip.file);
      }
      tables.push_back(std::move(clips));
    }
    if (const ManifestFailure checked = check_locator(manifest, tables, locator.rows);
        !checked.ok()) {
      return refuse(ConvertError::ManifestRefused,
                    locator_path.generic_string() + ": " +
                        std::string(manifest_error_name(checked.error)) + " " + checked.where);
    }
    inputs.rigs = true;
    for (const ManifestModel& model : manifest.models) {
      const fs::path directory = options.exports / model.directory;
      inputs.models.push_back({model.name, directory, directory / model.model,
                               directory / model.materials, directory / model.rig,
                               model.sockets.empty() ? fs::path() : directory / model.sockets,
                               options.exports / model.bones,
                               model.secondary.empty() ? fs::path() : directory / model.secondary});
    }
    for (const ManifestTable& table : manifest.tables) {
      // The table's model is its prefix's second word (`model.<name>.`).
      const std::size_t first = table.prefix.find('.');
      const std::size_t second = table.prefix.find('.', first + 1U);
      const std::string model = first == std::string::npos || second == std::string::npos
                                    ? std::string()
                                    : table.prefix.substr(first + 1U, second - first - 1U);
      inputs.tables.push_back(
          {table.prefix, options.exports / table.path, table.mask ? model : std::string()});
    }
    for (const ManifestCurves& curves : manifest.curves) {
      const auto row = std::find_if(locator.rows.begin(), locator.rows.end(),
                                    [&](const LocatorRow& r) { return r.id == curves.id; });
      inputs.curves.push_back({curves.id, options.exports / row->curves_file, curves.model});
    }
    locator_bytes_kept = locator_bytes.bytes;
  }
  const std::uint32_t threads = worker_count(options.threads);
  StagePlan plan;
  if (stages) {
    std::error_code ec;
    if (!fs::is_directory(install.path, ec)) {
      return refuse(ConvertError::InstallNotLocated,
                    install.path.generic_string() + (ec ? ": " + ec.message() : ""));
    }
    if (ConvertResult planned = plan_stages(manifest, options, threads, plan); !planned.ok()) {
      return planned;
    }
  }
  // The transaction names the set, the manifest and every file the import
  // reads, so a record left by another generation never describes this one.
  const SliceRecord record{options.set, std::string(described->text), options.exports,
                           locator_bytes_kept};
  if (!stages) {
    return run_import(inputs, options, install, &record);
  }
  const auto started = std::chrono::steady_clock::now();
  OpenedFiles opened;
  if (characters) {
    result = run_import(inputs, options, install, &record, &opened);
    if (!result.ok()) {
      return result;
    }
  } else {
    result = prepare_output(options.output);
    if (!result.ok()) {
      return result;
    }
  }
  const bool characters_failed = !result.report.failed.empty();
  run_stage_jobs(plan, options, install, threads, result.report, opened);
  std::sort(result.report.failed.begin(), result.report.failed.end(),
            [](const FailedAsset& a, const FailedAsset& b) {
              return a.id != b.id ? a.id < b.id : a.reason < b.reason;
            });
  if (!characters_failed && result.report.failed.empty()) {
    write_record(options.output, install, result, slice_transaction(record, std::move(opened)));
  }
  result.report.seconds +=
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  return result;
}

ConvertResult run_dev_viewer_assets(const DevViewerAssetsOptions& options) {
  const auto started = std::chrono::steady_clock::now();
  // The output probed and its record removed before anything is written.
  ConvertResult result = prepare_output(options.output);
  if (!result.ok()) {
    return result;
  }
  const JobContext context{options.output, {}};
  const std::string revision = "dev-viewer-assets " + decimal(kDevViewerAssetsRevision);
  const auto hash_of = [&revision](content::AssetKind kind, std::string_view id) {
    InputHasher hasher(kind, id);
    hasher.add_text(revision);
    return hasher;
  };
  const auto encoded = [](std::string_view layout, std::string& failure,
                          std::vector<std::byte> payload, const EncodeFailure& encode) {
    if (!encode.ok()) {
      failure = encode_failure_text(layout, encode);
    }
    return payload;
  };
  std::vector<JobResult> jobs(4);
  emit(context, jobs[0], content::AssetKind::Mesh, id_of(kFloorMeshId),
       hash_of(content::AssetKind::Mesh, kFloorMeshId).finish(), [&](std::string& failure) {
         MeshAssetData mesh;
         failure = build_floor_mesh(mesh);
         if (!failure.empty()) {
           return std::vector<std::byte>{};
         }
         EncodeFailure encode{};
         std::vector<std::byte> payload = encode_mesh_asset(mesh, encode);
         return encoded("mesh", failure, std::move(payload), encode);
       });
  // The material with its unmapped fields file, as every material: none of
  // its fields is unmapped, so the file is empty; it is skipped only when
  // that file is there too, and written before the asset.
  const content::AssetId material_id = id_of(kFloorMaterialId);
  const content::Hash material_hash =
      hash_of(content::AssetKind::Material, kFloorMaterialId).finish();
  const fs::path material_path = options.output / content::asset_relative_path(material_id);
  if (unchanged_file(material_path, material_id, content::AssetKind::Material, material_hash)
          .has_value() &&
      cached_unmapped(unmapped_fields_path(material_path)).has_value()) {
    ++jobs[1].skipped_unchanged;
  } else if (const std::string unmapped_error =
                 write_file_atomically(unmapped_fields_path(material_path), {});
             !unmapped_error.empty()) {
    jobs[1].failed.push_back(
        {std::string(kFloorMaterialId), "unmapped fields file: " + unmapped_error});
  } else {
    write_asset(context, jobs[1], content::AssetKind::Material, material_id, material_hash,
                [&](std::string& failure) {
                  EncodeFailure encode{};
                  std::vector<std::byte> payload = encode_material_asset(floor_material(), encode);
                  return encoded("material", failure, std::move(payload), encode);
                });
  }
  emit(context, jobs[2], content::AssetKind::Texture, id_of(kFloorTextureId),
       hash_of(content::AssetKind::Texture, kFloorTextureId).finish(), [&](std::string& failure) {
         EncodeFailure encode{};
         std::vector<std::byte> payload = encode_texture_asset(grid_texture(), encode);
         return encoded("texture", failure, std::move(payload), encode);
       });
  // The set from the same compiled-in description import-characters cooks.
  const auto described = std::find_if(
      authored_descriptions().begin(), authored_descriptions().end(),
      [](const AuthoredDescription& d) { return d.path == kLocomotionSetDescription; });
  if (described == authored_descriptions().end()) {
    jobs[3].failed.push_back(
        {std::string(kLocomotionSetId),
         "authored description " + std::string(kLocomotionSetDescription) + " is not compiled in"});
  } else {
    const ClipSetTextParse parse = parse_clip_set_text(described->text);
    InputHasher hasher = hash_of(content::AssetKind::ClipSet, kLocomotionSetId);
    hasher.add_text(described->text);
    emit(context, jobs[3], content::AssetKind::ClipSet, id_of(kLocomotionSetId), hasher.finish(),
         [&](std::string& failure) {
           if (!parse.ok()) {
             failure = "clip set text: " + std::string(name_of(parse.error)) + " line " +
                       decimal(parse.line);
             return std::vector<std::byte>{};
           }
           EncodeFailure encode{};
           std::vector<std::byte> payload = encode_clip_set_asset(parse.set, encode);
           return encoded("clip set", failure, std::move(payload), encode);
         });
  }
  gather(jobs, result.report);
  // The layer's record, last and only when every asset was written. It
  // names no install: the overlay is made from nothing the install holds,
  // and its transaction is one open_layers admits for no converted layer.
  if (result.report.failed.empty()) {
    write_record(options.output, content::InstallLocation{}, result, revision);
  }
  result.report.seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  return result;
}

namespace {

// `count` little-endian bytes of `value`, then `bytes`, at the end of `out`.
void append_framed(std::string& out, std::uint64_t value, std::size_t count,
                   std::span<const std::byte> bytes) {
  for (std::size_t i = 0; i < count; ++i) {
    out.push_back(static_cast<char>((value >> (8U * i)) & 0xFFU));
  }
  const std::size_t at = out.size();
  out.resize(at + bytes.size());
  if (!bytes.empty()) {
    std::memcpy(out.data() + at, bytes.data(), bytes.size());
  }
}

} // namespace

InputHasher::InputHasher(content::AssetKind kind, std::string_view id) {
  append_framed(buffer_, content::kCookedFormatVersion, 4, {});
  append_framed(buffer_, static_cast<std::uint32_t>(kind), 4, {});
  add_text(id);
}

void InputHasher::add(std::span<const std::byte> bytes) {
  append_framed(buffer_, bytes.size(), 8, bytes);
}

void InputHasher::add_text(std::string_view text) { add(std::as_bytes(std::span(text))); }

content::Hash InputHasher::finish() const noexcept {
  return content::hash_bytes(std::as_bytes(std::span(buffer_)));
}

} // namespace bw::content_converter

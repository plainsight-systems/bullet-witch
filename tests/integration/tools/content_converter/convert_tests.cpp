// Integration test: bw/content_converter/conversion.hpp's run_conversion.
// pw0_counts reads the PW0 cache the CTest fixture pw0_cache converts once
// with the content_converter executable from the player's install; the
// others convert a synthetic install of containers built from the readers'
// stated framing (bw/testing/cpr_fixture.hpp) into <scratch>/<scenario>.tmp,
// removed before and after, and need no game data. Nothing is written under
// the player's install.
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/install.hpp"
#include "bw/content/layers.hpp"
#include "bw/content_converter/cloth_conversion.hpp"
#include "bw/content_converter/conversion.hpp"
#include "bw/content_converter/cpr_container.hpp"
#include "bw/content_converter/material_mapping.hpp"
#include "bw/content_converter/mesh_reader.hpp"
#include "bw/content_converter/rat_index.hpp"
#include "bw/content_converter/texture_reader.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"
#include "bw/rendering/materials/material_asset.hpp"
#include "bw/testing/cpr_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace cc = bw::content_converter;
namespace content = bw::content;
namespace fx = bw::testing::cpr;
using bw::testing::require;
using Bytes = std::vector<std::byte>;

struct Arguments {
  fs::path scratch{};
  // Empty when no game data is configured; only pw0_counts reads them.
  fs::path install{};
  // The cache the pw0_cache fixture converted (prefixes model.pw0.,
  // remaster.chara.pw0., model.m20., remaster.chara.m20. and model.pw1. to
  // model.pw5.).
  fs::path pw0_cache{};
};

constexpr std::string_view kPw0Prefix = "model.pw0.";
constexpr std::string_view kPw0AuthoredPrefix = "remaster.chara.pw0.";
constexpr std::string_view kPw0Mesh = "model.pw0.mesh";
constexpr std::string_view kPw0OwnTextures = "model.pw0.texture.";
constexpr std::string_view kPw0Directory = "data/data/stable/graphics/chara/PW0";
// PW0's two prefixes, and every prefix the fixture converts.
constexpr std::array<std::string_view, 2> kPw0Prefixes{kPw0Prefix, kPw0AuthoredPrefix};
constexpr std::array<std::string_view, 10> kFixturePrefixes{
    kPw0Prefix,   kPw0AuthoredPrefix, "model.m20.", "remaster.chara.m20.", "model.pw1.",
    "model.pw2.", "model.pw3.",       "model.pw4.", "model.pw5.",          "remaster.chara.pw5."};
constexpr std::string_view kStable = "data/data/stable";

// The scenario's own directory, empty on entry and removed on exit.
class ScratchTree {
public:
  ScratchTree(const fs::path& scratch, std::string_view scenario)
      : root_(scratch / (std::string(scenario) + ".tmp")) {
    fs::remove_all(root_);
    fs::create_directories(root_);
  }
  ScratchTree(const ScratchTree&) = delete;
  ScratchTree& operator=(const ScratchTree&) = delete;
  ScratchTree(ScratchTree&&) = delete;
  ScratchTree& operator=(ScratchTree&&) = delete;
  ~ScratchTree() {
    std::error_code ec;
    fs::remove_all(root_, ec);
  }
  [[nodiscard]] const fs::path& root() const noexcept { return root_; }

private:
  fs::path root_;
};

Bytes read_bytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  require(in.good(), "readable: " + path.string());
  const std::vector<char> chars((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
  Bytes bytes(chars.size());
  std::transform(chars.begin(), chars.end(), bytes.begin(),
                 [](char c) { return static_cast<std::byte>(c); });
  return bytes;
}

void write_bytes(const fs::path& path, std::span<const std::byte> bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  require(out.good(), "written: " + path.string());
}

cc::ConvertOptions options_for(const fs::path& cache, std::string_view prefix,
                               std::uint32_t threads,
                               const cc::TexturePipelineOptions& texture = {}) {
  cc::ConvertOptions options{};
  options.output = cache;
  options.only_prefix = std::string(prefix);
  options.threads = threads;
  options.texture = texture;
  return options;
}

// A run that must succeed with no failed asset. The authored rigs cook from
// their descriptions alone, so a synthetic install builds them too
// (conversion.hpp, "Authored descriptions").
cc::ConvertResult convert(const content::InstallLocation& install, const fs::path& cache,
                          std::string_view prefix, std::uint32_t threads,
                          const cc::TexturePipelineOptions& texture = {}) {
  cc::ConvertResult result =
      cc::run_conversion(options_for(cache, prefix, threads, texture), install);
  require(result.ok(), "the conversion runs: " + result.detail);
  if (!result.report.failed.empty()) {
    std::cerr << cc::render_report(result.report);
  }
  require(result.report.failed.empty(), "no asset fails");
  return result;
}

// Every cooked asset of a cache, read back by its header: every id, and
// the ids, by kind, of the model a scenario counts.
struct Census {
  std::set<std::string> every_id{};
  std::map<content::AssetKind, std::set<std::string>> ids{};
  // Texture ids named by the counted model's materials (textures and the
  // unmapped TR slots).
  std::set<std::string> named_textures{};
  std::uint64_t slots{};
};

// Whether an id, or a cache path relative to the cache whose segments are
// an id's (asset_id.hpp, asset_relative_path), is under one of the
// prefixes.
bool id_under(std::string_view id, std::span<const std::string_view> prefixes) {
  return std::any_of(prefixes.begin(), prefixes.end(),
                     [id](std::string_view prefix) { return id.starts_with(prefix); });
}
bool path_under(const fs::path& relative, std::span<const std::string_view> prefixes) {
  std::string as_id = relative.generic_string();
  std::replace(as_id.begin(), as_id.end(), '/', '.');
  return id_under(as_id, prefixes);
}

bool is_unmapped_file(const fs::path& path) {
  return path.string().ends_with(cc::kUnmappedFieldsSuffix);
}

// Each unmapped field named "TR.<tag>" (a slot no lit parameter takes, or a
// second slot of a tag), whose value is the slot's id.
void count_unmapped_file(const fs::path& path, Census& census) {
  const Bytes file = read_bytes(path);
  const std::string text(reinterpret_cast<const char*>(file.data()), file.size());
  std::vector<cc::UnmappedField> fields;
  require(cc::parse_unmapped_fields(text, fields),
          "an unmapped fields file parses: " + path.string());
  for (const cc::UnmappedField& field : fields) {
    if (field.name.starts_with("TR.")) {
      census.named_textures.insert(field.value);
      ++census.slots;
    }
  }
}

// Materials' slots: every texture record.
void count_material(std::span<const std::byte> payload, Census& census, std::string_view id) {
  bw::materials::MaterialAssetView view;
  const bw::materials::MaterialAssetFailure failure =
      bw::materials::decode_material_asset(payload, view);
  require(failure.error == bw::materials::MaterialAssetError::None,
          "material decodes: " + std::string(id));
  for (std::uint32_t t = 0; t < view.header().texture_count; ++t) {
    const bw::materials::TextureRecord record = view.texture_record(t);
    census.named_textures.insert(std::string(view.string(record.id_offset, record.id_length)));
    ++census.slots;
  }
}

// Every asset of the cache is read and checked; the ids under `prefixes`
// (the scenario's own model) are counted by kind, with their materials'
// texture slots.
Census take_census(const fs::path& cache, std::span<const std::string_view> prefixes) {
  Census census;
  for (const fs::directory_entry& entry : fs::recursive_directory_iterator(cache)) {
    if (!entry.is_regular_file()) {
      continue;
    }
    if (entry.path().filename() == content::kConvertedCacheRecordFile) {
      continue;
    }
    if (is_unmapped_file(entry.path())) {
      if (path_under(fs::relative(entry.path(), cache), prefixes)) {
        count_unmapped_file(entry.path(), census);
      }
      continue;
    }
    const Bytes file = read_bytes(entry.path());
    const content::CookedParse parse = content::parse_cooked_header(file);
    require(parse.ok(), "a cooked asset parses: " + entry.path().string());
    require(content::verify_payload_hash(file, parse.header) == content::CookedError::None,
            "its payload hash holds: " + entry.path().string());
    const std::string id(content::cooked_id(file, parse.header));
    require(fs::relative(entry.path(), cache).generic_string() ==
                content::asset_relative_path(content::make_asset_id(id).id),
            "the file sits at its id's path: " + id);
    census.every_id.insert(id);
    if (!id_under(id, prefixes)) {
      continue;
    }
    census.ids[parse.header.kind].insert(id);
    if (parse.header.kind == content::AssetKind::Material) {
      count_material(content::cooked_payload(file, parse.header), census, id);
    }
  }
  return census;
}

std::size_t count(const Census& census, content::AssetKind kind) {
  const auto it = census.ids.find(kind);
  return it == census.ids.end() ? 0U : it->second.size();
}

void require_every_slot_resolved(const Census& census) {
  const auto textures = census.ids.find(content::AssetKind::Texture);
  for (const std::string& id : census.named_textures) {
    require(textures != census.ids.end() && textures->second.contains(id),
            "a texture a material names is in the cache: " + id);
  }
}

// A container of the install, read and parsed; the bytes outlive the views.
struct ReadContainer {
  Bytes file{};
  cc::CprContainer container{};
  explicit ReadContainer(const fs::path& path) : file(read_bytes(path)) {
    require(cc::parse_cpr(file, container) == cc::CprError::None, "parses: " + path.string());
  }
};

// (conversion.hpp, run_conversion: Ids; Meshes, tangent handedness; Write)
// over PW0's assets as the executable converted them: the counts the content
// holds, more vertices than PW0 stores (the handedness rule is wired into
// the run) and every material slot resolved, the unmapped TR slots read from
// the unmapped fields files. Alone catches a reader or an id rule that stops
// matching the shipped containers.
void pw0_counts(const Arguments& arguments) {
  require(!arguments.install.empty() && !arguments.pw0_cache.empty(),
          "the install and the PW0 cache are given");
  const fs::path& cache = arguments.pw0_cache;
  const Census census = take_census(cache, kPw0Prefixes);

  for (const std::string& id : census.every_id) {
    require(id_under(id, kFixturePrefixes),
            "only ids with the prefixes the fixture converts are written: " + id);
  }
  require(count(census, content::AssetKind::Mesh) == 1U, "one mesh");
  require(count(census, content::AssetKind::Skeleton) == 1U, "one skeleton");
  require(count(census, content::AssetKind::MorphTargets) == 4U, "four morph sets");

  const Bytes mesh_file =
      read_bytes(cache / content::asset_relative_path(content::make_asset_id(kPw0Mesh).id));
  const content::CookedParse mesh_parse = content::parse_cooked_header(mesh_file);
  require(mesh_parse.ok(), "mesh frame parses");
  bw::geometry::MeshAssetView mesh;
  require(
      bw::geometry::decode_mesh_asset(content::cooked_payload(mesh_file, mesh_parse.header), mesh)
              .error == bw::geometry::MeshAssetError::None,
      "mesh decodes");
  require(mesh.group_count() == 9U, "nine mesh groups");
  require(mesh.bone_map_count() == 46U, "46 bone maps");
  std::set<std::uint32_t> morph_sets;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    if (mesh.group(g).morph_set != bw::geometry::kNoMorphSet) {
      morph_sets.insert(mesh.group(g).morph_set);
    }
  }
  require(morph_sets == std::set<std::uint32_t>{0, 1, 2, 3}, "groups name morph sets 0 to 3");
  require(count(census, content::AssetKind::Material) == mesh.header().material_count,
          "one material asset per mesh material");
  {
    const ReadContainer source_file(arguments.install / kPw0Directory / "model/mesh.cpr");
    cc::MeshSource source;
    require(cc::read_mesh_container(source_file.container, source).ok(), "PW0's mesh reads");
    std::uint64_t stored = 0;
    for (const cc::MeshGroupData& group : source.mesh.groups) {
      stored += group.vertex_count;
    }
    std::uint64_t converted = 0;
    for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
      converted += mesh.group(g).vertex_count;
    }
    require(converted > stored, "the handedness rule splits vertices: " + std::to_string(stored) +
                                    " stored, " + std::to_string(converted) + " converted");
  }

  const Bytes skeleton_file =
      read_bytes(cache / content::asset_relative_path(
                             content::make_asset_id(std::string(kPw0Mesh) + ".skeleton").id));
  const content::CookedParse skeleton_parse = content::parse_cooked_header(skeleton_file);
  bw::animation::SkeletonAssetView skeleton;
  require(skeleton_parse.ok() &&
              bw::animation::decode_skeleton_asset(
                  content::cooked_payload(skeleton_file, skeleton_parse.header), skeleton)
                      .error == bw::animation::SkeletonAssetError::None,
          "skeleton decodes");
  require(skeleton.bone_count() == 125U, "125 bones");

  std::size_t own = 0;
  for (const std::string& id : census.ids.at(content::AssetKind::Texture)) {
    own += id.starts_with(kPw0OwnTextures) ? 1U : 0U;
  }
  require(own == 14U, "14 own textures");
  require(count(census, content::AssetKind::Texture) == own, "the textures written are PW0's own");
  // PW0's texture table names no shared texture; a shared one is
  // shared_texture_resolves's.
  for (const std::string& id : census.named_textures) {
    require(id.starts_with(kPw0OwnTextures), "a PW0 material names an own texture: " + id);
  }
  require(census.slots > 0U, "the materials name textures");
  require_every_slot_resolved(census);
}

// A cooked asset of the PW0 cache: the whole file, its payload viewing it.
struct CachedAsset {
  Bytes file{};
  std::span<const std::byte> payload{};
};
CachedAsset cached_asset(const fs::path& cache, std::string_view id, content::AssetKind kind) {
  CachedAsset asset;
  asset.file = read_bytes(cache / content::asset_relative_path(content::make_asset_id(id).id));
  const content::CookedParse parse = content::parse_cooked_header(asset.file);
  require(parse.ok() && parse.header.kind == kind,
          "a cooked asset of its kind: " + std::string(id));
  asset.payload = content::cooked_payload(asset.file, parse.header);
  return asset;
}

// A clip of the PW0 cache, decoded; the asset outlives the view.
struct CachedClip {
  CachedAsset asset{};
  bw::animation::ClipAssetView view{};
};
CachedClip cached_clip(const fs::path& cache, std::string_view clip) {
  CachedClip out;
  const std::string id = "model.pw0.motion.compress." + std::string(clip);
  out.asset = cached_asset(cache, id, content::AssetKind::AnimationClip);
  require(bw::animation::decode_clip_asset(out.asset.payload, out.view).error ==
              bw::animation::ClipAssetError::None,
          "the clip decodes: " + id);
  return out;
}

// The starts of a clip's events of one kind, in order, and how many have an
// end.
struct EventStarts {
  std::vector<std::int32_t> starts{};
  std::size_t ended{};
};
EventStarts events_of(const bw::animation::ClipAssetView& clip, bw::animation::ClipEventKind kind) {
  EventStarts out;
  for (std::uint32_t e = 0; e < clip.event_count(); ++e) {
    const bw::animation::ClipEventRecord event = clip.event(e);
    if (event.kind == static_cast<std::uint32_t>(kind)) {
      out.starts.push_back(event.start);
      out.ended += event.end != -1 ? 1U : 0U;
    }
  }
  return out;
}

// The u32 and f32 at `at` of a record's payload, little-endian.
std::uint32_t u32_at(std::span<const std::byte> bytes, std::size_t at) {
  require(at + 4U <= bytes.size(), "a word inside the record");
  std::uint32_t value = 0;
  std::memcpy(&value, bytes.data() + at, sizeof(value));
  return value;
}

// (conversion.hpp: Clips, the Waist_direction rule, Space, Authored
// descriptions, Meshes, deformable streams; clip_reader.hpp,
// read_motion_clip; clip_record_reader.hpp, read_clip_record;
// control_point_reader.hpp) over PW0's clips and rig as the fixture
// converted them: every motion clip of the compress set and its 6 shape
// clips; pw0_walk_l of the skeleton's 125 bones, ending at frame 60 at 60
// frames a second and looping, with Waist_direction's rotation the
// identity constant, its root track ending at z = +1.409 (the stored
// value mirrored) and a rotation key the stored one with x and y negated;
// pw0_die_snip_fr not looping; pw0_at_stagger with its blend-in of 10
// frames at 60 a second, SE events at frames 26 and 38 and a KAK event
// with a start and an end; pw0_stay with its eight FAC events at their
// stored frames; the set remaster.chara.pw0.set.shoot_walk; two rig
// assets, PW0's with its five layers and its root 0 at control point 6, and
// M20's; the skeletons of PW0, PW1 and PW2 naming PW0's rig with their own
// control points, PW0's point 6 in the engine's space, and M20's naming its
// rig with none; PW0's deformable groups split into Position, Normal and
// Tangent in stream 0 and the rest in stream 1; vertex_color set on M20's
// materials and clear on PW0's. Alone catches a reader, a record table, the
// mirror or the Waist_direction rule that stops matching the shipped
// files.
void pw0_animation(const Arguments& arguments) {
  namespace a = bw::animation;
  require(!arguments.pw0_cache.empty(), "the PW0 cache is given");
  const fs::path& cache = arguments.pw0_cache;
  const Census census = take_census(cache, kPw0Prefixes);
  std::size_t motion = 0;
  for (const std::string& id : census.ids.at(content::AssetKind::AnimationClip)) {
    motion += id.starts_with("model.pw0.motion.compress.") ? 1U : 0U;
  }
  require(motion == 161U, "161 motion clips, found " + std::to_string(motion));
  std::size_t shape_clips = 0;
  for (const std::string& id : census.ids.at(content::AssetKind::AnimationClip)) {
    shape_clips += id.starts_with("model.pw0.shape.") ? 1U : 0U;
  }
  require(shape_clips == 6U, "6 shape clips, found " + std::to_string(shape_clips));
  require(census.ids.contains(content::AssetKind::ClipSet) &&
              census.ids.at(content::AssetKind::ClipSet)
                  .contains(std::string(kPw0AuthoredPrefix) + "set.shoot_walk"),
          "the set remaster.chara.pw0.set.shoot_walk");

  const CachedAsset skeleton_asset =
      cached_asset(cache, std::string(kPw0Mesh) + ".skeleton", content::AssetKind::Skeleton);
  a::SkeletonAssetView skeleton;
  require(a::decode_skeleton_asset(skeleton_asset.payload, skeleton).error ==
              a::SkeletonAssetError::None,
          "the skeleton decodes");
  std::uint32_t waist = skeleton.bone_count();
  for (std::uint32_t b = 0; b < skeleton.bone_count(); ++b) {
    waist = skeleton.name(b) == "Waist_direction" ? b : waist;
  }
  require(waist < skeleton.bone_count(), "the skeleton names Waist_direction");

  const CachedClip walk = cached_clip(cache, "pw0_walk_l");
  require(walk.view.header().bone_count == 125U && walk.view.header().end == 60.0F &&
              walk.view.header().rate == 60.0F && walk.view.loops(),
          "pw0_walk_l: 125 bones, end 60, rate 60, loops");
  bool held = false;
  for (std::uint32_t t = 0; t < walk.view.track_count(); ++t) {
    const a::ClipTrackRecord track = walk.view.track(t);
    if (track.bone == waist) {
      held = track.rotation.key_count == 0U &&
             track.rotation.constant == std::array<float, 4>{0.0F, 0.0F, 0.0F, 1.0F};
    }
  }
  require(held, "Waist_direction's rotation is the identity, with no keys");
  {
    // The root track's last translation key, mirrored in z.
    std::uint32_t root = skeleton.bone_count();
    for (std::uint32_t b = 0; b < skeleton.bone_count(); ++b) {
      root = skeleton.bone(b).parent < 0 ? b : root;
    }
    float end_z = 0.0F;
    for (std::uint32_t t = 0; t < walk.view.track_count(); ++t) {
      const a::ClipTrackRecord track = walk.view.track(t);
      if (track.bone == root && track.translation.key_count != 0U) {
        const std::span<const std::byte> keys = walk.view.key_values(track.translation);
        std::memcpy(&end_z, keys.data() + keys.size() - 4U, sizeof(end_z));
      }
    }
    require(std::abs(end_z - 1.409F) < 0.001F,
            "pw0_walk_l's root track ends at z = +1.409: " + std::to_string(end_z));
  }
  {
    // A rotation key against the stored one, read by clip_reader.hpp's
    // framing from the install's record.
    const ReadContainer bundle(arguments.install / kPw0Directory / "motion/compress/bundler.cpr");
    const cc::CprRecord* record = bundle.container.find_record("pw0_walk_l._ba");
    require(record != nullptr, "the install holds pw0_walk_l._ba");
    const std::span<const std::byte> stored = record->payload;
    // The bone-to-track map at 0x18, the per-bone flags after it, then the
    // track offsets.
    const std::size_t bones = u32_at(stored, 0x14U);
    const std::size_t offsets = 0x18U + (8U * bones);
    bool compared = false;
    for (std::uint32_t t = 0; t < walk.view.track_count() && !compared; ++t) {
      const a::ClipTrackRecord track = walk.view.track(t);
      if (track.rotation.key_count == 0U ||
          track.rotation.encoding != static_cast<std::uint32_t>(a::ClipKeyEncoding::Half4)) {
        continue;
      }
      const std::size_t mapped = u32_at(stored, 0x18U + (4U * std::size_t{track.bone}));
      const std::uint32_t at = u32_at(stored, offsets + (4U * mapped));
      const std::uint32_t descriptor = u32_at(stored, at + 0x30U);
      const std::uint32_t values = u32_at(stored, descriptor + 28U);
      const std::span<const std::byte> cooked = walk.view.key_values(track.rotation);
      std::array<std::uint16_t, 4> want{};
      std::array<std::uint16_t, 4> got{};
      std::memcpy(want.data(), stored.data() + values, sizeof(want));
      std::memcpy(got.data(), cooked.data(), sizeof(got));
      want[0] ^= 0x8000U;
      want[1] ^= 0x8000U;
      require(got == want, "a rotation key is the stored one with x and y negated, bone " +
                               std::to_string(track.bone));
      compared = true;
    }
    require(compared, "pw0_walk_l has a keyed half-float rotation");
  }
  require(!cached_clip(cache, "pw0_die_snip_fr").view.loops(), "pw0_die_snip_fr does not loop");

  const CachedClip stagger = cached_clip(cache, "pw0_at_stagger");
  require((stagger.view.header().flags & a::kClipHasBlendIn) != 0U &&
              stagger.view.header().blend_in_seconds == 10.0F / 60.0F,
          "pw0_at_stagger blends in over 10 frames at 60 a second");
  const EventStarts se = events_of(stagger.view, a::ClipEventKind::Se);
  require(std::find(se.starts.begin(), se.starts.end(), 26) != se.starts.end() &&
              std::find(se.starts.begin(), se.starts.end(), 38) != se.starts.end(),
          "pw0_at_stagger has SE events at frames 26 and 38");
  require(events_of(stagger.view, a::ClipEventKind::Kak).ended >= 1U,
          "pw0_at_stagger has a KAK event with a start and an end");
  require(events_of(cached_clip(cache, "pw0_stay").view, a::ClipEventKind::Fac).starts ==
              std::vector<std::int32_t>{31, 34, 68, 141, 202, 215, 353, 357},
          "pw0_stay has eight FAC events at frames 31, 34, 68, 141, 202, 215, 353 and 357");

  const Census everything = take_census(cache, kFixturePrefixes);
  require(everything.ids.at(content::AssetKind::Rig) ==
              std::set<std::string>{"remaster.chara.m20.rig", "remaster.chara.pw0.rig",
                                    "remaster.chara.pw5.rig"},
          "three rig assets, PW0's description's, PW5's and M20's, none for the other models");
  const CachedAsset rig_asset =
      cached_asset(cache, std::string(kPw0AuthoredPrefix) + "rig", content::AssetKind::Rig);
  a::RigAssetView rig;
  require(a::decode_rig_asset(rig_asset.payload, rig).error == a::RigAssetError::None,
          "the rig decodes");
  require(rig.layer_count() == 5U, "PW0's rig has five layers");
  require(rig.header().node_count == 41U && rig.header().collider_count == 3U &&
              rig.header().root_count == 9U && rig.root(0).control_point == 6U,
          "PW0's rig has 41 nodes, 3 colliders and 9 roots, root 0 at control point 6");
  // The skeletons of the models the descriptions name carry the rig id and
  // their own control points; control point 6's first point of PW0's is
  // stored as (0.0329306, 1.6491134, -0.0794653).
  for (const std::string_view model : {"model.pw0.mesh", "model.pw1.mesh", "model.pw2.mesh"}) {
    const CachedAsset asset =
        cached_asset(cache, std::string(model) + ".skeleton", content::AssetKind::Skeleton);
    a::SkeletonAssetView view;
    require(a::decode_skeleton_asset(asset.payload, view).error == a::SkeletonAssetError::None &&
                view.rig_id() == "remaster.chara.pw0.rig" && view.control_point_count() > 6U &&
                view.control_point(6).present == 1U,
            std::string(model) + "'s skeleton names PW0's rig and holds control point 6");
  }
  const a::ControlPointRecord point = skeleton.control_point(6);
  require(std::abs(point.points[0] - 0.0329306F) < 1e-6F &&
              std::abs(point.points[1] - 1.6491134F) < 1e-6F &&
              std::abs(point.points[2] - 0.0794653F) < 1e-6F,
          "PW0's control point 6's first point in the engine's space");
  {
    const CachedAsset asset =
        cached_asset(cache, "model.m20.mesh.skeleton", content::AssetKind::Skeleton);
    a::SkeletonAssetView view;
    require(a::decode_skeleton_asset(asset.payload, view).error == a::SkeletonAssetError::None &&
                view.rig_id() == "remaster.chara.m20.rig" && view.control_point_count() == 0U,
            "M20's skeleton names its rig and holds no control point");
  }

  {
    // PW0's deformable groups' streams.
    namespace geometry = bw::geometry;
    const CachedAsset pw0 = cached_asset(cache, kPw0Mesh, content::AssetKind::Mesh);
    geometry::MeshAssetView mesh;
    require(geometry::decode_mesh_asset(pw0.payload, mesh).error == geometry::MeshAssetError::None,
            "PW0's mesh decodes");
    std::size_t deformable = 0;
    for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
      const geometry::MeshGroupRecord group = mesh.group(g);
      const geometry::VertexStreamLayout layout = mesh.layout(group);
      bool slots = false;
      for (std::uint8_t k = 0; k < layout.attribute_count; ++k) {
        slots = slots || layout.attributes[k].attribute == geometry::VertexAttribute::BoneSlots;
      }
      if (!slots && group.morph_set == geometry::kNoMorphSet) {
        continue;
      }
      ++deformable;
      std::vector<geometry::VertexAttribute> first;
      std::uint32_t offset = 0;
      bool ordered = true;
      for (const geometry::VertexAttribute moving :
           {geometry::VertexAttribute::Position, geometry::VertexAttribute::Normal,
            geometry::VertexAttribute::Tangent}) {
        for (std::uint8_t k = 0; k < layout.attribute_count; ++k) {
          const geometry::VertexAttributeDescription& d = layout.attributes[k];
          if (d.attribute == moving) {
            ordered = ordered && d.stream == 0U && d.offset == offset;
            offset += geometry::element_bytes(d.type);
          }
        }
      }
      for (std::uint8_t k = 0; k < layout.attribute_count; ++k) {
        const geometry::VertexAttribute attribute = layout.attributes[k].attribute;
        const bool moving = attribute == geometry::VertexAttribute::Position ||
                            attribute == geometry::VertexAttribute::Normal ||
                            attribute == geometry::VertexAttribute::Tangent;
        ordered = ordered && (moving || layout.attributes[k].stream == 1U);
      }
      require(ordered && layout.streams[0].stride == offset, g,
              "a deformable group: Position, Normal, Tangent in stream 0, the rest in stream 1");
    }
    require(deformable > 0U, "PW0 has deformable groups");
    const auto vertex_colour = [&cache](std::string_view model, std::uint32_t material) {
      const std::string id = std::string(model) + ".material." + std::to_string(material);
      const CachedAsset asset = cached_asset(cache, id, content::AssetKind::Material);
      bw::materials::MaterialAssetView view;
      require(bw::materials::decode_material_asset(asset.payload, view).error ==
                  bw::materials::MaterialAssetError::None,
              "the material decodes: " + id);
      const bw::materials::MaterialAssetView::SwitchLookup found =
          view.find_switch(bw::materials::kVertexColorSwitch);
      return found.found && found.value;
    };
    for (std::uint32_t k = 0; k < mesh.header().material_count; ++k) {
      require(!vertex_colour(kPw0Mesh, k), k, "PW0's material has vertex_color clear");
    }
    const CachedAsset m20_mesh = cached_asset(cache, "model.m20.mesh", content::AssetKind::Mesh);
    geometry::MeshAssetView m20_view;
    require(geometry::decode_mesh_asset(m20_mesh.payload, m20_view).error ==
                geometry::MeshAssetError::None,
            "M20's mesh decodes");
    for (std::uint32_t k = 0; k < m20_view.header().material_count; ++k) {
      require(vertex_colour("model.m20.mesh", k), k, "M20's material has vertex_color set");
    }
  }

  // M20: its material clip's weight tracks and its mesh's track bindings,
  // the TANM chunks of first word 0, the `.t0` ones, to set 0's offsets,
  // and of first word 1, the `.t1` ones, to set 1's.
  const CachedAsset matanim =
      cached_asset(cache, "model.m20.matanim.nocompress.matanim_m20_rotation_l",
                   content::AssetKind::AnimationClip);
  a::ClipAssetView material_clip;
  require(a::decode_clip_asset(matanim.payload, material_clip).error == a::ClipAssetError::None,
          "M20's material clip decodes");
  std::set<std::string> tracks;
  for (std::uint32_t t = 0; t < material_clip.weight_track_count(); ++t) {
    tracks.insert(std::string(material_clip.weight_track_name(t)));
  }
  std::set<std::string> expected;
  for (const char* material : {"Material6", "Material5", "Material4"}) {
    for (const char* track : {".t0.u", ".t0.v", ".t1.u", ".t1.v"}) {
      expected.insert(std::string(material) + track);
    }
  }
  require(material_clip.weight_track_count() == 12U && tracks == expected,
          "M20's material clip has the 12 tracks Material{6,5,4}.t{0,1}.{u,v}");
  const CachedAsset m20 = cached_asset(cache, "model.m20.mesh", content::AssetKind::Mesh);
  bw::geometry::MeshAssetView mesh;
  require(bw::geometry::decode_mesh_asset(m20.payload, mesh).error ==
              bw::geometry::MeshAssetError::None,
          "M20's mesh decodes");
  std::set<std::string> bound;
  for (std::uint32_t b = 0; b < mesh.track_binding_count(); ++b) {
    const std::string track(mesh.track_binding_track(b));
    const std::string set = track.find(".t1.") != std::string::npos ? "1" : "0";
    const std::string_view axis = track.ends_with(".u") ? "u" : "v";
    require(mesh.track_binding_parameter(b) == "texcoord" + set + "_offset_" + std::string(axis),
            "binding " + std::to_string(b) + " of " + track + " names its set's and axis' offset");
    bound.insert(track);
  }
  require(bound == expected, "M20's bindings name the twelve .t0 and .t1 tracks");
  require(mesh.track_binding_count() == 12U, "M20 has " +
                                                 std::to_string(mesh.track_binding_count()) +
                                                 " bindings, one per track per draw");
}

// (conversion.hpp, "Cloth and bodies"; cloth_conversion.hpp, rule 14;
// bodies_asset.hpp; cloth_asset.hpp; mesh_asset.hpp, rule 8) over the six
// player models as the fixture converted them: PW0 to PW3 each have a
// cloth asset that decodes, which holds every piece to a kinematic
// particle (cloth_asset.hpp, rule 9), a mesh naming it, and a bodies asset
// whose bodies are the ones in the garment's reach; PW4, with no garment
// triangle, and PW5, whose description has no garment, have neither and
// their runs failed nothing (the fixture's exit); PW5's skeleton names its
// own rig, which holds a chain driving the sway bones. Alone catches a
// body kept out of reach or one in reach dropped, a piece left without a
// fixed particle, or a model without a garment given cloth or bodies.
void cloth_and_bodies(const Arguments& arguments) {
  require(!arguments.pw0_cache.empty(), "the PW0 cache is given");
  const fs::path& cache = arguments.pw0_cache;
  const auto absent = [&cache](const std::string& id) {
    return !fs::exists(cache / content::asset_relative_path(content::make_asset_id(id).id));
  };
  const std::array<std::pair<std::string_view, std::set<std::string_view>>, 6> models{{
      {"pw0",
       {"HipsBone", "LeftUpLeg", "LeftLeg", "LeftFoot", "RightUpLeg", "RightLeg", "RightFoot"}},
      {"pw1", {"HipsBone", "LeftUpLeg", "LeftLeg", "RightUpLeg", "RightLeg"}},
      {"pw2", {"HipsBone", "Spine", "LeftUpLeg", "RightUpLeg"}},
      {"pw3", {"HipsBone", "LeftUpLeg", "RightUpLeg"}},
      {"pw4", {}},
      {"pw5", {}},
  }};
  for (const auto& [model, reach] : models) {
    const std::string mesh_id = "model." + std::string(model) + ".mesh";
    const CachedAsset mesh_asset = cached_asset(cache, mesh_id, content::AssetKind::Mesh);
    bw::geometry::MeshAssetView mesh;
    require(bw::geometry::decode_mesh_asset(mesh_asset.payload, mesh).error ==
                bw::geometry::MeshAssetError::None,
            mesh_id + " decodes");
    const std::string cloth_id = mesh_id + ".cloth";
    if (reach.empty()) {
      require(mesh.cloth_id().empty() && absent(cloth_id) && absent(mesh_id + ".bodies"),
              mesh_id + " has no garment: no cloth, no bodies and no cloth id");
      continue;
    }
    const CachedAsset skeleton_asset =
        cached_asset(cache, mesh_id + ".skeleton", content::AssetKind::Skeleton);
    bw::animation::SkeletonAssetView skeleton;
    require(bw::animation::decode_skeleton_asset(skeleton_asset.payload, skeleton).error ==
                bw::animation::SkeletonAssetError::None,
            mesh_id + "'s skeleton decodes");
    const CachedAsset bodies_asset =
        cached_asset(cache, mesh_id + ".bodies", content::AssetKind::Bodies);
    bw::cloth::BodiesAssetView bodies;
    require(bw::cloth::decode_bodies_asset(bodies_asset.payload, bodies).error ==
                bw::cloth::BodiesAssetError::None,
            mesh_id + "'s bodies decode");
    std::set<std::string_view> on;
    for (std::uint32_t b = 0; b < bodies.body_count(); ++b) {
      on.insert(skeleton.name(bodies.body(b).bone));
    }
    require(on == reach, mesh_id + "'s bodies are those in the garment's reach");
    require(bodies.collider_triangle_count() > 0U && bodies.collider_vertex_count() > 0U,
            mesh_id + "'s bodies hold a body-surface collider (cloth_conversion.hpp, rule 16)");
    const CachedAsset cloth_asset = cached_asset(cache, cloth_id, content::AssetKind::Cloth);
    bw::cloth::ClothAssetView cloth;
    require(bw::cloth::decode_cloth_asset(cloth_asset.payload, cloth).error ==
                    bw::cloth::ClothAssetError::None &&
                cloth.bodies_id() == mesh_id + ".bodies",
            cloth_id + " decodes, every piece held, and names the bodies");
    // The garment block of PW0's rig, through rule 15 (cloth_conversion.hpp).
    const cc::GarmentConstants garment =
        cc::garment_constants({{0.0F, -6.125F, 0.0F}, 0.25F, {0.3F, 0.45F, 0.3F}, 0.7F, 0.5F});
    const bw::cloth::ClothConstantsRecord& k = cloth.constants();
    require(k.gravity == garment.gravity && k.damping == garment.damping &&
                k.linear_velocity_scale == garment.linear_velocity_scale &&
                k.linear_velocity_noise_slope == garment.linear_velocity_noise_slope &&
                k.linear_velocity_noise_offset == garment.linear_velocity_noise_offset,
            cloth_id + " holds the garment block's values, converted");
    require(mesh.cloth_id() == cloth_id, mesh_id + " names its cloth");
  }
  const CachedAsset skeleton_asset =
      cached_asset(cache, "model.pw5.mesh.skeleton", content::AssetKind::Skeleton);
  bw::animation::SkeletonAssetView skeleton;
  require(bw::animation::decode_skeleton_asset(skeleton_asset.payload, skeleton).error ==
                  bw::animation::SkeletonAssetError::None &&
              skeleton.rig_id() == "remaster.chara.pw5.rig",
          "PW5's skeleton names its own rig");
  const CachedAsset rig_asset =
      cached_asset(cache, "remaster.chara.pw5.rig", content::AssetKind::Rig);
  bw::animation::RigAssetView rig;
  require(bw::animation::decode_rig_asset(rig_asset.payload, rig).error ==
              bw::animation::RigAssetError::None,
          "PW5's rig decodes");
  bool sway = false;
  for (std::uint32_t n = 0; n < rig.header().node_count; ++n) {
    sway = sway || rig.text(rig.node(n).bone).starts_with("zcp_");
  }
  require(sway, "PW5's rig holds a chain driving the sway bones");
}

// ---- a synthetic install ----------------------------------------------------

struct CatalogEntry {
  std::string directory;
  std::string file;
};

// A catalog in rat_index.hpp's framing: sections 0 to 3 empty, section 4
// the file entries, section 5 the string pool with the empty string at 0.
Bytes rat_catalog(std::span<const CatalogEntry> entries) {
  Bytes strings{std::byte{0}};
  const auto add = [&strings](std::string_view text) {
    const auto offset = static_cast<std::uint32_t>(strings.size());
    fx::append_text(strings, text);
    strings.push_back(std::byte{0});
    return offset;
  };
  Bytes files;
  for (const CatalogEntry& entry : entries) {
    fx::append_u32(files, add(entry.directory));
    fx::append_u32(files, add(entry.file));
  }
  Bytes rat(cc::kRatHeaderBytes, std::byte{0});
  for (std::size_t k = 0; k < 4; ++k) {
    rat[k] = static_cast<std::byte>("RAT "[k]);
  }
  const std::array<const Bytes*, 6> sections{nullptr, nullptr, nullptr, nullptr, &files, &strings};
  for (std::size_t s = 0; s < sections.size(); ++s) {
    fx::put_u32(rat, 0x10U + (8U * s), static_cast<std::uint32_t>(rat.size()));
    if (sections[s] != nullptr) {
      fx::put_u32(rat, 0x14U + (8U * s), static_cast<std::uint32_t>(sections[s]->size()));
      rat.insert(rat.end(), sections[s]->begin(), sections[s]->end());
    }
  }
  fx::put_u32(rat, 4, static_cast<std::uint32_t>(rat.size()));
  return rat;
}

// One container of a synthetic install: its path under data/data/stable
// ('/' separators) and its records.
struct SyntheticContainer {
  std::string path;
  std::vector<fx::Record> records;
};
using SyntheticInstall = std::vector<SyntheticContainer>;

constexpr std::string_view kModelPath = "graphics/chara/SX0/model/mesh.cpr";
constexpr std::string_view kMesh = "model.sx0.mesh";
constexpr std::string_view kTextureA = "model.sx0.texture.dds.sx0_a_psd";
constexpr std::string_view kTextureB = "model.sx0.texture.dds.sx0_b_psd";
constexpr std::string_view kSharedTexture = "shared_texture.sx_share.dds.sx_share_psd";
// The texture table's names, as the CALL stores them: material 0's base
// color is A and its normal map B; material 1's base color is the shared
// texture.
constexpr std::array<std::string_view, 3> kTableNames{"model.SX0.texture.dds.sx0_a_psd",
                                                      "model.SX0.texture.dds.sx0_b_psd",
                                                      "shared_texture.SX_Share.dds.sx_share_psd"};
// Positions of synthetic_install's containers.
constexpr std::size_t kModelContainer = 0;
constexpr std::size_t kTableContainer = 1;
constexpr std::size_t kTextureContainer = 2;

fx::Record texture_record(std::string_view qualified_name, Bytes png,
                          Bytes descriptor = fx::dxt1_descriptor()) {
  return {
      "DDS ", "texture.dds", std::string(qualified_name), std::move(png), std::move(descriptor), {},
      {}};
}

// The model of bw/testing/cpr_fixture.hpp (two groups, two materials whose
// slots name the table's three textures, a morph set, no skeleton) created
// by a CALL naming `mesh`.
std::vector<fx::Record> model_records(std::string_view mesh) {
  std::vector<fx::Record> records = fx::build_model(fx::ModelSpec{}).records;
  records.push_back({"CALL", "vfx2.mesh.create", std::string(mesh), {}, {}, {}, {}});
  return records;
}

// The model, its texture table, its texture container of A and B, and a
// shared container holding the third texture the table names.
SyntheticInstall synthetic_install() {
  return {
      {std::string(kModelPath), model_records("model.SX0.mesh")},
      {"graphics/chara/SX0/texture/default.cpr",
       fx::texture_table({cc::kTextureCreateCall, cc::kTableSlot, cc::kDdsSlot}, kTableNames)},
      {"graphics/chara/SX0/texture/texture.cpr",
       {texture_record(kTableNames[0], fx::png_bytes(fx::kPng)),
        texture_record(kTableNames[1], fx::png_bytes(fx::kPng))}},
      {"graphics/chara/shared_texture/SX_Share.cpr",
       {texture_record(kTableNames[2], fx::png_bytes(fx::kPng))}},
  };
}

// Writes every container under `root` and a stable.rat listing exactly them.
content::InstallLocation write_install(const fs::path& root, const SyntheticInstall& install) {
  std::vector<CatalogEntry> entries;
  for (const SyntheticContainer& container : install) {
    write_bytes(root / kStable / container.path, fx::build(container.records));
    const std::size_t slash = container.path.rfind('/');
    std::string directory = container.path.substr(0, slash);
    std::replace(directory.begin(), directory.end(), '/', '\\');
    entries.push_back({std::move(directory), container.path.substr(slash + 1)});
  }
  write_bytes(root / kStable / "stable.rat", rat_catalog(entries));
  content::InstallLocation location{};
  location.path = root;
  location.graphics_containers = static_cast<std::uint32_t>(install.size());
  return location;
}

fs::path cached_path(const fs::path& cache, std::string_view id) {
  return cache / content::asset_relative_path(content::make_asset_id(id).id);
}

std::map<std::string, Bytes> snapshot(const fs::path& cache) {
  std::map<std::string, Bytes> files;
  for (const fs::directory_entry& entry : fs::recursive_directory_iterator(cache)) {
    if (entry.is_regular_file()) {
      files[fs::relative(entry.path(), cache).generic_string()] = read_bytes(entry.path());
    }
  }
  return files;
}

struct Identity {
  std::string id{};
  content::AssetKind kind{};
};

// (conversion.hpp, run_conversion: Determinism, Parallel, Incremental, Write;
// Input hash) over the synthetic install: two fresh caches converted with one
// worker and with the hardware's count are byte-identical file by file,
// record included; a rerun skips every asset; then each row changes one
// input and the next run rewrites exactly the assets whose hash covers it,
// counted by the report as converted and the rest as skipped. A row that
// changes the install leaves every other file's bytes as they were and
// changes the rewritten ones; a row that damages the cache leaves the whole
// cache as it was before the damage. The rows: a base color texture's PNG
// (that texture and its material), a normal map's PNG (that texture, not the
// material it is the normal map of), a base color record's
// descriptor alone (that texture and the material it is the base color of),
// a vertex buffer byte (the mesh and its morph set, not its materials),
// the case of a texture-table name (every material, not the mesh), a cached
// file carrying another format version or not parsing (that file), a
// material whose unmapped fields file is missing or does not parse (that
// material), and each texture pipeline option (every texture). A rerun that
// skips every material reports the same unmapped fields.
void incremental_reconverts_dependents(const Arguments& arguments) {
  const ScratchTree tree(arguments.scratch, "incremental_reconverts_dependents");
  SyntheticInstall source = synthetic_install();
  const content::InstallLocation install = write_install(tree.root() / "install", source);
  const fs::path cache_a = tree.root() / "cache_a";
  const fs::path cache_b = tree.root() / "cache_b";
  const cc::ConvertResult first = convert(install, cache_a, {}, 1);
  convert(install, cache_b, {}, 0);
  const std::map<std::string, Bytes> a = snapshot(cache_a);
  require(a.size() > 1U && a == snapshot(cache_b), "byte-identical across worker counts");
  const std::uint64_t assets = first.report.converted;
  std::map<std::string, Identity> identities;
  for (const auto& [path, file] : a) {
    if (path != content::kConvertedCacheRecordFile && !is_unmapped_file(path)) {
      const content::CookedParse parse = content::parse_cooked_header(file);
      require(parse.ok(), "a cached asset parses: " + path);
      identities[path] = {std::string(content::cooked_id(file, parse.header)), parse.header.kind};
    }
  }
  require(assets == identities.size(), "every cooked file is a converted asset");

  const cc::ConvertResult rerun = convert(install, cache_a, {}, 0);
  require(rerun.report.converted == 0U && rerun.report.skipped_unchanged == assets,
          "an unchanged rerun skips every asset");
  require(std::equal(rerun.report.unmapped.begin(), rerun.report.unmapped.end(),
                     first.report.unmapped.begin(), first.report.unmapped.end(),
                     [](const cc::UnmappedCount& x, const cc::UnmappedCount& y) {
                       return x.field == y.field && x.count == y.count;
                     }),
          "the skipping rerun reports the same unmapped fields");

  const std::string material_0 = std::string(kMesh) + ".material.0";
  const std::string material_1 = std::string(kMesh) + ".material.1";
  const std::string shapes_id = std::string(kMesh) + ".shapes.0";
  const auto unmapped_of = [&cache_a](std::string_view id) {
    fs::path path = cached_path(cache_a, id);
    path += cc::kUnmappedFieldsSuffix;
    return path;
  };
  const auto rewrite_install = [&] { write_install(install.path, source); };
  cc::TexturePipelineOptions uber{};
  uber.bc7_uber_level = uber.bc7_uber_level == 0U ? 1U : uber.bc7_uber_level - 1U;
  cc::TexturePipelineOptions uber_and_green = uber;
  uber_and_green.normal_green = cc::NormalMapConvention::FlipGreen;

  struct Change {
    std::string_view name;
    std::function<void()> apply;
    std::function<bool(const Identity&)> rewrites;
    cc::TexturePipelineOptions texture;
    // The row damages the cache rather than changing the install.
    bool damages_cache{};
    // Files the change removes that the run writes again.
    std::size_t restored{};
  };
  const std::vector<Change> changes{
      {"a base color texture's PNG",
       [&] {
         source[kTextureContainer].records = {
             texture_record(kTableNames[0], fx::png_bytes(fx::kSecondPng)),
             texture_record(kTableNames[1], fx::png_bytes(fx::kPng))};
         rewrite_install();
       },
       [&](const Identity& asset) { return asset.id == kTextureA || asset.id == material_0; },
       {}},
      {"a normal map's PNG",
       [&] {
         source[kTextureContainer].records = {
             texture_record(kTableNames[0], fx::png_bytes(fx::kSecondPng)),
             texture_record(kTableNames[1], fx::png_bytes(fx::kSecondPng))};
         rewrite_install();
       },
       [&](const Identity& asset) { return asset.id == kTextureB; },
       {}},
      {"a base color record's descriptor",
       [&] {
         Bytes linear = fx::dxt1_descriptor();
         fx::put_u32(linear, 28, 0x84000002U); // sign 0 (unsigned) in place of 3 (gamma)
         source[kTextureContainer].records = {
             texture_record(kTableNames[0], fx::png_bytes(fx::kSecondPng), linear),
             texture_record(kTableNames[1], fx::png_bytes(fx::kSecondPng))};
         rewrite_install();
       },
       [&](const Identity& asset) { return asset.id == kTextureA || asset.id == material_0; },
       {}},
      {"a vertex buffer byte",
       [&] {
         fx::Record& vertices = source[kModelContainer].records[1];
         require(vertices.short_name == "vertex_000.bin", "the first vertex buffer record");
         vertices.payload[0] ^= std::byte{1};
         rewrite_install();
       },
       [&](const Identity& asset) { return asset.id == kMesh || asset.id == shapes_id; },
       {}},
      {"a texture-table name's case",
       [&] {
         std::array<std::string_view, 3> names = kTableNames;
         names[0] = "model.sx0.texture.dds.sx0_a_psd";
         source[kTableContainer].records =
             fx::texture_table({cc::kTextureCreateCall, cc::kTableSlot, cc::kDdsSlot}, names);
         rewrite_install();
       },
       [](const Identity& asset) { return asset.kind == content::AssetKind::Material; },
       {}},
      {"a cached file of another format version",
       [&] {
         Bytes file = read_bytes(cached_path(cache_a, kMesh));
         fx::put_u32(file, 4, content::kCookedFormatVersion + 1U);
         write_bytes(cached_path(cache_a, kMesh), file);
       },
       [&](const Identity& asset) { return asset.id == kMesh; },
       {},
       true},
      {"a cached file that does not parse",
       [&] {
         Bytes file = read_bytes(cached_path(cache_a, shapes_id));
         file.resize(10);
         write_bytes(cached_path(cache_a, shapes_id), file);
       },
       [&](const Identity& asset) { return asset.id == shapes_id; },
       {},
       true},
      {"a material whose unmapped fields file is missing or does not parse",
       [&] {
         fs::remove(unmapped_of(material_0));
         const std::string_view text = "no tab";
         write_bytes(unmapped_of(material_1), std::as_bytes(std::span(text)));
       },
       [&](const Identity& asset) { return asset.id == material_0 || asset.id == material_1; },
       {},
       true,
       1},
      {"the BC7 uber level", [] {},
       [](const Identity& asset) { return asset.kind == content::AssetKind::Texture; }, uber},
      {"the green convention", [] {},
       [](const Identity& asset) { return asset.kind == content::AssetKind::Texture; },
       uber_and_green},
  };
  for (std::size_t row = 0; row < changes.size(); ++row) {
    const Change& change = changes[row];
    const std::map<std::string, Bytes> undamaged = snapshot(cache_a);
    change.apply();
    const std::map<std::string, Bytes> before = snapshot(cache_a);
    const cc::ConvertResult result = convert(install, cache_a, {}, 0, change.texture);
    const std::map<std::string, Bytes> after = snapshot(cache_a);
    require(after.size() == before.size() + change.restored, row,
            "no file appears or disappears but the ones the change removed");
    std::uint64_t expected = 0;
    for (const auto& [path, identity] : identities) {
      const bool rewritten = change.rewrites(identity);
      expected += rewritten ? 1U : 0U;
      if (!change.damages_cache) {
        require((after.at(path) != before.at(path)) == rewritten, row,
                std::string(change.name) + (rewritten ? " rewrites " : " leaves untouched ") +
                    identity.id);
      }
    }
    if (change.damages_cache) {
      require(after == undamaged, row,
              std::string(change.name) + ": the cache is as it was before the damage");
    }
    require(expected > 0U, row, "the change concerns an asset");
    require(result.report.converted == expected &&
                result.report.skipped_unchanged == assets - expected,
            row, std::string(change.name) + ": the report counts the rewritten and the skipped");
  }
}

// (conversion.hpp, Ids: a texture record by its qualified name; material
// slots resolved through every record the run indexed) over the synthetic
// install, converted with no prefix: material 1's base color slot resolves to
// the texture of the shared container its table names, and that texture is
// written.
void shared_texture_resolves(const Arguments& arguments) {
  const ScratchTree tree(arguments.scratch, "shared_texture_resolves");
  const content::InstallLocation install =
      write_install(tree.root() / "install", synthetic_install());
  const fs::path cache = tree.root() / "cache";
  convert(install, cache, {}, 0);
  const Bytes file = read_bytes(cached_path(cache, std::string(kMesh) + ".material.1"));
  const content::CookedParse parse = content::parse_cooked_header(file);
  bw::materials::MaterialAssetView material;
  require(parse.ok() && bw::materials::decode_material_asset(
                            content::cooked_payload(file, parse.header), material)
                                .error == bw::materials::MaterialAssetError::None,
          "material 1 decodes");
  require(material.find_texture(bw::materials::kBaseColorTexture).id == kSharedTexture,
          "its base color is the shared texture");
  require(content::parse_cooked_header(read_bytes(cached_path(cache, kSharedTexture))).ok(),
          "the shared texture is written");
}

// (conversion.hpp, Ids: collision; Report: failed with id and reason;
// Parallel: sorted by id) over the synthetic install and two more model
// containers whose CALLs name the same mesh id: the first converts, every
// asset of each later one is a failed row naming the container that holds
// the id first, and the rows are in id order, which two jobs failing the
// same ids reach only by sorting. Alone catches a later container
// overwriting the first without a failure.
void collision_fails_second_container(const Arguments& arguments) {
  const ScratchTree tree(arguments.scratch, "collision_fails_second_container");
  SyntheticInstall containers = synthetic_install();
  containers.push_back({"graphics/chara/SX1/model/mesh.cpr", model_records("model.SX0.mesh")});
  containers.push_back({"graphics/chara/SX2/model/mesh.cpr", model_records("model.SX0.mesh")});
  const content::InstallLocation install = write_install(tree.root() / "install", containers);
  const cc::ConvertResult result =
      cc::run_conversion(options_for(tree.root() / "cache", kMesh, 0), install);
  require(result.ok(), "the run with a colliding model completes: " + result.detail);
  require(result.report.converted > 1U, "the first model's assets convert");
  require(result.report.failed.size() == 2U * result.report.converted,
          "every asset of each later model is a failed row");
  require(std::is_sorted(
              result.report.failed.begin(), result.report.failed.end(),
              [](const cc::FailedAsset& x, const cc::FailedAsset& y) { return x.id < y.id; }),
          "the failed rows are in id order");
  const std::string first = std::string(kStable) + "/" + std::string(kModelPath);
  for (const cc::FailedAsset& failed : result.report.failed) {
    require(failed.id.starts_with(kMesh) && failed.reason.find(first) != std::string::npos,
            "a failed row names the container holding the id first: " + failed.reason);
  }
}

// The model under graphics/chara/<dir>, created as model.<dir>.mesh, with its
// texture table of `names` (material 0's base color, its normal map,
// material 1's base color) and its texture container of `textures`.
void add_model(SyntheticInstall& install, const std::string& dir,
               const std::array<std::string, 3>& names, std::vector<fx::Record> textures) {
  const std::string root = "graphics/chara/" + dir;
  install.push_back({root + "/model/mesh.cpr", model_records("model." + dir + ".mesh")});
  const std::array<std::string_view, 3> table{names[0], names[1], names[2]};
  install.push_back(
      {root + "/texture/default.cpr",
       fx::texture_table({cc::kTextureCreateCall, cc::kTableSlot, cc::kDdsSlot}, table)});
  install.push_back({root + "/texture/texture.cpr", std::move(textures)});
}

// (conversion.hpp, run_conversion: Materials; Write; Report;
// material_mapping.hpp, BlendMarkerUnknown) over the synthetic install and
// three more models, one material per case. Each fails naming which, writes
// no asset and is not counted converted: a base color record that is a cube
// (SX1 material 0), one no container holds (SX1 material 1, refused when its
// slot resolves), one whose descriptor the texture plan refuses (SX2
// material 0), one whose PNG does not decode (SX2 material 1), an SRS tag
// that is no marker (SX3 material 0), and a directory where SX0 material 0's
// unmapped fields file goes. The run's other materials convert, among them
// SX3 material 1, whose base record holds half texels whose pairs of pixels
// have alpha 0 and 255: Opaque, not Masked.
void material_base_color_record_failures(const Arguments& arguments) {
  const ScratchTree tree(arguments.scratch, "material_base_color_record_failures");
  SyntheticInstall source = synthetic_install();
  const auto names = [](const std::string& dir) {
    const std::string stem = "model." + dir + ".texture.dds.";
    return std::array<std::string, 3>{stem + "a", stem + "b", stem + "c"};
  };
  const Bytes png = fx::png_bytes(fx::kPng);
  Bytes cube = fx::dxt1_descriptor();
  fx::put_u32(cube, 48, 0x0027CE00U); // dimension 3
  Bytes signed_dxt1 = fx::dxt1_descriptor();
  fx::put_u32(signed_dxt1, 28, 0x84000156U); // sign 85 on DXT1
  Bytes half = signed_dxt1;
  fx::put_u32(half, 32, 0x0025C05DU); // 16_16_16_16_EXPAND
  fx::put_u32(half, 36, 0U);          // 1 x 1, half the PNG's width
  const std::array<std::string, 3> sx1 = names("SX1");
  add_model(source, "SX1", sx1,
            {{"DDSC", "texture.dds", sx1[0], png, cube, {}, {png, png, png, png, png}},
             texture_record(sx1[1], png)});
  const std::array<std::string, 3> sx2 = names("SX2");
  add_model(source, "SX2", sx2,
            {texture_record(sx2[0], png, signed_dxt1), texture_record(sx2[1], png),
             texture_record(sx2[2], fx::text_bytes("not a png"))});
  const std::array<std::string, 3> sx3 = names("SX3");
  add_model(source, "SX3", sx3,
            {texture_record(sx3[0], png), texture_record(sx3[1], png),
             texture_record(sx3[2], fx::png_bytes(fx::kAlphaPng), half)});
  // SX3's model: material 0's SRS tag BTAD (stored last-first) becomes XXXX.
  Bytes& header = source[source.size() - 3].records[0].payload;
  const Bytes btad = fx::text_bytes("DATB");
  const auto at = std::search(header.begin(), header.end(), btad.begin(), btad.end());
  require(at != header.end(), "SX3's header holds the SRS tag");
  std::fill_n(at, 4, std::byte{'X'});
  const content::InstallLocation install = write_install(tree.root() / "install", source);
  const fs::path cache = tree.root() / "cache";
  fs::path unmapped = cached_path(cache, std::string(kMesh) + ".material.0");
  unmapped += cc::kUnmappedFieldsSuffix;
  fs::create_directories(unmapped);

  const cc::ConvertResult result = cc::run_conversion(options_for(cache, {}, 0), install);
  require(result.ok(), "the run completes: " + result.detail);
  std::map<std::string, std::string> failed;
  for (const cc::FailedAsset& f : result.report.failed) {
    failed[f.id] = f.reason;
  }
  const std::array<std::pair<std::string_view, std::string_view>, 6> cases{{
      {"model.sx1.mesh.material.0", "2D"},
      {"model.sx1.mesh.material.1", "TextureMissing"},
      {"model.sx2.mesh.material.0", "SignUnsupported"},
      {"model.sx2.mesh.material.1", "png"},
      {"model.sx3.mesh.material.0", "BlendMarkerUnknown XXXX"},
      {"model.sx0.mesh.material.0", "unmapped fields file"},
  }};
  for (std::size_t i = 0; i < cases.size(); ++i) {
    const auto found = failed.find(std::string(cases[i].first));
    require(found != failed.end() && found->second.find(cases[i].second) != std::string::npos &&
                !fs::exists(cached_path(cache, cases[i].first)),
            i,
            std::string(cases[i].first) + " fails naming " + std::string(cases[i].second) +
                " and writes no asset");
  }
  std::uint64_t written = 0;
  for (const fs::directory_entry& entry : fs::recursive_directory_iterator(cache)) {
    written += entry.is_regular_file() && !is_unmapped_file(entry.path()) &&
                       entry.path().filename() != content::kConvertedCacheRecordFile
                   ? 1U
                   : 0U;
  }
  require(result.report.converted == written, "converted counts the assets written alone");
  require(fs::exists(cached_path(cache, std::string(kMesh) + ".material.1")),
          "the run's other materials convert");
  const Bytes file = read_bytes(cached_path(cache, "model.sx3.mesh.material.1"));
  const content::CookedParse parse = content::parse_cooked_header(file);
  bw::materials::MaterialAssetView material;
  require(parse.ok() && bw::materials::decode_material_asset(
                            content::cooked_payload(file, parse.header), material)
                                .error == bw::materials::MaterialAssetError::None,
          "the half-texel material decodes");
  const auto blend = material.find_scalar(bw::materials::kBlendModeParameter);
  require(blend.found &&
              blend.value == static_cast<float>(static_cast<int>(bw::materials::BlendMode::Opaque)),
          "a half-texel base converts Opaque");
}

// (conversion.hpp, InputHasher and Input hash: the mesh's items) over the
// synthetic install: the mesh's input hash from the revision text, header.bin,
// the buffer records its VTXS, VTX and IDX chunks name in document order and
// the shapeoffset record its VTXS names equals the hash its cooked file
// carries.
void input_hash_from_items(const Arguments& arguments) {
  const ScratchTree tree(arguments.scratch, "input_hash_from_items");
  const SyntheticInstall source = synthetic_install();
  const content::InstallLocation install = write_install(tree.root() / "install", source);
  const fs::path cache = tree.root() / "cache";
  convert(install, cache, kMesh, 0);
  const std::vector<fx::Record>& records = source[kModelContainer].records;
  cc::InputHasher hasher(content::AssetKind::Mesh, kMesh);
  hasher.add_text("mesh-conversion " + std::to_string(cc::kMeshConversionRevision));
  for (const std::string_view name :
       {"header.bin", "shapevertex_000.bin", "vertex_000.bin", "index_000.bin", "vertex_001.bin",
        "index_001.bin", "shapeoffset_000.bin"}) {
    const auto record = std::find_if(records.begin(), records.end(),
                                     [name](const fx::Record& r) { return r.short_name == name; });
    require(record != records.end(), "the fixture holds " + std::string(name));
    hasher.add(record->payload);
  }
  const Bytes file = read_bytes(cached_path(cache, kMesh));
  const content::CookedParse parse = content::parse_cooked_header(file);
  require(parse.ok() && parse.header.input_hash == hasher.finish(),
          "the mesh's input hash is the hash of its items");
}

using Scenario = bw::testing::Scenario<Arguments>;
constexpr std::array kScenarios{
    Scenario{"pw0_counts", &pw0_counts},
    Scenario{"pw0_animation", &pw0_animation},
    Scenario{"cloth_and_bodies", &cloth_and_bodies},
    Scenario{"incremental_reconverts_dependents", &incremental_reconverts_dependents},
    Scenario{"shared_texture_resolves", &shared_texture_resolves},
    Scenario{"collision_fails_second_container", &collision_fails_second_container},
    Scenario{"material_base_color_record_failures", &material_base_color_record_failures},
    Scenario{"input_hash_from_items", &input_hash_from_items},
};

} // namespace

int main(int argc, char** argv) {
  return bw::testing::run_scenario(
      argc, argv, kScenarios, "<scratch directory> [<install root> <PW0 cache>]",
      [](std::span<char* const> rest, Arguments& arguments) {
        if ((rest.size() != 1U && rest.size() != 3U) || std::string_view(rest[0]).empty()) {
          return false;
        }
        arguments.scratch = rest[0];
        if (rest.size() == 3U) {
          arguments.install = rest[1];
          arguments.pw0_cache = rest[2];
        }
        return true;
      });
}

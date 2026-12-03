// Integration test: bw/content_converter/conversion.hpp's
// run_character_import over a tiny export tree it writes into
// <scratch>/<scenario>.tmp from the character import's fixture
// (bw/testing/glb_fixture.hpp), removed before and after; no game data.
// player_sources reads the cache the CTest fixture pw0_cache imported once
// from the exported characters with --animations.
#include "bw/animation/bound_rig.hpp"
#include "bw/animation/clip_asset.hpp"
#include "bw/animation/clip_set_asset.hpp"
#include "bw/animation/layers.hpp"
#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/rig_asset.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/install.hpp"
#include "bw/content/layers.hpp"
#include "bw/content/loader.hpp"
#include "bw/content_converter/conversion.hpp"
#include "bw/testing/glb_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace cc = bw::content_converter;
namespace content = bw::content;
namespace glb = bw::testing::glb;
using bw::testing::require;
using Bytes = std::vector<std::byte>;

struct Arguments {
  fs::path scratch{};
  // player_sources only: the imported cache.
  fs::path cache{};
};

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

std::map<std::string, Bytes> snapshot(const fs::path& cache) {
  std::map<std::string, Bytes> files;
  for (const fs::directory_entry& entry : fs::recursive_directory_iterator(cache)) {
    if (entry.is_regular_file()) {
      files[fs::relative(entry.path(), cache).generic_string()] = read_bytes(entry.path());
    }
  }
  return files;
}

// One draw of one bone, a base colour and a normal map; the two images
// differ by costume so no two costumes share bytes.
glb::Model tiny_model(std::uint8_t shade) {
  glb::Model model;
  model.joints = {{"root", -1}, {"tip", 0, {0.0F, 1.0F, 0.0F}}};
  model.images = {glb::png_rgba(4, 4, std::vector<std::uint8_t>(64, shade)),
                  glb::png_rgba(4, 4, std::vector<std::uint8_t>(64, 128))};
  glb::Primitive draw;
  draw.material = "MI_X_draw_00";
  draw.base_image = 0;
  draw.normal_image = 1;
  for (const std::array<float, 3> p :
       {std::array{0.0F, 0.0F, 0.0F}, std::array{1.0F, 0.0F, 0.0F}, std::array{0.0F, 1.0F, 0.0F}}) {
    glb::Vertex v;
    v.position = p;
    v.uv = {p[0], p[1]};
    v.stored_tangent = {1.0F, 0.0F, 0.0F};
    v.joints = {1, 0, 0, 0};
    draw.vertices.push_back(v);
  }
  draw.indices = {0, 1, 2};
  model.primitives = {draw};
  return model;
}

std::vector<glb::Record> tiny_records(std::string_view costume, float spcc) {
  glb::Record record{
      0,
      false,
      0,
      {{"BTX0", std::string(costume) + "_body"}, {"NMAP", std::string(costume) + "_body_n"}}};
  record.spcc = {spcc, 0.1F};
  return {record};
}

// Writes the six costumes and the clip table under `exports`.
void write_exports(const fs::path& exports, float pw3_spcc) {
  for (std::uint32_t n = 0; n < cc::kCostumeCount; ++n) {
    const std::string upper = "PW" + std::to_string(n);
    const fs::path directory = exports / "out" / upper / "export";
    write_bytes(directory / ("SK_" + upper + ".glb"),
                glb::build(tiny_model(static_cast<std::uint8_t>(40U * n))));
    write_bytes(
        directory / "materials.json",
        glb::bytes_of(glb::materials_json(tiny_records(upper, n == 3U ? pw3_spcc : 40.0F))));
  }
  write_bytes(exports / "out" / "clips" / "PW0" / "export" / "clips.json",
              glb::bytes_of(glb::clips_json({"root", "tip"})));
}

// The worker count of a run.
struct RunSettings {
  std::uint32_t threads{};
};

cc::ImportOptions options_for(const fs::path& exports, const fs::path& cache,
                              RunSettings settings) {
  cc::ImportOptions options;
  options.exports = exports;
  options.install = exports;
  options.output = cache;
  options.threads = settings.threads;
  return options;
}

// The relative paths whose bytes differ between two snapshots, or that one
// holds and the other does not.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::vector<std::string> changed(const std::map<std::string, Bytes>& before,
                                 const std::map<std::string, Bytes>& after) {
  std::vector<std::string> paths;
  for (const auto& [path, bytes] : after) {
    const auto found = before.find(path);
    if (found == before.end() || found->second != bytes) {
      paths.push_back(path);
    }
  }
  for (const auto& [path, bytes] : before) {
    if (!after.contains(path)) {
      paths.push_back(path);
    }
  }
  return paths;
}

// (conversion.hpp, import-characters: Inputs, Input hash; Incremental,
// Parallel, Determinism, Record): two fresh caches written with one worker
// and with four are byte-identical file by file, record included; a rerun
// rewrites nothing; a changed material record of one costume rewrites that
// costume's mesh, skeleton and material (with its unmapped fields file)
// and no texture; a costume that fails over a valid cache leaves it no
// completion record; a missing export file is ExportsIncomplete before
// anything is written.
void cache_dependencies(const Arguments& arguments) {
  const ScratchTree tree(arguments.scratch, "cache_dependencies");
  const fs::path exports = tree.root() / "exports";
  write_exports(exports, 40.0F);
  content::InstallLocation install{};
  install.path = exports;
  install.graphics_containers = 7;

  const fs::path one = tree.root() / "one";
  const fs::path four = tree.root() / "four";
  const cc::ConvertResult first = cc::run_character_import(options_for(exports, one, {1}), install);
  require(first.ok() && first.report.failed.empty(), "the tiny exports import: " + first.detail);
  // Per costume: mesh, skeleton, one material, two textures.
  require(first.report.converted == std::uint64_t{5} * cc::kCostumeCount, "every asset written");
  require(cc::run_character_import(options_for(exports, four, {4}), install).ok(),
          "the four-worker run");
  const std::map<std::string, Bytes> base = snapshot(one);
  require(base == snapshot(four), "one worker and four write the same bytes");
  require(base.contains(std::string(content::kConvertedCacheRecordFile)), "the record written");

  const cc::ConvertResult again = cc::run_character_import(options_for(exports, one, {2}), install);
  require(again.ok() && again.report.converted == 0U &&
              again.report.skipped_unchanged == std::uint64_t{5} * cc::kCostumeCount &&
              snapshot(one) == base,
          "an unchanged rerun rewrites nothing");

  write_exports(exports, 30.0F);
  const cc::ConvertResult record =
      cc::run_character_import(options_for(exports, one, {2}), install);
  const std::vector<std::string> by_record = changed(base, snapshot(one));
  require(record.ok() && record.report.converted == 3U, "three assets of one costume rewritten");
  for (const std::string& path : by_record) {
    require(path.starts_with("model/pw3/mesh"), "only PW3's mesh, skeleton and material: " + path);
  }
  require(by_record.size() == 4U,
          "the mesh, skeleton and material files and the material's unmapped fields file");

  write_bytes(exports / "out" / "PW2" / "export" / "SK_PW2.glb", glb::bytes_of("not a glb"));
  const cc::ConvertResult broken =
      cc::run_character_import(options_for(exports, one, {2}), install);
  require(!broken.report.failed.empty() && !fs::exists(one / content::kConvertedCacheRecordFile),
          "a failed costume over a valid cache leaves no completion record");

  fs::remove(exports / "out" / "PW5" / "export" / "materials.json");
  const fs::path empty = tree.root() / "empty";
  const cc::ConvertResult missing =
      cc::run_character_import(options_for(exports, empty, {1}), install);
  require(missing.error == cc::ConvertError::ExportsIncomplete &&
              missing.detail.find("PW5") != std::string::npos && !fs::exists(empty),
          "a missing export file stops the run before anything is written");
}

// ---- the imported characters ---------------------------------------------------

namespace anim = bw::animation;

content::AssetHandle load(const content::Loader& loader, std::string_view id,
                          content::AssetKind kind) {
  content::LoadResult loaded = loader.load(content::make_asset_id(id).id, kind);
  require(loaded.ok(), std::string(id) + " loads: " + content::load_failure_text(loaded.failure));
  return std::move(loaded.handle);
}

// Bone b's translation in its parent's frame from model-space rows of three
// by four: inverse(M_p) * (t_b - t_p), M_p the parent's three-by-three.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
std::array<double, 3> local_translation(std::span<const float> model, std::size_t parent,
                                        std::size_t bone) {
  const auto m = [&](std::size_t r, std::size_t c) {
    return static_cast<double>(model[(parent * 12U) + (r * 4U) + c]);
  };
  const std::array<double, 3> d{static_cast<double>(model[(bone * 12U) + 3U]) - m(0, 3),
                                static_cast<double>(model[(bone * 12U) + 7U]) - m(1, 3),
                                static_cast<double>(model[(bone * 12U) + 11U]) - m(2, 3)};
  const double det = (m(0, 0) * ((m(1, 1) * m(2, 2)) - (m(1, 2) * m(2, 1)))) -
                     (m(0, 1) * ((m(1, 0) * m(2, 2)) - (m(1, 2) * m(2, 0)))) +
                     (m(0, 2) * ((m(1, 0) * m(2, 1)) - (m(1, 1) * m(2, 0))));
  const std::array<std::array<double, 3>, 3> inverse{{
      {((m(1, 1) * m(2, 2)) - (m(1, 2) * m(2, 1))) / det,
       ((m(0, 2) * m(2, 1)) - (m(0, 1) * m(2, 2))) / det,
       ((m(0, 1) * m(1, 2)) - (m(0, 2) * m(1, 1))) / det},
      {((m(1, 2) * m(2, 0)) - (m(1, 0) * m(2, 2))) / det,
       ((m(0, 0) * m(2, 2)) - (m(0, 2) * m(2, 0))) / det,
       ((m(0, 2) * m(1, 0)) - (m(0, 0) * m(1, 2))) / det},
      {((m(1, 0) * m(2, 1)) - (m(1, 1) * m(2, 0))) / det,
       ((m(0, 1) * m(2, 0)) - (m(0, 0) * m(2, 1))) / det,
       ((m(0, 0) * m(1, 1)) - (m(0, 1) * m(1, 0))) / det},
  }};
  std::array<double, 3> out{};
  for (std::size_t r = 0; r < 3; ++r) {
    out.at(r) = (inverse.at(r)[0] * d[0]) + (inverse.at(r)[1] * d[1]) + (inverse.at(r)[2] * d[2]);
  }
  return out;
}

// (player.hpp, contract 1 and add_clip, add_set: compatible sources;
// model_scene.hpp, 1b and 1c, the pose a source gives): for each of the six
// imported costumes the skeleton names its rig, the rig binds to that
// costume's own skeleton, and a player made from them accepts every
// imported clip and the authored set; with pw0_stand_l on the base layer
// for half a second, a bone the clips do not animate keeps that costume's
// own rest under its parent. Alone catches a valid import whose rig, set or
// clip references, bone hash or per-costume rest fail when connected.
void player_sources(const Arguments& arguments) {
  const content::OpenLayersResult opened =
      content::open_layers(std::nullopt, std::nullopt, arguments.cache);
  require(opened.ok(), "the imported layer opens: " + opened.detail);
  const content::Loader loader(opened.layers);
  std::vector<std::string> clip_ids;
  for (const fs::directory_entry& entry :
       fs::directory_iterator(arguments.cache / "model" / "pw0" / "motion" / "compress")) {
    clip_ids.push_back("model.pw0.motion.compress." + entry.path().stem().string());
  }
  std::sort(clip_ids.begin(), clip_ids.end());
  require(clip_ids.size() == 161U, "the 161 clips: " + std::to_string(clip_ids.size()));
  // The files and their views outlive every player (player.hpp, contract 1).
  std::vector<content::AssetHandle> clip_files;
  std::vector<anim::ClipAssetView> clip_views(clip_ids.size());
  for (std::size_t c = 0; c < clip_ids.size(); ++c) {
    clip_files.push_back(load(loader, clip_ids[c], content::AssetKind::AnimationClip));
    require(anim::decode_clip_asset(clip_files.back().payload(), clip_views[c]).error ==
                anim::ClipAssetError::None,
            clip_ids[c] + " decodes");
  }
  for (std::uint32_t n = 0; n < cc::kCostumeCount; ++n) {
    const std::string costume = "pw" + std::to_string(n);
    const content::AssetHandle skeleton_file =
        load(loader, "model." + costume + ".mesh.skeleton", content::AssetKind::Skeleton);
    anim::SkeletonAssetView skeleton_view;
    require(anim::decode_skeleton_asset(skeleton_file.payload(), skeleton_view).error ==
                anim::SkeletonAssetError::None,
            costume + ": the skeleton decodes");
    const std::string rig_id(skeleton_view.rig_id());
    require(rig_id == (n == 5U ? "remaster.chara.pw5.rig" : "remaster.chara.pw0.rig"),
            std::string(costume).append(": the skeleton names its rig: ").append(rig_id));
    anim::Skeleton skeleton;
    require(anim::make_skeleton(skeleton_view, skeleton).ok(), costume + ": make_skeleton");
    const content::AssetHandle rig_file = load(loader, rig_id, content::AssetKind::Rig);
    anim::RigAssetView rig_view;
    require(anim::decode_rig_asset(rig_file.payload(), rig_view).error == anim::RigAssetError::None,
            costume + ": the rig decodes");
    anim::BoundRig bound;
    const anim::RigBindFailure bound_failure = anim::bind_rig(rig_view, skeleton, bound);
    require(bound_failure.ok(), costume + ": the rig binds: " + bound_failure.name);
    anim::Player player;
    require(anim::create_player(skeleton, bound.view, player).ok(), costume + ": the player");
    std::map<std::string, anim::SourceId> sources;
    for (std::size_t c = 0; c < clip_ids.size(); ++c) {
      anim::SourceId source{};
      require(player.add_clip(clip_views[c], source) == anim::PlayerError::None,
              std::string(costume).append(": the player accepts ").append(clip_ids[c]));
      sources[clip_ids[c]] = source;
    }
    const content::AssetHandle set_file =
        load(loader, "remaster.chara.pw0.set.shoot_walk", content::AssetKind::ClipSet);
    anim::ClipSetAssetView set;
    require(anim::decode_clip_set_asset(set_file.payload(), set).error ==
                anim::ClipSetAssetError::None,
            "the set decodes");
    std::vector<anim::SourceId> samples;
    for (std::uint32_t s = 0; s < set.sample_count(); ++s) {
      const auto found = sources.find(std::string(set.clip_id(s)));
      require(found != sources.end(), "the set's sample names an imported clip");
      samples.push_back(found->second);
    }
    anim::SourceId set_source{};
    require(player.add_set(set, samples, set_source) == anim::PlayerError::None,
            costume + ": the player accepts the set");

    const std::optional<std::uint32_t> base = bound.view.find_layer("base");
    if (!base.has_value()) {
      require(false, costume + ": the rig's base layer");
      return;
    }
    anim::PlayRequest play{};
    play.layer = *base;
    play.source = sources.at("model.pw0.motion.compress.pw0_stand_l");
    play.looping = true;
    require(player.request(play).ok(), costume + ": stand plays");
    player.advance(0.5F);
    constexpr std::array<float, 12> kIdentity{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    player.evaluate(kIdentity);
    const anim::Publication published = player.publication();
    // A bone no clip animates under a parent no clip animates either: the
    // clips' animated bones are bones 0 to 84, so the first bone after 85
    // whose parent is at or after 85.
    std::size_t tail = 86;
    while (tail < skeleton.bone_count() && skeleton.parents[tail] < 85) {
      ++tail;
    }
    require(tail < skeleton.bone_count(), costume + ": a tail bone under a tail bone");
    const std::array<double, 3> local =
        local_translation(published.model, static_cast<std::size_t>(skeleton.parents[tail]), tail);
    const anim::LocalTransform& rest = skeleton.rest[tail];
    for (std::size_t r = 0; r < 3; ++r) {
      require(std::abs(local.at(r) - rest.translation.at(r)) < 1e-5,
              costume + ": the tail bone keeps its own rest under its parent");
    }
  }
}

using Scenario = bw::testing::Scenario<Arguments>;
constexpr std::array kScenarios{
    Scenario{"cache_dependencies", &cache_dependencies},
    Scenario{"player_sources", &player_sources},
};

} // namespace

int main(int argc, char** argv) {
  return bw::testing::run_scenario(argc, argv, kScenarios, "<scratch directory> [<imported cache>]",
                                   [](std::span<char* const> rest, Arguments& arguments) {
                                     if ((rest.size() != 1U && rest.size() != 2U) ||
                                         std::string_view(rest[0]).empty()) {
                                       return false;
                                     }
                                     arguments.scratch = rest[0];
                                     if (rest.size() == 2U) {
                                       arguments.cache = rest[1];
                                     }
                                     return true;
                                   });
}

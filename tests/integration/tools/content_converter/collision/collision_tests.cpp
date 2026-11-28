// Integration test: the Collision job's asset for stage 01's piece st01_a,
// converted once by the fixture st01_a_collision
// (bw/content_converter/conversion.hpp, Collision; hit_reader.hpp).
#include "bw/content/asset_id.hpp"
#include "bw/content/collision_payload.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <vector>

namespace {

using bw::testing::require;

struct Arguments {
  std::filesystem::path cache{};
  std::string id{};
};

// (conversion.hpp, Collision; hit_reader.hpp, contracts 2 and 5): the job is
// planned for the piece's terrain hit container, its asset sits at the
// container-record id of `collision` as kind Collision, and on real data its
// parts are the three categories of the queried shapes, the twins outside
// the query set left out: category 0 (8,046 coarse triangles, 24,138 fine),
// 0x200 (158) and 0x2200 (574), each mesh with one surface a triangle.
void st01_a(const Arguments& arguments) {
  const bw::content::AssetIdResult id = bw::content::make_asset_id(arguments.id);
  require(id.ok(), "the id validates");
  const std::filesystem::path path = arguments.cache / bw::content::asset_relative_path(id.id);
  std::ifstream file(path, std::ios::binary);
  require(file.good(), "the asset exists at its id's path: " + path.string());
  std::vector<char> text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  std::vector<std::byte> bytes(text.size());
  std::transform(text.begin(), text.end(), bytes.begin(),
                 [](char c) { return static_cast<std::byte>(c); });
  const bw::content::CookedParse parse = bw::content::parse_cooked_header(bytes);
  require(parse.ok(), "the frame parses");
  require(bw::content::check_expectations(bytes, parse.header, id.id.view(),
                                          bw::content::AssetKind::Collision) ==
              bw::content::CookedError::None,
          "the id and the kind");
  bw::content::CollisionPayloadView view;
  require(
      bw::content::decode_collision_payload(bw::content::cooked_payload(bytes, parse.header), view)
          .ok(),
      "the payload decodes");
  struct Part {
    std::uint32_t category;
    std::uint32_t simple_triangles;
    std::uint32_t complex_triangles;
  };
  constexpr std::array parts{Part{0, 8046, 24138}, Part{0x200, 158, 0}, Part{0x2200, 574, 0}};
  require(view.part_count() == parts.size(), "three parts");
  for (std::uint32_t p = 0; p < parts.size(); ++p) {
    const bw::content::CollisionPartRecord record = view.part(p);
    require(record.category == parts[p].category, p, "category");
    require(record.simple.index_count == parts[p].simple_triangles * 3U &&
                record.simple.surface_count == parts[p].simple_triangles,
            p, "the simple mesh's triangles");
    require(record.complex.index_count == parts[p].complex_triangles * 3U &&
                record.complex.surface_count == parts[p].complex_triangles,
            p, "the complex mesh's triangles");
    require(record.use == 0U && record.double_sided == 0U, p, "use and sidedness");
  }
}

bool parse(std::span<char* const> rest, Arguments& out) {
  if (rest.size() != 2U) {
    return false;
  }
  out.cache = rest[0];
  out.id = rest[1];
  return true;
}

using Scenario = bw::testing::Scenario<Arguments>;
constexpr std::array kScenarios{Scenario{"st01_a", &st01_a}};

} // namespace

int main(int argc, char** argv) {
  return bw::testing::run_scenario(argc, argv, kScenarios, "<cache> <asset id>", parse);
}

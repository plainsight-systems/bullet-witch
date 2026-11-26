// Unit test: the answer two sides give, the order of hits and the check of
// a description (bw/physics/channels.hpp, hit.hpp, description.hpp).
#include "bw/physics/channels.hpp"
#include "bw/physics/description.hpp"
#include "bw/physics/hit.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace {

using bw::physics::Channel;
using bw::physics::ChannelSet;
using bw::physics::Response;
using bw::physics::Responses;
using bw::testing::require;

constexpr Channel kQuery{bw::physics::kFirstGameChannel};
constexpr Channel kBody{bw::physics::kFirstGameChannel + 1};

// (channels.hpp, contracts 2 to 5): the lesser of what the body answers the
// query's channel and what the query answers the body's; a set blocks on a
// body of its channels and ignores the rest; a shared mask bit excludes.
void answers() {
  struct Row {
    Response body_to_query;
    Response query_to_body;
    Response expected;
  };
  constexpr std::array rows{
      Row{Response::Block, Response::Block, Response::Block},
      Row{Response::Block, Response::Overlap, Response::Overlap},
      Row{Response::Overlap, Response::Block, Response::Overlap},
      Row{Response::Ignore, Response::Block, Response::Ignore},
      Row{Response::Block, Response::Ignore, Response::Ignore},
  };
  for (std::size_t index = 0; index < rows.size(); ++index) {
    Responses body{};
    body.set_all(Response::Ignore).set(kQuery, rows[index].body_to_query);
    Responses query{};
    query.set_all(Response::Ignore).set(kBody, rows[index].query_to_body);
    require(bw::physics::answer_by_channel(kQuery, query, kBody, body) == rows[index].expected,
            index, "answer_by_channel");
  }
  require(Responses{}.get(kBody) == Response::Block, "a new Responses blocks every channel");
  const ChannelSet set = ChannelSet{}.add(kBody);
  require(bw::physics::answer_by_set(set, kBody) == Response::Block, "a channel of the set");
  require(bw::physics::answer_by_set(set, kQuery) == Response::Ignore, "a channel not in it");
  require(bw::physics::masks_exclude(0b0110U, 0b0100U), "a shared bit excludes");
  require(!bw::physics::masks_exclude(0b0110U, 0b1001U), "no shared bit");
}

bw::physics::Hit hit(float fraction, bool blocking, std::uint32_t tag, bool penetrating = false) {
  bw::physics::Hit result{};
  result.fraction = fraction;
  result.blocking = blocking;
  result.face = tag;
  result.start_penetrating = penetrating;
  return result;
}

// The tags of the kept hits, in order.
std::vector<std::uint32_t> ordered(std::vector<bw::physics::Hit> hits) {
  const std::size_t kept = bw::physics::order_hits(hits);
  std::vector<std::uint32_t> tags;
  tags.reserve(kept);
  for (std::size_t index = 0; index < kept; ++index) {
    tags.push_back(hits[index].face);
  }
  return tags;
}

// (hit.hpp, contract 10): ascending fraction, an overlap before a block at
// the same fraction, nothing after the first block that does not start in
// penetration, a penetrating block cutting nothing, every hit kept with no
// block. Hits equal in fraction and blocking flag are compared as a set.
void order_hits() {
  using Tags = std::vector<std::uint32_t>;
  require(ordered({hit(0.7F, false, 1), hit(0.5F, true, 2), hit(0.5F, false, 3),
                   hit(0.2F, false, 4), hit(0.9F, true, 5)}) == Tags{4, 3, 2},
          "order, overlap first at a tie, cut after the block");
  require(ordered({hit(0.6F, true, 1), hit(0.0F, true, 2, true), hit(0.3F, false, 3)}) ==
              Tags{2, 3, 1},
          "a block starting in penetration cuts nothing");
  require(ordered({hit(0.8F, false, 1), hit(0.1F, false, 2)}) == Tags{2, 1}, "no block, no cut");
  Tags tied = ordered({hit(0.4F, false, 1), hit(0.4F, false, 2), hit(0.9F, true, 3)});
  require(tied.size() == 3U && tied[2] == 3U, "a tie of overlaps before the block");
  std::sort(tied.begin(), tied.begin() + 2);
  require(tied[0] == 1U && tied[1] == 2U, "both tied overlaps kept");
}

// (description.hpp, contract 4): one row per error name, each breaking one
// rule, with the mesh and index it names.
void description_errors() {
  using bw::physics::CollisionUse;
  using bw::physics::DescriptionError;
  const std::array<float, 9> triangle{0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 1.0F, 0.0F, 0.0F};
  const std::array<std::uint32_t, 3> indices{0, 1, 2};
  const std::array<std::uint32_t, 3> out_of_range{0, 1, 3};
  const std::array<std::uint32_t, 2> short_indices{0, 1};
  const std::array<float, 8> short_positions{};
  std::array<float, 9> not_finite = triangle;
  not_finite[4] = std::numeric_limits<float>::infinity();
  const std::array<bw::physics::SurfaceType, 2> two_surfaces{};
  const bw::physics::TriangleMeshSource good{triangle, indices, {}};
  // The mesh is compared where the error is about one mesh, the index
  // where the error names a vertex or a triangle (contract 4).
  struct Row {
    bw::physics::DescriptionSource source{};
    DescriptionError error{};
    bool has_mesh{};
    std::uint32_t mesh{};
    bool has_index{};
    std::uint32_t index{};
  };
  constexpr auto both = CollisionUse::SimpleAndComplex;
  const std::array rows{
      Row{{{}, {}, both, false}, DescriptionError::NoMesh, false, 0, false, 0},
      Row{{good, {short_positions, {}, {}}, both, false},
          DescriptionError::PositionCountInvalid,
          true,
          1,
          false,
          0},
      Row{{{triangle, short_indices, {}}, {}, both, false},
          DescriptionError::IndexCountInvalid,
          true,
          0,
          false,
          0},
      Row{{good, {not_finite, indices, {}}, both, false},
          DescriptionError::VertexNotFinite,
          true,
          1,
          true,
          1},
      Row{{{triangle, out_of_range, {}}, {}, both, false},
          DescriptionError::IndexOutOfRange,
          true,
          0,
          true,
          0},
      Row{{good, {triangle, indices, two_surfaces}, both, false},
          DescriptionError::SurfaceCountInvalid,
          true,
          1,
          false,
          0},
  };
  for (std::size_t index = 0; index < rows.size(); ++index) {
    const bw::physics::DescriptionFailure failure =
        bw::physics::check_description(rows[index].source);
    require(failure.error == rows[index].error, index, "error");
    require(!rows[index].has_mesh || failure.mesh == rows[index].mesh, index, "mesh");
    require(!rows[index].has_index || failure.index == rows[index].index, index, "index");
  }
  require(bw::physics::check_description({good, good, CollisionUse::ComplexAsSimple, false}).ok(),
          "a source breaking no rule");
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"answers", &answers},
    Scenario{"order_hits", &order_hits},
    Scenario{"description_errors", &description_errors},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

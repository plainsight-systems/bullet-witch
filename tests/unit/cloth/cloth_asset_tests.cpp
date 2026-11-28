// Unit test: public contracts of bw/cloth/cloth_asset.hpp and
// bodies_asset.hpp; each scenario names the declaration it asserts.
// Payloads and the rows' changes come from the shared cloth fixture.
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/testing/cloth_fixture.hpp"
#include "bw/testing/harness.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <string_view>
#include <vector>

namespace {

namespace c = bw::cloth;
namespace f = bw::testing::cloth;
using bw::testing::require;
using f::Bytes;
using f::same;

template <class Error> struct Row {
  std::string_view note;
  f::Change change;
  Error expected{};
  std::uint32_t index{};
};

// (cloth_asset.hpp, decode_cloth_asset, ClothAssetView, rules 1 to 11): the
// fixture's held quad decodes and reads back; each row then breaks one
// rule and is named with its particle or triangle. Alone catches a rule
// not checked or a record read from the wrong place.
void cloth_rejections_named() {
  const f::HeldQuad q = f::held_quad();
  c::ClothAssetView view;
  require(c::decode_cloth_asset(q.bytes, view).error == c::ClothAssetError::None &&
              same(view.constants(), q.constants) && view.particle_count() == 4U &&
              view.triangle_count() == 2U && view.bodies_id() == f::kBodiesId,
          "the cloth decodes with its constants, counts and bodies id");
  for (std::uint32_t i = 0; i < 4U; ++i) {
    require(same(view.particle(i), q.particles[i]) && same(view.tether(i), q.tethers[i]) &&
                (i >= 2U || same(view.triangle(i), q.triangles[i])),
            i, "the particle, its tether and the triangle read back");
  }
  using E = c::ClothAssetError;
  using P = c::ClothParticleRecord;
  using T = c::ClothTetherRecord;
  using H = c::ClothPayloadHeader;
  const auto header = [](const std::function<void(H&)>& fn) { return f::change_at<H>(0, fn); };
  std::vector<P> particles = q.particles;
  particles.push_back(f::particle({std::numeric_limits<float>::infinity(), 0, 0}, 0));
  std::vector<T> tethers = q.tethers;
  tethers.emplace_back();
  const Bytes fifth = f::cloth_payload(q.constants, particles, q.triangles, tethers);
  const std::array rows{
      Row<E>{"header one byte short", [](Bytes& b) { b.resize(sizeof(H) - 1U); },
             E::HeaderTruncated, 0},
      Row<E>{"tethers off 16", header([](H& r) { r.tethers_offset += 4U; }), E::SectionMisaligned,
             0},
      Row<E>{"triangles past the end", header([](H& r) { r.triangle_count = 0x10000000U; }),
             E::SectionOutOfBounds, 0},
      Row<E>{"triangle 1 names particle 4", q.triangle(1, {{1, 3, 4}}), E::IndexOutOfRange, 1},
      Row<E>{"particle 2's weights sum to 0.9", q.particle(2, [](P& p) { p.weights[1] = 0.15F; }),
             E::WeightsInvalid, 2},
      Row<E>{"particle 1's normal of length 2",
             q.particle(1, [](P& p) { p.bind_normal[2] = 2.0F; }), E::NormalNotUnit, 1},
      Row<E>{"triangle 1 on one line, particle 3 between 1 and 2",
             q.particle(3, [](P& p) { p.bind_position = {0.5F, 0.5F, 0.0F}; }),
             E::TriangleDegenerate, 1},
      Row<E>{"particle 3's backstop radius below 0",
             q.particle(3, [](P& p) { p.backstop_radius = -0.01F; }), E::MapValueNegative, 3},
      Row<E>{"the bodies id past the string table", header([](H& r) { r.bodies_id_length += 1U; }),
             E::BodiesIdInvalid, 0},
      Row<E>{"particle 0 made dynamic under particle 2's tether",
             q.particle(0, [](P& p) { p.max_distance = 0.1F; }), E::TetherInvalid, 2},
      Row<E>{"particle 3's tether of length below 0",
             f::change_at<T>(q.header.tethers_offset + (3U * sizeof(T)),
                             [](T& r) { r.lengths[0] = -1.0F; }),
             E::TetherInvalid, 3},
      Row<E>{"particle 3 left on its own", q.triangle(1, {{0, 1, 2}}), E::PieceNotHeld, 3},
      Row<E>{"a linear scale times (slope + offset) above 1: 0.75 x (0 + 1.5)",
             header([](H& r) { r.constants.linear_velocity_noise_offset = 1.5F; }),
             E::ConstantsInvalid, 0},
      Row<E>{"a fifth particle, kinematic and in no triangle, at x infinite",
             [&fifth](Bytes& b) { b = fifth; }, E::PositionInvalid, 4},
  };
  for (std::size_t i = 0; i < rows.size(); ++i) {
    Bytes changed = q.bytes;
    rows[i].change(changed);
    const c::ClothAssetFailure failure = c::decode_cloth_asset(changed, view);
    require(failure.error == rows[i].expected && failure.index == rows[i].index, i, rows[i].note);
  }
}

// (bodies_asset.hpp, decode_bodies_asset, BodiesAssetView, rules 1 to 9):
// the fixture's two bodies and a collider of one triangle decode and read
// back; each row breaks one rule and is named with its body, collider
// vertex or collider triangle. Alone catches a rule not checked.
void bodies_rejections_named() {
  const std::vector<c::BodyRecord> bodies = f::two_bodies();
  const std::array<c::ColliderVertexRecord, 3> vertices{
      f::collider_vertex({0, 0, 0}), f::collider_vertex({1, 0, 0}), f::collider_vertex({0, 1, 0})};
  const std::array<c::ColliderTriangleRecord, 1> triangles{{{{0, 1, 2}}}};
  const Bytes bytes = f::bodies_payload(bodies, vertices, triangles);
  c::BodiesAssetView view;
  require(c::decode_bodies_asset(bytes, view).error == c::BodiesAssetError::None &&
              view.body_count() == 2U && same(view.body(0), bodies[0]) &&
              same(view.body(1), bodies[1]) && view.collider_vertex_count() == 3U &&
              view.collider_vertex(2).bind_position == vertices[2].bind_position &&
              view.collider_triangle_count() == 1U &&
              view.collider_triangle(0).vertices == triangles[0].vertices,
          "the bodies and the collider decode and read back");
  using E = c::BodiesAssetError;
  using B = c::BodyRecord;
  using H = c::BodiesPayloadHeader;
  using V = c::ColliderVertexRecord;
  using T = c::ColliderTriangleRecord;
  // The fixture puts the records at the first 16-aligned offset, 32, and
  // each section after at the next.
  const auto body = [](std::uint32_t i, const std::function<void(B&)>& fn) {
    return f::change_at<B>(sizeof(H) + (i * sizeof(B)), fn);
  };
  H laid{};
  std::memcpy(&laid, bytes.data(), sizeof(H));
  const auto vertex = [&laid](std::uint32_t i, const std::function<void(V&)>& fn) {
    return f::change_at<V>(laid.collider_vertices_offset + (i * sizeof(V)), fn);
  };
  const auto triangle = [&laid](const std::function<void(T&)>& fn) {
    return f::change_at<T>(laid.collider_triangles_offset, fn);
  };
  const auto header = [](const std::function<void(H&)>& fn) { return f::change_at<H>(0, fn); };
  const std::array rows{
      Row<E>{"header one byte short", [](Bytes& b) { b.resize(sizeof(H) - 1U); },
             E::HeaderTruncated, 0},
      Row<E>{"bodies at 8, within the payload", header([](H& r) { r.bodies_offset = 8U; }),
             E::SectionMisaligned, 0},
      Row<E>{"a hundred bodies, past the payload's end", header([](H& r) { r.body_count = 100; }),
             E::SectionOutOfBounds, 0},
      Row<E>{"no body", header([](H& r) { r.body_count = 0; }), E::NoBodies, 0},
      Row<E>{"body 1's axis of length 1.06", body(1, [](B& r) { r.axis[0] = 0.7F; }),
             E::AxisNotUnit, 1},
      Row<E>{"body 1's radius 0", body(1, [](B& r) { r.radius = 0.0F; }), E::RadiusInvalid, 1},
      Row<E>{"body 0's length below 0", body(0, [](B& r) { r.length = -0.1F; }), E::LengthInvalid,
             0},
      Row<E>{"body 1's centre y not a number", body(1, [](B& r) { r.centre[1] = std::nanf(""); }),
             E::CentreInvalid, 1},
      Row<E>{"collider vertex 1 at x infinite",
             vertex(1, [](V& r) { r.bind_position[0] = std::numeric_limits<float>::infinity(); }),
             E::ColliderPositionInvalid, 1},
      Row<E>{"collider vertex 2's weights summing to 0.9",
             vertex(2, [](V& r) { r.weights[0] = 0.9F; }), E::ColliderWeightsInvalid, 2},
      Row<E>{"the triangle naming vertex 3", triangle([](T& r) { r.vertices[2] = 3; }),
             E::ColliderIndexOutOfRange, 0},
      Row<E>{"the triangle of area 0, vertex 2 moved onto vertex 0",
             vertex(2, [](V& r) { r.bind_position = {0, 0, 0}; }), E::ColliderTriangleDegenerate,
             0},
  };
  for (std::size_t i = 0; i < rows.size(); ++i) {
    Bytes changed = bytes;
    rows[i].change(changed);
    const c::BodiesAssetFailure failure = c::decode_bodies_asset(changed, view);
    require(failure.error == rows[i].expected && failure.index == rows[i].index, i, rows[i].note);
  }
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"cloth_rejections_named", &cloth_rejections_named},
    Scenario{"bodies_rejections_named", &bodies_rejections_named},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

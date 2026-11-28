// Unit test: public contracts of bw/content_converter/cloth_conversion.hpp;
// each scenario names the rule it asserts. Every surface is a few vertices
// built here, and every expected value is the rule worked by hand on it.
#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"
#include "bw/content_converter/cloth_conversion.hpp"
#include "bw/testing/harness.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <numbers>
#include <span>
#include <string_view>
#include <vector>

namespace {

namespace cc = bw::content_converter;
using bw::testing::require;
using V3 = std::array<float, 3>;
using Tri = std::array<std::uint32_t, 3>;

bool near(float a, float b, float tolerance = 1e-5F) { return std::abs(a - b) <= tolerance; }

cc::SurfaceWeights on(std::uint32_t bone) {
  cc::SurfaceWeights w;
  w.bones[0] = bone;
  w.weights[0] = 1.0F;
  return w;
}

// Every vertex with the normal (0, 1, 0) and its whole weight on `bone`.
cc::Surface surface(std::vector<V3> positions, std::vector<Tri> triangles, std::uint32_t bone = 0) {
  cc::Surface s;
  s.normals.assign(positions.size(), V3{0.0F, 1.0F, 0.0F});
  s.weights.assign(positions.size(), on(bone));
  s.positions = std::move(positions);
  s.triangles = std::move(triangles);
  return s;
}

// A span<const bool> over a list of flags.
struct Flags {
  explicit Flags(std::vector<bool> flags) : size(flags.size()), data(new bool[flags.size()]) {
    for (std::size_t k = 0; k < size; ++k) {
      data[k] = flags[k];
    }
  }
  [[nodiscard]] std::span<const bool> view() const { return {data.get(), size}; }
  std::size_t size;
  std::unique_ptr<bool[]> data;
};

std::map<std::uint32_t, float> as_map(const cc::SurfaceWeights& w) {
  std::map<std::uint32_t, float> m;
  for (std::size_t k = 0; k < w.bones.size(); ++k) {
    if (w.weights[k] > 0.0F) {
      m[w.bones[k]] += w.weights[k];
    }
  }
  return m;
}

bool same(const std::map<std::uint32_t, float>& a, const std::map<std::uint32_t, float>& b) {
  if (a.size() != b.size()) {
    return false;
  }
  for (const auto& [bone, w] : a) {
    if (!b.contains(bone) || !near(w, b.at(bone))) {
      return false;
    }
  }
  return true;
}

// W for rule 12: a panel round the vertical line, radius 0.1, its columns
// of vertices every 5 degrees from -120 to 120 and its levels 0.01 apart
// from y = 0. Its top is uneven: level 10 (0.10 m) where the angle is 0 or
// less, level 12 above. A pleat stands out 0.03 m at -60 degrees between
// columns at -60.5 and -59.5. A slit at 60 degrees runs from the hem up to
// level 10: below it the column's vertices are doubled, the cells on either
// side taking their own. The corner from 115 degrees on holds levels 11 and
// 12 alone. Every edge is under 0.03, so h is kMinSheetSpacing.
cc::Surface panel() {
  std::vector<std::array<float, 2>> curve; // degrees, radius
  for (int a = -120; a <= 120; a += 5) {
    if (a == -60) {
      curve.insert(curve.end(), {{-60.5F, 0.1F}, {-60.0F, 0.13F}, {-59.5F, 0.1F}});
    } else {
      curve.push_back({static_cast<float>(a), 0.1F});
    }
  }
  constexpr std::uint32_t kNone = 0xFFFFFFFFU;
  cc::Surface s;
  // id[c][level][side]; side 1 is the slit's second copy.
  std::vector<std::array<std::array<std::uint32_t, 2>, 13>> id(curve.size());
  for (std::size_t c = 0; c < curve.size(); ++c) {
    const float a = curve[c][0];
    for (std::size_t level = 0; level < 13U; ++level) {
      id[c][level] = {kNone, kNone};
      if (level > (a <= 0.0F ? 10U : 12U) || (a >= 115.0F && level < 11U)) {
        continue;
      }
      const float t = a * std::numbers::pi_v<float> / 180.0F;
      const V3 p{curve[c][1] * std::sin(t), 0.01F * static_cast<float>(level),
                 curve[c][1] * std::cos(t)};
      const std::size_t copies = a == 60.0F && level < 10U ? 2U : 1U;
      for (std::size_t side = 0; side < copies; ++side) {
        id[c][level][side] = static_cast<std::uint32_t>(s.positions.size());
        s.positions.push_back(p);
      }
      id[c][level][1] = copies == 2U ? id[c][level][1] : id[c][level][0];
    }
  }
  for (std::size_t c = 0; c + 1U < curve.size(); ++c) {
    const std::size_t side = curve[c][0] == 60.0F ? 1U : 0U;
    for (std::size_t level = 0; level < 12U; ++level) {
      const std::array<std::uint32_t, 4> q{id[c][level][side], id[c + 1U][level][0],
                                           id[c + 1U][level + 1U][0], id[c][level + 1U][side]};
      if (std::none_of(q.begin(), q.end(), [](std::uint32_t v) { return v == kNone; })) {
        s.triangles.push_back({q[0], q[1], q[2]});
        s.triangles.push_back({q[0], q[2], q[3]});
      }
    }
  }
  s.normals.assign(s.positions.size(), V3{0.0F, 1.0F, 0.0F});
  s.weights.assign(s.positions.size(), on(0));
  return s;
}

// The panel's top: 0.10 m at an angle of 0 or less, 0.12 m above.
float panel_top(float degrees) { return degrees <= 0.0F ? 0.10F : 0.12F; }

float degrees_of(const V3& p) {
  return std::atan2(p[0], p[2]) * 180.0F / std::numbers::pi_v<float>;
}

// The panel's sheet, its fixed vertices those on its top.
cc::SimulationSheet panel_sheet(const cc::Surface& w) {
  std::vector<bool> top(w.positions.size());
  for (std::size_t v = 0; v < top.size(); ++v) {
    top[v] = w.positions[v][1] >= panel_top(degrees_of(w.positions[v])) - 1e-4F;
  }
  cc::SimulationSheet out;
  require(cc::simulation_sheet(w, cc::distances_from_fixed(w, Flags(top).view()), out).ok(),
          "the panel gives a sheet");
  return out;
}

// (cloth_conversion.hpp, 1): of each pair the face turned away from the axis
// is kept, and a kept face that disagrees with the orientation propagated
// from the piece's lowest-numbered triangle is swapped for its twin. An
// outer panel at x = 1 facing +x (triangles 0, 1) with its inner twins (2,
// 3), and a turn-back folding in from its top edge (4, facing away, and its
// twin 5, which agrees with triangle 0 across the fold). Then a panel of two
// untwinned triangles: 0 faces the axis and 1, facing away, runs along
// their shared edge the same way as 0, so it disagrees and is reversed;
// both then face the axis, and the piece is turned whole, each reversed.
void one_layer_from_two() {
  const std::vector<V3> p{{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1},       {1, 0, 0},
                          {1, 1, 0}, {1, 1, 1}, {1, 0, 1}, {0.9F, 0.5F, 0}, {0.9F, 0.5F, 0}};
  const cc::Surface garment =
      surface(p, {{0, 1, 2}, {0, 2, 3}, {4, 6, 5}, {4, 7, 6}, {2, 8, 1}, {6, 5, 9}});
  const cc::Surface out = cc::one_layer(garment, {{0, 0, 0}, {0, 1, 0}});
  std::vector<Tri> kept = out.triangles;
  std::sort(kept.begin(), kept.end());
  require(kept == std::vector<Tri>{{0, 1, 2}, {0, 2, 3}, {6, 5, 9}},
          "the outer faces kept, the turn-back swapped for its agreeing twin");
  require(out.positions.size() == p.size(), "vertices kept as given");

  const cc::Surface lone =
      surface({{1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1}}, {{0, 2, 1}, {0, 2, 3}});
  require(cc::one_layer(lone, {{0, 0, 0}, {0, 1, 0}}).triangles ==
              std::vector<Tri>{{0, 1, 2}, {0, 2, 3}},
          "the untwinned triangle reversed, then the piece facing the axis turned whole");
}

// (cloth_conversion.hpp, 2): vertex 3 lies 0.5 mm from vertex 0 and joins it,
// which keeps its place; the triangle naming 0 twice and the triangle of no
// area are dropped, and so is vertex 4, which no triangle names. The three
// left take the kept triangle's normal, (0, 0, 1).
void weld_and_cleanup() {
  const cc::Surface sheet =
      surface({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {0.0005F, 0, 0}, {5, 5, 5}, {2, 0, 0}},
              {{3, 1, 2}, {0, 3, 1}, {0, 1, 5}});
  const cc::Surface out = cc::weld_sheet(sheet);
  require(out.positions == std::vector<V3>{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}} &&
              out.triangles == std::vector<Tri>{{0, 1, 2}},
          "one triangle over the first three vertices");
  require(out.normals == std::vector<V3>(3, V3{0, 0, 1}),
          "each normal its triangles' by the winding, not the input's (0, 1, 0)");
}

// (cloth_conversion.hpp, 4). A square fan in y = 0: corners 0 (fixed, bone
// 7), 1 (matched), 2 and 3 (fixed, bone 9), centre 4. The transfer radius is
// 0.05 of the diagonal 0.283, 0.01414. Under corner 1 at y = -0.01 a body
// triangle whose normal faces down (the flipped retry) holds corner 1's
// projection at barycentrics (0.5, 0.25, 0.25) over bones 3, 4, 4: corner 1
// takes {3: 0.5, 4: 0.5}. Under corner 0 a body triangle on bone 3, which a
// fixed vertex never takes. Then an uneven patch far from the body, its six
// boundary vertices fixed on bones 7 and 9 and its two inner vertices, 6 and
// 7, inpainted: the rule worked on it (Q = -L + L M^-1 L, the 2 x 2 solve
// per bone, then ten passes of smoothing) gives 6 {7: 0.645206, 9:
// 0.354794} and 7 {7: 0.328569, 9: 0.671431}; -L alone, a uniform
// Laplacian or Q without M^-1 each give 7 a weight on bone 9 0.0096 or more
// away, and no smoothing 0.6067 on 6's bone 7.
void weights_kept_matched_inpainted() {
  const float s = 0.1F;
  cc::Surface sheet = surface({{-s, 0, -s}, {s, 0, -s}, {s, 0, s}, {-s, 0, s}, {0, 0, 0}},
                              {{4, 0, 1}, {4, 1, 2}, {4, 2, 3}, {4, 3, 0}});
  sheet.weights = {on(7), {}, on(9), on(9), {}};
  cc::Surface body = surface({{0.09F, -0.01F, -0.11F},
                              {0.12F, -0.01F, -0.1F},
                              {0.1F, -0.01F, -0.08F},
                              {-0.12F, -0.01F, -0.12F},
                              {-0.08F, -0.01F, -0.12F},
                              {-0.1F, -0.01F, -0.08F}},
                             {{0, 1, 2}, {3, 4, 5}}, 3);
  body.weights[1] = on(4);
  body.weights[2] = on(4);
  body.normals.assign(6, V3{0.0F, -1.0F, 0.0F});
  const Flags fixed({true, false, true, true, false});
  std::vector<cc::SurfaceWeights> out;
  require(cc::sheet_weights(sheet, fixed.view(), body, out).ok(), "the weights are made");
  require(same(as_map(out[0]), {{7, 1.0F}}), "the fixed corner keeps its own");
  require(same(as_map(out[1]), {{3, 0.5F}, {4, 0.5F}}), "the matched corner's blend");

  const std::vector<V3> at{{0, 0, 0},         {0.3F, 0, 0.02F},  {0.62F, 0, 0},
                           {0.65F, 0, 0.3F},  {0.35F, 0, 0.36F}, {-0.02F, 0, 0.31F},
                           {0.18F, 0, 0.14F}, {0.43F, 0, 0.19F}};
  std::vector<V3> moved;
  moved.reserve(at.size());
  for (const V3& q : at) {
    moved.push_back({q[0] + 10.0F, q[1], q[2] + 10.0F});
  }
  cc::Surface patch = surface(
      moved,
      {{0, 1, 6}, {1, 7, 6}, {1, 2, 7}, {2, 3, 7}, {3, 4, 7}, {4, 6, 7}, {4, 5, 6}, {5, 0, 6}});
  patch.weights = {on(7), on(9), on(9), on(9), on(7), on(7), {}, {}};
  const Flags rim({true, true, true, true, true, true, false, false});
  require(cc::sheet_weights(patch, rim.view(), body, out).ok() &&
              same(as_map(out[6]), {{7, 0.645206F}, {9, 0.354794F}}) &&
              same(as_map(out[7]), {{7, 0.328569F}, {9, 0.671431F}}),
          "the inner vertices take the inpainted and smoothed weights");

  const cc::Surface lone = surface({{5, 5, 5}, {6, 5, 5}, {5, 5, 6}}, {{0, 1, 2}});
  const Flags none({false, false, false});
  const cc::ClothConversionFailure failure = cc::sheet_weights(lone, none.view(), body, out);
  require(failure.error == cc::ClothConversionError::PieceUnmatched && failure.index == 0U,
          "a piece with no fixed and no matched vertex is PieceUnmatched");
}

// (cloth_conversion.hpp, 3 and 5): vertex 0's weight is on bone 1, which is
// not a sway bone, so it alone is fixed. The diagonal joins 1 and 3, so 2 is
// reached along the sheet through 1 or 3, 0.7 away (0.5 straight): L is 0,
// 0.3, 0.7, 0.4, and infinite on a piece no fixed vertex reaches; a cone of
// 90 degrees is a chord of 2 sin 45 = sqrt 2 a unit of that distance.
void fixed_set_and_max_distance() {
  cc::Surface sheet =
      surface({{0, 0, 0}, {0.3F, 0, 0}, {0.3F, 0.4F, 0}, {0, 0.4F, 0}}, {{0, 1, 3}, {1, 2, 3}}, 2);
  sheet.weights[0] = on(1);
  const Flags sway({false, false, true});
  const std::vector<bool> fixed = cc::fixed_vertices(sheet, sway.view());
  require(fixed == std::vector<bool>{true, false, false, false}, "vertex 0 alone is fixed");
  const cc::Surface apart = surface(
      {{0, 0, 0}, {0.3F, 0, 0}, {0.3F, 0.4F, 0}, {0, 0.4F, 0}, {5, 0, 0}, {6, 0, 0}, {5, 1, 0}},
      {{0, 1, 3}, {1, 2, 3}, {4, 5, 6}});
  const std::vector<float> l = cc::distances_from_fixed(
      apart, Flags({true, false, false, false, false, false, false}).view());
  require(near(l[0], 0.0F) && near(l[1], 0.3F) && near(l[2], 0.7F) && near(l[3], 0.4F) &&
              std::isinf(l[4]),
          "L: the distance along the sheet from the fixed vertex, infinite where none reaches");
  std::vector<float> out;
  require(cc::max_distances(sheet, Flags(fixed).view(), 90.0F, out).ok(), "max distances made");
  const float r = std::sqrt(2.0F);
  require(near(out[0], 0.0F) && near(out[1], 0.3F * r) && near(out[2], 0.7F * r) &&
              near(out[3], 0.4F * r),
          "distance along the sheet times the cone's chord");
  const cc::ClothConversionFailure failure =
      cc::max_distances(sheet, Flags({false, false, false, false}).view(), 90.0F, out);
  require(failure.error == cc::ClothConversionError::PieceNotFixed && failure.index == 0U,
          "a piece with no fixed vertex is PieceNotFixed");
}

// (cloth_conversion.hpp, 6): vertex 0 at y = 0.1 looks down its normal onto
// the body plane y = 0: distance 0.1. The hit (0, 0, 0) is 0.05 - 0.04 = 0.01
// from capsule A's surface and 0.3 - 0.295 = 0.005 from capsule B's, so B's
// radius. Vertex 1 is 0.6 from the plane, beyond the reach of 0.5; vertex 2
// has no body below it.
void backstop_maps() {
  const cc::Surface sheet = surface({{0, 0.1F, 0}, {0.1F, 0.6F, 0}, {5, 0.1F, 0}}, {{0, 1, 2}});
  const cc::Surface body = surface({{-1, 0, -1}, {1, 0, -1}, {0, 0, 1}}, {{0, 1, 2}});
  const std::array<cc::BindCapsule, 2> capsules{
      cc::BindCapsule{{0, -0.05F, 0}, {1, 0, 0}, 0.04F, 0.1F},
      cc::BindCapsule{{0, -0.3F, 0}, {1, 0, 0}, 0.295F, 0.1F}};
  const std::vector<cc::Backstop> out = cc::backstops(sheet, body, capsules);
  require(near(out[0].distance, 0.1F) && near(out[0].radius, 0.295F),
          "the clearance and the radius of the capsule nearest the hit");
  require(out[1].distance == 0.0F && out[1].radius == 0.0F && out[2].distance == 0.0F &&
              out[2].radius == 0.0F,
          "no backstop beyond the reach or with nothing below");
}

// (cloth_conversion.hpp, 7): a strip of two rows, 0.1 apart. Island A is
// vertices 0 and 1 (joined by an edge), island B vertex 4. Vertex 2 is 0.1
// from 0 and 0.1 from 4: both, the lower index first. Vertex 3 is 0.1 from 1
// and 0.1414 from 4. Vertex 5 is 0.1 from 4 and 0.2 from 1, through 3.
void tethers_by_island() {
  const cc::Surface sheet = surface(
      {{0, 0, 0}, {0, 0.1F, 0}, {0.1F, 0, 0}, {0.1F, 0.1F, 0}, {0.2F, 0, 0}, {0.2F, 0.1F, 0}},
      {{0, 2, 1}, {1, 2, 3}, {2, 4, 3}, {3, 4, 5}});
  const std::vector<bw::cloth::ClothTetherRecord> out =
      cc::tethers(sheet, Flags({true, true, false, false, true, false}).view());
  const std::uint32_t none = bw::cloth::kNoTether;
  struct Row {
    std::uint32_t vertex;
    std::array<std::uint32_t, 2> particles;
    std::array<float, 2> lengths;
  };
  const std::array<Row, 3> rows{Row{2, {0, 4}, {0.1F, 0.1F}},
                                Row{3, {1, 4}, {0.1F, std::sqrt(0.02F)}},
                                Row{5, {4, 1}, {0.1F, 0.2F}}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const bw::cloth::ClothTetherRecord& t = out[rows[i].vertex];
    require(t.particles[0] == rows[i].particles[0] && t.particles[1] == rows[i].particles[1] &&
                t.particles[2] == none && near(t.lengths[0], rows[i].lengths[0]) &&
                near(t.lengths[1], rows[i].lengths[1]),
            i, "one tether an island, nearest first, at its distance along the sheet");
  }
  require(out[0].particles[0] == none && out[4].particles[0] == none, "kinematic: none");
}

// (cloth_conversion.hpp, 9). One simulated triangle A (0,0,0), B (1,0,0),
// C (0,1,0), normals (0,0,1); A and B kinematic. The vertex (0.25, 0.25,
// 0.1) lies in the triangle moved 0.1 along the normals, at (0.5, 0.25,
// 0.25); its normal's tip, kBindingTipLength out, at 0.11, same
// barycentrics; its tangent's tip (0.26, 0.25, 0.1) at (0.49, 0.26, 0.25).
// Blend: the kinematic corners' share, 0.75.
void render_binding_and_blend() {
  cc::Surface sheet = surface({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}});
  sheet.normals.assign(3, V3{0.0F, 0.0F, 1.0F});
  const std::array<cc::RenderedVertex, 1> rendered{
      cc::RenderedVertex{{0.25F, 0.25F, 0.1F}, {0, 0, 1}, {1, 0, 0}}};
  const std::vector<cc::RenderedBinding> out =
      cc::render_binding(rendered, sheet, Flags({true, true, false}).view());
  const bw::geometry::MeshClothBindingRecord& b = out[0].binding;
  const auto entry = [](const std::array<float, 3>& bary, float d, const std::array<float, 4>& e) {
    return near(bary[0], e[0]) && near(bary[1], e[1]) && near(bary[2], e[2]) && near(d, e[3]);
  };
  require(b.particles == Tri{0, 1, 2}, "the nearest triangle's particles");
  require(entry(b.position_barycentrics, b.position_distance, {0.5F, 0.25F, 0.25F, 0.1F}) &&
              entry(b.normal_barycentrics, b.normal_distance, {0.5F, 0.25F, 0.25F, 0.11F}) &&
              entry(b.tangent_barycentrics, b.tangent_distance, {0.49F, 0.26F, 0.25F, 0.1F}),
          "the position, normal-tip and tangent-tip entries");
  require(near(b.blend, 0.75F), "the blend is the kinematic corners' share");
}

// (cloth_conversion.hpp, 9c): the blend is clamped to 0 to 1. The triangle
// A (0,0,0), B (1,0,0), C (0,1,0), normals (0,0,1); the vertex (-1, 0, 0.1)
// lies off it, its position barycentrics (2, -1, 0). With A alone kinematic
// the sum is 2, with B alone -1. Alone catches the sum stored unclamped.
void render_binding_blend_clamped() {
  struct Row {
    std::vector<bool> kinematic;
    float blend;
  };
  const std::array rows{Row{{true, false, false}, 1.0F}, Row{{false, true, false}, 0.0F}};
  cc::Surface sheet = surface({{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}, {{0, 1, 2}});
  sheet.normals.assign(3, V3{0.0F, 0.0F, 1.0F});
  const std::array<cc::RenderedVertex, 1> rendered{
      cc::RenderedVertex{{-1.0F, 0.0F, 0.1F}, {0, 0, 1}, {1, 0, 0}}};
  for (std::size_t k = 0; k < rows.size(); ++k) {
    const std::vector<cc::RenderedBinding> out =
        cc::render_binding(rendered, sheet, Flags(rows[k].kinematic).view());
    require(near(out[0].binding.blend, rows[k].blend), k,
            "the kinematic corners' share, clamped to 0 to 1");
  }
}

// (cloth_conversion.hpp, 15): PW0's garment block, gravity (0, -6.125,
// 0.5), damping 0.25, world damping (0.3, 0.45, 0.2) slope 0.7 offset 0.5:
// z negated, 1 - 0.75^(1/2) = 0.133975, the rest as written. Alone catches
// the damping's base, gravity's axis or a value moved between fields.
void garment_constants_converted() {
  const cc::GarmentConstants c =
      cc::garment_constants({{0.0F, -6.125F, 0.5F}, 0.25F, {0.3F, 0.45F, 0.2F}, 0.7F, 0.5F});
  require(c.gravity == V3{0.0F, -6.125F, -0.5F} && std::abs(c.damping - 0.133975F) <= 1e-6F &&
              c.linear_velocity_scale == V3{0.3F, 0.45F, 0.2F} &&
              c.linear_velocity_noise_slope == 0.7F && c.linear_velocity_noise_offset == 0.5F,
          "the block's values in the cloth's terms");
}

// (cloth_conversion.hpp, 16): one bone, every vertex on it; one dynamic
// particle at (0, 0, 0.5), max distance 1 (the nearest triangle lies 0.5
// from it, the farthest kept 0.87). The weld: draw 0's two triangles share
// two corners drawn twice (vertices 3 and 5 at 1 and 2), welded to 4
// collider vertices; draw 1's triangle at vertex 0's place keeps its own
// 3; its far triangle (x = 100) is out of reach and goes with its
// vertices: 7 vertices, 3 triangles. Twins on the corners (0,0,0),
// (1,0,0), (0,1,0), wound opposite: with the bone 1 m under them, o is +z
// and c = 1, so the first, facing +z, is kept. With the bone beside them
// in their plane c = 0: alone, the pair is dropped whole; beside a face
// (1,0,0), (1,1,0), (0,1,0) that runs their shared edge opposite to the
// first, the first is kept by propagation. Twins whose corners match two to
// one, A (0,0,0), (0.0005,0.0005,0), (0.03,0,0) and B (0,0,0), (0.03,0,0),
// (0.03,0.0005,0), centroids 10 mm apart: found, and with the bone under
// them B, facing +z, kept (renumbered (0, 1, 2) once A's own corner goes). Twins A (0,0,0),
// (0.03,0,0), (0.0005,0.0005,0) and B (0,0,0), (0.03,0,0), (0.03,-0.0005,0) with the bone beside
// them, and a face N (0,0,0), (0.03,0,0), (0,0,1) running their shared edge the way both run it:
// each member scores -1 on its own edges, so neither is kept and the pair is dropped, N alone
// left. Alone catches the weld across draws, a pair settled the wrong way or not at all, an
// unsettled pair kept, a member kept on the other's score, a pair the search misses, or reach not
// applied.
void body_collider_made() {
  using Corners = std::vector<V3>;
  const auto bind_at = [](V3 t) {
    return std::vector<float>{1, 0, 0, t[0], 0, 1, 0, t[1], 0, 0, 1, t[2]};
  };
  const std::vector<std::int32_t> parents{-1};
  cc::Surface sheet = surface({{0, 0, 0.5F}}, {});
  const std::vector<float> reach{1.0F};
  const cc::Surface welded = surface(Corners{{0, 0, 0},
                                             {1, 0, 0},
                                             {0, 1, 0},
                                             {1, 0, 0},
                                             {1, 1, 0},
                                             {0, 1, 0},
                                             {0, 0, 0},
                                             {-1, 0, 0},
                                             {0, -1, 0},
                                             {100, 0, 0},
                                             {101, 0, 0},
                                             {100, 1, 0}},
                                     {{0, 1, 2}, {3, 4, 5}, {6, 7, 8}, {9, 10, 11}});
  const std::vector<std::uint32_t> welded_draws{0, 0, 1, 1};
  cc::ColliderSurface a;
  cc::body_collider(welded, welded_draws, parents, bind_at({0, 0, -1}), sheet, reach, 0.01F, a);
  require(a.vertices.size() == 7U && a.triangles.size() == 3U,
          "welded per draw, the far triangle and its vertices left out");
  using Tri = std::array<std::uint32_t, 3>;
  const Corners square{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}};
  struct Row {
    std::string_view note;
    Corners corners;
    std::vector<Tri> triangles;
    V3 bone;
    std::vector<Tri> kept;
    std::array<std::uint32_t, 3> pairs; // outward, propagated, dropped
  };
  const std::array rows{
      Row{"by the bone: the twin facing away from it kept",
          square,
          {{0, 1, 2}, {0, 2, 1}},
          {1.0F / 3.0F, 1.0F / 3.0F, -1},
          {{0, 1, 2}},
          {1, 0, 0}},
      Row{"unsettled alone: both dropped",
          square,
          {{0, 1, 2}, {0, 2, 1}},
          {5, 5, 0},
          {},
          {0, 0, 1}},
      Row{"by its neighbour's winding: the consistent twin kept",
          square,
          {{0, 1, 2}, {0, 2, 1}, {1, 3, 2}},
          {5, 5, 0},
          {{0, 1, 2}, {1, 3, 2}},
          {0, 1, 0}},
      Row{"twins matched two corners to one: found",
          {{0, 0, 0}, {0.0005F, 0.0005F, 0}, {0.03F, 0, 0}, {0.03F, 0.0005F, 0}},
          {{0, 1, 2}, {0, 2, 3}},
          {0.015F, 0.0002F, -1},
          {{0, 1, 2}},
          {1, 0, 0}},
      Row{"neither member consistent with its neighbour: both dropped",
          {{0, 0, 0}, {0.03F, 0, 0}, {0.0005F, 0.0005F, 0}, {0.03F, -0.0005F, 0}, {0, 0, 1}},
          {{0, 1, 2}, {0, 1, 3}, {0, 1, 4}},
          {5, 5, 0},
          {{0, 1, 2}},
          {0, 0, 1}}};
  for (std::size_t i = 0; i < rows.size(); ++i) {
    const cc::Surface pair = surface(rows[i].corners, rows[i].triangles);
    const std::vector<std::uint32_t> one_draw(rows[i].triangles.size(), 0U);
    cc::ColliderSurface c;
    cc::body_collider(pair, one_draw, parents, bind_at(rows[i].bone), sheet, reach, 0.01F, c);
    std::vector<Tri> kept;
    kept.reserve(c.triangles.size());
    for (const bw::cloth::ColliderTriangleRecord& t : c.triangles) {
      kept.push_back(t.vertices);
    }
    require(kept == rows[i].kept &&
                std::array<std::uint32_t, 3>{c.pairs_outward, c.pairs_propagated,
                                             c.pairs_dropped} == rows[i].pairs,
            i, rows[i].note);
  }
}

// (cloth_conversion.hpp, 17): the triangle (0,0,0), (1,0,0), (0,1,0),
// normal +z, thickness 0.01. Above its face at 0.5 the thickness is
// capped at 0.01; at 0.003 it is the clearance; 0.02 under it (inside) it
// is the floor, 0.0005; with no collider triangle every particle takes
// 0.01. Alone catches the cap, the clearance or the floor missing, or the
// sign of the clearance.
void collision_thicknesses_set() {
  const cc::Surface sheet =
      surface({{0.25F, 0.25F, 0.5F}, {0.25F, 0.25F, 0.003F}, {0.25F, 0.25F, -0.02F}}, {});
  cc::ColliderSurface collider;
  for (const V3& p : {V3{0, 0, 0}, V3{1, 0, 0}, V3{0, 1, 0}}) {
    bw::cloth::ColliderVertexRecord v{};
    v.bind_position = p;
    v.weights[0] = 1.0F;
    collider.vertices.push_back(v);
  }
  collider.triangles.push_back({{0, 1, 2}});
  const std::vector<float> h = cc::collision_thicknesses(sheet, collider, 0.01F);
  require(near(h[0], 0.01F) && near(h[1], 0.003F) && near(h[2], cc::kMinCollisionThickness),
          "capped, the clearance, the floor inside");
  const std::vector<float> none = cc::collision_thicknesses(sheet, {}, 0.01F);
  require(none == std::vector<float>(3, 0.01F), "no collider: the constants' thickness");
}

// (cloth_conversion.hpp, 10). Bones: 0 the root, 1 and 3 its children, 2
// under 1. Bone 1's bind moves by (1, 0, 0); the others' are the identity.
// Bone 1's eight vertices are the corners of a box centred (1.5, 1, 0.5),
// half extents 0.3 along u = (1, 0, 1) / sqrt 2 and 0.05 across: its
// covariance's dominant axis is u, the box in the frame along it gives
// radius 0.05 x 1.01 and length 0.3 x 1.01, centre (0.5, 1, 0.5) in bone 1's
// space. Bone 2 has its own body far off, and none of its vertices is bone
// 1's. Bones 0 and 3 each hold a triangle of size 0.1, under 0.17: bone 3's
// folds into the root, which then gets a body at 0.2.
// Then ten vertices weighted half to bone 1 and half to bone 0, bone 1 in
// the first slot: bone 1 is every vertex's dominant bone and alone gets a
// body. Eight lie at x = +-0.001, y = 0 or 0.01, z = +-0.2 and two at x =
// +-0.3, y = 0.005: z has the most variance, so the frame's z is (0, 0, 1),
// its y (1, 0, 0) and its x (0, -1, 0); the half extents are 0.005, 0.3 and
// 0.2, so the capsule lies along the frame's y, radius 0.2 x 1.01 and
// length 0.3 x 1.01, centre (0, 0.005, 0).
// (cloth_conversion.hpp, 13 and 14): below, on two boxes. Alone catches the
// offset search, the end bounds and search, a fixed particle counted, or
// a body kept out of reach.
void bodies_fitted() {
  const float r2 = 1.0F / std::sqrt(2.0F);
  const V3 c{1.5F, 1.0F, 0.5F};
  std::vector<V3> p;
  for (const float a : {-0.3F, 0.3F}) {
    for (const float b : {-0.05F, 0.05F}) {
      for (const float d : {-0.05F, 0.05F}) {
        p.push_back({c[0] + (a * r2) - (d * r2), c[1] + b, c[2] + (a * r2) + (d * r2)});
      }
    }
  }
  const std::vector<V3> far{{5, 4.7F, 0},   {5.05F, 5.3F, 0}, {4.95F, 5.3F, 0.05F},
                            {-0.1F, -2, 0}, {0.1F, -2, 0},    {0, -2, 0},
                            {-0.1F, -3, 0}, {0.1F, -3, 0},    {0, -3, 0}};
  p.insert(p.end(), far.begin(), far.end());
  cc::Surface body =
      surface(p, {{0, 1, 2}, {3, 4, 5}, {5, 6, 7}, {8, 9, 10}, {11, 12, 13}, {14, 15, 16}}, 1);
  for (std::size_t v = 8; v < 17U; ++v) {
    body.weights[v] = on(v < 11U ? 2U : (v < 14U ? 0U : 3U));
  }
  const std::array<std::int32_t, 4> parents{-1, 0, 1, 0};
  std::vector<float> bind;
  for (std::uint32_t b = 0; b < 4U; ++b) {
    bind.insert(bind.end(), {1, 0, 0, b == 1U ? 1.0F : 0.0F, 0, 1, 0, 0, 0, 0, 1, 0});
  }
  std::vector<bw::cloth::BodyRecord> out;
  require(cc::fit_bodies(parents, bind, body, 0.17F, out).ok(), "bodies are fitted");
  require(out.size() == 3U && out[0].bone == 0U && out[1].bone == 1U && out[2].bone == 2U,
          "bodies on bones 0, 1 and 2; bone 3 folded into 0");
  const bw::cloth::BodyRecord& one = out[1];
  require(near(std::abs(one.axis[0]), r2) && near(one.axis[1], 0.0F) &&
              near(std::abs(one.axis[2]), r2) && one.axis[0] * one.axis[2] > 0.0F,
          "bone 1's axis along u");
  require(near(one.centre[0], 0.5F) && near(one.centre[1], 1.0F) && near(one.centre[2], 0.5F),
          "bone 1's centre in its own space");
  require(near(one.radius, 0.0505F) && near(one.length, 0.303F), "bone 1's radius and length");
  require(cc::fit_bodies(parents, bind, body, 10.0F, out).error == cc::ClothConversionError::NoBody,
          "no bone above the minimum size is NoBody");

  std::vector<V3> q;
  for (const float x : {-0.001F, 0.001F}) {
    for (const float y : {0.0F, 0.01F}) {
      for (const float z : {-0.2F, 0.2F}) {
        q.push_back({x, y, z});
      }
    }
  }
  q.insert(q.end(), {{-0.3F, 0.005F, 0}, {0.3F, 0.005F, 0}});
  cc::Surface tied = surface(q, {{0, 1, 2}, {3, 4, 5}, {6, 7, 8}, {9, 0, 1}});
  cc::SurfaceWeights half;
  half.bones = {1, 0};
  half.weights = {0.5F, 0.5F};
  tied.weights.assign(q.size(), half);
  const std::array<std::int32_t, 2> two{-1, 0};
  const std::vector<float> still{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0,
                                 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  require(cc::fit_bodies(two, still, tied, 0.17F, out).ok() && out.size() == 1U &&
              out[0].bone == 1U,
          "the first of a tie is the dominant bone");
  require(near(std::abs(out[0].axis[0]), 1.0F) && near(out[0].radius, 0.202F) &&
              near(out[0].length, 0.303F) && near(out[0].centre[1], 0.005F),
          "the capsule along the frame's y, the half extent above both others");

  // Rules 13 and 14 on two boxes of corners, bone 1's from x = -0.5 to 0.6
  // and bone 2's about (5, 0, 0), under bone 0.
  std::vector<V3> corners;
  for (const auto& [lo, hi, y, z] : {std::array<float, 4>{-0.5F, 0.6F, 0.1F, 0.08F},
                                     std::array<float, 4>{4.7F, 5.3F, 0.05F, 0.05F}}) {
    for (const float x : {lo, hi}) {
      for (const float sy : {-y, y}) {
        for (const float sz : {-z, z}) {
          corners.push_back({x, sy, sz});
        }
      }
    }
  }
  cc::Surface boxes =
      surface(corners, {{0, 1, 2}, {3, 4, 5}, {6, 7, 0}, {8, 9, 10}, {11, 12, 13}, {14, 15, 8}}, 1);
  for (std::size_t v = 8; v < 16U; ++v) {
    boxes.weights[v] = on(2);
  }
  const std::array<std::int32_t, 3> three{-1, 0, 0};
  const std::vector<float> still3{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1,
                                  0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  std::vector<bw::cloth::BodyRecord> fitted;
  require(cc::fit_bodies(three, still3, boxes, 0.17F, fitted).ok() && fitted.size() == 2U,
          "a body on each box");
  // P (moving) lies 0.08 above bone 1's segment, Q (moving) past its +x end
  // and F, fixed, on its axis; S (moving) 0.0600750 from bone 2's axis over
  // its middle. Worked by the rule: bone 1's capsule moves to (0, -0.014203,
  // -0.0063125) off its centre with radius 0.0854573, R - |o|; its +x end
  // goes out 0.077709, as far as Q allows, and its -x end 0.186793 to its
  // vertices' range, so its length is 0.5555 + 0.264501 and its centre moves
  // (0.077709 - 0.186793) / 2 along x. Bone 2's keeps its centre, S setting
  // its radius to 0.0600750 - 0.01: S then lies at r + H from the segment
  // exactly, and as neither end comes nearer to S both go out to the
  // vertices' range, 0.098425 each. Were F counted, bone 1 would move three
  // times as far.
  const cc::Surface sheet = surface(
      {{0.05F, 0.08F, 0.01F}, {0.45F, 0.07F, 0}, {0, 0, 0}, {5, 0.06F, 0.003F}}, {{0, 1, 2}});
  const Flags held({false, false, true, false});
  const std::vector<bw::cloth::BodyRecord> under =
      cc::fit_under_garment(fitted, three, still3, boxes, sheet, held.view(), 0.01F);
  const auto at = [](const bw::cloth::BodyRecord& b, const V3& c, float tolerance) {
    return near(b.centre[0], c[0], tolerance) && near(b.centre[1], c[1], tolerance) &&
           near(b.centre[2], c[2], tolerance);
  };
  require(under.size() == 2U && near(under[0].radius, 0.0854573F) &&
              at(under[0], {-0.004542F, -0.014203F, -0.0063125F}, 5e-5F) &&
              near(under[0].length, 0.820001F, 1e-4F),
          "bone 1's capsule moved off-centre under P, its ends out to Q and to its range");
  require(near(under[1].radius, 0.0500750F) && at(under[1], {5, 0, 0}, 1e-5F) &&
              near(under[1].length, 0.499850F),
          "bone 2's radius set by S, its ends out to its range past S");
  std::vector<bw::cloth::BodyRecord> kept;
  const std::array<float, 3> reach{0.0F, 0.0F, 0.0F};
  require(cc::bodies_in_reach(under, still3, sheet, reach, kept).ok() && kept.size() == 1U &&
              kept[0].bone == 1U,
          "the body some particle reaches, F inside bone 1's");
  const cc::Surface apart =
      surface({{0.05F, 0.3F, 0}, {0.45F, 0.3F, 0}, {0.2F, 0.4F, 0}}, {{0, 1, 2}});
  require(cc::bodies_in_reach(under, still3, apart, reach, kept).error ==
              cc::ClothConversionError::NoBody,
          "a garment in reach of no body is NoBody");
}

// (cloth_conversion.hpp, 12c and 12k) on the panel. r is about 0.1, so n_c
// = 21 columns of 17 degrees, and the gap of 119.5 degrees opens the piece:
// it is not sampled. Its particles are W's vertices in their order, each
// with W's position, normal and L, and its triangles W's in their order and
// winding. Its fixed vertices are those on its top, so a particle is fixed
// exactly where its L is 0; the level under the top, L 0.01 (h / 3), is
// within 12j's band and is not. Alone catches an open piece sampled, its
// triangles reordered or rewound, or 12j's band applied to it.
void simulation_sheet_from_panel() {
  const cc::Surface w = panel();
  const cc::SimulationSheet sheet = panel_sheet(w);
  require(sheet.surface.positions == w.positions && sheet.surface.normals == w.normals,
          "the particles are W's vertices in their order, with W's positions and normals");
  require(sheet.surface.triangles == w.triangles, "the triangles are W's in order and winding");
  for (std::size_t i = 0; i < sheet.fixed.size(); ++i) {
    require(sheet.fixed[i] == (sheet.distances[i] == 0.0F), i, "fixed exactly where L is 0");
  }
}

using Scenario = bw::testing::Scenario<void>;
constexpr std::array kScenarios{
    Scenario{"one_layer_from_two", &one_layer_from_two},
    Scenario{"weld_and_cleanup", &weld_and_cleanup},
    Scenario{"weights_kept_matched_inpainted", &weights_kept_matched_inpainted},
    Scenario{"fixed_set_and_max_distance", &fixed_set_and_max_distance},
    Scenario{"backstop_maps", &backstop_maps},
    Scenario{"tethers_by_island", &tethers_by_island},
    Scenario{"render_binding_and_blend", &render_binding_and_blend},
    Scenario{"render_binding_blend_clamped", &render_binding_blend_clamped},
    Scenario{"garment_constants_converted", &garment_constants_converted},
    Scenario{"body_collider_made", &body_collider_made},
    Scenario{"collision_thicknesses_set", &collision_thicknesses_set},
    Scenario{"bodies_fitted", &bodies_fitted},
    Scenario{"simulation_sheet_from_panel", &simulation_sheet_from_panel},
};

} // namespace

int main(int argc, char** argv) { return bw::testing::run_scenario(argc, argv, kScenarios); }

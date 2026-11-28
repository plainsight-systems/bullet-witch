#include "bw/content_converter/cloth_conversion.hpp"

#include "cloth_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// Responsibility: rules 1 to 3 of bw/content_converter/cloth_conversion.hpp:
// one layer of a garment drawn as two, the weld, the fixed vertices and the
// distance from them.
//
// Readings of the header that the code encodes:
//   Rule 1. "One place" is the transitive closure of corners within
//   kWeldDistance. A pair is symmetric: each corner of either triangle lies
//   within kLayerOffset of a corner of the other. Triangles are paired in
//   index order, each with the lowest-numbered later triangle still
//   unpaired that passes. Orientation crosses an edge only where exactly
//   two kept triangles share it, and a piece is a set of kept triangles
//   connected through such edges. Each triangle's orientation is decided
//   once, against the neighbour it is reached from, as that neighbour was
//   decided. A triangle's facing away from the axis, for the last pass, is
//   that of the triangle written for it (its twin, or itself reversed,
//   when it is turned). The kept triangles are written in input order,
//   each as itself, its twin, or reversed.
//   Rule 2. "First earlier vertex" is judged on the given positions; a
//   vertex joins the vertex its first earlier neighbour joined. A
//   triangle's area is 0 when the cross product of two of its edges at the
//   welded positions, in float, is the zero vector, the cloth decoder's
//   test (bw/cloth/cloth_asset.hpp, rule 5).
namespace bw::content_converter {

namespace {

using cloth_detail::D3;
using cloth_detail::position;

// Vertices bucketed by the cell of size `cell` their position falls in.
class Grid {
public:
  Grid(const Surface& s, double cell) : surface_(s), cell_(cell) {
    for (std::uint32_t v = 0; v < s.positions.size(); ++v) {
      cells_[key(position(s, v))].push_back(v);
    }
  }
  // Every vertex within `reach` of p, in increasing order.
  [[nodiscard]] std::vector<std::uint32_t> near(const D3& p, double reach) const {
    std::vector<std::uint32_t> out;
    const Key k = key(p);
    for (std::int64_t dx = -1; dx <= 1; ++dx) {
      for (std::int64_t dy = -1; dy <= 1; ++dy) {
        for (std::int64_t dz = -1; dz <= 1; ++dz) {
          const auto found = cells_.find({k[0] + dx, k[1] + dy, k[2] + dz});
          if (found == cells_.end()) {
            continue;
          }
          for (const std::uint32_t v : found->second) {
            if (cloth_detail::length(position(surface_, v) - p) <= reach) {
              out.push_back(v);
            }
          }
        }
      }
    }
    std::sort(out.begin(), out.end());
    return out;
  }

private:
  using Key = std::array<std::int64_t, 3>;
  [[nodiscard]] Key key(const D3& p) const {
    return {static_cast<std::int64_t>(std::floor(p.x / cell_)),
            static_cast<std::int64_t>(std::floor(p.y / cell_)),
            static_cast<std::int64_t>(std::floor(p.z / cell_))};
  }
  const Surface& surface_;
  double cell_;
  std::map<Key, std::vector<std::uint32_t>> cells_{};
};

bool within_corners(const Surface& s, const std::array<std::uint32_t, 3>& t,
                    const std::array<std::uint32_t, 3>& u) {
  return std::all_of(t.begin(), t.end(), [&](std::uint32_t a) {
    return std::any_of(u.begin(), u.end(), [&](std::uint32_t b) {
      return cloth_detail::length(position(s, a) - position(s, b)) <=
             static_cast<double>(kLayerOffset);
    });
  });
}

bool faces_away(const Surface& s, const std::array<std::uint32_t, 3>& t, const BodyAxis& axis) {
  const D3 a = position(s, t[0]);
  const D3 b = position(s, t[1]);
  const D3 c = position(s, t[2]);
  const D3 centroid = (a + b + c) * (1.0 / 3.0);
  const D3 d = cloth_detail::unit(cloth_detail::to_d3(axis.direction));
  const D3 from = centroid - cloth_detail::to_d3(axis.point);
  const D3 radial = from - (d * cloth_detail::dot(from, d));
  return cloth_detail::dot(cloth_detail::cross(b - a, c - a), radial) > 0.0;
}

// The triangle's area times the cosine between its face normal, by its
// winding, and the direction from the axis to its centroid: half its
// cross product projected on that unit direction.
double area_facing(const Surface& s, const std::array<std::uint32_t, 3>& t, const BodyAxis& axis) {
  const D3 a = position(s, t[0]);
  const D3 b = position(s, t[1]);
  const D3 c = position(s, t[2]);
  const D3 centroid = (a + b + c) * (1.0 / 3.0);
  const D3 d = cloth_detail::unit(cloth_detail::to_d3(axis.direction));
  const D3 from = centroid - cloth_detail::to_d3(axis.point);
  const D3 radial = cloth_detail::unit(from - (d * cloth_detail::dot(from, d)));
  return 0.5 * cloth_detail::dot(cloth_detail::cross(b - a, c - a), radial);
}

// Whether triangle t runs along the edge (p, q) of places, p < q, from p
// to q.
bool runs_forward(const std::array<std::uint32_t, 3>& places, std::uint32_t p, std::uint32_t q) {
  for (std::size_t k = 0; k < 3U; ++k) {
    if (places[k] == p && places[(k + 1U) % 3U] == q) {
      return true;
    }
  }
  return false;
}

// Rule 2's normals: the step's output normals at the bind pose
// (simulation.hpp, step 9). A vertex whose sum is 0 keeps the normal the
// weld kept.
void step_normals(Surface& sheet) {
  std::vector<D3> sum(sheet.positions.size());
  for (const std::array<std::uint32_t, 3>& t : sheet.triangles) {
    const D3 a = position(sheet, t[0]);
    const D3 n = cloth_detail::unit(
        cloth_detail::cross(position(sheet, t[1]) - a, position(sheet, t[2]) - a));
    for (const std::uint32_t v : t) {
      sum[v] = sum[v] + n;
    }
  }
  for (std::size_t v = 0; v < sum.size(); ++v) {
    const D3 n = cloth_detail::unit(sum[v]);
    if (cloth_detail::length(n) > 0.0) {
      sheet.normals[v] = cloth_detail::to_f3(n);
    }
  }
}

} // namespace

// This project's rule (cloth_conversion.hpp, rule 1).
Surface one_layer(const Surface& garment, const BodyAxis& axis) {
  const std::size_t tri_count = garment.triangles.size();
  const Grid weld_grid(garment, static_cast<double>(kWeldDistance));
  cloth_detail::Sets places(garment.positions.size());
  for (std::uint32_t v = 0; v < garment.positions.size(); ++v) {
    for (const std::uint32_t u : weld_grid.near(position(garment, v), kWeldDistance)) {
      places.join(v, u);
    }
  }
  std::vector<std::array<std::uint32_t, 3>> place_of(tri_count);
  for (std::size_t i = 0; i < tri_count; ++i) {
    for (std::size_t k = 0; k < 3U; ++k) {
      place_of[i][k] = places.find(garment.triangles[i][k]);
    }
  }

  // Pairs.
  std::vector<std::vector<std::uint32_t>> triangles_of(garment.positions.size());
  for (std::uint32_t i = 0; i < tri_count; ++i) {
    for (const std::uint32_t v : garment.triangles[i]) {
      triangles_of[v].push_back(i);
    }
  }
  const Grid layer_grid(garment, static_cast<double>(kLayerOffset));
  constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();
  std::vector<std::uint32_t> partner(tri_count, kNone);
  for (std::uint32_t i = 0; i < tri_count; ++i) {
    if (partner[i] != kNone) {
      continue;
    }
    const std::array<std::uint32_t, 3>& t = garment.triangles[i];
    std::vector<std::uint32_t> candidates;
    for (const std::uint32_t v : layer_grid.near(position(garment, t[0]), kLayerOffset)) {
      candidates.insert(candidates.end(), triangles_of[v].begin(), triangles_of[v].end());
    }
    std::sort(candidates.begin(), candidates.end());
    for (const std::uint32_t j : candidates) {
      if (j <= i || partner[j] != kNone) {
        continue;
      }
      const std::array<std::uint32_t, 3>& u = garment.triangles[j];
      if (within_corners(garment, t, u) && within_corners(garment, u, t)) {
        partner[i] = j;
        partner[j] = i;
        break;
      }
    }
  }
  // Kept, and each kept triangle's twin.
  std::vector<bool> kept(tri_count, true);
  for (std::uint32_t i = 0; i < tri_count; ++i) {
    const std::uint32_t j = partner[i];
    if (j == kNone || j < i) {
      continue;
    }
    const bool away_i = faces_away(garment, garment.triangles[i], axis);
    const bool away_j = faces_away(garment, garment.triangles[j], axis);
    kept[(away_j && !away_i) ? i : j] = false;
  }

  // One orientation a piece, across edges two kept triangles share.
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::uint32_t>> edge_triangles;
  for (std::uint32_t i = 0; i < tri_count; ++i) {
    if (!kept[i]) {
      continue;
    }
    for (std::size_t k = 0; k < 3U; ++k) {
      const std::uint32_t a = place_of[i][k];
      const std::uint32_t b = place_of[i][(k + 1U) % 3U];
      if (a != b) {
        edge_triangles[{std::min(a, b), std::max(a, b)}].push_back(i);
      }
    }
  }
  struct Neighbour {
    std::uint32_t triangle;
    std::uint32_t p;
    std::uint32_t q;
  };
  std::vector<std::vector<Neighbour>> adjacent(tri_count);
  for (const auto& [edge, list] : edge_triangles) {
    if (list.size() == 2U && list[0] != list[1]) {
      adjacent[list[0]].push_back({list[1], edge.first, edge.second});
      adjacent[list[1]].push_back({list[0], edge.first, edge.second});
    }
  }
  std::vector<std::optional<bool>> flip(tri_count);
  std::vector<std::uint32_t> piece(tri_count, kNone);
  for (std::uint32_t seed = 0; seed < tri_count; ++seed) {
    if (!kept[seed] || flip[seed].has_value()) {
      continue;
    }
    flip[seed] = false;
    piece[seed] = seed;
    std::deque<std::uint32_t> open{seed};
    while (!open.empty()) {
      const std::uint32_t x = open.front();
      open.pop_front();
      for (const Neighbour& n : adjacent[x]) {
        const bool forward_x = runs_forward(place_of[x], n.p, n.q) != flip[x].value_or(false);
        const bool forward_y = runs_forward(place_of[n.triangle], n.p, n.q);
        if (!flip[n.triangle].has_value()) {
          flip[n.triangle] = forward_x == forward_y;
          piece[n.triangle] = seed;
          open.push_back(n.triangle);
        }
      }
    }
  }

  // The triangle written for kept triangle i: itself, or when turned its
  // twin, or itself reversed where it has none.
  const auto written = [&](std::uint32_t i, bool turned) -> std::array<std::uint32_t, 3> {
    if (!turned) {
      return garment.triangles[i];
    }
    if (partner[i] != kNone) {
      return garment.triangles[partner[i]];
    }
    const std::array<std::uint32_t, 3>& t = garment.triangles[i];
    return {t[0], t[2], t[1]};
  };
  // Last, a piece facing toward the axis over most of its area is turned
  // whole.
  std::vector<double> facing(tri_count, 0.0);
  for (std::uint32_t i = 0; i < tri_count; ++i) {
    if (kept[i]) {
      facing[piece[i]] += area_facing(garment, written(i, flip[i].value_or(false)), axis);
    }
  }
  Surface out;
  out.positions = garment.positions;
  out.normals = garment.normals;
  out.weights = garment.weights;
  for (std::uint32_t i = 0; i < tri_count; ++i) {
    if (!kept[i]) {
      continue;
    }
    const bool turned = flip[i].value_or(false) != (facing[piece[i]] < 0.0);
    out.triangles.push_back(written(i, turned));
  }
  return out;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/ClothingSystemEditor/Private/ClothingAssetFactory.cpp:356-397, 434-438,
// 471-475
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAsset/Source/ChaosClothAsset/Public/ChaosClothAsset/
// ClothGeometryTools.h:98-102 (degenerate triangles and unused vertices removed)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Private/
// ChaosClothAsset/ClothDataflowTools.cpp:52-139 (the import's weld, threshold 0.00002)
Surface weld_sheet(const Surface& sheet) {
  const std::size_t n = sheet.positions.size();
  const Grid grid(sheet, static_cast<double>(kWeldDistance));
  std::vector<std::uint32_t> target(n);
  for (std::uint32_t v = 0; v < n; ++v) {
    target[v] = v;
    for (const std::uint32_t u : grid.near(position(sheet, v), kWeldDistance)) {
      if (u < v) {
        target[v] = target[u];
        break;
      }
    }
  }
  std::vector<std::array<std::uint32_t, 3>> triangles;
  for (const std::array<std::uint32_t, 3>& t : sheet.triangles) {
    const std::array<std::uint32_t, 3> w{target[t[0]], target[t[1]], target[t[2]]};
    if (w[0] == w[1] || w[1] == w[2] || w[0] == w[2]) {
      continue;
    }
    const std::array<float, 3>& pa = sheet.positions[w[0]];
    const std::array<float, 3>& pb = sheet.positions[w[1]];
    const std::array<float, 3>& pc = sheet.positions[w[2]];
    const std::array<float, 3> e1{pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
    const std::array<float, 3> e2{pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
    const std::array<float, 3> c{(e1[1] * e2[2]) - (e1[2] * e2[1]),
                                 (e1[2] * e2[0]) - (e1[0] * e2[2]),
                                 (e1[0] * e2[1]) - (e1[1] * e2[0])};
    if (!(((c[0] * c[0]) + (c[1] * c[1]) + (c[2] * c[2])) > 0.0F)) {
      continue;
    }
    triangles.push_back(w);
  }
  constexpr std::uint32_t kUnused = std::numeric_limits<std::uint32_t>::max();
  std::vector<std::uint32_t> remap(n, kUnused);
  for (const std::array<std::uint32_t, 3>& t : triangles) {
    for (const std::uint32_t v : t) {
      remap[v] = 0;
    }
  }
  Surface out;
  for (std::uint32_t v = 0; v < n; ++v) {
    if (remap[v] == kUnused) {
      continue;
    }
    remap[v] = static_cast<std::uint32_t>(out.positions.size());
    out.positions.push_back(sheet.positions[v]);
    out.normals.push_back(sheet.normals[v]);
    out.weights.push_back(sheet.weights[v]);
  }
  for (const std::array<std::uint32_t, 3>& t : triangles) {
    out.triangles.push_back({remap[t[0]], remap[t[1]], remap[t[2]]});
  }
  step_normals(out);
  return out;
}

// This project's rule (cloth_conversion.hpp, rule 3).
std::vector<bool> fixed_vertices(const Surface& sheet, std::span<const bool> sway) {
  std::vector<bool> fixed(sheet.positions.size(), true);
  for (std::size_t v = 0; v < sheet.weights.size(); ++v) {
    const SurfaceWeights& w = sheet.weights[v];
    for (std::size_t k = 0; k < w.bones.size(); ++k) {
      if (w.weights[k] > 0.0F && w.bones[k] < sway.size() && sway[w.bones[k]]) {
        fixed[v] = false;
      }
    }
  }
  return fixed;
}

// This project's rule (cloth_conversion.hpp, rule 3).
std::vector<float> distances_from_fixed(const Surface& sheet, std::span<const bool> fixed) {
  std::vector<std::uint32_t> sources;
  for (std::uint32_t v = 0; v < sheet.positions.size(); ++v) {
    if (fixed[v]) {
      sources.push_back(v);
    }
  }
  const cloth_detail::Edges edges = cloth_detail::edges_of(sheet.positions.size(), sheet.triangles);
  const std::vector<double> along = cloth_detail::distance_along(sheet, edges, sources);
  std::vector<float> out(along.size());
  for (std::size_t v = 0; v < along.size(); ++v) {
    out[v] = static_cast<float>(along[v]);
  }
  return out;
}

} // namespace bw::content_converter

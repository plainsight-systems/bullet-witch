#include "bw/content_converter/cloth_conversion.hpp"

#include "cloth_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// Responsibility: rule 4 of bw/content_converter/cloth_conversion.hpp, the
// sheet's bone weights: the fixed vertices' own, the matched vertices'
// from the body surface, the rest by weight inpainting, then smoothing.
//
// Readings of the header that the code encodes:
//   The body's normal at the closest point is its three vertices' normals
//   blended by the point's barycentrics and normalized, the source's. The
//   closest triangle is the first of equals in triangle order. A matched
//   vertex's blended weights, like every other set of weights the rule
//   writes, keep their largest cloth::kMaxParticleInfluences and are
//   normalized: the sheet holds no more. The system is solved per piece,
//   which is the whole system's solution since Q joins no two pieces; the
//   columns are the bones the piece's matched rows name, in increasing
//   order. "Within" the radius along the sheet includes the radius. A
//   smoothing pass's mean is over every neighbour by sheet edges, a
//   neighbour with no weights counting as zeros; a vertex whose neighbours
//   hold no weight is left as it is. Weights are written largest first, the
//   lower bone first among equals. Arithmetic is in double.
namespace bw::content_converter {

namespace {

using cloth_detail::D3;
using cloth_detail::position;
using Sparse = std::vector<std::pair<std::uint32_t, double>>;

// Rule 4: a triangle whose twice area is at or under twice this is small.
constexpr double kSmallTriangleArea = 1e-8;

void add_to(Sparse& s, std::uint32_t bone, double w) {
  for (auto& [b, v] : s) {
    if (b == bone) {
      v += w;
      return;
    }
  }
  s.emplace_back(bone, w);
}

double weight_of(const Sparse& s, std::uint32_t bone) {
  for (const auto& [b, v] : s) {
    if (b == bone) {
      return v;
    }
  }
  return 0.0;
}

// The largest kMaxParticleInfluences entries above 0, normalized; empty
// when none is above 0.
Sparse top_normalized(Sparse s) {
  std::erase_if(s, [](const auto& e) { return !(e.second > 0.0); });
  std::sort(s.begin(), s.end(), [](const auto& a, const auto& b) {
    return a.second != b.second ? a.second > b.second : a.first < b.first;
  });
  if (s.size() > cloth::kMaxParticleInfluences) {
    s.resize(cloth::kMaxParticleInfluences);
  }
  double sum = 0.0;
  for (const auto& e : s) {
    sum += e.second;
  }
  if (!(sum > 0.0)) {
    return {};
  }
  for (auto& e : s) {
    e.second /= sum;
  }
  return s;
}

Sparse to_sparse(const SurfaceWeights& w) {
  Sparse s;
  for (std::size_t k = 0; k < w.bones.size(); ++k) {
    if (w.weights[k] > 0.0F) {
      add_to(s, w.bones[k], w.weights[k]);
    }
  }
  return s;
}

SurfaceWeights to_surface(const Sparse& s) {
  SurfaceWeights out;
  for (std::size_t k = 0; k < s.size() && k < out.bones.size(); ++k) {
    out.bones[k] = s[k].first;
    out.weights[k] = static_cast<float>(s[k].second);
  }
  return out;
}

struct Box {
  D3 lo{};
  D3 hi{};
};

double box_distance(const Box& b, const D3& p) {
  const double dx = std::max({b.lo.x - p.x, 0.0, p.x - b.hi.x});
  const double dy = std::max({b.lo.y - p.y, 0.0, p.y - b.hi.y});
  const double dz = std::max({b.lo.z - p.z, 0.0, p.z - b.hi.z});
  return std::sqrt((dx * dx) + (dy * dy) + (dz * dz));
}

// Solves A x = b for each column of b in place by Gaussian elimination with
// partial pivoting, the first of equal pivots; A is n x n row-major.
// Returns the unknown whose pivot is 0, the system then singular and `b`
// left part-way, or nothing when every pivot is above 0 in magnitude.
std::optional<std::size_t> solve_dense(std::vector<double> a, std::size_t n, std::vector<double>& b,
                                       std::size_t cols) {
  for (std::size_t c = 0; c < n; ++c) {
    std::size_t pivot = c;
    for (std::size_t r = c + 1U; r < n; ++r) {
      if (std::abs(a[(r * n) + c]) > std::abs(a[(pivot * n) + c])) {
        pivot = r;
      }
    }
    if (pivot != c) {
      for (std::size_t k = 0; k < n; ++k) {
        std::swap(a[(c * n) + k], a[(pivot * n) + k]);
      }
      for (std::size_t k = 0; k < cols; ++k) {
        std::swap(b[(c * cols) + k], b[(pivot * cols) + k]);
      }
    }
    const double d = a[(c * n) + c];
    if (d == 0.0) {
      return c;
    }
    for (std::size_t r = c + 1U; r < n; ++r) {
      const double f = a[(r * n) + c] / d;
      if (f == 0.0) {
        continue;
      }
      for (std::size_t k = c; k < n; ++k) {
        a[(r * n) + k] -= f * a[(c * n) + k];
      }
      for (std::size_t k = 0; k < cols; ++k) {
        b[(r * cols) + k] -= f * b[(c * cols) + k];
      }
    }
  }
  for (std::size_t c = n; c-- > 0U;) {
    const double d = a[(c * n) + c];
    for (std::size_t k = 0; k < cols; ++k) {
      double v = b[(c * cols) + k];
      for (std::size_t j = c + 1U; j < n; ++j) {
        v -= a[(c * n) + j] * b[(j * cols) + k];
      }
      b[(c * cols) + k] = v / d;
    }
  }
  return std::nullopt;
}

// A triangle's cotangent at each corner and its mixed Voronoi area there,
// from its edges ab, ac, bc and twice its area.
struct CornerTerms {
  std::array<double, 3> cot{};
  std::array<double, 3> voronoi{};
};

CornerTerms corner_terms(const D3& ab, const D3& ac, const D3& bc, double twice) {
  CornerTerms out;
  if (!(twice > 2.0 * kSmallTriangleArea)) {
    // A small triangle, one of area 0 included, takes an equilateral
    // triangle's cotangents and a third of the small area at each corner.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Solvers/
    // PrecomputedMeshWeightData.cpp:93-104
    const double cot_of_60 = 1.0 / std::sqrt(3.0);
    out.cot = {cot_of_60, cot_of_60, cot_of_60};
    out.voronoi = {kSmallTriangleArea / 3.0, kSmallTriangleArea / 3.0, kSmallTriangleArea / 3.0};
    return out;
  }
  const std::array<double, 3> cot{cloth_detail::dot(ab, ac) / twice,
                                  -cloth_detail::dot(ab, bc) / twice,
                                  cloth_detail::dot(ac, bc) / twice};
  out.cot = cot;
  const double area = 0.5 * twice;
  if (cot[0] < 0.0 || cot[1] < 0.0 || cot[2] < 0.0) {
    for (std::size_t k = 0; k < 3U; ++k) {
      out.voronoi[k] = (cot[k] < 0.0 ? 0.5 : 0.25) * area;
    }
    return out;
  }
  const double lab = cloth_detail::dot(ab, ab);
  const double lac = cloth_detail::dot(ac, ac);
  const double lbc = cloth_detail::dot(bc, bc);
  out.voronoi = {((lab * cot[2]) + (lac * cot[1])) / 8.0, ((lab * cot[2]) + (lbc * cot[0])) / 8.0,
                 ((lac * cot[1]) + (lbc * cot[0])) / 8.0};
  return out;
}

// Q = -L + L M^-1 L over the sheet, dense, row-major.
std::vector<double> inpainting_matrix(const Surface& s) {
  const std::size_t n = s.positions.size();
  std::vector<std::vector<std::pair<std::uint32_t, double>>> l(n);
  std::vector<double> mass(n, 0.0);
  const auto add_l = [&l](std::uint32_t i, std::uint32_t j, double v) {
    for (auto& [k, w] : l[i]) {
      if (k == j) {
        w += v;
        return;
      }
    }
    l[i].emplace_back(j, v);
  };
  for (const std::array<std::uint32_t, 3>& t : s.triangles) {
    const D3 a = position(s, t[0]);
    const D3 b = position(s, t[1]);
    const D3 c = position(s, t[2]);
    const D3 ab = b - a;
    const D3 ac = c - a;
    const D3 bc = c - b;
    const double twice = cloth_detail::length(cloth_detail::cross(ab, ac));
    const CornerTerms terms = corner_terms(ab, ac, bc, twice);
    const std::array<double, 3>& cot = terms.cot;
    const std::array<double, 3>& voronoi = terms.voronoi;
    for (std::size_t k = 0; k < 3U; ++k) {
      mass[t[k]] += voronoi[k];
      const std::uint32_t i = t[(k + 1U) % 3U];
      const std::uint32_t j = t[(k + 2U) % 3U];
      add_l(i, j, cot[k]);
      add_l(j, i, cot[k]);
    }
  }
  for (std::uint32_t i = 0; i < n; ++i) {
    double sum = 0.0;
    for (const auto& e : l[i]) {
      sum += e.second;
    }
    add_l(i, i, -sum);
  }
  std::vector<double> q(n * n, 0.0);
  for (std::uint32_t i = 0; i < n; ++i) {
    for (const auto& [k, lik] : l[i]) {
      q[(std::size_t{i} * n) + k] -= lik;
      if (!(mass[k] > 0.0)) {
        continue;
      }
      for (const auto& [j, lkj] : l[k]) {
        q[(std::size_t{i} * n) + j] += lik * lkj / mass[k];
      }
    }
  }
  return q;
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Operations/
// TransferBoneWeights.cpp:37-107, 426-430, 499-550, 561-592, 597-617, 665-700, 737-766
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Public/Solvers/
// LaplacianMatrixAssembly.h:905-967
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Solvers/
// PrecomputedMeshWeightData.cpp:35-107
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Solvers/Internal/
// QuadraticProgramming.cpp:59-256
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/Runtime/GeometryProcessing/Source/DynamicMesh/Private/Operations/
// SmoothBoneWeights.cpp:150-319, 397-506
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Private/
// ChaosClothAsset/TransferSkinWeightsNode.cpp:592, 603-607
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Public/
// ChaosClothAsset/TransferSkinWeightsNode.h:14-172
// Departs in one step: the fixed vertices keep the original's weights and
// stand as matched (this project's rule, cloth_conversion.hpp, rule 4).
ClothConversionFailure sheet_weights(const Surface& sheet, std::span<const bool> fixed,
                                     const Surface& body, std::vector<SurfaceWeights>& out) {
  const std::size_t n = sheet.positions.size();
  out.assign(n, SurfaceWeights{});
  if (n == 0U) {
    return {};
  }
  D3 lo = position(sheet, 0);
  D3 hi = lo;
  for (std::uint32_t v = 0; v < n; ++v) {
    const D3 p = position(sheet, v);
    lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
    hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
  }
  const double radius =
      static_cast<double>(kTransferRadiusFraction) * cloth_detail::length(hi - lo);
  const double threshold = static_cast<double>(kTransferNormalDegrees) * std::numbers::pi / 180.0;

  std::vector<Box> boxes(body.triangles.size());
  for (std::size_t i = 0; i < body.triangles.size(); ++i) {
    const D3 a = position(body, body.triangles[i][0]);
    const D3 b = position(body, body.triangles[i][1]);
    const D3 c = position(body, body.triangles[i][2]);
    boxes[i] = {{std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y}), std::min({a.z, b.z, c.z})},
                {std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y}), std::max({a.z, b.z, c.z})}};
  }

  std::vector<Sparse> w(n);
  std::vector<bool> matched(n, false);
  for (std::uint32_t v = 0; v < n; ++v) {
    if (fixed[v]) {
      w[v] = to_sparse(sheet.weights[v]);
      matched[v] = true;
      continue;
    }
    const D3 p = position(sheet, v);
    std::size_t best = body.triangles.size();
    cloth_detail::Closest closest{};
    closest.distance = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < body.triangles.size(); ++i) {
      if (box_distance(boxes[i], p) >= closest.distance) {
        continue;
      }
      const std::array<std::uint32_t, 3>& t = body.triangles[i];
      const cloth_detail::Closest c = cloth_detail::closest_on_triangle(
          p, position(body, t[0]), position(body, t[1]), position(body, t[2]));
      if (c.distance < closest.distance) {
        closest = c;
        best = i;
      }
    }
    if (best == body.triangles.size() || closest.distance > radius) {
      continue;
    }
    const std::array<std::uint32_t, 3>& t = body.triangles[best];
    D3 normal{};
    for (std::size_t k = 0; k < 3U; ++k) {
      normal = normal + (cloth_detail::to_d3(body.normals[t[k]]) * closest.barycentrics[k]);
    }
    const double cosine = std::clamp(
        cloth_detail::dot(cloth_detail::unit(normal), cloth_detail::to_d3(sheet.normals[v])), -1.0,
        1.0);
    const double angle = std::acos(cosine);
    if (!(angle <= threshold || (std::numbers::pi - angle) <= threshold)) {
      continue;
    }
    Sparse blended;
    for (std::size_t k = 0; k < 3U; ++k) {
      const SurfaceWeights& bw = body.weights[t[k]];
      for (std::size_t s = 0; s < bw.bones.size(); ++s) {
        if (bw.weights[s] > 0.0F) {
          add_to(blended, bw.bones[s], closest.barycentrics[k] * bw.weights[s]);
        }
      }
    }
    w[v] = top_normalized(std::move(blended));
    if (w[v].empty()) {
      return {ClothConversionError::WeightsUnsolved, v};
    }
    matched[v] = true;
  }

  // Each piece needs a fixed row.
  const std::vector<std::uint32_t> piece = cloth_detail::vertex_pieces(sheet);
  std::vector<bool> held(n, false);
  for (std::uint32_t v = 0; v < n; ++v) {
    held[piece[v]] = held[piece[v]] || matched[v];
  }
  for (std::uint32_t v = 0; v < n; ++v) {
    if (piece[v] == v && !held[v]) {
      return {ClothConversionError::PieceUnmatched, v};
    }
  }

  // Inpainting, per piece.
  const std::vector<double> q = inpainting_matrix(sheet);
  std::vector<std::uint32_t> filled;
  for (std::uint32_t root = 0; root < n; ++root) {
    if (piece[root] != root) {
      continue;
    }
    std::vector<std::uint32_t> vars;
    std::vector<std::uint32_t> knowns;
    for (std::uint32_t v = 0; v < n; ++v) {
      if (piece[v] == root) {
        (matched[v] ? knowns : vars).push_back(v);
      }
    }
    if (vars.empty()) {
      continue;
    }
    std::vector<std::uint32_t> bones;
    for (const std::uint32_t v : knowns) {
      for (const auto& e : w[v]) {
        bones.push_back(e.first);
      }
    }
    std::sort(bones.begin(), bones.end());
    bones.erase(std::unique(bones.begin(), bones.end()), bones.end());
    const std::size_t nv = vars.size();
    const std::size_t nc = bones.size();
    std::vector<double> a(nv * nv);
    std::vector<double> rhs(nv * nc, 0.0);
    for (std::size_t r = 0; r < nv; ++r) {
      for (std::size_t c = 0; c < nv; ++c) {
        a[(r * nv) + c] = q[(std::size_t{vars[r]} * n) + vars[c]];
      }
      for (const std::uint32_t f : knowns) {
        const double qf = q[(std::size_t{vars[r]} * n) + f];
        if (qf == 0.0) {
          continue;
        }
        for (std::size_t c = 0; c < nc; ++c) {
          rhs[(r * nc) + c] -= qf * weight_of(w[f], bones[c]);
        }
      }
    }
    if (const std::optional<std::size_t> singular = solve_dense(std::move(a), nv, rhs, nc)) {
      return {ClothConversionError::WeightsUnsolved, vars[*singular]};
    }
    for (std::size_t r = 0; r < nv; ++r) {
      Sparse s;
      for (std::size_t c = 0; c < nc; ++c) {
        const double value = rhs[(r * nc) + c];
        if (value > static_cast<double>(kWeightDropThreshold)) {
          s.emplace_back(bones[c], std::clamp(value, 0.0, 1.0));
        }
      }
      w[vars[r]] = top_normalized(std::move(s));
      if (w[vars[r]].empty()) {
        return {ClothConversionError::WeightsUnsolved, vars[r]};
      }
      filled.push_back(vars[r]);
    }
  }
  std::sort(filled.begin(), filled.end());

  // Smoothing over the filled vertices and the matched ones within the
  // radius of one along the sheet, the fixed left out.
  const cloth_detail::Edges edges = cloth_detail::edges_of(n, sheet.triangles);
  const std::vector<double> reach = cloth_detail::distance_along(sheet, edges, filled);
  std::vector<std::uint32_t> smoothed;
  for (std::uint32_t v = 0; v < n; ++v) {
    if (!fixed[v] && reach[v] <= radius) {
      smoothed.push_back(v);
    }
  }
  for (std::uint32_t pass = 0; pass < kSmoothingPasses; ++pass) {
    for (const std::uint32_t v : smoothed) {
      const std::vector<std::uint32_t>& around = edges.neighbours[v];
      if (around.empty()) {
        continue;
      }
      Sparse target;
      for (const std::uint32_t y : around) {
        for (const auto& e : w[y]) {
          add_to(target, e.first, e.second);
        }
      }
      if (target.empty()) {
        continue;
      }
      Sparse moved;
      for (const auto& e : w[v]) {
        add_to(moved, e.first, 0.0);
      }
      for (const auto& e : target) {
        add_to(moved, e.first, 0.0);
      }
      const double count = static_cast<double>(around.size());
      for (auto& [b, value] : moved) {
        const double own = weight_of(w[v], b);
        const double mean = weight_of(target, b) / count;
        value =
            std::clamp(own + ((mean - own) * static_cast<double>(kSmoothingStrength)), 0.0, 1.0);
      }
      w[v] = top_normalized(std::move(moved));
    }
  }

  for (std::uint32_t v = 0; v < n; ++v) {
    out[v] = fixed[v] ? sheet.weights[v] : to_surface(w[v]);
  }
  return {};
}

} // namespace bw::content_converter

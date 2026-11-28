#ifndef BW_CONTENT_CONVERTER_CLOTH_GEOMETRY_HPP
#define BW_CONTENT_CONVERTER_CLOTH_GEOMETRY_HPP

#include "bw/content_converter/cloth_conversion.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <numeric>
#include <queue>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

// Responsibility: the double-precision geometry the cloth conversion's
// rules share (cloth_conversion.hpp): vectors, the closest point of a
// triangle, a surface's unique edges and neighbours, its pieces, the
// distance along it, and a body at the bind pose and a point's distance to
// its segment. Private to the tool's library; no public header
// names it. Every loop runs in index order and the library is built without
// fused multiply-adds, so a result depends on the host only through the C
// library's sin, cos, acos and cbrt, which the rules call.
namespace bw::content_converter::cloth_detail {

struct D3 {
  double x{};
  double y{};
  double z{};
};

[[nodiscard]] inline D3 operator+(const D3& a, const D3& b) noexcept {
  return {a.x + b.x, a.y + b.y, a.z + b.z};
}
[[nodiscard]] inline D3 operator-(const D3& a, const D3& b) noexcept {
  return {a.x - b.x, a.y - b.y, a.z - b.z};
}
[[nodiscard]] inline D3 operator*(const D3& a, double s) noexcept {
  return {a.x * s, a.y * s, a.z * s};
}
[[nodiscard]] inline double dot(const D3& a, const D3& b) noexcept {
  return (a.x * b.x) + (a.y * b.y) + (a.z * b.z);
}
[[nodiscard]] inline D3 cross(const D3& a, const D3& b) noexcept {
  return {(a.y * b.z) - (a.z * b.y), (a.z * b.x) - (a.x * b.z), (a.x * b.y) - (a.y * b.x)};
}
[[nodiscard]] inline double length(const D3& a) noexcept { return std::sqrt(dot(a, a)); }
// The unit vector along `a`, or zero for a zero vector.
[[nodiscard]] inline D3 unit(const D3& a) noexcept {
  const double l = length(a);
  return l > 0.0 ? a * (1.0 / l) : D3{};
}
[[nodiscard]] inline D3 to_d3(const std::array<float, 3>& a) noexcept { return {a[0], a[1], a[2]}; }
[[nodiscard]] inline std::array<float, 3> to_f3(const D3& a) noexcept {
  return {static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)};
}

// The closest point of triangle ABC to P, its barycentrics over A, B, C and
// its distance.
struct Closest {
  D3 point{};
  std::array<double, 3> barycentrics{};
  double distance{};
};

[[nodiscard]] inline Closest closest_on_triangle(const D3& p, const D3& a, const D3& b,
                                                 const D3& c) noexcept {
  const auto at = [&](double u, double v, double w) {
    const D3 q = (a * u) + (b * v) + (c * w);
    return Closest{q, {u, v, w}, length(p - q)};
  };
  const D3 ab = b - a;
  const D3 ac = c - a;
  const D3 ap = p - a;
  const double d1 = dot(ab, ap);
  const double d2 = dot(ac, ap);
  if (d1 <= 0.0 && d2 <= 0.0) {
    return at(1.0, 0.0, 0.0);
  }
  const D3 bp = p - b;
  const double d3 = dot(ab, bp);
  const double d4 = dot(ac, bp);
  if (d3 >= 0.0 && d4 <= d3) {
    return at(0.0, 1.0, 0.0);
  }
  const double vc = (d1 * d4) - (d3 * d2);
  if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) {
    const double v = d1 / (d1 - d3);
    return at(1.0 - v, v, 0.0);
  }
  const D3 cp = p - c;
  const double d5 = dot(ab, cp);
  const double d6 = dot(ac, cp);
  if (d6 >= 0.0 && d5 <= d6) {
    return at(0.0, 0.0, 1.0);
  }
  const double vb = (d5 * d2) - (d1 * d6);
  if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) {
    const double w = d2 / (d2 - d6);
    return at(1.0 - w, 0.0, w);
  }
  const double va = (d3 * d6) - (d5 * d4);
  if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0) {
    const double w = (d4 - d3) / ((d4 - d3) + (d5 - d6));
    return at(0.0, 1.0 - w, w);
  }
  const double sum = va + vb + vc;
  if (!(sum != 0.0)) {
    return at(1.0, 0.0, 0.0);
  }
  const double v = vb / sum;
  const double w = vc / sum;
  return at(1.0 - v - w, v, w);
}

// The barycentrics of P's projection on the plane of ABC; zeros for a
// triangle of no area.
[[nodiscard]] inline std::array<double, 3> plane_barycentrics(const D3& p, const D3& a, const D3& b,
                                                              const D3& c) noexcept {
  const D3 v0 = b - a;
  const D3 v1 = c - a;
  const D3 v2 = p - a;
  const double d00 = dot(v0, v0);
  const double d01 = dot(v0, v1);
  const double d11 = dot(v1, v1);
  const double d20 = dot(v2, v0);
  const double d21 = dot(v2, v1);
  const double den = (d00 * d11) - (d01 * d01);
  if (!(den != 0.0)) {
    return {};
  }
  const double v = ((d11 * d20) - (d01 * d21)) / den;
  const double w = ((d00 * d21) - (d01 * d20)) / den;
  return {1.0 - v - w, v, w};
}

[[nodiscard]] inline D3 position(const Surface& s, std::uint32_t v) noexcept {
  return to_d3(s.positions[v]);
}

// A surface's unique undirected edges, each (lower, higher), sorted, and
// each vertex's neighbours in increasing order.
struct Edges {
  std::vector<std::pair<std::uint32_t, std::uint32_t>> list{};
  std::vector<std::vector<std::uint32_t>> neighbours{};
};

[[nodiscard]] inline Edges edges_of(std::size_t vertex_count,
                                    std::span<const std::array<std::uint32_t, 3>> triangles) {
  Edges out;
  for (const std::array<std::uint32_t, 3>& t : triangles) {
    for (std::size_t k = 0; k < 3U; ++k) {
      const std::uint32_t a = t[k];
      const std::uint32_t b = t[(k + 1U) % 3U];
      if (a != b) {
        out.list.emplace_back(std::min(a, b), std::max(a, b));
      }
    }
  }
  std::sort(out.list.begin(), out.list.end());
  out.list.erase(std::unique(out.list.begin(), out.list.end()), out.list.end());
  out.neighbours.resize(vertex_count);
  for (const auto& [a, b] : out.list) {
    out.neighbours[a].push_back(b);
    out.neighbours[b].push_back(a);
  }
  for (std::vector<std::uint32_t>& n : out.neighbours) {
    std::sort(n.begin(), n.end());
  }
  return out;
}

// Union-find with the lowest index as each set's root.
class Sets {
public:
  explicit Sets(std::size_t count) : parent_(count) {
    std::iota(parent_.begin(), parent_.end(), std::uint32_t{0});
  }
  [[nodiscard]] std::uint32_t find(std::uint32_t x) {
    while (parent_[x] != x) {
      parent_[x] = parent_[parent_[x]];
      x = parent_[x];
    }
    return x;
  }
  void join(std::uint32_t a, std::uint32_t b) {
    const std::uint32_t ra = find(a);
    const std::uint32_t rb = find(b);
    if (ra != rb) {
      parent_[std::max(ra, rb)] = std::min(ra, rb);
    }
  }

private:
  std::vector<std::uint32_t> parent_;
};

// Each vertex's piece (cloth_conversion.hpp, "Terms"): the lowest vertex of
// the set connected to it through triangles; a vertex no triangle names is
// its own piece.
[[nodiscard]] inline std::vector<std::uint32_t> vertex_pieces(const Surface& s) {
  Sets sets(s.positions.size());
  for (const std::array<std::uint32_t, 3>& t : s.triangles) {
    sets.join(t[0], t[1]);
    sets.join(t[0], t[2]);
  }
  std::vector<std::uint32_t> piece(s.positions.size());
  for (std::uint32_t v = 0; v < piece.size(); ++v) {
    piece[v] = sets.find(v);
  }
  return piece;
}

inline constexpr double kUnreached = std::numeric_limits<double>::infinity();

// Distance along the surface from the nearest of `sources`, each edge its
// length; kUnreached where no path leads. `origin` receives, per vertex,
// the source it is nearest, the lower index of equals. A vertex `blocked`
// marks is never stepped onto (an empty span marks none); the sources still
// start there.
inline std::vector<double> distance_along(const Surface& s, const Edges& edges,
                                          std::span<const std::uint32_t> sources,
                                          std::vector<std::uint32_t>* origin = nullptr,
                                          std::span<const bool> blocked = {}) {
  const std::size_t n = s.positions.size();
  std::vector<double> dist(n, kUnreached);
  std::vector<std::uint32_t> from(n, std::numeric_limits<std::uint32_t>::max());
  using Entry = std::tuple<double, std::uint32_t, std::uint32_t>; // distance, origin, vertex
  std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
  for (const std::uint32_t v : sources) {
    if (dist[v] > 0.0 || v < from[v]) {
      dist[v] = 0.0;
      from[v] = std::min(from[v], v);
      open.emplace(0.0, from[v], v);
    }
  }
  while (!open.empty()) {
    const auto [d, o, x] = open.top();
    open.pop();
    if (d > dist[x] || (d == dist[x] && o != from[x])) {
      continue;
    }
    for (const std::uint32_t y : edges.neighbours[x]) {
      if (!blocked.empty() && blocked[y]) {
        continue;
      }
      const double nd = d + length(position(s, x) - position(s, y));
      if (nd < dist[y] || (nd == dist[y] && o < from[y])) {
        dist[y] = nd;
        from[y] = o;
        open.emplace(nd, o, y);
      }
    }
  }
  if (origin != nullptr) {
    *origin = std::move(from);
  }
  return dist;
}

// A body at the bind pose (rules 6, 13 and 14): its record with its centre
// and axis taken into the model's space by its bone's bind transform, three
// rows of four floats, the axis renormalized.
[[nodiscard]] inline BindCapsule body_at_bind(const cloth::BodyRecord& body,
                                              std::span<const float> bind) {
  const std::span<const float> m =
      bind.subspan(std::size_t{body.bone} * kClothTransformFloats, kClothTransformFloats);
  const auto row = [&](std::size_t r, const std::array<float, 3>& p, float w) {
    return (m[(r * 4U) + 0U] * p[0]) + (m[(r * 4U) + 1U] * p[1]) + (m[(r * 4U) + 2U] * p[2]) +
           (m[(r * 4U) + 3U] * w);
  };
  const D3 axis = unit({row(0, body.axis, 0.0F), row(1, body.axis, 0.0F), row(2, body.axis, 0.0F)});
  return {{row(0, body.centre, 1.0F), row(1, body.centre, 1.0F), row(2, body.centre, 1.0F)},
          to_f3(axis),
          body.radius,
          body.length};
}

// The distance from P to a capsule's segment, centre +- axis * length / 2.
[[nodiscard]] inline double segment_distance(const D3& p, const BindCapsule& capsule) noexcept {
  const D3 axis = to_d3(capsule.axis);
  const D3 centre = to_d3(capsule.centre);
  const double half = 0.5 * static_cast<double>(capsule.length);
  const double t = std::clamp(dot(p - centre, axis), -half, half);
  return length(p - (centre + (axis * t)));
}

} // namespace bw::content_converter::cloth_detail

#endif

#include "bw/content_converter/cloth_conversion.hpp"

#include "cloth_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

// Responsibility: rules 16 and 17 of bw/content_converter/cloth_conversion.hpp:
// the body-surface collider and each particle's collision thickness.
//
// Readings of the header that the code encodes:
//   The weld compares squared distances in double precision against the
//   weld distance squared. A triangle's area test is the single-precision
//   cross product's squared length above 0, the test the bodies decoder
//   runs. The twin search finds the twins a test of every pair finds: when
//   neither triangle has an edge of at most 2 * kTwinDistance, two
//   corners of one cannot match one corner of the other, so the matching
//   is one to one, the centroids lie within kTwinDistance, and the pair
//   lies in the same or a neighbouring cell of a grid of 2 * kTwinDistance;
//   a triangle with such a short edge is tested against every triangle,
//   and every other triangle against the short ones as well as its
//   neighbouring cells. The
//   corner region of a closest point is the one with two zero
//   barycentrics, an edge's the one with one.
namespace bw::content_converter {

namespace {

using cloth_detail::cross;
using cloth_detail::D3;
using cloth_detail::dot;
using cloth_detail::length;
using cloth_detail::to_d3;
using cloth_detail::unit;

using Tri = std::array<std::uint32_t, 3>;

D3 translation(std::span<const float> bind, std::uint32_t bone) {
  const float* m = bind.data() + (std::size_t{bone} * kClothTransformFloats);
  return {m[3], m[7], m[11]};
}

// The nearest point to p on the segment a-b.
D3 on_segment(const D3& p, const D3& a, const D3& b) {
  const D3 ab = b - a;
  const double squared = dot(ab, ab);
  if (!(squared > 0.0)) {
    return a;
  }
  const double t = std::clamp(dot(p - a, ab) / squared, 0.0, 1.0);
  return a + (ab * t);
}

// The corners A, B, C in order.
bool area_above_zero(const std::array<std::array<float, 3>, 3>& corners) {
  const auto& [a, b, c] = corners;
  const std::array<float, 3> u{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
  const std::array<float, 3> w{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
  const std::array<float, 3> n{(u[1] * w[2]) - (u[2] * w[1]), (u[2] * w[0]) - (u[0] * w[2]),
                               (u[0] * w[1]) - (u[1] * w[0])};
  return ((n[0] * n[0]) + (n[1] * n[1]) + (n[2] * n[2])) > 0.0F;
}

D3 vertex_position(const ColliderSurface& c, std::uint32_t v) {
  return to_d3(c.vertices[v].bind_position);
}

D3 triangle_normal(const ColliderSurface& c, const Tri& t) {
  const D3 a = vertex_position(c, t[0]);
  return unit(cross(vertex_position(c, t[1]) - a, vertex_position(c, t[2]) - a));
}

// 16a.
void weld(const Surface& body, std::span<const std::uint32_t> draws, ColliderSurface& out) {
  std::vector<std::uint32_t> order(draws.begin(), draws.end());
  std::sort(order.begin(), order.end());
  order.erase(std::unique(order.begin(), order.end()), order.end());
  const double squared_reach = kColliderWeldDistance * kColliderWeldDistance;
  for (const std::uint32_t draw : order) {
    std::vector<std::uint32_t> named;
    for (std::size_t t = 0; t < body.triangles.size(); ++t) {
      if (draws[t] == draw) {
        named.insert(named.end(), body.triangles[t].begin(), body.triangles[t].end());
      }
    }
    std::sort(named.begin(), named.end());
    named.erase(std::unique(named.begin(), named.end()), named.end());
    const auto first_of_draw = static_cast<std::uint32_t>(out.vertices.size());
    std::unordered_map<std::uint32_t, std::uint32_t> collider_of;
    for (const std::uint32_t v : named) {
      const D3 p = to_d3(body.positions[v]);
      std::uint32_t found = static_cast<std::uint32_t>(out.vertices.size());
      for (std::uint32_t c = first_of_draw; c < out.vertices.size(); ++c) {
        const D3 d = p - vertex_position(out, c);
        if (dot(d, d) <= squared_reach) {
          found = c;
          break;
        }
      }
      if (found == out.vertices.size()) {
        cloth::ColliderVertexRecord record{};
        record.bind_position = body.positions[v];
        std::size_t slot = 0;
        const SurfaceWeights& w = body.weights[v];
        for (std::size_t k = 0; k < w.weights.size() && slot < cloth::kMaxColliderInfluences; ++k) {
          if (w.weights[k] > 0.0F) {
            record.bones[slot] = w.bones[k];
            record.weights[slot] = w.weights[k];
            ++slot;
          }
        }
        out.vertices.push_back(record);
      }
      collider_of[v] = found;
    }
    for (std::size_t t = 0; t < body.triangles.size(); ++t) {
      if (draws[t] != draw) {
        continue;
      }
      const Tri& b = body.triangles[t];
      const Tri c{collider_of[b[0]], collider_of[b[1]], collider_of[b[2]]};
      if (c[0] == c[1] || c[1] == c[2] || c[0] == c[2] ||
          !area_above_zero({out.vertices[c[0]].bind_position, out.vertices[c[1]].bind_position,
                            out.vertices[c[2]].bind_position})) {
        continue;
      }
      out.triangles.push_back({c});
    }
  }
}

// 16b's outward direction of a triangle.
D3 outward(const ColliderSurface& c, const Tri& t, std::span<const std::int32_t> parents,
           std::span<const float> bind) {
  std::map<std::uint32_t, double> summed;
  for (const std::uint32_t v : t) {
    const cloth::ColliderVertexRecord& r = c.vertices[v];
    for (std::size_t k = 0; k < cloth::kMaxColliderInfluences; ++k) {
      if (r.weights[k] > 0.0F) {
        summed[r.bones[k]] += r.weights[k];
      }
    }
  }
  std::uint32_t dominant = 0;
  double best = -1.0;
  for (const auto& [bone, weight] : summed) {
    if (weight > best) {
      best = weight;
      dominant = bone;
    }
  }
  const D3 centroid =
      (vertex_position(c, t[0]) + vertex_position(c, t[1]) + vertex_position(c, t[2])) *
      (1.0 / 3.0);
  const D3 from = translation(bind, dominant);
  D3 q = from;
  double nearest = -1.0;
  for (std::size_t child = 0; child < parents.size(); ++child) {
    if (parents[child] != static_cast<std::int32_t>(dominant)) {
      continue;
    }
    const D3 on = on_segment(centroid, from, translation(bind, static_cast<std::uint32_t>(child)));
    const double d = length(centroid - on);
    if (nearest < 0.0 || d < nearest) {
      nearest = d;
      q = on;
    }
  }
  return unit(centroid - q);
}

bool twins(const ColliderSurface& c, const Tri& a, const Tri& b) {
  if (!(dot(triangle_normal(c, a), triangle_normal(c, b)) < 0.0)) {
    return false;
  }
  const double reach = static_cast<double>(kTwinDistance);
  const auto covered = [&](const Tri& x, const Tri& y) {
    return std::all_of(x.begin(), x.end(), [&](std::uint32_t u) {
      return std::any_of(y.begin(), y.end(), [&](std::uint32_t w) {
        return length(vertex_position(c, u) - vertex_position(c, w)) <= reach;
      });
    });
  };
  return covered(a, b) && covered(b, a);
}

// 16b's propagation over the pairs the outward test left: a face is
// resolved when it is kept and not pending. Corners are one when their
// positions agree rounded to the micrometre, so faces of different draws
// meet at an edge. For a pending pair (a, b), each member is scored over
// its own edges: each resolved face sharing an edge with the member adds 1
// when it runs that edge opposite to the member (a winding consistent with
// it) and subtracts 1 otherwise. The twin test lets a corner of one member
// match two of the other's, so b need not run a's edges reversed and a's
// score says nothing about b's. A member is kept when its score is above 0
// and the other's is not; any other scores leave the pair pending. Pairs
// are visited in their order, each resolved at once, in rounds until a
// round resolves none; the rest drop both members.
void propagate(ColliderSurface& c, const std::vector<std::array<std::uint32_t, 2>>& pairs,
               std::vector<bool>& pending, std::vector<bool>& dropped) {
  using Key = std::tuple<std::int64_t, std::int64_t, std::int64_t>;
  std::map<Key, std::uint32_t> corner_of_key;
  std::vector<std::uint32_t> corner(c.vertices.size());
  for (std::size_t v = 0; v < c.vertices.size(); ++v) {
    const std::array<float, 3>& p = c.vertices[v].bind_position;
    const Key key{std::llround(static_cast<double>(p[0]) * 1e6),
                  std::llround(static_cast<double>(p[1]) * 1e6),
                  std::llround(static_cast<double>(p[2]) * 1e6)};
    corner[v] = corner_of_key.try_emplace(key, static_cast<std::uint32_t>(corner_of_key.size()))
                    .first->second;
  }
  // Per undirected edge, the faces on it and whether each runs it from its
  // lower corner to its higher.
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::pair<std::uint32_t, bool>>>
      edges;
  const auto directed = [&](std::uint32_t t, std::size_t k) {
    const Tri& tri = c.triangles[t].vertices;
    return std::pair{corner[tri[k]], corner[tri[(k + 1U) % 3U]]};
  };
  for (std::uint32_t t = 0; t < c.triangles.size(); ++t) {
    for (std::size_t k = 0; k < 3U; ++k) {
      const auto [from, to] = directed(t, k);
      if (from != to) {
        edges[{std::min(from, to), std::max(from, to)}].emplace_back(t, from < to);
      }
    }
  }
  std::vector<bool> settled(pairs.size(), false);
  bool progress = true;
  while (progress) {
    progress = false;
    for (std::size_t q = 0; q < pairs.size(); ++q) {
      if (settled[q]) {
        continue;
      }
      const std::uint32_t a = pairs[q][0];
      const std::uint32_t b = pairs[q][1];
      const auto score = [&](std::uint32_t member) {
        int sum = 0;
        for (std::size_t k = 0; k < 3U; ++k) {
          const auto [from, to] = directed(member, k);
          if (from == to) {
            continue;
          }
          const bool member_up = from < to;
          for (const auto& [face, up] : edges[{std::min(from, to), std::max(from, to)}]) {
            if (face == a || face == b || pending[face] || dropped[face]) {
              continue;
            }
            sum += up != member_up ? 1 : -1;
          }
        }
        return sum;
      };
      const int score_a = score(a);
      const int score_b = score(b);
      const bool keep_a = score_a > 0 && score_b <= 0;
      const bool keep_b = score_b > 0 && score_a <= 0;
      if (!keep_a && !keep_b) {
        continue;
      }
      const std::uint32_t keep = keep_a ? a : b;
      const std::uint32_t drop = keep_a ? b : a;
      pending[keep] = false;
      pending[drop] = false;
      dropped[drop] = true;
      settled[q] = true;
      ++c.pairs_propagated;
      progress = true;
    }
  }
  for (std::size_t q = 0; q < pairs.size(); ++q) {
    if (!settled[q]) {
      dropped[pairs[q][0]] = true;
      dropped[pairs[q][1]] = true;
      ++c.pairs_dropped;
    }
  }
}

// 16b.
void resolve_twins(std::span<const std::int32_t> parents, std::span<const float> bind,
                   ColliderSurface& c) {
  const std::size_t n = c.triangles.size();
  const double cell = 2.0 * static_cast<double>(kTwinDistance);
  using Key = std::tuple<std::int64_t, std::int64_t, std::int64_t>;
  std::map<Key, std::vector<std::uint32_t>> grid;
  std::vector<Key> keys(n);
  for (std::size_t t = 0; t < n; ++t) {
    const Tri& tri = c.triangles[t].vertices;
    const D3 centroid =
        (vertex_position(c, tri[0]) + vertex_position(c, tri[1]) + vertex_position(c, tri[2])) *
        (1.0 / 3.0);
    keys[t] = {static_cast<std::int64_t>(std::floor(centroid.x / cell)),
               static_cast<std::int64_t>(std::floor(centroid.y / cell)),
               static_cast<std::int64_t>(std::floor(centroid.z / cell))};
    grid[keys[t]].push_back(static_cast<std::uint32_t>(t));
  }
  // Triangles with an edge of at most 2 * kTwinDistance, in index order.
  std::vector<bool> short_edge(n, false);
  std::vector<std::uint32_t> shorts;
  for (std::size_t t = 0; t < n; ++t) {
    const Tri& tri = c.triangles[t].vertices;
    for (std::size_t k = 0; k < 3U; ++k) {
      const double edge =
          length(vertex_position(c, tri[(k + 1U) % 3U]) - vertex_position(c, tri[k]));
      short_edge[t] = short_edge[t] || edge <= 2.0 * static_cast<double>(kTwinDistance);
    }
    if (short_edge[t]) {
      shorts.push_back(static_cast<std::uint32_t>(t));
    }
  }
  std::vector<bool> paired(n, false);
  std::vector<bool> dropped(n, false);
  std::vector<bool> pending(n, false);
  std::vector<std::array<std::uint32_t, 2>> ambiguous;
  for (std::size_t t = 0; t < n; ++t) {
    if (paired[t]) {
      continue;
    }
    const Tri& a = c.triangles[t].vertices;
    std::uint32_t twin = static_cast<std::uint32_t>(n);
    const auto consider = [&](std::uint32_t u) {
      if (u != t && !paired[u] && u < twin && twins(c, a, c.triangles[u].vertices)) {
        twin = u;
      }
    };
    if (short_edge[t]) {
      for (std::uint32_t u = 0; u < n; ++u) {
        consider(u);
      }
    }
    for (const std::uint32_t u : shorts) {
      consider(u);
    }
    const auto [kx, ky, kz] = keys[t];
    for (std::int64_t dx = -1; dx <= 1; ++dx) {
      for (std::int64_t dy = -1; dy <= 1; ++dy) {
        for (std::int64_t dz = -1; dz <= 1; ++dz) {
          const auto found = grid.find({kx + dx, ky + dy, kz + dz});
          if (found == grid.end()) {
            continue;
          }
          for (const std::uint32_t u : found->second) {
            consider(u);
          }
        }
      }
    }
    if (twin == n) {
      continue;
    }
    paired[t] = true;
    paired[twin] = true;
    const Tri& b = c.triangles[twin].vertices;
    const D3 sum = outward(c, a, parents, bind) + outward(c, b, parents, bind);
    const double cosine = length(sum) > 0.0 ? dot(triangle_normal(c, a), unit(sum)) : 0.0;
    if (std::fabs(cosine) >= static_cast<double>(kTwinClearCosine)) {
      dropped[cosine > 0.0 ? twin : t] = true;
      ++c.pairs_outward;
    } else {
      ambiguous.push_back({static_cast<std::uint32_t>(t), twin});
      pending[t] = true;
      pending[twin] = true;
    }
  }
  propagate(c, ambiguous, pending, dropped);
  std::vector<cloth::ColliderTriangleRecord> kept;
  for (std::size_t t = 0; t < n; ++t) {
    if (!dropped[t]) {
      kept.push_back(c.triangles[t]);
    }
  }
  c.triangles = std::move(kept);
}

// 16c.
void keep_in_reach(const Surface& sheet, std::span<const float> max_distance,
                   float collision_thickness, ColliderSurface& c) {
  std::vector<cloth::ColliderTriangleRecord> kept;
  for (const cloth::ColliderTriangleRecord& t : c.triangles) {
    const D3 a = vertex_position(c, t.vertices[0]);
    const D3 b = vertex_position(c, t.vertices[1]);
    const D3 d = vertex_position(c, t.vertices[2]);
    bool reached = false;
    for (std::size_t p = 0; p < sheet.positions.size() && !reached; ++p) {
      if (cloth::is_kinematic(max_distance[p])) {
        continue;
      }
      const double bound =
          static_cast<double>(max_distance[p]) + (1.5 * static_cast<double>(collision_thickness));
      reached =
          cloth_detail::closest_on_triangle(to_d3(sheet.positions[p]), a, b, d).distance <= bound;
    }
    if (reached) {
      kept.push_back(t);
    }
  }
  std::vector<std::uint32_t> renumber(c.vertices.size(), 0);
  std::vector<bool> named(c.vertices.size(), false);
  for (const cloth::ColliderTriangleRecord& t : kept) {
    for (const std::uint32_t v : t.vertices) {
      named[v] = true;
    }
  }
  std::vector<cloth::ColliderVertexRecord> vertices;
  for (std::size_t v = 0; v < c.vertices.size(); ++v) {
    if (named[v]) {
      renumber[v] = static_cast<std::uint32_t>(vertices.size());
      vertices.push_back(c.vertices[v]);
    }
  }
  for (cloth::ColliderTriangleRecord& t : kept) {
    for (std::uint32_t& v : t.vertices) {
      v = renumber[v];
    }
  }
  c.vertices = std::move(vertices);
  c.triangles = std::move(kept);
}

} // namespace

void body_collider(const Surface& body, std::span<const std::uint32_t> draws,
                   std::span<const std::int32_t> parents, std::span<const float> bind,
                   const Surface& sheet, std::span<const float> max_distance,
                   float collision_thickness, ColliderSurface& out) {
  out = {};
  weld(body, draws, out);
  resolve_twins(parents, bind, out);
  keep_in_reach(sheet, max_distance, collision_thickness, out);
}

std::vector<float> collision_thicknesses(const Surface& sheet, const ColliderSurface& collider,
                                         float collision_thickness) {
  std::vector<float> out(sheet.positions.size(), collision_thickness);
  if (collider.triangles.empty()) {
    return out;
  }
  // Corners: one per micrometre-rounded position.
  using Key = std::tuple<std::int64_t, std::int64_t, std::int64_t>;
  std::map<Key, std::uint32_t> corner_of_key;
  std::vector<std::uint32_t> corner(collider.vertices.size());
  for (std::size_t v = 0; v < collider.vertices.size(); ++v) {
    const std::array<float, 3>& p = collider.vertices[v].bind_position;
    const Key key{std::llround(static_cast<double>(p[0]) * 1e6),
                  std::llround(static_cast<double>(p[1]) * 1e6),
                  std::llround(static_cast<double>(p[2]) * 1e6)};
    corner[v] = corner_of_key.try_emplace(key, static_cast<std::uint32_t>(corner_of_key.size()))
                    .first->second;
  }
  std::vector<D3> corner_normal(corner_of_key.size());
  std::map<std::pair<std::uint32_t, std::uint32_t>, D3> edge_normal;
  std::vector<D3> face_normal;
  for (const cloth::ColliderTriangleRecord& t : collider.triangles) {
    const D3 n = triangle_normal(collider, t.vertices);
    face_normal.push_back(n);
    for (std::size_t k = 0; k < 3U; ++k) {
      const D3 here = vertex_position(collider, t.vertices[k]);
      const D3 u = unit(vertex_position(collider, t.vertices[(k + 1U) % 3U]) - here);
      const D3 w = unit(vertex_position(collider, t.vertices[(k + 2U) % 3U]) - here);
      const double angle = std::acos(std::clamp(dot(u, w), -1.0, 1.0));
      corner_normal[corner[t.vertices[k]]] = corner_normal[corner[t.vertices[k]]] + (n * angle);
      const std::uint32_t c0 = corner[t.vertices[k]];
      const std::uint32_t c1 = corner[t.vertices[(k + 1U) % 3U]];
      D3& e = edge_normal[{std::min(c0, c1), std::max(c0, c1)}];
      e = e + n;
    }
  }
  for (std::size_t p = 0; p < sheet.positions.size(); ++p) {
    const D3 at = to_d3(sheet.positions[p]);
    double nearest = -1.0;
    D3 normal{};
    D3 point{};
    for (std::size_t i = 0; i < collider.triangles.size(); ++i) {
      const auto& v = collider.triangles[i].vertices;
      const cloth_detail::Closest c = cloth_detail::closest_on_triangle(
          at, vertex_position(collider, v[0]), vertex_position(collider, v[1]),
          vertex_position(collider, v[2]));
      if (!(nearest < 0.0 || c.distance < nearest)) {
        continue;
      }
      nearest = c.distance;
      point = c.point;
      std::size_t zeros = 0;
      std::array<std::size_t, 3> nonzero{};
      std::size_t nonzeros = 0;
      for (std::size_t k = 0; k < 3U; ++k) {
        if (c.barycentrics[k] == 0.0) {
          ++zeros;
        } else {
          nonzero[nonzeros++] = k;
        }
      }
      if (zeros == 2U) {
        normal = corner_normal[corner[v[nonzero[0]]]];
      } else if (zeros == 1U) {
        const std::uint32_t c0 = corner[v[nonzero[0]]];
        const std::uint32_t c1 = corner[v[nonzero[1]]];
        normal = edge_normal[{std::min(c0, c1), std::max(c0, c1)}];
      } else {
        normal = face_normal[i];
      }
    }
    const double s = dot(at - point, normal) >= 0.0 ? nearest : -nearest;
    out[p] = std::max(kMinCollisionThickness, std::min(collision_thickness, static_cast<float>(s)));
  }
  return out;
}

} // namespace bw::content_converter

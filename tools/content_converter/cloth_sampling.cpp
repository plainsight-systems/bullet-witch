#include "bw/content_converter/cloth_conversion.hpp"

#include "cloth_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

// Responsibility: rule 12 of bw/content_converter/cloth_conversion.hpp: the
// simulation sheet from W, a closed piece sampled at an even spacing and an
// open piece kept as its own triangles.
//
// Readings of the header that the code encodes:
//   Every length, angle and barycentric is worked in double from W's float
//   positions; the sheet's positions are rounded to float last.
//   b. A ray's crossing is the Moller-Trumbore test: with e1 = B - A, e2 =
//   C - A and P = direction x e2, det = e1 . P; u and v the barycentrics of
//   B and C, a crossing when u is 0 to 1, v at least 0 and u + v at most 1;
//   the distance (e2 . (O - A) x e1) / det.
//   f. A node's L is infinite when any vertex its blend takes is, whatever
//   that vertex's share; a profile node takes both its segment's samples
//   and a filled node both its ends.
//   i. Two triangles are connected when they name a node in common.
//   j. A sample's weights are summed bone by bone over its triangle's three
//   corners, each slot of weight above 0 times the corner's barycentric.
//   k. An open piece's vertex's blended weights are its own slots of weight
//   above 0, summed bone by bone; it is fixed when its L is exactly 0.
namespace bw::content_converter {

namespace {

using cloth_detail::D3;
using cloth_detail::position;

constexpr std::uint32_t kNone = std::numeric_limits<std::uint32_t>::max();

// A ray's farthest crossing of the piece (b).
struct Hit {
  bool hit{};
  D3 point{};
  std::uint32_t triangle{};
  std::array<double, 3> barycentrics{};
};

// A horizontal ray from the vertical line: its height and its direction t.
struct Ray {
  double height{};
  double angle{};
};

Hit cast(const Surface& w, std::span<const std::uint32_t> triangles, const Ray& ray) {
  const D3 origin{0.0, ray.height, 0.0};
  const D3 direction{std::sin(ray.angle), 0.0, std::cos(ray.angle)};
  Hit best;
  double farthest = 0.0;
  for (const std::uint32_t index : triangles) {
    const std::array<std::uint32_t, 3>& tri = w.triangles[index];
    const D3 a = position(w, tri[0]);
    const D3 e1 = position(w, tri[1]) - a;
    const D3 e2 = position(w, tri[2]) - a;
    const D3 p = cloth_detail::cross(direction, e2);
    const double det = cloth_detail::dot(e1, p);
    if (std::abs(det) < 1e-12) {
      continue;
    }
    const double inverse = 1.0 / det;
    const D3 s = origin - a;
    const double u = cloth_detail::dot(s, p) * inverse;
    if (u < 0.0 || u > 1.0) {
      continue;
    }
    const D3 q = cloth_detail::cross(s, e1);
    const double v = cloth_detail::dot(direction, q) * inverse;
    if (v < 0.0 || u + v > 1.0) {
      continue;
    }
    const double distance = cloth_detail::dot(e2, q) * inverse;
    if (distance > 0.0 && (!best.hit || distance > farthest)) {
      farthest = distance;
      best = {true, origin + (direction * distance), index, {1.0 - u - v, u, v}};
    }
  }
  return best;
}

struct Anchor {
  std::uint32_t vertex{};
  double offset{};
};

// A sample, a profile node or a filled node (d, e, g): its place, the W
// triangle it lies on when it has one (f), its anchors (f) and its blended
// attributes (j).
struct Node {
  bool exists{};
  D3 point{};
  std::uint32_t triangle{kNone};
  std::vector<Anchor> anchors{};
  std::map<std::uint32_t, double> weights{};
  double distance{};
};

// The blend of `from`'s attributes into `to` with share `share`.
void add_attributes(Node& to, const Node& from, double share) {
  for (const auto& [bone, weight] : from.weights) {
    to.weights[bone] += share * weight;
  }
  to.distance += share * from.distance;
  if (std::isinf(from.distance)) {
    to.distance = cloth_detail::kUnreached;
  }
}

// A particle's weights from blended weights by bone (j, k): the bones of
// weight above 0, the largest cloth::kMaxParticleInfluences by weight, the
// lower bone first among equals, normalized to sum 1.
SurfaceWeights particle_weights(const std::map<std::uint32_t, double>& blended) {
  std::vector<std::pair<std::uint32_t, double>> bones;
  for (const auto& [bone, weight] : blended) {
    if (weight > 0.0) {
      bones.emplace_back(bone, weight);
    }
  }
  std::stable_sort(bones.begin(), bones.end(),
                   [](const auto& x, const auto& y) { return x.second > y.second; });
  bones.resize(std::min<std::size_t>(bones.size(), cloth::kMaxParticleInfluences));
  double total = 0.0;
  for (const auto& entry : bones) {
    total += entry.second;
  }
  SurfaceWeights weights{};
  for (std::size_t k = 0; k < bones.size(); ++k) {
    weights.bones[k] = bones[k].first;
    weights.weights[k] = static_cast<float>(bones[k].second / total);
  }
  return weights;
}

// W as the sampling reads it: the distance along it between two of its
// vertices, each source's distances made when first asked for, and the
// samples its triangles and their corners' weights and L give.
class WayAlongW {
public:
  WayAlongW(const Surface& w, std::span<const float> distances)
      : w_(w), distances_(distances),
        edges_(cloth_detail::edges_of(w.positions.size(), w.triangles)), from_(w.positions.size()) {
  }

  [[nodiscard]] double between(std::uint32_t a, std::uint32_t b) {
    if (from_[a].empty()) {
      const std::array<std::uint32_t, 1> source{a};
      from_[a] = cloth_detail::distance_along(w_, edges_, source);
    }
    return from_[a][b];
  }

  // A sample at a ray's hit (d).
  [[nodiscard]] Node sample(const Hit& hit) const {
    Node n;
    n.exists = true;
    n.point = hit.point;
    n.triangle = hit.triangle;
    const std::array<std::uint32_t, 3>& tri = w_.triangles[hit.triangle];
    for (std::size_t c = 0; c < 3U; ++c) {
      n.anchors.push_back({tri[c], cloth_detail::length(hit.point - position(w_, tri[c]))});
      const SurfaceWeights& sw = w_.weights[tri[c]];
      for (std::size_t k = 0; k < sw.bones.size(); ++k) {
        if (sw.weights[k] > 0.0F) {
          n.weights[sw.bones[k]] += hit.barycentrics[c] * static_cast<double>(sw.weights[k]);
        }
      }
      const double l = static_cast<double>(distances_[tri[c]]);
      n.distance += hit.barycentrics[c] * l;
    }
    for (const std::uint32_t corner : tri) {
      if (std::isinf(distances_[corner])) {
        n.distance = cloth_detail::kUnreached;
      }
    }
    return n;
  }

  // The anchors of `from`, taken with their straight distance from `at`.
  [[nodiscard]] std::vector<Anchor> moved(const std::vector<Anchor>& from, const D3& at) const {
    std::vector<Anchor> out;
    out.reserve(from.size());
    for (const Anchor& anchor : from) {
      out.push_back({anchor.vertex, cloth_detail::length(at - position(w_, anchor.vertex))});
    }
    return out;
  }

private:
  const Surface& w_;
  std::span<const float> distances_;
  cloth_detail::Edges edges_;
  std::vector<std::vector<double>> from_;
};

// (f): joined when both exist and their way along W is at most their
// straight distance plus kFoldDetour h.
bool joined(WayAlongW& way, const Node& a, const Node& b, double h) {
  if (!a.exists || !b.exists) {
    return false;
  }
  const double straight = cloth_detail::length(a.point - b.point);
  double along = straight;
  if (a.triangle == kNone || a.triangle != b.triangle) {
    along = cloth_detail::kUnreached;
    for (const Anchor& x : a.anchors) {
      for (const Anchor& y : b.anchors) {
        along = std::min(along, x.offset + way.between(x.vertex, y.vertex) + y.offset);
      }
    }
  }
  return along <= straight + (static_cast<double>(kFoldDetour) * h);
}

// A column's profile (d): its samples and their arc lengths.
struct Profile {
  std::vector<Node> samples{};
  std::vector<double> arc{};
};

Profile profile_of(WayAlongW& way, const std::vector<Hit>& rays, double h) {
  std::size_t first = rays.size();
  std::size_t last = 0;
  for (std::size_t i = 0; i < rays.size(); ++i) {
    if (rays[i].hit) {
      first = std::min(first, i);
      last = i;
    }
  }
  Profile out;
  if (first == rays.size()) {
    return out;
  }
  std::vector<std::vector<Node>> runs(1);
  for (std::size_t i = first; i <= last; ++i) {
    if (rays[i].hit) {
      runs.back().push_back(way.sample(rays[i]));
      continue;
    }
    std::size_t e = i;
    while (!rays[e].hit) {
      ++e;
    }
    if (!joined(way, runs.back().back(), way.sample(rays[e]), h)) {
      runs.emplace_back();
    }
    i = e - 1U;
  }
  std::size_t longest = 0;
  for (std::size_t r = 1; r < runs.size(); ++r) {
    longest = runs[r].size() > runs[longest].size() ? r : longest;
  }
  out.samples = std::move(runs[longest]);
  out.arc.assign(out.samples.size(), 0.0);
  for (std::size_t k = 1; k < out.samples.size(); ++k) {
    out.arc[k] =
        out.arc[k - 1U] + cloth_detail::length(out.samples[k].point - out.samples[k - 1U].point);
  }
  return out;
}

// The node of row k of a profile with m intervals (e).
Node profile_node(const WayAlongW& way, const Profile& p, std::uint32_t k, std::uint32_t m) {
  const double total = p.arc.back();
  const double target = total * static_cast<double>(k) / static_cast<double>(m);
  std::size_t s = 0;
  while (s + 2U < p.samples.size() && p.arc[s + 1U] < target) {
    ++s;
  }
  const double segment = p.arc[s + 1U] - p.arc[s];
  const double f = segment > 0.0 ? std::clamp((target - p.arc[s]) / segment, 0.0, 1.0) : 0.0;
  const Node& a = p.samples[s];
  const Node& b = p.samples[s + 1U];
  Node n;
  n.exists = true;
  n.point = (a.point * (1.0 - f)) + (b.point * f);
  n.triangle = f < 0.5 ? a.triangle : b.triangle;
  n.anchors = way.moved(a.anchors, n.point);
  const std::vector<Anchor> far = way.moved(b.anchors, n.point);
  n.anchors.insert(n.anchors.end(), far.begin(), far.end());
  add_attributes(n, a, 1.0 - f);
  add_attributes(n, b, f);
  return n;
}

// A piece of W: its triangles and its vertices, each in increasing order.
struct Piece {
  std::vector<std::uint32_t> triangles{};
  std::vector<std::uint32_t> vertices{};
};

// Rule 12k: an open piece's part of the sheet is its own vertices of W, in
// their order, and W's triangles, in their order and winding.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/ClothingSystemEditor/Private/ClothingAssetFactory.cpp:356-397,
// 434-475 (the simulation mesh is the section's welded vertices and its own triangles)
void keep_piece(const Surface& w, std::span<const float> distances, const Piece& piece,
                SimulationSheet& out) {
  const std::size_t particles = out.surface.positions.size() + piece.vertices.size();
  out.surface.positions.reserve(particles);
  out.surface.normals.reserve(particles);
  out.surface.weights.reserve(particles);
  out.distances.reserve(particles);
  out.fixed.reserve(particles);
  out.surface.triangles.reserve(out.surface.triangles.size() + piece.triangles.size());
  std::map<std::uint32_t, std::uint32_t> particle;
  for (const std::uint32_t v : piece.vertices) {
    particle.emplace(v, static_cast<std::uint32_t>(out.surface.positions.size()));
    out.surface.positions.push_back(w.positions[v]);
    out.surface.normals.push_back(w.normals[v]);
    std::map<std::uint32_t, double> blended;
    const SurfaceWeights& sw = w.weights[v];
    for (std::size_t k = 0; k < sw.bones.size(); ++k) {
      if (sw.weights[k] > 0.0F) {
        blended[sw.bones[k]] += static_cast<double>(sw.weights[k]);
      }
    }
    out.surface.weights.push_back(particle_weights(blended));
    out.distances.push_back(distances[v]);
    out.fixed.push_back(distances[v] == 0.0F);
  }
  for (const std::uint32_t t : piece.triangles) {
    const std::array<std::uint32_t, 3>& tri = w.triangles[t];
    out.surface.triangles.push_back(
        {particle.at(tri[0]), particle.at(tri[1]), particle.at(tri[2])});
  }
}

// Rule 12 for one piece of W, appending its particles and triangles: a
// closed piece sampled (d to j), an open one kept (k).
void piece_sheet(const Surface& w, WayAlongW& way, std::span<const float> distances,
                 const Piece& piece, double h, SimulationSheet& out) {
  const std::span<const std::uint32_t> triangles = piece.triangles;
  const std::span<const std::uint32_t> vertices = piece.vertices;
  double y_max = -std::numeric_limits<double>::infinity();
  double y_min = std::numeric_limits<double>::infinity();
  double radius_sum = 0.0;
  for (const std::uint32_t v : vertices) {
    const D3 p = position(w, v);
    y_max = std::max(y_max, p.y);
    y_min = std::min(y_min, p.y);
    radius_sum += std::sqrt((p.x * p.x) + (p.z * p.z));
  }
  const double r = radius_sum / static_cast<double>(vertices.size());
  // b. Heights.
  const double inset = static_cast<double>(kRayEndInset);
  const auto heights = static_cast<std::uint32_t>(std::max(
      2.0, std::floor((y_max - y_min) / (h / static_cast<double>(kProfileStepsPerSpacing))) + 1.0));
  const auto height = [&](std::uint32_t i) {
    return y_max - inset -
           (static_cast<double>(i) * (y_max - y_min - (2.0 * inset)) /
            static_cast<double>(heights - 1U));
  };
  // c. Columns.
  const double tau = 2.0 * std::numbers::pi;
  std::vector<bool> hits(kExtentDirections, false);
  for (std::uint32_t a = 0; a < kExtentDirections; ++a) {
    const double t =
        (tau * static_cast<double>(a) / static_cast<double>(kExtentDirections)) - std::numbers::pi;
    for (std::uint32_t i = 0; i < heights && !hits[a]; i += 2U) {
      hits[a] = cast(w, triangles, {height(i), t}).hit;
    }
  }
  if (std::none_of(hits.begin(), hits.end(), [](bool x) { return x; })) {
    return;
  }
  std::uint32_t gap = 0;
  for (std::uint32_t a = 0; a < kExtentDirections; ++a) {
    if (hits[a] || !hits[(a + kExtentDirections - 1U) % kExtentDirections]) {
      continue;
    }
    std::uint32_t run = 0;
    while (!hits[(a + run) % kExtentDirections]) {
      ++run;
    }
    gap = std::max(gap, run);
  }
  const double step = tau / static_cast<double>(kExtentDirections);
  const auto closed_columns =
      static_cast<std::uint32_t>(std::max<long>(kMinClosedColumns, std::lround(tau * r / h)));
  const bool closed = static_cast<double>(gap) * step < tau / static_cast<double>(closed_columns);
  if (!closed) {
    keep_piece(w, distances, piece, out);
    return;
  }
  std::vector<double> column_angle;
  column_angle.reserve(closed_columns);
  for (std::uint32_t j = 0; j < closed_columns; ++j) {
    column_angle.push_back(tau * static_cast<double>(j) / static_cast<double>(closed_columns));
  }
  const auto columns = static_cast<std::uint32_t>(column_angle.size());
  // d. Profiles.
  std::vector<Profile> profiles(columns);
  std::vector<double> lengths;
  for (std::uint32_t j = 0; j < columns; ++j) {
    std::vector<Hit> rays(heights);
    for (std::uint32_t i = 0; i < heights; ++i) {
      rays[i] = cast(w, triangles, {height(i), column_angle[j]});
    }
    profiles[j] = profile_of(way, rays, h);
    if (profiles[j].samples.size() >= 2U) {
      lengths.push_back(profiles[j].arc.back());
    }
  }
  if (lengths.empty()) {
    return;
  }
  // e. Rows.
  std::sort(lengths.begin(), lengths.end());
  const double median = lengths[lengths.size() / 2U];
  const auto m = static_cast<std::uint32_t>(std::max<long>(2, std::lround(median / h)));
  const std::uint32_t rows = m + 1U;
  std::vector<Node> grid(std::size_t{rows} * columns);
  const auto at = [&](std::uint32_t k, std::uint32_t j) -> Node& {
    return grid[(std::size_t{k} * columns) + (j % columns)];
  };
  const double sliver = static_cast<double>(kMinRowSpacingFraction) * h;
  for (std::uint32_t j = 0; j < columns; ++j) {
    const Profile& p = profiles[j];
    if (p.samples.size() < 2U || p.arc.back() / static_cast<double>(m) < sliver) {
      continue;
    }
    for (std::uint32_t k = 0; k < rows; ++k) {
      at(k, j) = profile_node(way, p, k, m);
    }
  }
  // g. Row fill.
  for (std::uint32_t k = 0; k < rows; ++k) {
    for (std::uint32_t j = 0; j < columns; ++j) {
      if (!at(k, j).exists) {
        continue;
      }
      const std::uint32_t limit = j + columns;
      std::uint32_t e = j + 1U;
      while (e < limit && !at(k, e).exists) {
        ++e;
      }
      if (e >= limit || e == j + 1U || !joined(way, at(k, j), at(k, e), h)) {
        continue;
      }
      // The fill writes only the nodes between the two ends.
      const Node& first = at(k, j);
      const Node& last = at(k, e);
      for (std::uint32_t x = j + 1U; x < e; ++x) {
        const double f = static_cast<double>(x - j) / static_cast<double>(e - j);
        Node n;
        n.exists = true;
        n.point = (first.point * (1.0 - f)) + (last.point * f);
        n.anchors = way.moved(first.anchors, n.point);
        const std::vector<Anchor> far = way.moved(last.anchors, n.point);
        n.anchors.insert(n.anchors.end(), far.begin(), far.end());
        add_attributes(n, first, 1.0 - f);
        add_attributes(n, last, f);
        at(k, x) = std::move(n);
      }
    }
  }
  // h. Triangles over the grid's indices.
  const auto index = [&](std::uint32_t k, std::uint32_t j) {
    return static_cast<std::uint32_t>((std::size_t{k} * columns) + (j % columns));
  };
  const auto linked = [&](std::uint32_t p, std::uint32_t q) {
    return joined(way, grid[p], grid[q], h);
  };
  const auto span_of = [&](std::uint32_t p, std::uint32_t q) {
    return cloth_detail::length(grid[p].point - grid[q].point);
  };
  std::vector<std::array<std::uint32_t, 3>> cells;
  for (std::uint32_t k = 0; k + 1U < rows; ++k) {
    for (std::uint32_t j = 0; j < columns; ++j) {
      const std::uint32_t a = index(k, j);
      const std::uint32_t b = index(k, j + 1U);
      const std::uint32_t c = index(k + 1U, j + 1U);
      const std::uint32_t d = index(k + 1U, j);
      const bool ab = linked(a, b);
      const bool bc = linked(b, c);
      const bool dc = linked(d, c);
      const bool ad = linked(a, d);
      const bool ac = linked(a, c);
      const bool bd = linked(b, d);
      if (ab && bc && dc && ad && (ac || bd)) {
        if (ac && (!bd || span_of(a, c) <= span_of(b, d))) {
          cells.push_back({a, b, c});
          cells.push_back({a, c, d});
        } else {
          cells.push_back({a, b, d});
          cells.push_back({b, c, d});
        }
        continue;
      }
      const std::array<std::array<std::uint32_t, 3>, 4> candidates{
          {{a, b, c}, {a, c, d}, {a, b, d}, {b, c, d}}};
      const std::array<bool, 4> whole{ab && bc && ac, ac && dc && ad, ab && bd && ad,
                                      bc && dc && bd};
      std::optional<std::size_t> chosen;
      double least = 0.0;
      for (std::size_t q = 0; q < candidates.size(); ++q) {
        if (!whole[q]) {
          continue;
        }
        const std::array<std::uint32_t, 3>& t = candidates[q];
        const double perimeter = span_of(t[0], t[1]) + span_of(t[1], t[2]) + span_of(t[2], t[0]);
        if (!chosen || perimeter < least) {
          chosen = q;
          least = perimeter;
        }
      }
      if (chosen) {
        cells.push_back(candidates[*chosen]);
      }
    }
  }
  for (std::array<std::uint32_t, 3>& t : cells) {
    const D3 pa = grid[t[0]].point;
    const D3 normal = cloth_detail::cross(grid[t[1]].point - pa, grid[t[2]].point - pa);
    const D3 centroid = (pa + grid[t[1]].point + grid[t[2]].point) * (1.0 / 3.0);
    if ((normal.x * centroid.x) + (normal.z * centroid.z) < 0.0) {
      std::swap(t[1], t[2]);
    }
  }
  // i. Small pieces.
  cloth_detail::Sets sets(grid.size());
  for (const std::array<std::uint32_t, 3>& t : cells) {
    sets.join(t[0], t[1]);
    sets.join(t[0], t[2]);
  }
  std::vector<std::uint32_t> count(grid.size(), 0);
  for (const std::array<std::uint32_t, 3>& t : cells) {
    ++count[sets.find(t[0])];
  }
  // j. Particles.
  const std::size_t first_particle = out.surface.positions.size();
  const std::size_t first_triangle = out.surface.triangles.size();
  std::vector<std::uint32_t> particle(grid.size(), kNone);
  const double fixed_below = static_cast<double>(kFixedSpacingFraction) * h;
  for (const std::array<std::uint32_t, 3>& t : cells) {
    if (count[sets.find(t[0])] < kMinSheetPieceTriangles) {
      continue;
    }
    std::array<std::uint32_t, 3> corners{};
    for (std::size_t c = 0; c < 3U; ++c) {
      const std::uint32_t g = t[c];
      if (particle[g] == kNone) {
        particle[g] = static_cast<std::uint32_t>(out.surface.positions.size());
        const Node& n = grid[g];
        out.surface.positions.push_back(cloth_detail::to_f3(n.point));
        out.surface.weights.push_back(particle_weights(n.weights));
        out.distances.push_back(static_cast<float>(n.distance));
        out.fixed.push_back(!std::isinf(n.distance) && n.distance < fixed_below);
      }
      corners[c] = particle[g];
    }
    out.surface.triangles.push_back(corners);
  }
  // Normals as rule 2 makes them, over the piece's own triangles; a particle
  // whose sum is 0 takes (0, 1, 0).
  Surface& s = out.surface;
  std::vector<D3> sum(s.positions.size() - first_particle);
  for (std::size_t t = first_triangle; t < s.triangles.size(); ++t) {
    const std::array<std::uint32_t, 3>& tri = s.triangles[t];
    const D3 a = position(s, tri[0]);
    const D3 n =
        cloth_detail::unit(cloth_detail::cross(position(s, tri[1]) - a, position(s, tri[2]) - a));
    for (const std::uint32_t v : tri) {
      sum[v - first_particle] = sum[v - first_particle] + n;
    }
  }
  s.normals.reserve(s.positions.size());
  for (const D3& total : sum) {
    const D3 n = cloth_detail::unit(total);
    s.normals.push_back(cloth_detail::length(n) > 0.0 ? cloth_detail::to_f3(n)
                                                      : std::array<float, 3>{0.0F, 1.0F, 0.0F});
  }
}

} // namespace

// This project's rule (cloth_conversion.hpp, rule 12).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Public/
// ChaosClothAsset/RemeshNode.h:48-81
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Private/
// ChaosClothAsset/RemeshNode.cpp:1563
// Not built: remeshing in a 2D pattern space; the game's garments have no
// pattern, so the sheet is sampled in space.
ClothConversionFailure simulation_sheet(const Surface& sheet, std::span<const float> distances,
                                        SimulationSheet& out) {
  out = {};
  // a. The spacing, over W's edges each once.
  const cloth_detail::Edges edges = cloth_detail::edges_of(sheet.positions.size(), sheet.triangles);
  std::vector<double> lengths;
  lengths.reserve(edges.list.size());
  for (const auto& [a, b] : edges.list) {
    lengths.push_back(cloth_detail::length(position(sheet, a) - position(sheet, b)));
  }
  std::sort(lengths.begin(), lengths.end());
  const double median = lengths.empty() ? 0.0 : lengths[lengths.size() / 2U];
  const double h = std::max(static_cast<double>(kMinSheetSpacing), median);
  // The pieces, in the order of their lowest vertex.
  const std::vector<std::uint32_t> piece = cloth_detail::vertex_pieces(sheet);
  WayAlongW way(sheet, distances);
  SimulationSheet built;
  for (std::uint32_t lowest = 0; lowest < piece.size(); ++lowest) {
    if (piece[lowest] != lowest) {
      continue;
    }
    Piece one;
    for (std::uint32_t v = lowest; v < piece.size(); ++v) {
      if (piece[v] == lowest) {
        one.vertices.push_back(v);
      }
    }
    for (std::uint32_t t = 0; t < sheet.triangles.size(); ++t) {
      if (piece[sheet.triangles[t][0]] == lowest) {
        one.triangles.push_back(t);
      }
    }
    if (!one.triangles.empty()) {
      piece_sheet(sheet, way, distances, one, h, built);
    }
  }
  if (built.surface.triangles.empty()) {
    return {ClothConversionError::SheetEmpty, 0};
  }
  out = std::move(built);
  return {};
}

} // namespace bw::content_converter

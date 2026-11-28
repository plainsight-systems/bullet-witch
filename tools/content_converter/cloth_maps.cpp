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
#include <tuple>
#include <vector>

// Responsibility: rules 5 to 8 of bw/content_converter/cloth_conversion.hpp:
// the max distances, the backstops, the tethers and the reference bone.
//
// Readings of the header that the code encodes:
//   Rule 6. The line from the vertex along minus its normal meets a body
//   triangle from either side at a parameter from 0 to kBackstopReach, the
//   nearest hit taken; the capsule nearest the hit is the one whose surface
//   is nearest (the distance to its segment less its radius), the first of
//   equals. With no capsule the radius is 0.
//   Rule 7. Islands are taken in the order of their lowest vertex; a
//   vertex's islands are ordered by distance, then by the index of the
//   vertex each tether names.
//   Rule 8. No bone is common when the weighted bones lie under different
//   roots, and the result is then none.
namespace bw::content_converter {

namespace {

using cloth_detail::D3;
using cloth_detail::position;

struct Ray {
  D3 origin{};
  D3 direction{};
};

// The parameter t >= 0 at which the ray meets the triangle, either side.
std::optional<double> ray_hit(const Ray& ray, const std::array<D3, 3>& tri) {
  const D3& p = ray.origin;
  const D3& d = ray.direction;
  const D3& a = tri[0];
  const D3& b = tri[1];
  const D3& c = tri[2];
  const D3 e1 = b - a;
  const D3 e2 = c - a;
  const D3 h = cloth_detail::cross(d, e2);
  const double det = cloth_detail::dot(e1, h);
  if (det == 0.0) {
    return std::nullopt;
  }
  const double inv = 1.0 / det;
  const D3 s = p - a;
  const double u = cloth_detail::dot(s, h) * inv;
  if (u < 0.0 || u > 1.0) {
    return std::nullopt;
  }
  const D3 qv = cloth_detail::cross(s, e1);
  const double v = cloth_detail::dot(d, qv) * inv;
  if (v < 0.0 || u + v > 1.0) {
    return std::nullopt;
  }
  const double t = cloth_detail::dot(e2, qv) * inv;
  if (t < 0.0) {
    return std::nullopt;
  }
  return t;
}

} // namespace

// This project's rule (cloth_conversion.hpp, rule 5).
ClothConversionFailure max_distances(const Surface& sheet, std::span<const bool> fixed,
                                     float cone_degrees, std::vector<float>& out) {
  const std::size_t n = sheet.positions.size();
  out.assign(n, 0.0F);
  const std::vector<std::uint32_t> piece = cloth_detail::vertex_pieces(sheet);
  std::vector<bool> held(n, false);
  std::vector<std::uint32_t> sources;
  for (std::uint32_t v = 0; v < n; ++v) {
    if (fixed[v]) {
      held[piece[v]] = true;
      sources.push_back(v);
    }
  }
  for (std::uint32_t v = 0; v < n; ++v) {
    if (piece[v] == v && !held[v]) {
      return {ClothConversionError::PieceNotFixed, v};
    }
  }
  const cloth_detail::Edges edges = cloth_detail::edges_of(n, sheet.triangles);
  const std::vector<double> dist = cloth_detail::distance_along(sheet, edges, sources);
  const double chord = 2.0 * std::sin(static_cast<double>(cone_degrees) * std::numbers::pi / 360.0);
  for (std::uint32_t v = 0; v < n; ++v) {
    out[v] = fixed[v] ? 0.0F : static_cast<float>(dist[v] * chord);
  }
  return {};
}

// This project's rule (cloth_conversion.hpp, rule 6).
std::vector<Backstop> backstops(const Surface& sheet, const Surface& body,
                                std::span<const BindCapsule> capsules) {
  std::vector<Backstop> out(sheet.positions.size());
  const double reach = static_cast<double>(kBackstopReach);
  for (std::uint32_t v = 0; v < sheet.positions.size(); ++v) {
    const D3 p = position(sheet, v);
    const D3 d = cloth_detail::unit(cloth_detail::to_d3(sheet.normals[v])) * -1.0;
    std::optional<double> best;
    for (const std::array<std::uint32_t, 3>& t : body.triangles) {
      const std::optional<double> hit =
          ray_hit({p, d}, {position(body, t[0]), position(body, t[1]), position(body, t[2])});
      if (hit && *hit <= reach && (!best || *hit < *best)) {
        best = hit;
      }
    }
    if (!best) {
      continue;
    }
    const D3 h = p + (d * *best);
    float radius = 0.0F;
    double nearest = std::numeric_limits<double>::infinity();
    for (const BindCapsule& capsule : capsules) {
      const double surface =
          cloth_detail::segment_distance(h, capsule) - static_cast<double>(capsule.radius);
      if (surface < nearest) {
        nearest = surface;
        radius = capsule.radius;
      }
    }
    out[v] = {static_cast<float>(*best), radius};
  }
  return out;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/ClothTetherData.cpp:57-663
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosCloth/Source/ChaosCloth/Public/ChaosCloth/ChaosClothConfig.h:201-219
// The order of the slots and the tie rule are this project's.
std::vector<cloth::ClothTetherRecord> tethers(const Surface& sheet,
                                              std::span<const bool> kinematic) {
  const std::size_t n = sheet.positions.size();
  std::vector<cloth::ClothTetherRecord> out(n);
  const cloth_detail::Edges edges = cloth_detail::edges_of(n, sheet.triangles);
  cloth_detail::Sets islands(n);
  for (const auto& [a, b] : edges.list) {
    if (kinematic[a] && kinematic[b]) {
      islands.join(a, b);
    }
  }
  struct Reach {
    std::vector<double> distance;
    std::vector<std::uint32_t> origin;
  };
  std::vector<Reach> reaches;
  for (std::uint32_t root = 0; root < n; ++root) {
    if (!kinematic[root] || islands.find(root) != root) {
      continue;
    }
    std::vector<std::uint32_t> members;
    for (std::uint32_t v = root; v < n; ++v) {
      if (kinematic[v] && islands.find(v) == root) {
        members.push_back(v);
      }
    }
    // The search steps onto no kinematic vertex but the island's own, where
    // it starts.
    // Source: Unreal Engine, f45729c0b6f0,
    // Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/ClothTetherData.cpp:572-576
    Reach r;
    r.distance = cloth_detail::distance_along(sheet, edges, members, &r.origin, kinematic);
    reaches.push_back(std::move(r));
  }
  for (std::uint32_t v = 0; v < n; ++v) {
    if (kinematic[v]) {
      continue;
    }
    std::vector<std::tuple<double, std::uint32_t>> found;
    for (const Reach& r : reaches) {
      if (r.distance[v] != cloth_detail::kUnreached) {
        found.emplace_back(r.distance[v], r.origin[v]);
      }
    }
    std::sort(found.begin(), found.end());
    for (std::size_t k = 0; k < found.size() && k < cloth::kMaxTethers; ++k) {
      out[v].particles[k] = std::get<1>(found[k]);
      out[v].lengths[k] = static_cast<float>(std::get<0>(found[k]));
    }
  }
  return out;
}

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAsset/Source/ChaosClothAssetEngine/Private/ChaosClothAsset/
// ClothEngineTools.cpp:214-283
std::optional<std::uint32_t> reference_bone(std::span<const std::int32_t> parents,
                                            std::span<const SurfaceWeights> weights) {
  std::vector<bool> used(parents.size(), false);
  for (const SurfaceWeights& w : weights) {
    for (std::size_t k = 0; k < w.bones.size(); ++k) {
      if (w.weights[k] > 0.0F && w.bones[k] < parents.size()) {
        used[w.bones[k]] = true;
      }
    }
  }
  std::optional<std::vector<std::uint32_t>> common; // root first
  for (std::uint32_t b = 0; b < parents.size(); ++b) {
    if (!used[b]) {
      continue;
    }
    std::vector<std::uint32_t> path;
    for (std::int32_t x = static_cast<std::int32_t>(b); x >= 0 && path.size() <= parents.size();
         x = parents[static_cast<std::size_t>(x)]) {
      path.push_back(static_cast<std::uint32_t>(x));
    }
    std::reverse(path.begin(), path.end());
    if (!common) {
      common = path;
      continue;
    }
    std::size_t k = 0;
    while (k < common->size() && k < path.size() && (*common)[k] == path[k]) {
      ++k;
    }
    common->resize(k);
  }
  if (!common || common->empty()) {
    return std::nullopt;
  }
  return common->back();
}

} // namespace bw::content_converter

#include "bw/content_converter/cloth_conversion.hpp"

#include "cloth_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

// Responsibility: rule 9 of bw/content_converter/cloth_conversion.hpp: each
// rendered garment vertex's weights, its binding to the simulated triangle
// it follows, and its blend.
//
// Readings of the header that the code encodes:
//   9a. The four slots are written largest first, the lower bone first
//   among equals; slots past the vertex's bones hold bone 0 and weight 0.
//   9b. The roots are those of the cubic in w the determinant expands to;
//   a leading coefficient at or under 1e-12 of the largest lowers the
//   degree, and every root is polished by two Newton steps on the cubic.
//   With no coefficient above 0, w = 0 is the one root. A root is passed
//   over when its magnitude is above three times P's distance to ABC; the
//   one taken (the first inside, else the nearest (0.5, 0.5, 0.5) in
//   Euclidean distance) is kept when x A' + y B' + z C' lies within 0.0001
//   of P, and the fallback is used otherwise. The fallback's normal is ABC's
//   by its winding, unit.
//   A rendered vertex with no tangent passes a zero one, and its tangent
//   entry is its position's.
namespace bw::content_converter {

namespace {

using cloth_detail::D3;
using cloth_detail::position;

constexpr double kReproduce = 0.0001;
constexpr double kDegreeFloor = 1e-12;

struct Entry {
  std::array<double, 3> barycentrics{};
  double distance{};
};

std::vector<double> real_roots(const std::array<double, 4>& c) {
  // c[0] + c[1] w + c[2] w^2 + c[3] w^3.
  const double scale = std::max({std::abs(c[0]), std::abs(c[1]), std::abs(c[2]), std::abs(c[3])});
  if (!(scale > 0.0)) {
    return {0.0};
  }
  std::vector<double> roots;
  const auto small = [&](double v) { return std::abs(v) <= kDegreeFloor * scale; };
  if (!small(c[3])) {
    const double a = c[2] / c[3];
    const double b = c[1] / c[3];
    const double d = c[0] / c[3];
    const double q = ((3.0 * b) - (a * a)) / 9.0;
    const double r = ((9.0 * a * b) - (27.0 * d) - (2.0 * a * a * a)) / 54.0;
    const double disc = (q * q * q) + (r * r);
    if (disc > 0.0) {
      const double s = std::cbrt(r + std::sqrt(disc));
      const double t = std::cbrt(r - std::sqrt(disc));
      roots.push_back(-a / 3.0 + s + t);
    } else if (q == 0.0) {
      roots.push_back(-a / 3.0);
    } else {
      const double theta = std::acos(std::clamp(r / std::sqrt(-(q * q * q)), -1.0, 1.0));
      const double m = 2.0 * std::sqrt(-q);
      for (const double k : {0.0, 2.0, 4.0}) {
        roots.push_back((m * std::cos((theta + (k * std::numbers::pi)) / 3.0)) - (a / 3.0));
      }
    }
  } else if (!small(c[2])) {
    const double disc = (c[1] * c[1]) - (4.0 * c[2] * c[0]);
    if (disc >= 0.0) {
      const double sq = std::sqrt(disc);
      const double qv = -0.5 * (c[1] + (c[1] >= 0.0 ? sq : -sq));
      if (qv != 0.0) {
        roots.push_back(qv / c[2]);
        roots.push_back(c[0] / qv);
      } else {
        roots.push_back(0.0);
      }
    }
  } else if (!small(c[1])) {
    roots.push_back(-c[0] / c[1]);
  } else {
    return {};
  }
  for (double& w : roots) {
    for (int k = 0; k < 2; ++k) {
      const double f = c[0] + (w * (c[1] + (w * (c[2] + (w * c[3])))));
      const double df = c[1] + (w * ((2.0 * c[2]) + (3.0 * w * c[3])));
      if (df != 0.0 && std::isfinite(f / df)) {
        w -= f / df;
      }
    }
  }
  return roots;
}

// Rule 9b for one point.
Entry entry_of(const D3& p, const std::array<D3, 3>& v, const std::array<D3, 3>& nv) {
  const D3 a = v[0] - p;
  const D3 b = v[1] - p;
  const D3 c = v[2] - p;
  const D3 bxc = cloth_detail::cross(b, c);
  const D3 mixed = cloth_detail::cross(b, nv[2]) + cloth_detail::cross(nv[1], c);
  const D3 nbxnc = cloth_detail::cross(nv[1], nv[2]);
  const std::array<double, 4> coefficients{
      cloth_detail::dot(a, bxc), cloth_detail::dot(a, mixed) + cloth_detail::dot(nv[0], bxc),
      cloth_detail::dot(a, nbxnc) + cloth_detail::dot(nv[0], mixed),
      cloth_detail::dot(nv[0], nbxnc)};
  std::vector<double> roots = real_roots(coefficients);
  std::stable_sort(roots.begin(), roots.end(),
                   [](double x, double y) { return std::abs(x) < std::abs(y); });
  const double limit = 3.0 * cloth_detail::closest_on_triangle(p, v[0], v[1], v[2]).distance;
  bool found = false;
  Entry chosen{};
  double nearest = std::numeric_limits<double>::infinity();
  for (const double w : roots) {
    if (!std::isfinite(w) || std::abs(w) > limit) {
      continue;
    }
    const std::array<double, 3> bc = cloth_detail::plane_barycentrics(
        p, v[0] + (nv[0] * w), v[1] + (nv[1] * w), v[2] + (nv[2] * w));
    const bool in =
        std::all_of(bc.begin(), bc.end(), [](double x) { return x >= 0.0 && x <= 1.0; });
    const double off = std::sqrt(((bc[0] - 0.5) * (bc[0] - 0.5)) + ((bc[1] - 0.5) * (bc[1] - 0.5)) +
                                 ((bc[2] - 0.5) * (bc[2] - 0.5)));
    if (in) {
      chosen = {bc, w};
      found = true;
      break;
    }
    if (off < nearest) {
      nearest = off;
      chosen = {bc, w};
      found = true;
    }
  }
  if (found) {
    const double w = chosen.distance;
    const D3 back = ((v[0] + (nv[0] * w)) * chosen.barycentrics[0]) +
                    ((v[1] + (nv[1] * w)) * chosen.barycentrics[1]) +
                    ((v[2] + (nv[2] * w)) * chosen.barycentrics[2]);
    if (cloth_detail::length(back - p) <= kReproduce) {
      return chosen;
    }
  }
  const D3 normal = cloth_detail::unit(cloth_detail::cross(v[1] - v[0], v[2] - v[0]));
  return {cloth_detail::plane_barycentrics(p, v[0], v[1], v[2]),
          cloth_detail::dot(p - v[0], normal)};
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/
// Private/ChaosClothAsset/TransferSkinWeightsNode.cpp:692-713
// Omitted: that transfer of bone weights from the simulation mesh to the
// render mesh, which runs only when the asset asks for it. The game's
// garments carry their own weights, and a rendered vertex keeps them
// (rule 9a), so no weight of a rendered vertex is written here.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/Utils/
// ClothingMeshUtils.cpp:293-325, 440-487, 678-826, 829-835, 968-1145
// The source solves with the normals negated and hands rendering negated
// normals; here both use the particle normals as stored.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/Utils/
// ClothingMeshUtils.cpp:1150-1203
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/
// Public/ChaosClothAsset/SkinningBlendNode.h:12-57
// Omitted: up to five weighted triangles a vertex (the multiple-influence
// option); off by default, and the converter binds each vertex to one.
std::vector<RenderedBinding> render_binding(std::span<const RenderedVertex> rendered,
                                            const Surface& sheet, std::span<const bool> kinematic) {
  std::vector<RenderedBinding> out(rendered.size());
  const std::size_t count = sheet.triangles.size();
  std::vector<std::pair<D3, D3>> boxes(count);
  for (std::size_t i = 0; i < count; ++i) {
    const D3 a = position(sheet, sheet.triangles[i][0]);
    const D3 b = position(sheet, sheet.triangles[i][1]);
    const D3 c = position(sheet, sheet.triangles[i][2]);
    boxes[i] = {{std::min({a.x, b.x, c.x}), std::min({a.y, b.y, c.y}), std::min({a.z, b.z, c.z})},
                {std::max({a.x, b.x, c.x}), std::max({a.y, b.y, c.y}), std::max({a.z, b.z, c.z})}};
  }
  for (std::size_t r = 0; r < rendered.size(); ++r) {
    const D3 p = cloth_detail::to_d3(rendered[r].position);
    // The sheet has a triangle (the precondition), so the search below
    // always takes one.
    std::size_t best = 0;
    cloth_detail::Closest closest{};
    closest.distance = std::numeric_limits<double>::infinity();
    for (std::size_t i = 0; i < count; ++i) {
      const auto& [lo, hi] = boxes[i];
      const double dx = std::max({lo.x - p.x, 0.0, p.x - hi.x});
      const double dy = std::max({lo.y - p.y, 0.0, p.y - hi.y});
      const double dz = std::max({lo.z - p.z, 0.0, p.z - hi.z});
      if (std::sqrt((dx * dx) + (dy * dy) + (dz * dz)) >= closest.distance) {
        continue;
      }
      const std::array<std::uint32_t, 3>& t = sheet.triangles[i];
      const cloth_detail::Closest c = cloth_detail::closest_on_triangle(
          p, position(sheet, t[0]), position(sheet, t[1]), position(sheet, t[2]));
      if (c.distance < closest.distance) {
        closest = c;
        best = i;
      }
    }
    const std::array<std::uint32_t, 3>& t = sheet.triangles[best];
    RenderedBinding& binding = out[r];

    // b. Binding.
    const std::array<D3, 3> corners{position(sheet, t[0]), position(sheet, t[1]),
                                    position(sheet, t[2])};
    const std::array<D3, 3> normals{cloth_detail::to_d3(sheet.normals[t[0]]),
                                    cloth_detail::to_d3(sheet.normals[t[1]]),
                                    cloth_detail::to_d3(sheet.normals[t[2]])};
    const Entry at_position = entry_of(p, corners, normals);
    // The tips lie kBindingTipLength out (rule 9b): near the triangle, so
    // the direction rebuilt from them follows the sheet.
    const double tip = kBindingTipLength;
    const Entry at_normal =
        entry_of(p + (cloth_detail::to_d3(rendered[r].normal) * tip), corners, normals);
    const Entry at_tangent =
        entry_of(p + (cloth_detail::to_d3(rendered[r].tangent) * tip), corners, normals);
    geometry::MeshClothBindingRecord& record = binding.binding;
    record.particles = t;
    const auto store = [](const Entry& e, std::array<float, 3>& bary, float& distance) {
      bary = {static_cast<float>(e.barycentrics[0]), static_cast<float>(e.barycentrics[1]),
              static_cast<float>(e.barycentrics[2])};
      distance = static_cast<float>(e.distance);
    };
    store(at_position, record.position_barycentrics, record.position_distance);
    store(at_normal, record.normal_barycentrics, record.normal_distance);
    store(at_tangent, record.tangent_barycentrics, record.tangent_distance);

    // c. Blend.
    const std::size_t held = static_cast<std::size_t>(kinematic[t[0]]) +
                             static_cast<std::size_t>(kinematic[t[1]]) +
                             static_cast<std::size_t>(kinematic[t[2]]);
    if (held == 3U) {
      record.blend = 1.0F;
    } else if (held == 0U) {
      record.blend = 0.0F;
    } else {
      double b = 0.0;
      for (std::size_t k = 0; k < 3U; ++k) {
        b += kinematic[t[k]] ? at_position.barycentrics[k] : 0.0;
      }
      // A vertex whose closest point lies off its triangle has barycentrics
      // outside 0 to 1, and so may the sum.
      // Source: Unreal Engine, f45729c0b6f0,
      // Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/Utils/ClothingMeshUtils.cpp:1186
      record.blend = static_cast<float>(std::clamp(b, 0.0, 1.0));
    }
  }
  return out;
}

// Rule 15, with the rules the converter library holds.
GarmentConstants garment_constants(const GarmentValues& values) noexcept {
  GarmentConstants c;
  c.gravity = {values.gravity[0], values.gravity[1], -values.gravity[2]};
  c.damping =
      static_cast<float>(1.0 - std::pow(1.0 - static_cast<double>(values.damping),
                                        1.0 / (60.0 * static_cast<double>(kGarmentStepSeconds))));
  c.linear_velocity_scale = values.world_damping;
  c.linear_velocity_noise_slope = values.noise_slope;
  c.linear_velocity_noise_offset = values.noise_offset;
  return c;
}

} // namespace bw::content_converter

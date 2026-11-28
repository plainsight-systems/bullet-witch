#include "bw/content_converter/cloth_conversion.hpp"

#include "cloth_geometry.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

// Responsibility: rules 10, 13 and 14 of
// bw/content_converter/cloth_conversion.hpp: a capsule on each bone large
// enough to hold one, fitted to the body surface; each kept under the
// garment; and those in the garment's reach.
//
// Readings of the header that the code encodes:
//   `bind` is three rows of four a bone, the engine's transform form
//   (bw/cloth/simulation.hpp); a point's bone-space place is the inverse of
//   its bone's bind applied to it. Leaves first is decreasing bone index:
//   a skeleton names each parent before its children
//   (bw/animation/skeleton_asset.hpp, ParentOrderInvalid). A bone of no
//   parent keeps its size. Bodies are written in bone order; a body bone
//   no triangle reaches gets no record.
//   Rules 13 and 14. Distances are worked in double from the float records
//   and the bind; a sheet with no particle leaves every radius as fitted.
//   Rule 13. A bone has a body when a record of `bodies` names it. Rule 10
//   writes a record for every bone with a body except one whose vertex set
//   is empty; such a bone and the bones reached through it hold no triangle
//   of the body surface, so taking it as a bone with no body gives every
//   other body the vertices rule 10 gave it. The radius b reads is a's
//   before it is held in a float. The offsets are visited with i along the
//   model's x, j along y and k along z.
namespace bw::content_converter {

namespace {

using cloth_detail::D3;

struct Affine {
  std::array<std::array<double, 4>, 3> m{};
};

Affine rows_of(std::span<const float> bind, std::size_t bone) {
  Affine a;
  for (std::size_t r = 0; r < 3U; ++r) {
    for (std::size_t c = 0; c < 4U; ++c) {
      a.m[r][c] = bind[(bone * kClothTransformFloats) + (r * 4U) + c];
    }
  }
  return a;
}

Affine inverse(const Affine& a) {
  const auto& m = a.m;
  const double det = (m[0][0] * ((m[1][1] * m[2][2]) - (m[1][2] * m[2][1]))) -
                     (m[0][1] * ((m[1][0] * m[2][2]) - (m[1][2] * m[2][0]))) +
                     (m[0][2] * ((m[1][0] * m[2][1]) - (m[1][1] * m[2][0])));
  Affine out;
  if (det == 0.0) {
    return out;
  }
  const double inv = 1.0 / det;
  auto& o = out.m;
  o[0][0] = ((m[1][1] * m[2][2]) - (m[1][2] * m[2][1])) * inv;
  o[0][1] = ((m[0][2] * m[2][1]) - (m[0][1] * m[2][2])) * inv;
  o[0][2] = ((m[0][1] * m[1][2]) - (m[0][2] * m[1][1])) * inv;
  o[1][0] = ((m[1][2] * m[2][0]) - (m[1][0] * m[2][2])) * inv;
  o[1][1] = ((m[0][0] * m[2][2]) - (m[0][2] * m[2][0])) * inv;
  o[1][2] = ((m[0][2] * m[1][0]) - (m[0][0] * m[1][2])) * inv;
  o[2][0] = ((m[1][0] * m[2][1]) - (m[1][1] * m[2][0])) * inv;
  o[2][1] = ((m[0][1] * m[2][0]) - (m[0][0] * m[2][1])) * inv;
  o[2][2] = ((m[0][0] * m[1][1]) - (m[0][1] * m[1][0])) * inv;
  for (std::size_t r = 0; r < 3U; ++r) {
    o[r][3] = -((o[r][0] * m[0][3]) + (o[r][1] * m[1][3]) + (o[r][2] * m[2][3]));
  }
  return out;
}

D3 apply(const Affine& a, const D3& p) {
  const auto& m = a.m;
  return {(m[0][0] * p.x) + (m[0][1] * p.y) + (m[0][2] * p.z) + m[0][3],
          (m[1][0] * p.x) + (m[1][1] * p.y) + (m[1][2] * p.z) + m[1][3],
          (m[2][0] * p.x) + (m[2][1] * p.y) + (m[2][2] * p.z) + m[2][3]};
}

// The bones of a vertex's largest weight, ties included, in its weights'
// order; the first is its dominant bone.
std::vector<std::uint32_t> largest_bones(const SurfaceWeights& w) {
  float largest = 0.0F;
  for (const float x : w.weights) {
    largest = std::max(largest, x);
  }
  std::vector<std::uint32_t> out;
  if (!(largest > 0.0F)) {
    return out;
  }
  for (std::size_t k = 0; k < w.bones.size(); ++k) {
    if (w.weights[k] == largest) {
      out.push_back(w.bones[k]);
    }
  }
  return out;
}

// The inverse of the three-by-three part of a bone's bind transform: its
// adjugate, applied, over its determinant; the precondition makes it
// invertible.
struct Linear {
  std::array<std::array<double, 3>, 3> adjugate{};
  double det{};
  [[nodiscard]] D3 apply(const D3& p) const {
    const auto& m = adjugate;
    return {((m[0][0] * p.x) + (m[0][1] * p.y) + (m[0][2] * p.z)) / det,
            ((m[1][0] * p.x) + (m[1][1] * p.y) + (m[1][2] * p.z)) / det,
            ((m[2][0] * p.x) + (m[2][1] * p.y) + (m[2][2] * p.z)) / det};
  }
};

Linear linear_inverse(std::span<const float> bind, std::uint32_t bone) {
  const std::span<const float> t =
      bind.subspan(std::size_t{bone} * kClothTransformFloats, kClothTransformFloats);
  const double a = t[0];
  const double b = t[1];
  const double c = t[2];
  const double d = t[4];
  const double e = t[5];
  const double f = t[6];
  const double g = t[8];
  const double h = t[9];
  const double i = t[10];
  Linear out;
  out.det = (a * ((e * i) - (f * h))) - (b * ((d * i) - (f * g))) + (c * ((d * h) - (e * g)));
  out.adjugate = {{{(e * i) - (f * h), (c * h) - (b * i), (b * f) - (c * e)},
                   {(f * g) - (d * i), (a * i) - (c * g), (c * d) - (a * f)},
                   {(d * h) - (e * g), (b * g) - (a * h), (a * e) - (b * d)}}};
  return out;
}

// A float point moved by a double offset, held in floats again.
std::array<float, 3> moved_point(const std::array<float, 3>& p, const D3& o) {
  return {static_cast<float>(static_cast<double>(p[0]) + o.x),
          static_cast<float>(static_cast<double>(p[1]) + o.y),
          static_cast<float>(static_cast<double>(p[2]) + o.z)};
}

// The vertices rule 10 fits body bone `bone` to, in increasing order:
// every vertex, once, of every triangle with a vertex one of whose largest
// weights, ties included, is on the bone or on a descendant reached from it
// through bones with no body.
std::vector<std::uint32_t> body_vertices(std::span<const std::int32_t> parents, const Surface& body,
                                         const std::vector<bool>& has_body, std::uint32_t bone) {
  const std::size_t bones = parents.size();
  std::vector<bool> group(bones, false);
  std::vector<std::uint32_t> open{bone};
  while (!open.empty()) {
    const std::uint32_t x = open.back();
    open.pop_back();
    group[x] = true;
    for (std::size_t c = 0; c < bones; ++c) {
      if (parents[c] == static_cast<std::int32_t>(x) && !has_body[c]) {
        open.push_back(static_cast<std::uint32_t>(c));
      }
    }
  }
  std::vector<bool> in(body.positions.size(), false);
  for (const std::array<std::uint32_t, 3>& t : body.triangles) {
    const bool reached = std::any_of(t.begin(), t.end(), [&](std::uint32_t v) {
      const std::vector<std::uint32_t> largest = largest_bones(body.weights[v]);
      return std::any_of(largest.begin(), largest.end(),
                         [&](std::uint32_t b) { return b < bones && group[b]; });
    });
    if (reached) {
      for (const std::uint32_t v : t) {
        in[v] = true;
      }
    }
  }
  std::vector<std::uint32_t> out;
  for (std::uint32_t v = 0; v < in.size(); ++v) {
    if (in[v]) {
      out.push_back(v);
    }
  }
  return out;
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Developer/PhysicsUtilities/Private/PhysicsAssetUtils.cpp:160-177, 325-350,
// 379-398, 646-718, 727-838, 865-892, 940-1004
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Developer/PhysicsUtilities/Private/SkinnedBoneTriangleCache.cpp:101-184
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Developer/PhysicsUtilities/Public/PhysicsAssetUtils.h:44-139
// Omitted: the retry with a minimum size of 1 when no body is made
// (PhysicsAssetUtils.cpp:622-635); a model with no body at its authored
// size fails by name.
// Omitted: the forced root body on the parent two first bodies share
// (PhysicsAssetUtils.cpp:355-376, 391-395). Rule 10 makes a body only above
// the minimum size, and no model of the game reaches the case: at 0.17 the
// first body's parent is shared by no second body on any of the six.
// Omitted: the weld floor below which a size is not added to its parent's
// (PhysicsAssetUtils.cpp:329); it lies far under the size of any bone of the
// game's models, so none reaches it.
ClothConversionFailure fit_bodies(std::span<const std::int32_t> parents,
                                  std::span<const float> bind, const Surface& body, float min_size,
                                  std::vector<cloth::BodyRecord>& out) {
  out.clear();
  const std::size_t bones = parents.size();
  std::vector<Affine> to_bone(bones);
  for (std::size_t b = 0; b < bones; ++b) {
    to_bone[b] = inverse(rows_of(bind, b));
  }
  const std::size_t n = body.positions.size();
  std::vector<std::vector<std::uint32_t>> by_bone(bones);
  for (std::uint32_t v = 0; v < n; ++v) {
    // A body's vertices take the largest weights with ties
    // (body_vertices); a bone's size takes the first of them alone.
    const std::vector<std::uint32_t> dominant = largest_bones(body.weights[v]);
    if (!dominant.empty() && dominant.front() < bones) {
      by_bone[dominant.front()].push_back(v);
    }
  }
  // Sizes, folded leaves first.
  std::vector<double> merged(bones, 0.0);
  for (std::size_t b = 0; b < bones; ++b) {
    if (by_bone[b].empty()) {
      continue;
    }
    D3 lo = apply(to_bone[b], cloth_detail::position(body, by_bone[b][0]));
    D3 hi = lo;
    for (const std::uint32_t v : by_bone[b]) {
      const D3 q = apply(to_bone[b], cloth_detail::position(body, v));
      lo = {std::min(lo.x, q.x), std::min(lo.y, q.y), std::min(lo.z, q.z)};
      hi = {std::max(hi.x, q.x), std::max(hi.y, q.y), std::max(hi.z, q.z)};
    }
    merged[b] = cloth_detail::length((hi - lo) * 0.5);
  }
  const double minimum = static_cast<double>(min_size);
  for (std::size_t b = bones; b-- > 0U;) {
    const std::int32_t parent = parents[b];
    if (merged[b] < minimum && parent >= 0 && static_cast<std::size_t>(parent) < bones) {
      merged[static_cast<std::size_t>(parent)] += merged[b];
    }
  }
  std::vector<bool> has_body(bones, false);
  for (std::size_t b = 0; b < bones; ++b) {
    has_body[b] = merged[b] > minimum;
  }
  for (std::uint32_t b = 0; b < bones; ++b) {
    if (!has_body[b]) {
      continue;
    }
    const std::vector<std::uint32_t> vertices = body_vertices(parents, body, has_body, b);
    if (vertices.empty()) {
      continue;
    }
    std::vector<D3> q;
    q.reserve(vertices.size());
    D3 mean{};
    for (const std::uint32_t v : vertices) {
      q.push_back(apply(to_bone[b], cloth_detail::position(body, v)));
      mean = mean + q.back();
    }
    mean = mean * (1.0 / static_cast<double>(q.size()));
    std::array<std::array<double, 3>, 3> cov{};
    for (const D3& p : q) {
      const std::array<double, 3> e{p.x - mean.x, p.y - mean.y, p.z - mean.z};
      for (std::size_t r = 0; r < 3U; ++r) {
        for (std::size_t c = 0; c < 3U; ++c) {
          cov[r][c] += e[r] * e[c];
        }
      }
    }
    for (auto& row : cov) {
      for (double& x : row) {
        x /= static_cast<double>(q.size());
      }
    }
    D3 axis{0.0, 0.0, 1.0};
    for (std::uint32_t i = 0; i < kPowerIterations; ++i) {
      const double l = cloth_detail::length(axis);
      if (l > 0.0) {
        axis = D3{(cov[0][0] * axis.x) + (cov[0][1] * axis.y) + (cov[0][2] * axis.z),
                  (cov[1][0] * axis.x) + (cov[1][1] * axis.y) + (cov[1][2] * axis.z),
                  (cov[2][0] * axis.x) + (cov[2][1] * axis.y) + (cov[2][2] * axis.z)} *
               (1.0 / l);
      }
    }
    axis = cloth_detail::unit(axis);
    if (!(cloth_detail::length(axis) > 0.0)) {
      axis = {0.0, 0.0, 1.0};
    }
    const D3 seed = (std::abs(axis.z) > std::abs(axis.x) && std::abs(axis.z) > std::abs(axis.y))
                        ? D3{1.0, 0.0, 0.0}
                        : D3{0.0, 0.0, 1.0};
    const D3 y = cloth_detail::unit(seed - (axis * cloth_detail::dot(seed, axis)));
    const D3 x = cloth_detail::cross(y, axis);
    D3 lo{cloth_detail::dot(q[0], x), cloth_detail::dot(q[0], y), cloth_detail::dot(q[0], axis)};
    D3 hi = lo;
    for (const D3& p : q) {
      const D3 l{cloth_detail::dot(p, x), cloth_detail::dot(p, y), cloth_detail::dot(p, axis)};
      lo = {std::min(lo.x, l.x), std::min(lo.y, l.y), std::min(lo.z, l.z)};
      hi = {std::max(hi.x, l.x), std::max(hi.y, l.y), std::max(hi.z, l.z)};
    }
    const D3 centre = (lo + hi) * 0.5;
    const double floor = static_cast<double>(kBodyHalfExtentFloor);
    const D3 half{std::max((hi.x - lo.x) * 0.5, floor), std::max((hi.y - lo.y) * 0.5, floor),
                  std::max((hi.z - lo.z) * 0.5, floor)};
    const double scale = static_cast<double>(kBodyFitScale);
    // Along the frame axis whose half extent is above both others, z
    // otherwise.
    D3 along = axis;
    double radius = std::max(half.x, half.y);
    double length = half.z;
    if (half.x > half.y && half.x > half.z) {
      along = x;
      radius = std::max(half.y, half.z);
      length = half.x;
    } else if (half.y > half.x && half.y > half.z) {
      along = y;
      radius = std::max(half.x, half.z);
      length = half.y;
    }
    cloth::BodyRecord record;
    record.bone = b;
    record.centre = cloth_detail::to_f3((x * centre.x) + (y * centre.y) + (axis * centre.z));
    record.axis = cloth_detail::to_f3(along);
    record.radius = static_cast<float>(radius * scale);
    record.length = static_cast<float>(length * scale);
    out.push_back(record);
  }
  if (out.empty()) {
    return {ClothConversionError::NoBody, 0};
  }
  return {};
}

// This project's rule (cloth_conversion.hpp, rule 13).
std::vector<cloth::BodyRecord> fit_under_garment(std::span<const cloth::BodyRecord> bodies,
                                                 std::span<const std::int32_t> parents,
                                                 std::span<const float> bind, const Surface& body,
                                                 const Surface& sheet, std::span<const bool> fixed,
                                                 float collision_thickness) {
  std::vector<bool> has_body(parents.size(), false);
  for (const cloth::BodyRecord& b : bodies) {
    has_body[b.bone] = true;
  }
  const double thickness = static_cast<double>(collision_thickness);
  // D(c): the least distance from a moving particle to c's segment.
  const auto least = [&](const BindCapsule& capsule) {
    double out = cloth_detail::kUnreached;
    for (std::uint32_t v = 0; v < sheet.positions.size(); ++v) {
      if (!fixed[v]) {
        out = std::min(out,
                       cloth_detail::segment_distance(cloth_detail::position(sheet, v), capsule));
      }
    }
    return out;
  };
  std::vector<cloth::BodyRecord> out;
  out.reserve(bodies.size());
  for (const cloth::BodyRecord& fitted : bodies) {
    const BindCapsule at_bind = cloth_detail::body_at_bind(fitted, bind);
    const Linear to_bone = linear_inverse(bind, fitted.bone);

    // a. The offset.
    const double fitted_radius = static_cast<double>(fitted.radius);
    const auto radius_at = [&](const D3& o) {
      BindCapsule moved = at_bind;
      moved.centre = moved_point(at_bind.centre, o);
      return std::min(fitted_radius - cloth_detail::length(o), least(moved) - thickness);
    };
    D3 best{};
    double best_radius = 0.0;
    double best_size = 0.0;
    bool any = false;
    const auto visit = [&](const D3& o) {
      const double size = cloth_detail::length(o);
      if (size > fitted_radius) {
        return;
      }
      const double r = radius_at(o);
      if (!any || r > best_radius || (r == best_radius && size < best_size)) {
        best = o;
        best_radius = r;
        best_size = size;
        any = true;
      }
    };
    double step = fitted_radius / kUnderGarmentStepDivisor;
    // `about` is taken by value: the pass is about the best at its start.
    const auto grid = [&](const D3 about) {
      for (std::int32_t i = -kUnderGarmentGridReach; i <= kUnderGarmentGridReach; ++i) {
        for (std::int32_t j = -kUnderGarmentGridReach; j <= kUnderGarmentGridReach; ++j) {
          for (std::int32_t k = -kUnderGarmentGridReach; k <= kUnderGarmentGridReach; ++k) {
            visit({about.x + (i * step), about.y + (j * step), about.z + (k * step)});
          }
        }
      }
    };
    grid(D3{});
    for (std::uint32_t pass = 0; pass < kUnderGarmentRefinements; ++pass) {
      step /= kUnderGarmentStepDivisor;
      grid(best);
    }
    const double radius = std::max(static_cast<double>(kMinBodyRadius), best_radius);
    cloth::BodyRecord record = fitted;
    const D3 offset = to_bone.apply(best);
    record.centre = moved_point(fitted.centre, offset);
    record.radius = static_cast<float>(radius);

    // b. The ends, on the body as a gives it.
    const BindCapsule moved = cloth_detail::body_at_bind(record, bind);
    const D3 axis = cloth_detail::to_d3(moved.axis);
    double s_lo = cloth_detail::kUnreached;
    double s_hi = -cloth_detail::kUnreached;
    for (const std::uint32_t v : body_vertices(parents, body, has_body, fitted.bone)) {
      const double s_v = cloth_detail::dot(cloth_detail::position(body, v), axis);
      s_lo = std::min(s_lo, s_v);
      s_hi = std::max(s_hi, s_v);
    }
    const double along = cloth_detail::dot(cloth_detail::to_d3(moved.centre), axis);
    const double half = 0.5 * static_cast<double>(moved.length);
    // "Clear": every moving particle at least r + H - kClearanceSlack away, so
    // the particle that set the radius in a, at r + H exactly, does not stop
    // an end it comes no nearer to by rounding.
    const double clearance = radius + thickness - kClearanceSlack;
    // e_+ then e_-: the segment with its +a end moved by `plus` and its -a
    // end by `minus`.
    const auto lengthened = [&](double plus, double minus) {
      BindCapsule c = moved;
      c.centre = moved_point(moved.centre, axis * (0.5 * (plus - minus)));
      c.length = static_cast<float>(static_cast<double>(moved.length) + plus + minus);
      return c;
    };
    std::array<double, 2> ends{0.0, 0.0};
    for (std::size_t end = 0; end < 2U; ++end) {
      const double bound =
          end == 0U ? s_hi - radius - (along + half) : (along - half) - radius - s_lo;
      const auto clear = [&](double e) {
        const BindCapsule c = end == 0U ? lengthened(e, 0.0) : lengthened(ends[0], e);
        return least(c) >= clearance;
      };
      if (!(bound > 0.0)) {
        continue;
      }
      if (clear(bound)) {
        ends[end] = bound;
        continue;
      }
      double lo = 0.0;
      double hi = bound;
      while (hi - lo > kEndSearchTolerance) {
        const double mid = 0.5 * (lo + hi);
        if (clear(mid)) {
          lo = mid;
        } else {
          hi = mid;
        }
      }
      ends[end] = clear(lo) ? lo : 0.0;
    }
    const D3 shift = to_bone.apply(axis * (0.5 * (ends[0] - ends[1])));
    record.centre = moved_point(record.centre, shift);
    record.length = static_cast<float>(static_cast<double>(record.length) + ends[0] + ends[1]);
    out.push_back(record);
  }
  return out;
}

// This project's rule (cloth_conversion.hpp, rule 14).
// Not built: the skinned triangle mesh collider; its reach is one and a half
// collision thicknesses and the game's limbs move 8 to 12 cm a step.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/
// PBDKinematicTriangleMeshCollisions.cpp:71-87, 381-425
ClothConversionFailure bodies_in_reach(std::span<const cloth::BodyRecord> bodies,
                                       std::span<const float> bind, const Surface& sheet,
                                       std::span<const float> max_distance,
                                       std::vector<cloth::BodyRecord>& out) {
  out.clear();
  for (const cloth::BodyRecord& body : bodies) {
    const BindCapsule capsule = cloth_detail::body_at_bind(body, bind);
    for (std::uint32_t v = 0; v < sheet.positions.size(); ++v) {
      const double gap = cloth_detail::segment_distance(cloth_detail::position(sheet, v), capsule) -
                         static_cast<double>(body.radius);
      if (gap <= static_cast<double>(max_distance[v])) {
        out.push_back(body);
        break;
      }
    }
  }
  if (out.empty()) {
    return {ClothConversionError::NoBody, 0};
  }
  return {};
}

} // namespace bw::content_converter

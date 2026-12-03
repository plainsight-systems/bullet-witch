// game_host's final-surface probes (surface_probe.hpp), development trace
// only.
#include "surface_probe.hpp"

#include "bw/math/matrix/matrix4.hpp"
#include "bw/rendering/geometry/mesh_asset.hpp"
#include "bw/rendering/geometry/vertex_streams.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <map>
#include <span>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bw::hosts {
namespace {

using Vec = std::array<double, 3>;

Vec vec(const std::array<float, 3>& v) { return {v[0], v[1], v[2]}; }
Vec sub(const Vec& a, const Vec& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec add(const Vec& a, const Vec& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec mul(const Vec& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(const Vec& a, const Vec& b) { return (a[0] * b[0]) + (a[1] * b[1]) + (a[2] * b[2]); }
Vec cross(const Vec& a, const Vec& b) {
  return {(a[1] * b[2]) - (a[2] * b[1]), (a[2] * b[0]) - (a[0] * b[2]),
          (a[0] * b[1]) - (a[1] * b[0])};
}
double length(const Vec& a) { return std::sqrt(dot(a, a)); }

// The attribute of a group's layout, or nullptr.
const geometry::VertexAttributeDescription* attribute(const geometry::VertexStreamLayout& layout,
                                                      geometry::VertexAttribute which) {
  for (std::uint32_t a = 0; a < layout.attribute_count; ++a) {
    if (layout.attributes.at(a).attribute == which) {
      return &layout.attributes.at(a);
    }
  }
  return nullptr;
}

// Four unsigned components of an element: u8 for UByte4 and UByte4Norm,
// u16 for UShort4Norm, with the scale that normalises them.
bool read_four(const std::byte* at, geometry::VertexElementType type,
               std::array<std::uint32_t, 4>& out, std::uint32_t& scale) {
  if (type == geometry::VertexElementType::UByte4 ||
      type == geometry::VertexElementType::UByte4Norm) {
    std::array<std::uint8_t, 4> v{};
    std::memcpy(v.data(), at, sizeof v);
    std::copy(v.begin(), v.end(), out.begin());
    scale = 255U;
    return true;
  }
  if (type == geometry::VertexElementType::UShort4Norm) {
    std::array<std::uint16_t, 4> v{};
    std::memcpy(v.data(), at, sizeof v);
    std::copy(v.begin(), v.end(), out.begin());
    scale = 65535U;
    return true;
  }
  return false;
}

// A uniform grid of boxes, by cell.
class Grid {
public:
  explicit Grid(double cell) : cell_(cell) {}
  void insert(const Vec& low, const Vec& high, std::uint32_t item) {
    const auto [a, b] = cells(low, high);
    for (std::int64_t x = a[0]; x <= b[0]; ++x) {
      for (std::int64_t y = a[1]; y <= b[1]; ++y) {
        for (std::int64_t z = a[2]; z <= b[2]; ++z) {
          items_[key(x, y, z)].push_back(item);
        }
      }
    }
  }
  // Every item whose cells meet the box's, once each, ascending.
  void query(const Vec& low, const Vec& high, std::vector<std::uint32_t>& out) const {
    out.clear();
    const auto [a, b] = cells(low, high);
    for (std::int64_t x = a[0]; x <= b[0]; ++x) {
      for (std::int64_t y = a[1]; y <= b[1]; ++y) {
        for (std::int64_t z = a[2]; z <= b[2]; ++z) {
          const auto found = items_.find(key(x, y, z));
          if (found != items_.end()) {
            out.insert(out.end(), found->second.begin(), found->second.end());
          }
        }
      }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
  }

private:
  using Cell = std::array<std::int64_t, 3>;
  [[nodiscard]] std::pair<Cell, Cell> cells(const Vec& low, const Vec& high) const {
    Cell a{};
    Cell b{};
    for (std::size_t c = 0; c < 3; ++c) {
      a.at(c) = static_cast<std::int64_t>(std::floor(low.at(c) / cell_));
      b.at(c) = static_cast<std::int64_t>(std::floor(high.at(c) / cell_));
    }
    return {a, b};
  }
  static std::uint64_t key(std::int64_t x, std::int64_t y, std::int64_t z) {
    constexpr std::int64_t kBias = 1 << 20;
    constexpr std::uint64_t kMask = (1U << 21U) - 1U;
    return ((static_cast<std::uint64_t>(x + kBias) & kMask) << 42U) |
           ((static_cast<std::uint64_t>(y + kBias) & kMask) << 21U) |
           (static_cast<std::uint64_t>(z + kBias) & kMask);
  }
  double cell_;
  std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> items_{};
};

// The point of triangle (a, b, c) nearest p.
// Source: Christer Ericson, Real-Time Collision Detection, 2005, section 5.1.5
Vec closest_on_triangle(const Vec& p, const Vec& a, const Vec& b, const Vec& c) {
  const Vec ab = sub(b, a);
  const Vec ac = sub(c, a);
  const Vec ap = sub(p, a);
  const double d1 = dot(ab, ap);
  const double d2 = dot(ac, ap);
  if (d1 <= 0.0 && d2 <= 0.0) {
    return a;
  }
  const Vec bp = sub(p, b);
  const double d3 = dot(ab, bp);
  const double d4 = dot(ac, bp);
  if (d3 >= 0.0 && d4 <= d3) {
    return b;
  }
  const double vc = (d1 * d4) - (d3 * d2);
  if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) {
    return add(a, mul(ab, d1 / (d1 - d3)));
  }
  const Vec cp = sub(p, c);
  const double d5 = dot(ab, cp);
  const double d6 = dot(ac, cp);
  if (d6 >= 0.0 && d5 <= d6) {
    return c;
  }
  const double vb = (d5 * d2) - (d1 * d6);
  if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) {
    return add(a, mul(ac, d2 / (d2 - d6)));
  }
  const double va = (d3 * d6) - (d5 * d4);
  if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0) {
    return add(b, mul(sub(c, b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));
  }
  const double denominator = 1.0 / (va + vb + vc);
  return add(a, add(mul(ab, vb * denominator), mul(ac, vc * denominator)));
}

// Whether segment (p, q) passes through triangle (a, b, c), its ends
// included: the ray test bounded to the segment.
// Source: Tomas Moller and Ben Trumbore, Fast, Minimum Storage Ray/Triangle Intersection, 1997,
// section 2
using Triangle = std::array<Vec, 3>;
struct Segment {
  Vec from{};
  Vec to{};
};

// How a segment meets a triangle: not, at a boundary (an end of the
// segment or an edge or corner of the triangle, within kTouch of the
// parameter range), or properly through the triangle's interior.
enum class Meet : std::uint8_t { None, Touch, Proper };
constexpr double kTouch = 1.0e-6;

Meet segment_meets(const Segment& segment, const Triangle& triangle) {
  const Vec& p = segment.from;
  const Vec& a = triangle[0];
  const Vec direction = sub(segment.to, p);
  const Vec e1 = sub(triangle[1], a);
  const Vec e2 = sub(triangle[2], a);
  const Vec h = cross(direction, e2);
  const double det = dot(e1, h);
  if (std::abs(det) < 1.0e-18) {
    return Meet::None;
  }
  const double inverse = 1.0 / det;
  const Vec s = sub(p, a);
  const double u = dot(s, h) * inverse;
  if (u < 0.0 || u > 1.0) {
    return Meet::None;
  }
  const Vec qv = cross(s, e1);
  const double v = dot(direction, qv) * inverse;
  if (v < 0.0 || u + v > 1.0) {
    return Meet::None;
  }
  const double t = dot(e2, qv) * inverse;
  if (t < 0.0 || t > 1.0) {
    return Meet::None;
  }
  const bool interior =
      u > kTouch && v > kTouch && u + v < 1.0 - kTouch && t > kTouch && t < 1.0 - kTouch;
  return interior ? Meet::Proper : Meet::Touch;
}

// Two triangles cross properly when an edge of one passes through the
// other's interior; they touch when they meet only at boundaries.
Meet triangles_cross(const Triangle& a, const Triangle& b) {
  Meet met = Meet::None;
  for (std::size_t e = 0; e < 3; ++e) {
    for (const Meet m : {segment_meets(Segment{a.at(e), a.at((e + 1U) % 3U)}, b),
                         segment_meets(Segment{b.at(e), b.at((e + 1U) % 3U)}, a)}) {
      met = std::max(met, m);
    }
  }
  return met;
}

// Whether two triangles lie in one plane, within kCoplanarDistance of each
// other's planes, and overlap there (a separating-axis test on their
// projection along the plane's largest normal component).
constexpr double kCoplanarDistance = 1.0e-5;
bool coplanar_overlap(const Triangle& a, const Triangle& b) {
  Vec n = cross(sub(a[1], a[0]), sub(a[2], a[0]));
  const double area = length(n);
  if (!(area > 0.0)) {
    return false;
  }
  n = mul(n, 1.0 / area);
  for (const Triangle* t : {&a, &b}) {
    for (const Vec& p : *t) {
      const Triangle& other = t == &a ? b : a;
      Vec m = cross(sub(other[1], other[0]), sub(other[2], other[0]));
      const double l = length(m);
      if (!(l > 0.0) || std::abs(dot(sub(p, other[0]), mul(m, 1.0 / l))) > kCoplanarDistance) {
        return false;
      }
    }
  }
  std::size_t drop = 0;
  for (std::size_t c = 1; c < 3; ++c) {
    drop = std::abs(n.at(c)) > std::abs(n.at(drop)) ? c : drop;
  }
  const std::size_t i = (drop + 1U) % 3U;
  const std::size_t j = (drop + 2U) % 3U;
  const auto separated = [&](const Triangle& edges, const Triangle& other) {
    for (std::size_t e = 0; e < 3; ++e) {
      const Vec& p = edges.at(e);
      const Vec& q = edges.at((e + 1U) % 3U);
      const double ax = -(q.at(j) - p.at(j));
      const double ay = q.at(i) - p.at(i);
      double lo1 = 1e300;
      double hi1 = -1e300;
      double lo2 = 1e300;
      double hi2 = -1e300;
      for (const Vec& v : edges) {
        const double d = (v.at(i) * ax) + (v.at(j) * ay);
        lo1 = std::min(lo1, d);
        hi1 = std::max(hi1, d);
      }
      for (const Vec& v : other) {
        const double d = (v.at(i) * ax) + (v.at(j) * ay);
        lo2 = std::min(lo2, d);
        hi2 = std::max(hi2, d);
      }
      if (hi1 <= lo2 || hi2 <= lo1) {
        return true;
      }
    }
    return false;
  };
  return !separated(a, b) && !separated(b, a);
}

Triangle corners(std::span<const SurfaceVertex> surface, const std::array<std::uint32_t, 3>& t) {
  return {vec(surface[t[0]].position), vec(surface[t[1]].position), vec(surface[t[2]].position)};
}

std::pair<Vec, Vec> box_of(const Triangle& t, double grow) {
  Vec low = t[0];
  Vec high = t[0];
  for (const Vec& p : t) {
    for (std::size_t c = 0; c < 3; ++c) {
      low.at(c) = std::min(low.at(c), p.at(c));
      high.at(c) = std::max(high.at(c), p.at(c));
    }
  }
  for (std::size_t c = 0; c < 3; ++c) {
    low.at(c) -= grow;
    high.at(c) += grow;
  }
  return {low, high};
}

// Each region vertex's depth inside the body (0 outside), its nearest body
// triangle (kNoSurfaceBone when none is within reach).
struct Depth {
  double depth{};
  std::uint32_t triangle{kNoSurfaceBone};
};
std::vector<Depth> depths(const SurfaceLayout& layout, const std::vector<bool>& is_region,
                          std::span<const std::uint32_t> body,
                          std::span<const SurfaceVertex> surface) {
  Grid grid(0.05);
  for (const std::uint32_t t : body) {
    const auto [low, high] = box_of(corners(surface, layout.triangles[t]), 0.0);
    grid.insert(low, high, t);
  }
  std::vector<Depth> out(surface.size());
  std::vector<std::uint32_t> near;
  for (std::size_t v = 0; v < surface.size(); ++v) {
    if (!is_region[v]) {
      continue;
    }
    const Vec p = vec(surface[v].position);
    grid.query(sub(p, {kProbeReach, kProbeReach, kProbeReach}),
               add(p, {kProbeReach, kProbeReach, kProbeReach}), near);
    double nearest = kProbeReach;
    double depth = 0.0;
    std::uint32_t found = kNoSurfaceBone;
    for (const std::uint32_t t : near) {
      const std::array<std::uint32_t, 3>& ids = layout.triangles[t];
      const Triangle c = corners(surface, ids);
      const Vec q = closest_on_triangle(p, c[0], c[1], c[2]);
      const double d = length(sub(p, q));
      if (d < nearest) {
        nearest = d;
        Vec n{};
        for (const std::uint32_t id : ids) {
          n = add(n, vec(surface[id].normal));
        }
        depth = dot(sub(p, q), n) < 0.0 ? d : 0.0;
        found = t;
      }
    }
    out[v] = Depth{depth, found};
  }
  return out;
}

// The candidate pairs that meet, each as (lower << 32 | higher) triangle
// index, with how: touching, crossing properly, or (when `coplanar` is
// asked) lying coplanar and overlapping, which takes precedence.
enum class Pair : std::uint8_t { Touch, Proper, Coplanar };
std::unordered_map<std::uint64_t, Pair> crossings(const SurfaceLayout& layout,
                                                  const std::vector<bool>& region_triangle,
                                                  std::span<const SurfaceVertex> surface,
                                                  bool coplanar) {
  Grid grid(0.02);
  for (std::uint32_t t = 0; t < layout.triangles.size(); ++t) {
    const auto [low, high] = box_of(corners(surface, layout.triangles[t]), 0.0);
    grid.insert(low, high, t);
  }
  std::unordered_map<std::uint64_t, Pair> out;
  std::vector<std::uint32_t> near;
  const auto shares = [&layout](const std::array<std::uint32_t, 3>& a,
                                const std::array<std::uint32_t, 3>& b) {
    for (const std::uint32_t x : a) {
      for (const std::uint32_t y : b) {
        if (x == y || layout.twin[x] == layout.twin[y]) {
          return true;
        }
      }
    }
    return false;
  };
  for (std::uint32_t t = 0; t < layout.triangles.size(); ++t) {
    if (!region_triangle[t]) {
      continue;
    }
    const Triangle a = corners(surface, layout.triangles[t]);
    const auto [low, high] = box_of(a, 0.0);
    grid.query(low, high, near);
    for (const std::uint32_t u : near) {
      if (u == t || (region_triangle[u] && u < t) ||
          shares(layout.triangles[t], layout.triangles[u])) {
        continue;
      }
      const Triangle b = corners(surface, layout.triangles[u]);
      const std::uint64_t key = (std::uint64_t{std::min(t, u)} << 32U) | std::max(t, u);
      if (coplanar && coplanar_overlap(a, b)) {
        out[key] = Pair::Coplanar;
        continue;
      }
      const Meet met = triangles_cross(a, b);
      if (met != Meet::None) {
        out[key] = met == Meet::Proper ? Pair::Proper : Pair::Touch;
      }
    }
  }
  return out;
}

// Each twin class's width: the largest distance of a member from its twin.
std::vector<double> seam_widths(const SurfaceLayout& layout,
                                std::span<const SurfaceVertex> surface) {
  std::vector<double> width(surface.size(), 0.0);
  for (std::size_t v = 0; v < surface.size(); ++v) {
    if (!layout.shown[v]) {
      continue;
    }
    const std::uint32_t twin = layout.twin[v];
    width[twin] =
        std::max(width[twin], length(sub(vec(surface[v].position), vec(surface[twin].position))));
  }
  return width;
}

std::string number(double value) {
  std::ostringstream text;
  text << std::setprecision(9) << value;
  return text.str();
}

} // namespace

std::string make_surface_layout(const geometry::MeshAssetView& mesh,
                                const std::vector<bool>& draw_shown, SurfaceLayout& out) {
  out = SurfaceLayout{};
  if (draw_shown.size() != mesh.draw_count()) {
    return "the shown flags do not match the mesh's draws";
  }
  out.draw_bone.assign(mesh.draw_count(), kNoSurfaceBone);
  for (std::uint32_t c = 0; c < mesh.cluster_count(); ++c) {
    const geometry::MeshClusterRecord cluster = mesh.cluster(c);
    if (cluster.bone != geometry::kNoClusterBone) {
      out.draw_bone.at(cluster.draw) = cluster.bone;
    }
  }
  std::uint32_t total = 0;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    out.group_first.push_back(total);
    total += mesh.group(g).vertex_count;
  }
  out.draw.assign(total, kNoSurfaceBone);
  out.dominant.assign(total, kNoSurfaceBone);
  out.twin.resize(total);
  for (std::uint32_t v = 0; v < total; ++v) {
    out.twin[v] = v;
  }
  out.shown.assign(total, false);
  std::map<std::string, std::uint32_t> first_of_key;
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const geometry::MeshGroupRecord group = mesh.group(g);
    const geometry::VertexStreamLayout layout = mesh.layout(group);
    const geometry::VertexAttributeDescription* position =
        attribute(layout, geometry::VertexAttribute::Position);
    const geometry::VertexAttributeDescription* slots =
        attribute(layout, geometry::VertexAttribute::BoneSlots);
    const geometry::VertexAttributeDescription* weights =
        attribute(layout, geometry::VertexAttribute::BoneWeights);
    if (position == nullptr || position->stream != 0U ||
        position->type != geometry::VertexElementType::Float3) {
      return "group " + std::to_string(g) + " has no float position in stream 0";
    }
    const std::span<const std::byte> stream0 = mesh.stream_bytes(group, 0);
    const std::span<const std::byte> stream1 =
        layout.stream_count > 1U ? mesh.stream_bytes(group, 1) : std::span<const std::byte>{};
    const std::uint32_t stride0 = layout.streams.at(0).stride;
    const std::uint32_t stride1 = layout.stream_count > 1U ? layout.streams.at(1).stride : 0U;
    const std::span<const std::byte> indices = mesh.index_bytes(group);
    for (std::uint32_t d = group.first_draw; d < group.first_draw + group.draw_count; ++d) {
      const geometry::MeshDrawRecord draw = mesh.draw(d);
      const std::uint32_t begin = draw.base_vertex + draw.min_index;
      for (std::uint32_t v = begin; v < begin + draw.vertex_count; ++v) {
        const std::uint32_t id = out.group_first[g] + v;
        out.draw[id] = d;
        out.shown[id] = draw_shown[d];
        std::string key(12U, '\0');
        std::memcpy(key.data(), stream0.data() + (std::size_t{v} * stride0) + position->offset,
                    key.size());
        if (out.draw_bone[d] != kNoSurfaceBone) {
          out.dominant[id] = out.draw_bone[d];
          key += "b" + std::to_string(out.draw_bone[d]);
        } else if (slots != nullptr && weights != nullptr &&
                   draw.bone_map != geometry::kNoBoneMap) {
          const geometry::MeshBoneMapRecord map = mesh.bone_map(draw.bone_map);
          const std::span<const std::byte> s1 = slots->stream == 0U ? stream0 : stream1;
          const std::span<const std::byte> w1 = weights->stream == 0U ? stream0 : stream1;
          const std::uint32_t ss = slots->stream == 0U ? stride0 : stride1;
          const std::uint32_t ws = weights->stream == 0U ? stride0 : stride1;
          std::array<std::uint32_t, 4> slot{};
          std::array<std::uint32_t, 4> weight{};
          std::uint32_t slot_scale = 0;
          std::uint32_t weight_scale = 0;
          if (!read_four(s1.data() + (std::size_t{v} * ss) + slots->offset,
                         static_cast<geometry::VertexElementType>(slots->type), slot, slot_scale) ||
              !read_four(w1.data() + (std::size_t{v} * ws) + weights->offset,
                         static_cast<geometry::VertexElementType>(weights->type), weight,
                         weight_scale)) {
            return "group " + std::to_string(g) + " has bone slots or weights of another type";
          }
          std::vector<std::pair<std::uint32_t, std::uint32_t>> skin;
          std::uint32_t heaviest = 0;
          for (std::size_t k = 0; k < 4U; ++k) {
            if (weight.at(k) == 0U) {
              continue;
            }
            if (slot.at(k) >= map.entry_count) {
              return "draw " + std::to_string(d) + " names a slot past its bone map";
            }
            const std::uint32_t bone = mesh.bone_entry(map.first_entry + slot.at(k));
            skin.emplace_back(bone, weight.at(k));
            if (weight.at(k) > heaviest) {
              heaviest = weight.at(k);
              out.dominant[id] = bone;
            }
          }
          std::sort(skin.begin(), skin.end());
          for (const auto& [bone, w] : skin) {
            key += "s" + std::to_string(bone) + ":" + std::to_string(w);
          }
        }
        out.twin[id] = draw_shown[d] ? first_of_key.try_emplace(key, id).first->second : id;
      }
      if (!draw_shown[d]) {
        continue;
      }
      for (std::uint32_t i = draw.first_index; i + 2U < draw.first_index + draw.index_count;
           i += 3U) {
        std::array<std::uint32_t, 3> triangle{};
        for (std::size_t k = 0; k < 3U; ++k) {
          std::uint16_t index = 0;
          std::memcpy(&index, indices.data() + ((std::size_t{i} + k) * sizeof index), sizeof index);
          triangle.at(k) = out.group_first[g] + draw.base_vertex + index;
        }
        out.triangles.push_back(triangle);
      }
    }
  }
  return {};
}

std::string gather_surface(const geometry::MeshAssetView& mesh, const SurfaceLayout& layout,
                           std::span<const std::span<const std::byte>> streams,
                           std::span<const float> skinning, const math::Matrix4f& to_world,
                           std::vector<SurfaceVertex>& out) {
  out.assign(layout.draw.size(), SurfaceVertex{});
  if (streams.size() != mesh.group_count()) {
    return "the streams do not match the mesh's groups";
  }
  for (std::uint32_t g = 0; g < mesh.group_count(); ++g) {
    const geometry::MeshGroupRecord group = mesh.group(g);
    const geometry::VertexStreamLayout vertex_layout = mesh.layout(group);
    const geometry::VertexAttributeDescription* position =
        attribute(vertex_layout, geometry::VertexAttribute::Position);
    const geometry::VertexAttributeDescription* normal =
        attribute(vertex_layout, geometry::VertexAttribute::Normal);
    const std::uint32_t stride = vertex_layout.streams.at(0).stride;
    const std::span<const std::byte> stream = streams[g];
    if (position == nullptr || normal == nullptr || normal->stream != 0U ||
        stream.size() < std::size_t{group.vertex_count} * stride) {
      return "group " + std::to_string(g) + " has no readable position and normal stream";
    }
    for (std::uint32_t v = 0; v < group.vertex_count; ++v) {
      const std::uint32_t id = layout.group_first[g] + v;
      const std::byte* at = stream.data() + (std::size_t{v} * stride);
      std::array<float, 3> p{};
      std::memcpy(p.data(), at + position->offset, sizeof p);
      std::array<std::int16_t, 4> packed{};
      std::memcpy(packed.data(), at + normal->offset, sizeof packed);
      std::array<float, 3> n{};
      for (std::size_t c = 0; c < 3U; ++c) {
        n.at(c) = std::max(-1.0F, static_cast<float>(packed.at(c)) / 32767.0F);
      }
      const std::uint32_t draw = layout.draw[id];
      const std::uint32_t bone = draw == kNoSurfaceBone ? kNoSurfaceBone : layout.draw_bone[draw];
      const auto apply = [](const auto& rows, const std::array<float, 3>& x, float w,
                            auto element) {
        std::array<float, 3> r{};
        for (std::size_t c = 0; c < 3U; ++c) {
          r.at(c) = (element(rows, 0, c) * x[0]) + (element(rows, 1, c) * x[1]) +
                    (element(rows, 2, c) * x[2]) + (element(rows, 3, c) * w);
        }
        return r;
      };
      if (bone != kNoSurfaceBone && !skinning.empty()) {
        const std::span<const float> r = skinning.subspan(
            std::size_t{bone} * animation::kTransformFloats, animation::kTransformFloats);
        // Three rows of four taking a column vector: element (k, c) of the
        // row-vector form is row c, column k.
        const auto element = [](std::span<const float> rows, std::size_t k, std::size_t c) {
          return rows[(c * 4U) + k];
        };
        p = apply(r, p, 1.0F, element);
        n = apply(r, n, 0.0F, element);
      }
      const auto element = [](const math::Matrix4f& m, std::size_t k, std::size_t c) {
        return m.m.at(k).at(c);
      };
      out[id].position = apply(to_world, p, 1.0F, element);
      out[id].normal = apply(to_world, n, 0.0F, element);
    }
  }
  return {};
}

SurfaceProbe probe_surface(const SurfaceLayout& layout, std::span<const std::uint32_t> output_bones,
                           const std::vector<bool>& leg_bone,
                           std::span<const SurfaceVertex> baseline,
                           std::span<const SurfaceVertex> simulated) {
  SurfaceProbe probe;
  const std::size_t count = layout.draw.size();
  std::vector<bool> is_region(count, false);
  std::vector<bool> is_leg(count, false);
  std::map<std::uint32_t, SurfaceRegion> regions;
  for (const std::uint32_t bone : output_bones) {
    regions.try_emplace(bone, SurfaceRegion{bone, 0, 0.0F, {}});
  }
  std::vector<std::uint32_t> members(count, 0U);
  for (std::size_t v = 0; v < count; ++v) {
    if (!layout.shown[v]) {
      continue;
    }
    ++members[layout.twin[v]];
    const std::uint32_t bone = layout.dominant[v];
    const auto region = regions.find(bone);
    if (region != regions.end()) {
      is_region[v] = true;
      ++region->second.vertices;
      region->second.max_displacement = std::max(
          region->second.max_displacement,
          static_cast<float>(length(sub(vec(simulated[v].position), vec(baseline[v].position)))));
    } else if (bone != kNoSurfaceBone && bone < leg_bone.size() && leg_bone[bone]) {
      is_leg[v] = true;
    }
  }
  for (const auto& [bone, region] : regions) {
    probe.regions.push_back(region);
  }
  probe.twin_classes = static_cast<std::uint32_t>(
      std::count_if(members.begin(), members.end(), [](std::uint32_t m) { return m > 1U; }));
  std::vector<bool> region_triangle(layout.triangles.size(), false);
  std::vector<std::uint32_t> body;
  for (std::uint32_t t = 0; t < layout.triangles.size(); ++t) {
    const std::array<std::uint32_t, 3>& ids = layout.triangles[t];
    region_triangle[t] = is_region[ids[0]] || is_region[ids[1]] || is_region[ids[2]];
    if (!region_triangle[t]) {
      body.push_back(t);
    }
    probe.leg_triangles += is_leg[ids[0]] && is_leg[ids[1]] && is_leg[ids[2]] ? 1U : 0U;
  }
  probe.body_triangles = static_cast<std::uint32_t>(body.size());
  probe.region_triangles = static_cast<std::uint32_t>(layout.triangles.size() - body.size());
  const std::vector<Depth> before = depths(layout, is_region, body, baseline);
  const std::vector<Depth> after = depths(layout, is_region, body, simulated);
  std::vector<SurfaceWitness> fresh;
  std::vector<SurfaceWitness> worse;
  for (std::size_t v = 0; v < count; ++v) {
    if (!is_region[v]) {
      continue;
    }
    if (after[v].triangle == kNoSurfaceBone) {
      ++probe.unresolved_penetrations;
      continue;
    }
    const SurfaceWitness witness{static_cast<std::uint32_t>(v), after[v].triangle,
                                 static_cast<float>(before[v].depth),
                                 static_cast<float>(after[v].depth)};
    if (after[v].depth > kPenetrationDepth && before[v].depth <= kPenetrationDepth) {
      ++probe.new_penetrations;
      probe.deepest_new_penetration =
          std::max(probe.deepest_new_penetration, static_cast<float>(after[v].depth));
      fresh.push_back(witness);
    } else if (before[v].depth > kPenetrationDepth && after[v].depth > before[v].depth) {
      ++probe.worsened_penetrations;
      probe.largest_worsening =
          std::max(probe.largest_worsening, static_cast<float>(after[v].depth - before[v].depth));
      worse.push_back(witness);
    }
  }
  const auto keep = [](std::vector<SurfaceWitness>& list, auto measure) {
    std::sort(list.begin(), list.end(), [&](const SurfaceWitness& x, const SurfaceWitness& y) {
      return measure(x) > measure(y);
    });
    list.resize(std::min(list.size(), kSurfaceWitnesses));
  };
  keep(fresh, [](const SurfaceWitness& w) { return w.after; });
  keep(worse, [](const SurfaceWitness& w) { return w.after - w.before; });
  probe.new_penetration_witnesses = fresh;
  probe.worsened_penetration_witnesses = worse;
  const std::unordered_map<std::uint64_t, Pair> met_before =
      crossings(layout, region_triangle, baseline, true);
  const std::unordered_map<std::uint64_t, Pair> met_after =
      crossings(layout, region_triangle, simulated, false);
  for (const auto& [pair, how] : met_after) {
    const auto previous = met_before.find(pair);
    if (previous != met_before.end()) {
      probe.baseline_coplanar_pairs += previous->second == Pair::Coplanar ? 1U : 0U;
      continue;
    }
    if (how == Pair::Touch) {
      ++probe.new_boundary_touches;
      continue;
    }
    ++probe.new_proper_crossings;
    const auto t = static_cast<std::uint32_t>(pair >> 32U);
    const auto u = static_cast<std::uint32_t>(pair & 0xFFFFFFFFU);
    const std::uint32_t other = region_triangle[t] ? u : t;
    const std::array<std::uint32_t, 3>& ids = layout.triangles[other];
    if (!region_triangle[other] && is_leg[ids[0]] && is_leg[ids[1]] && is_leg[ids[2]]) {
      ++probe.new_proper_leg_crossings;
      if (probe.leg_crossing_witnesses.size() < kSurfaceWitnesses) {
        probe.leg_crossing_witnesses.push_back({t, u});
      }
    }
  }
  const std::vector<double> seams_before = seam_widths(layout, baseline);
  const std::vector<double> seams_after = seam_widths(layout, simulated);
  for (std::size_t v = 0; v < count; ++v) {
    if (seams_after[v] > kSeamWidth && seams_before[v] <= kSeamWidth) {
      ++probe.new_open_seams;
      probe.widest_new_seam = std::max(probe.widest_new_seam, static_cast<float>(seams_after[v]));
    }
  }
  return probe;
}

std::string surface_probe_json(const SurfaceProbe& probe) {
  std::ostringstream text;
  text << "{\"regions\":[";
  for (std::size_t r = 0; r < probe.regions.size(); ++r) {
    const SurfaceRegion& region = probe.regions[r];
    text << (r == 0U ? "" : ",") << "{\"bone\":" << region.bone << ",\"name\":\"" << region.name
         << '"' << ",\"vertices\":" << region.vertices
         << ",\"max_displacement_m\":" << number(region.max_displacement) << '}';
  }
  text << "],\"body_triangles\":" << probe.body_triangles
       << ",\"region_triangles\":" << probe.region_triangles
       << ",\"leg_triangles\":" << probe.leg_triangles << ",\"twin_classes\":" << probe.twin_classes
       << ",\"new_penetrations\":" << probe.new_penetrations
       << ",\"deepest_new_penetration_m\":" << number(probe.deepest_new_penetration)
       << ",\"worsened_penetrations\":" << probe.worsened_penetrations
       << ",\"largest_worsening_m\":" << number(probe.largest_worsening)
       << ",\"unresolved_penetrations\":" << probe.unresolved_penetrations;
  const auto witnesses = [&text](const char* name, const std::vector<SurfaceWitness>& list) {
    text << ",\"" << name << "\":[";
    for (std::size_t w = 0; w < list.size(); ++w) {
      text << (w == 0U ? "" : ",") << "{\"vertex\":" << list[w].vertex
           << ",\"triangle\":" << list[w].triangle << ",\"before_m\":" << number(list[w].before)
           << ",\"after_m\":" << number(list[w].after) << '}';
    }
    text << ']';
  };
  witnesses("new_penetration_witnesses", probe.new_penetration_witnesses);
  witnesses("worsened_penetration_witnesses", probe.worsened_penetration_witnesses);
  text << ",\"new_proper_crossings\":" << probe.new_proper_crossings
       << ",\"new_boundary_touches\":" << probe.new_boundary_touches
       << ",\"baseline_coplanar_pairs\":" << probe.baseline_coplanar_pairs
       << ",\"new_proper_leg_crossings\":" << probe.new_proper_leg_crossings
       << ",\"leg_crossing_witnesses\":[";
  for (std::size_t w = 0; w < probe.leg_crossing_witnesses.size(); ++w) {
    text << (w == 0U ? "" : ",") << '[' << probe.leg_crossing_witnesses[w][0] << ','
         << probe.leg_crossing_witnesses[w][1] << ']';
  }
  text << ']' << ",\"new_open_seams\":" << probe.new_open_seams
       << ",\"widest_new_seam_m\":" << number(probe.widest_new_seam) << '}';
  return text.str();
}

} // namespace bw::hosts

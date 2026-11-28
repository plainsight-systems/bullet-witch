#include "bw/cloth/cloth_asset.hpp"

#include "bw/content/asset_id.hpp"

#include <algorithm>
#include <array>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

// Responsibility: the out-of-line part of bw/cloth/cloth_asset.hpp: the
// payload decoder and the view's record reads.
//
// Readings of the header that the checks encode:
//   The checks run in ClothAssetError order, each a pass over its table
//   before the next runs, except ConstantsInvalid, which runs right after
//   the sections because it reads the header alone, and PositionInvalid,
//   which runs before TriangleDegenerate because the areas read the bind
//   positions. Records are copied out
//   of the bytes; nothing is read before the bytes it lives in are known to
//   be within the payload.
//   SectionMisaligned and SectionOutOfBounds cover the four sections the
//   header names (particles, triangles, tethers, strings), index 0;
//   SectionOutOfBounds also names a particle count above
//   kMaxClothParticles, index 0.
//   A unit vector is one whose length is within 0.0001 of 1; the weights
//   sum to 1 within 0.0001. A value that is not a number breaks every rule
//   that bounds it.
//   A triangle has an area of 0 when the cross product of two of its edges
//   at the bind positions is the zero vector.
//   IndexOutOfRange for a tether names the particle whose tether it is; a
//   slot of kNoTether is not an index.
//   Pieces are found over the triangles alone; the reported index is the
//   lowest particle of the piece. The decoder allocates nothing
//   (check_pieces).
namespace bw::cloth {

namespace {

constexpr std::uint64_t kAlignment = 16;
constexpr float kTolerance = 0.0001F;

template <class Record>
Record read_record(std::span<const std::byte> payload, std::uint64_t offset) noexcept {
  Record record{};
  std::memcpy(&record, payload.data() + offset, sizeof(Record));
  return record;
}

bool within(std::uint64_t offset, std::uint64_t size, std::uint64_t limit) noexcept {
  return offset <= limit && size <= limit - offset;
}

bool aligned(std::uint64_t offset) noexcept { return offset % kAlignment == 0U; }

std::uint64_t element(std::uint32_t base, std::uint32_t index, std::uint64_t bytes) noexcept {
  return base + (static_cast<std::uint64_t>(index) * bytes);
}

struct Tables {
  std::span<const std::byte> bytes{};
  ClothPayloadHeader h{};

  [[nodiscard]] ClothParticleRecord particle(std::uint32_t i) const noexcept {
    return read_record<ClothParticleRecord>(
        bytes, element(h.particles_offset, i, sizeof(ClothParticleRecord)));
  }
  [[nodiscard]] ClothTriangleRecord triangle(std::uint32_t i) const noexcept {
    return read_record<ClothTriangleRecord>(
        bytes, element(h.triangles_offset, i, sizeof(ClothTriangleRecord)));
  }
  [[nodiscard]] ClothTetherRecord tether(std::uint32_t i) const noexcept {
    return read_record<ClothTetherRecord>(bytes,
                                          element(h.tethers_offset, i, sizeof(ClothTetherRecord)));
  }
};

bool unit(const std::array<float, 3>& v) noexcept {
  const float length = std::sqrt((v[0] * v[0]) + (v[1] * v[1]) + (v[2] * v[2]));
  return std::fabs(length - 1.0F) <= kTolerance;
}

// At least `low`, a value that is not a number refused.
bool at_least(float value, float low) noexcept { return value >= low; }
bool above(float value, float low) noexcept { return value > low; }
bool unit_range(float value) noexcept { return value >= 0.0F && value <= 1.0F; }

struct Section {
  std::uint32_t offset{};
  std::uint64_t bytes{};
};

ClothAssetFailure check_sections(const ClothPayloadHeader& h, std::uint64_t size) noexcept {
  using E = ClothAssetError;
  const std::array<Section, 4> sections{
      Section{h.particles_offset,
              static_cast<std::uint64_t>(h.particle_count) * sizeof(ClothParticleRecord)},
      Section{h.triangles_offset,
              static_cast<std::uint64_t>(h.triangle_count) * sizeof(ClothTriangleRecord)},
      Section{h.tethers_offset,
              static_cast<std::uint64_t>(h.particle_count) * sizeof(ClothTetherRecord)},
      Section{h.strings_offset, h.string_bytes},
  };
  for (const Section& s : sections) {
    if (!aligned(s.offset)) {
      return {E::SectionMisaligned, 0};
    }
  }
  for (const Section& s : sections) {
    if (!within(s.offset, s.bytes, size)) {
      return {E::SectionOutOfBounds, 0};
    }
  }
  if (h.particle_count > kMaxClothParticles) {
    return {E::SectionOutOfBounds, 0};
  }
  return {};
}

bool finite(const std::array<float, 3>& v) noexcept {
  return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

// Rule 10. Every float of the record is finite first; the bounds below then
// read finite values.
bool constants_valid(const ClothConstantsRecord& c) noexcept {
  const std::array<float, 18> scalars{c.density,
                                      c.min_particle_mass,
                                      c.edge_stiffness,
                                      c.bending_stiffness,
                                      c.area_stiffness,
                                      c.buckling_ratio,
                                      c.buckling_stiffness,
                                      c.tether_stiffness,
                                      c.tether_scale,
                                      c.damping,
                                      c.collision_thickness,
                                      c.friction,
                                      c.drag,
                                      c.lift,
                                      c.air_density,
                                      c.linear_velocity_noise_slope,
                                      c.linear_velocity_noise_offset,
                                      c.angular_velocity_scale};
  for (const float value : scalars) {
    if (!std::isfinite(value)) {
      return false;
    }
  }
  if (!finite(c.gravity) || !finite(c.wind) || !finite(c.linear_velocity_scale)) {
    return false;
  }
  const bool counts = c.iterations >= 1U && c.max_iterations >= c.iterations && c.substeps == 1U;
  const bool masses = above(c.density, 0.0F) && above(c.min_particle_mass, 0.0F);
  const bool damping = at_least(c.damping, 0.0F) && c.damping < 1.0F;
  const bool fractions = unit_range(c.edge_stiffness) && unit_range(c.bending_stiffness) &&
                         unit_range(c.area_stiffness) && unit_range(c.buckling_ratio) &&
                         unit_range(c.buckling_stiffness) && unit_range(c.tether_stiffness) &&
                         unit_range(c.angular_velocity_scale);
  // Each axis's scale within 0 to 1 and, with the noise at 1, its share not
  // followed at most 1.
  const float noise_sum = c.linear_velocity_noise_slope + c.linear_velocity_noise_offset;
  const bool carry =
      at_least(c.linear_velocity_noise_slope, 0.0F) &&
      at_least(c.linear_velocity_noise_offset, 0.0F) &&
      std::all_of(c.linear_velocity_scale.begin(), c.linear_velocity_scale.end(),
                  [&](float scale) { return unit_range(scale) && scale * noise_sum <= 1.0F; });
  const bool rest = above(c.tether_scale, 0.0F) && at_least(c.collision_thickness, 0.0F) &&
                    at_least(c.friction, 0.0F) && at_least(c.drag, 0.0F) &&
                    at_least(c.lift, 0.0F) && at_least(c.air_density, 0.0F);
  return counts && masses && damping && fractions && carry && rest;
}

// Rule 2.
ClothAssetFailure check_indices(const Tables& t) noexcept {
  for (std::uint32_t i = 0; i < t.h.triangle_count; ++i) {
    for (const std::uint32_t p : t.triangle(i).particles) {
      if (p >= t.h.particle_count) {
        return {ClothAssetError::IndexOutOfRange, i};
      }
    }
  }
  for (std::uint32_t i = 0; i < t.h.particle_count; ++i) {
    for (const std::uint32_t p : t.tether(i).particles) {
      if (p != kNoTether && p >= t.h.particle_count) {
        return {ClothAssetError::IndexOutOfRange, i};
      }
    }
  }
  return {};
}

// Rules 3 and 4, one pass each.
ClothAssetFailure check_particles(const Tables& t) noexcept {
  for (std::uint32_t i = 0; i < t.h.particle_count; ++i) {
    const ClothParticleRecord p = t.particle(i);
    float sum = 0.0F;
    bool each = true;
    for (const float w : p.weights) {
      each = each && at_least(w, 0.0F);
      sum += w;
    }
    if (!each || !(std::fabs(sum - 1.0F) <= kTolerance)) {
      return {ClothAssetError::WeightsInvalid, i};
    }
  }
  for (std::uint32_t i = 0; i < t.h.particle_count; ++i) {
    if (!unit(t.particle(i).bind_normal)) {
      return {ClothAssetError::NormalNotUnit, i};
    }
  }
  return {};
}

// Rule 11. Runs before rule 5, whose areas read the bind positions.
ClothAssetFailure check_positions(const Tables& t) noexcept {
  for (std::uint32_t i = 0; i < t.h.particle_count; ++i) {
    if (!finite(t.particle(i).bind_position)) {
      return {ClothAssetError::PositionInvalid, i};
    }
  }
  return {};
}

// Rule 5. Runs after rule 2, so every index names a particle.
ClothAssetFailure check_triangles(const Tables& t) noexcept {
  for (std::uint32_t i = 0; i < t.h.triangle_count; ++i) {
    const ClothTriangleRecord tri = t.triangle(i);
    const auto [a, b, c] = tri.particles;
    if (a == b || b == c || a == c) {
      return {ClothAssetError::TriangleDegenerate, i};
    }
    const std::array<float, 3> pa = t.particle(a).bind_position;
    const std::array<float, 3> pb = t.particle(b).bind_position;
    const std::array<float, 3> pc = t.particle(c).bind_position;
    const std::array<float, 3> u{pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
    const std::array<float, 3> v{pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
    const std::array<float, 3> n{(u[1] * v[2]) - (u[2] * v[1]), (u[2] * v[0]) - (u[0] * v[2]),
                                 (u[0] * v[1]) - (u[1] * v[0])};
    if (!above((n[0] * n[0]) + (n[1] * n[1]) + (n[2] * n[2]), 0.0F)) {
      return {ClothAssetError::TriangleDegenerate, i};
    }
  }
  return {};
}

// Rule 6.
ClothAssetFailure check_maps(const Tables& t) noexcept {
  for (std::uint32_t i = 0; i < t.h.particle_count; ++i) {
    const ClothParticleRecord p = t.particle(i);
    if (!at_least(p.max_distance, 0.0F) || !at_least(p.backstop_distance, 0.0F) ||
        !at_least(p.backstop_radius, 0.0F) || !at_least(p.collision_thickness, 0.0F)) {
      return {ClothAssetError::MapValueNegative, i};
    }
  }
  return {};
}

// Rule 7.
bool bodies_id_valid(const Tables& t) noexcept {
  const ClothPayloadHeader& h = t.h;
  return h.bodies_id_length != 0U &&
         within(h.bodies_id_offset, h.bodies_id_length, h.string_bytes) &&
         content::validate_asset_id(
             t.bytes.subspan(static_cast<std::size_t>(h.strings_offset) + h.bodies_id_offset,
                             h.bodies_id_length)) == content::AssetIdError::None;
}

// Rule 8. Runs after rules 2 and 6, so every slot names a particle.
ClothAssetFailure check_tethers(const Tables& t) noexcept {
  for (std::uint32_t i = 0; i < t.h.particle_count; ++i) {
    const bool kinematic = is_kinematic(t.particle(i).max_distance);
    const ClothTetherRecord tether = t.tether(i);
    for (std::uint32_t slot = 0; slot < kMaxTethers; ++slot) {
      const std::uint32_t p = tether.particles[slot];
      if (p == kNoTether) {
        continue;
      }
      const float length = tether.lengths[slot];
      if (kinematic || !is_kinematic(t.particle(p).max_distance) || !std::isfinite(length) ||
          !at_least(length, 0.0F)) {
        return {ClothAssetError::TetherInvalid, i};
      }
    }
  }
  return {};
}

// Rule 9. A particle is held when it is kinematic or shares a triangle
// with a held particle; passes over the triangles spread the mark until a
// pass marks nothing new. The first particle left unmarked is the lowest of
// its piece, the index reported. The marks are a fixed set on the stack, so
// the decoder allocates nothing; rule 1 has already refused a count the set
// cannot hold.
ClothAssetFailure check_pieces(const Tables& t) noexcept {
  std::bitset<kMaxClothParticles> held;
  for (std::uint32_t i = 0; i < t.h.particle_count; ++i) {
    held[i] = is_kinematic(t.particle(i).max_distance);
  }
  bool changed = true;
  while (changed) {
    changed = false;
    for (std::uint32_t i = 0; i < t.h.triangle_count; ++i) {
      const ClothTriangleRecord tri = t.triangle(i);
      const bool any = held[tri.particles[0]] || held[tri.particles[1]] || held[tri.particles[2]];
      const bool all = held[tri.particles[0]] && held[tri.particles[1]] && held[tri.particles[2]];
      if (any && !all) {
        for (const std::uint32_t p : tri.particles) {
          held[p] = true;
        }
        changed = true;
      }
    }
  }
  for (std::uint32_t i = 0; i < t.h.particle_count; ++i) {
    if (!held[i]) {
      return {ClothAssetError::PieceNotHeld, i};
    }
  }
  return {};
}

} // namespace

ClothParticleRecord ClothAssetView::particle(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.particle(index);
}
ClothTriangleRecord ClothAssetView::triangle(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.triangle(index);
}
ClothTetherRecord ClothAssetView::tether(std::uint32_t index) const noexcept {
  return Tables{payload_, header_}.tether(index);
}
std::string_view ClothAssetView::bodies_id() const noexcept {
  const std::span<const std::byte> bytes =
      payload_.subspan(static_cast<std::size_t>(header_.strings_offset) + header_.bodies_id_offset,
                       header_.bodies_id_length);
  // Viewing bytes as characters is the one cast the language allows for
  // this (char may alias any object).
  return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

ClothAssetFailure decode_cloth_asset(std::span<const std::byte> payload,
                                     ClothAssetView& view) noexcept {
  using E = ClothAssetError;
  if (payload.size() < sizeof(ClothPayloadHeader)) {
    return {E::HeaderTruncated, 0};
  }
  const Tables t{payload, read_record<ClothPayloadHeader>(payload, 0)};
  if (const ClothAssetFailure f = check_sections(t.h, payload.size()); f.error != E::None) {
    return f;
  }
  if (!constants_valid(t.h.constants)) {
    return {E::ConstantsInvalid, 0};
  }
  if (const ClothAssetFailure f = check_indices(t); f.error != E::None) {
    return f;
  }
  if (const ClothAssetFailure f = check_particles(t); f.error != E::None) {
    return f;
  }
  if (const ClothAssetFailure f = check_positions(t); f.error != E::None) {
    return f;
  }
  if (const ClothAssetFailure f = check_triangles(t); f.error != E::None) {
    return f;
  }
  if (const ClothAssetFailure f = check_maps(t); f.error != E::None) {
    return f;
  }
  if (!bodies_id_valid(t)) {
    return {E::BodiesIdInvalid, 0};
  }
  if (const ClothAssetFailure f = check_tethers(t); f.error != E::None) {
    return f;
  }
  if (const ClothAssetFailure f = check_pieces(t); f.error != E::None) {
    return f;
  }
  view.payload_ = payload;
  view.header_ = t.h;
  return {E::None, 0};
}

} // namespace bw::cloth

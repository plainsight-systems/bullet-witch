#ifndef BW_TESTS_SUPPORT_BW_TESTING_CLOTH_FIXTURE_HPP
#define BW_TESTS_SUPPORT_BW_TESTING_CLOTH_FIXTURE_HPP
// Cloth and bodies payloads made through the public records of
// bw/cloth/cloth_asset.hpp and bodies_asset.hpp: the header at 0, each
// table copied to the next 16-aligned offset in the order the layout
// names, the string table holding the bodies id alone. The cloth asset
// tests and the step's tests build their synthetic cloths with it; the
// asset tests' cloth and bodies, and the changes their rows make, are here
// too.

#include "bw/cloth/bodies_asset.hpp"
#include "bw/cloth/cloth_asset.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

namespace bw::testing::cloth {

using Bytes = std::vector<std::byte>;

inline constexpr std::string_view kBodiesId = "model.pw0.mesh.bodies";

// The values cloth_asset.hpp gives beside each constant, the wind 0 and
// the reference bone 0; for the garment's: gravity (0, -9.80665, 0),
// damping 0.01, a linear scale of 0.75 on every axis with noise slope 0
// and offset 1, so 0.75 of the translation is not followed.
inline bw::cloth::ClothConstantsRecord default_constants() {
  return {{0.0F, -9.80665F, 0.0F},
          0.35F,
          0.0001F,
          1.0F,
          1.0F,
          1.0F,
          0.5F,
          0.9F,
          1.0F,
          1.0F,
          0.01F,
          0.01F,
          0.8F,
          0.035F,
          0.035F,
          1.225F,
          {0.75F, 0.75F, 0.75F},
          0.0F,
          1.0F,
          0.75F,
          1,
          6,
          1,
          0,
          {0.0F, 0.0F, 0.0F}};
}

// A particle wholly on bone 0, its normal +z, no backstop.
inline bw::cloth::ClothParticleRecord particle(const std::array<float, 3>& at, float max_distance) {
  bw::cloth::ClothParticleRecord p{};
  p.bind_position = at;
  p.bind_normal = {0.0F, 0.0F, 1.0F};
  p.max_distance = max_distance;
  p.weights[0] = 1.0F;
  return p;
}

inline std::uint32_t append(Bytes& bytes, std::span<const std::byte> data) {
  bytes.resize((bytes.size() + 15U) & ~std::size_t{15});
  const auto offset = static_cast<std::uint32_t>(bytes.size());
  bytes.insert(bytes.end(), data.begin(), data.end());
  return offset;
}

// `tethers` holds one record a particle.
inline Bytes cloth_payload(const bw::cloth::ClothConstantsRecord& constants,
                           std::span<const bw::cloth::ClothParticleRecord> particles,
                           std::span<const bw::cloth::ClothTriangleRecord> triangles,
                           std::span<const bw::cloth::ClothTetherRecord> tethers) {
  bw::cloth::ClothPayloadHeader h{};
  h.constants = constants;
  h.particle_count = static_cast<std::uint32_t>(particles.size());
  h.triangle_count = static_cast<std::uint32_t>(triangles.size());
  h.string_bytes = static_cast<std::uint32_t>(kBodiesId.size());
  h.bodies_id_length = h.string_bytes;
  Bytes bytes(sizeof(h));
  h.particles_offset = append(bytes, std::as_bytes(particles));
  h.triangles_offset = append(bytes, std::as_bytes(triangles));
  h.tethers_offset = append(bytes, std::as_bytes(tethers));
  h.strings_offset = append(bytes, std::as_bytes(std::span(kBodiesId)));
  std::memcpy(bytes.data(), &h, sizeof(h));
  return bytes;
}

// The bodies, then the collider's vertices and triangles, each section at
// the next 16-aligned offset.
inline Bytes
bodies_payload(std::span<const bw::cloth::BodyRecord> bodies,
               std::span<const bw::cloth::ColliderVertexRecord> collider_vertices = {},
               std::span<const bw::cloth::ColliderTriangleRecord> collider_triangles = {}) {
  bw::cloth::BodiesPayloadHeader h{};
  h.body_count = static_cast<std::uint32_t>(bodies.size());
  h.collider_vertex_count = static_cast<std::uint32_t>(collider_vertices.size());
  h.collider_triangle_count = static_cast<std::uint32_t>(collider_triangles.size());
  Bytes bytes(sizeof(h));
  h.bodies_offset = append(bytes, std::as_bytes(bodies));
  h.collider_vertices_offset = append(bytes, std::as_bytes(collider_vertices));
  h.collider_triangles_offset = append(bytes, std::as_bytes(collider_triangles));
  std::memcpy(bytes.data(), &h, sizeof(h));
  return bytes;
}

// A collider vertex wholly on `bone`.
inline bw::cloth::ColliderVertexRecord collider_vertex(const std::array<float, 3>& at,
                                                       std::uint32_t bone = 0) {
  bw::cloth::ColliderVertexRecord v{};
  v.bind_position = at;
  v.bones[0] = bone;
  v.weights[0] = 1.0F;
  return v;
}

// Byte for byte: a record reads back as the bytes it was written from.
template <class T> bool same(const T& a, const T& b) {
  using Raw = std::array<std::byte, sizeof(T)>;
  return std::bit_cast<Raw>(a) == std::bit_cast<Raw>(b);
}

// A change to a payload: `fn` applied to the T at `offset`, in place.
using Change = std::function<void(Bytes&)>;
template <class T> auto change_at(std::size_t offset, const std::function<void(T&)>& fn) {
  return [offset, fn](Bytes& b) {
    T value{};
    std::memcpy(&value, b.data() + offset, sizeof(T));
    fn(value);
    std::memcpy(b.data() + offset, &value, sizeof(T));
  };
}

// Four particles, 0 and 1 kinematic, 2 and 3 dynamic and tethered to them,
// each weighted 0.75 to its own bone and 0.25 to bone 9; triangles (0, 1,
// 2) and (1, 3, 2); the default constants with a wind of (1, 0, -2).
struct HeldQuad {
  bw::cloth::ClothConstantsRecord constants{};
  std::vector<bw::cloth::ClothParticleRecord> particles{};
  std::vector<bw::cloth::ClothTriangleRecord> triangles{{{0, 1, 2}}, {{1, 3, 2}}};
  std::vector<bw::cloth::ClothTetherRecord> tethers{4};
  Bytes bytes{};
  bw::cloth::ClothPayloadHeader header{};

  [[nodiscard]] auto
  particle(std::uint32_t i, const std::function<void(bw::cloth::ClothParticleRecord&)>& fn) const {
    return change_at(header.particles_offset + (i * sizeof(bw::cloth::ClothParticleRecord)), fn);
  }
  [[nodiscard]] auto triangle(std::uint32_t i, bw::cloth::ClothTriangleRecord r) const {
    return change_at<bw::cloth::ClothTriangleRecord>(
        header.triangles_offset + (i * sizeof(r)),
        [r](bw::cloth::ClothTriangleRecord& t) { t = r; });
  }
};

inline HeldQuad held_quad() {
  HeldQuad q;
  const std::array<std::array<float, 3>, 4> at{{{0, 1, 0}, {1, 1, 0}, {0, 0, 0}, {1, 0, 0}}};
  for (std::uint32_t i = 0; i < 4U; ++i) {
    q.particles.push_back(particle(at[i], i < 2U ? 0.0F : 0.1F));
    q.particles[i].bones = {i, 9, 0, 0, 0, 0, 0, 0};
    q.particles[i].weights = {0.75F, 0.25F, 0, 0, 0, 0, 0, 0};
    if (i >= 2U) {
      q.tethers[i].particles[0] = i - 2U;
      q.tethers[i].lengths[0] = 1.0F;
    }
  }
  q.constants = default_constants();
  q.constants.wind = {1.0F, 0.0F, -2.0F};
  q.bytes = cloth_payload(q.constants, q.particles, q.triangles, q.tethers);
  std::memcpy(&q.header, q.bytes.data(), sizeof(q.header));
  return q;
}

// Two bodies on bones 4 and 7, the second of length 0.
inline std::vector<bw::cloth::BodyRecord> two_bodies() {
  return {{4, {0, 0.1F, 0}, {0, 1, 0}, 0.1F, 0.3F, 0},
          {7, {0, 0, 0.2F}, {0.6F, 0, 0.8F}, 0.05F, 0, 0}};
}

} // namespace bw::testing::cloth

#endif

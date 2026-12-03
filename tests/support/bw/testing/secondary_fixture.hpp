#ifndef BW_TESTS_SUPPORT_BW_TESTING_SECONDARY_FIXTURE_HPP
#define BW_TESTS_SUPPORT_BW_TESTING_SECONDARY_FIXTURE_HPP

#include "bw/physics/secondary_asset.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// A secondary payload (bw/physics/secondary_asset.hpp) for tests: a root on
// control point 0 at the origin and `links` capsules hanging 0.1 m apart
// down -z, each jointed at its parent's origin with its twist axis down,
// its contact sphere at its origin, and one collider; the records may be
// edited before bytes() lays them out with the full disabled pair table.
// The links collide with the collider through their collider bits.
namespace bw::testing {

struct SecondaryFixture {
  physics::SecondaryPayloadHeader header{};
  std::vector<physics::SecondaryBodyRecord> bodies{};
  physics::SecondaryColliderRecord collider{0, 1, {}, {}, {1.0F, 0.0F, 0.0F}, 0.06F, 0.07F, 0.07F};
  std::string strings{"a"};
  // Pairs left off the end of the disabled table.
  std::uint32_t drop_pairs{};

  [[nodiscard]] std::vector<std::byte> bytes() const {
    physics::SecondaryPayloadHeader h = header;
    h.body_count = static_cast<std::uint32_t>(bodies.size());
    h.collider_count = 1U;
    std::vector<physics::SecondaryPairRecord> pairs;
    for (std::uint32_t a = 0; a <= h.body_count; ++a) {
      for (std::uint32_t b = a + 1U; b <= h.body_count; ++b) {
        if (b != h.body_count || bodies[a].kind != 1U || (bodies[a].collider_bits & 1U) == 0U) {
          pairs.push_back({a, b});
        }
      }
    }
    pairs.resize(pairs.size() - drop_pairs);
    h.disabled_pair_count = static_cast<std::uint32_t>(pairs.size());
    const auto align = [](std::size_t at) {
      return static_cast<std::uint32_t>((at + 15U) / 16U * 16U);
    };
    h.bodies_offset = align(sizeof h);
    h.colliders_offset = align(h.bodies_offset + (bodies.size() * sizeof(bodies[0])));
    h.disabled_pairs_offset = align(h.colliders_offset + sizeof collider);
    h.attachments_offset = h.strings_offset =
        align(h.disabled_pairs_offset + (pairs.size() * sizeof(pairs[0])));
    h.string_bytes = static_cast<std::uint32_t>(strings.size());
    std::vector<std::byte> out(align(h.strings_offset + strings.size()));
    std::memcpy(out.data() + h.strings_offset, strings.data(), strings.size());
    std::memcpy(out.data(), &h, sizeof h);
    std::memcpy(out.data() + h.bodies_offset, bodies.data(), bodies.size() * sizeof(bodies[0]));
    std::memcpy(out.data() + h.colliders_offset, &collider, sizeof collider);
    std::memcpy(out.data() + h.disabled_pairs_offset, pairs.data(),
                pairs.size() * sizeof(pairs[0]));
    return out;
  }
};

inline SecondaryFixture secondary_fixture(std::uint32_t links) {
  SecondaryFixture f;
  f.header.velocity_iterations = 10U;
  f.header.position_iterations = 2U;
  f.header.step_seconds = 1.0F / 60.0F;
  f.header.decay_rate = 8.63046217F;
  f.header.gravity = {0.0F, 0.0F, -9.8000004F};
  f.header.wind.idle_direction = {1.0F, 0.0F, 0.0F};
  f.header.wind.magnitude_octaves = f.header.wind.noise_octaves = 1U;
  f.bodies.push_back({0, 0, 0, 1, 0, physics::kNoSecondaryParent, 0, 1, 0});
  for (std::uint32_t k = 1; k <= links; ++k) {
    physics::SecondaryBodyRecord link{
        k, 1, 0, 1, 0, static_cast<std::int32_t>(k - 1U), physics::kNoControlPoint, 1, 1};
    link.bind.position = {0.0F, 0.0F, -0.1F * static_cast<float>(k)};
    link.capsule_axis = {0.0F, 0.0F, 1.0F};
    link.half_height = 0.03F;
    link.radius = 0.02F;
    link.mass = 0.1F;
    link.inertia = {1.0e-4F, 1.0e-4F, 1.0e-4F};
    link.frame_in_parent.rotation =
        link.frame_in_child.rotation = {0.0F, 0.70710678F, 0.0F, 0.70710678F};
    link.frame_in_child.position = {0.0F, 0.0F, 0.1F};
    link.swing_limits = {1.0471976F, 1.0471976F};
    link.rest_stiffness = {60.0F, 60.0F};
    link.segment_length = 0.1F;
    link.contact_radius = 0.00505F;
    f.bodies.push_back(link);
  }
  return f;
}

} // namespace bw::testing

#endif

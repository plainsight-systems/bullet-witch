#ifndef BW_PHYSICS_QUERY_HPP
#define BW_PHYSICS_QUERY_HPP

#include "bw/math/vector/vector3.hpp"
#include "bw/physics/channels.hpp"
#include "bw/physics/hit.hpp"

#include <cstdint>
#include <span>

// Responsibility: what a query is made of (docs/architecture/physics.md,
// Query; invariants 4, 5 and 7): the shape it sweeps or rests, the way it
// names what it wants, its options, and the mode it is asked in. The scene
// (bw/physics/scene.hpp) runs queries; this header is their vocabulary.
//
// Contract.
//   1. A query shape is a sphere of a radius, a box of half extents along
//      its own x, y and z, or a capsule of a radius and a half height
//      along its own z, the half height being half the capsule's whole
//      length, caps included. Every extent is above 0 and a capsule's
//      half height is at least its radius.
//   2. An ask names what the query wants in one of three ways: a channel
//      with the responses the query itself has (by_channel; every
//      response Block when none is given); a set of channels (by_set); or
//      a profile of the scene, whose channel and responses the query then
//      has (by_profile). What a body answers is
//      bw/physics/channels.hpp, contracts 3 and 4: an ask by channel or
//      by profile takes the lesser answer, an ask by set blocks on a body
//      whose channel is in the set.
//   3. Options: `complexity` says whether the query reads simple or
//      complex collision (bw/physics/description.hpp, contract 2); `mask`
//      is the query's mask (channels.hpp, contract 5); `ignored` names
//      bodies the query skips; `find_initial_overlaps` says whether a
//      sweep reports a shape it starts overlapping (hit.hpp, contract 5);
//      `return_face` and `return_surface` ask for a hit's face and
//      surface (hit.hpp, contract 7).
//   4. A mode is Test, Single or Multi: is there a blocking hit; the
//      first blocking hit; every hit (scene.hpp, contract 5).
//
// Core guidelines read: Enum.3, F.21, I.1 (a query is its arguments).
// Performance guidelines read: COPY.4 (an ask and its options are small
// plain values).
namespace bw::physics {

struct ProfileId {
  std::uint32_t value{0xFFFFFFFFU};
  [[nodiscard]] friend constexpr bool operator==(ProfileId, ProfileId) noexcept = default;
};
inline constexpr ProfileId kNoProfile{};

// There is no line shape and no shape near zero turned into a line: a
// caller that wants a line asks a trace, and a shape's extents are above
// 0. The capsule stands along z, the engine's up (bw/math/frame/basis.hpp).
enum class ShapeKind : std::uint8_t { Sphere, Box, Capsule };

struct QueryShape {
  ShapeKind kind{ShapeKind::Sphere};
  // Sphere and capsule.
  float radius{};
  // Capsule.
  float half_height{};
  // Box.
  math::Vector3f half_extents{math::zero_init};
};

[[nodiscard]] inline QueryShape sphere_shape(float radius) noexcept {
  QueryShape shape{};
  shape.kind = ShapeKind::Sphere;
  shape.radius = radius;
  return shape;
}
[[nodiscard]] inline QueryShape box_shape(const math::Vector3f& half_extents) noexcept {
  QueryShape shape{};
  shape.kind = ShapeKind::Box;
  shape.half_extents = half_extents;
  return shape;
}
// A capsule's two measures (contract 1).
struct CapsuleSize {
  float radius{};
  float half_height{};
};
[[nodiscard]] inline QueryShape capsule_shape(CapsuleSize size) noexcept {
  QueryShape shape{};
  shape.kind = ShapeKind::Capsule;
  shape.radius = size.radius;
  shape.half_height = size.half_height;
  return shape;
}

// A query asks by channel with responses, by a set of channels, or by
// profile. A profile is named by the id the scene gave it, so a name is not
// resolved on every query: an unknown name is found when it is looked up
// (scene.hpp, find_profile), not answered.
enum class AskKind : std::uint8_t { Channel, Set, Profile };

struct Ask {
  AskKind kind{AskKind::Channel};
  // Channel.
  Channel channel{};
  Responses responses{};
  // Set.
  ChannelSet set{};
  // Profile.
  ProfileId profile{};
};

[[nodiscard]] constexpr Ask by_channel(Channel channel,
                                       const Responses& responses = Responses{}) noexcept {
  Ask ask{};
  ask.kind = AskKind::Channel;
  ask.channel = channel;
  ask.responses = responses;
  return ask;
}
[[nodiscard]] constexpr Ask by_set(ChannelSet set) noexcept {
  Ask ask{};
  ask.kind = AskKind::Set;
  ask.set = set;
  return ask;
}
[[nodiscard]] constexpr Ask by_profile(ProfileId profile) noexcept {
  Ask ask{};
  ask.kind = AskKind::Profile;
  ask.profile = profile;
  return ask;
}

enum class Complexity : std::uint8_t { Simple, Complex };

// A body is the unit a query ignores.
struct QueryOptions {
  Complexity complexity{Complexity::Simple};
  Mask mask{};
  // Viewed for the call.
  std::span<const BodyId> ignored{};
  bool find_initial_overlaps{true};
  bool return_face{};
  bool return_surface{};
};

// The Test, Single and Multi forms of each query. Every form answers in
// the call.
enum class QueryMode : std::uint8_t { Test, Single, Multi };

} // namespace bw::physics
#endif

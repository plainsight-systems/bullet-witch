#ifndef BW_PHYSICS_CHANNELS_HPP
#define BW_PHYSICS_CHANNELS_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

// Responsibility: the classes bodies and queries belong to and what one
// answers the other (docs/architecture/physics.md, Channel, Response,
// Profile; invariants 1, 5 and 6). Every function here is a pure function
// of its arguments; the scene (bw/physics/scene.hpp) applies them to each
// body a query meets.
//
// Contract.
//   1. A channel is an index below kMaxChannels. The engine names four;
//      a game names its own from kFirstGameChannel up.
//   2. A response is Ignore, Overlap or Block, ordered Ignore < Overlap <
//      Block. A new Responses answers Block to every channel.
//   3. answer_by_channel(query channel, the query's responses, body
//      channel, the body's responses) is the lesser of two answers: what
//      the body answers to the query's channel, and what the query
//      answers to the body's channel.
//   4. answer_by_set(set, body channel) is Block when the body's channel
//      is in the set and Ignore otherwise.
//   5. masks_exclude(query mask, body mask) is true when the two share a
//      bit; a query skips such a body whatever the answers are.
//   6. An enabled mode says whether a body answers queries: None answers
//      nothing, Queries answers queries.
//
// Core guidelines read: Enum.3, Con.5 (the answers are constexpr), I.1.
// Performance guidelines read: CACHE.2 (a response per channel is one byte,
// a set of channels one word).
namespace bw::physics {

// The game's classes are four engine channels and its own name-prefix
// classes, under 32 in all.
inline constexpr std::size_t kMaxChannels = 32;

struct Channel {
  std::uint8_t index{};
  [[nodiscard]] friend constexpr bool operator==(Channel, Channel) noexcept = default;
};

// The engine's channels (physics.md, Channel: static world, moving world,
// character, camera). There are no others: a class the game needs is one
// of its own channels.
inline constexpr Channel kChannelWorldStatic{0};
inline constexpr Channel kChannelWorldDynamic{1};
inline constexpr Channel kChannelCharacter{2};
inline constexpr Channel kChannelCamera{3};
inline constexpr std::uint8_t kFirstGameChannel = 4;

enum class Response : std::uint8_t { Ignore = 0, Overlap = 1, Block = 2 };

// A response to every channel; every channel Block by default.
struct Responses {
  std::array<Response, kMaxChannels> to{};

  constexpr Responses() noexcept {
    for (Response& entry : to) {
      entry = Response::Block;
    }
  }

  // Precondition: channel.index < kMaxChannels.
  [[nodiscard]] constexpr Response get(Channel channel) const noexcept { return to[channel.index]; }
  // Precondition: channel.index < kMaxChannels.
  constexpr Responses& set(Channel channel, Response response) noexcept {
    to[channel.index] = response;
    return *this;
  }
  constexpr Responses& set_all(Response response) noexcept {
    for (Response& entry : to) {
      entry = response;
    }
    return *this;
  }
};

// A set of channels, one bit a channel. A caller names its channels.
struct ChannelSet {
  std::uint32_t bits{};
  // Precondition: channel.index < kMaxChannels.
  constexpr ChannelSet& add(Channel channel) noexcept {
    bits |= std::uint32_t{1} << channel.index;
    return *this;
  }
  // Precondition: channel.index < kMaxChannels.
  [[nodiscard]] constexpr bool contains(Channel channel) const noexcept {
    return (bits & (std::uint32_t{1} << channel.index)) != 0U;
  }
};

// Bits a body and a query hold; a shared bit means the query skips the
// body (contract 5). A mask is a word, because the game's collision items
// carry their skip bits in a 32-bit word.
using Mask = std::uint32_t;

// physics.md's Simulation, Both and Probe are not modes yet: nothing
// simulates until the step exists.
enum class Enabled : std::uint8_t { None = 0, Queries = 1 };

// A named set of a channel, an enabled mode and responses (physics.md,
// Profile). The name is viewed. A profile holds its responses outright.
struct Profile {
  std::string_view name{};
  Enabled enabled{Enabled::Queries};
  Channel channel{kChannelWorldStatic};
  Responses responses{};
};

[[nodiscard]] constexpr Response lesser(Response a, Response b) noexcept {
  return static_cast<std::uint8_t>(a) < static_cast<std::uint8_t>(b) ? a : b;
}

// Contract 3. Precondition: both channels are below kMaxChannels.
[[nodiscard]] constexpr Response answer_by_channel(Channel query_channel,
                                                   const Responses& query_responses,
                                                   Channel body_channel,
                                                   const Responses& body_responses) noexcept {
  return lesser(body_responses.get(query_channel), query_responses.get(body_channel));
}

// Contract 4. Precondition: body_channel is below kMaxChannels. A block
// stays a block for every way of asking, a query for every hit included
// (physics.md 6 and 9 state the block and the cut).
[[nodiscard]] constexpr Response answer_by_set(ChannelSet set, Channel body_channel) noexcept {
  return set.contains(body_channel) ? Response::Block : Response::Ignore;
}

// Contract 5.
[[nodiscard]] constexpr bool masks_exclude(Mask query_mask, Mask body_mask) noexcept {
  return (query_mask & body_mask) != 0U;
}

} // namespace bw::physics
#endif

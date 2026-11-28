// The order hits are returned in (bw/physics/hit.hpp, contract 10).
#include "bw/physics/hit.hpp"

#include <algorithm>
#include <cstddef>
#include <span>

namespace bw::physics {

// Hits sorted by time, an overlap before a block at the same time; the hits
// past the closest block dropped. A blocking overlap at the start is kept,
// and the query goes on to a blocking hit that does not overlap.
std::size_t order_hits(std::span<Hit> hits) noexcept {
  // std::sort allocates nothing; hits equal in both keys keep no promised
  // order (contract 10).
  std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
    if (a.fraction != b.fraction) {
      return a.fraction < b.fraction;
    }
    return !a.blocking && b.blocking;
  });
  for (std::size_t index = 0; index < hits.size(); ++index) {
    if (hits[index].blocking && !hits[index].start_penetrating) {
      return index + 1;
    }
  }
  return hits.size();
}

} // namespace bw::physics

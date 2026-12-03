#ifndef BW_PHYSICS_WIND_HPP
#define BW_PHYSICS_WIND_HPP

#include "bw/math/vector/vector3.hpp"

#include <cstdint>
#include <utility>
#include <vector>

// Responsibility: the scene's wind sources and the wind they make at a
// point (docs/architecture/physics.md, "Wind"). A source is directional or
// a point; the game sets and animates its properties, and whatever the
// wind moves (the secondary rigs) asks for the wind at a position. It
// holds values only: nothing here steps, draws or reads a clock.
//
// Contract.
//   1. WindSources(capacity) holds up to `capacity` sources. add(source,
//      id) writes a new source's id, false when the capacity is used;
//      set(id, source) replaces its properties and remove(id) takes it
//      out, each false for an id it did not give or has removed. An id is
//      not given again. Precondition: a source's values are finite, a
//      directional source's direction unit and a point source's radius
//      above 0.
//   2. A source's sample at a position, with its weight: directional: its
//      direction, speed and gust amounts, weight its strength; point: only
//      within its radius r of its position p, at distance d from it, the
//      direction (position - p) / d (zero at d = 0), the speed and gust
//      amounts each times the falloff max(1 - (d / r)^2, 0), weight
//      (r - d) / r times its strength; beyond r, no sample.
//   3. parameters(position) blends the samples of every source that gives
//      one: speed, gust amounts and direction each the sum of the sample's
//      times its weight; over a total weight above 0 each is divided by it
//      and the direction made unit (left as it is when its length is not
//      above 1e-4); with no sample at all, direction +x and speed and gust
//      amounts 0. Sources are summed in the order added, so the same
//      sources give the same bits. A source's strength alone does not
//      scale the wind: with one source the speed is its own.
//
// Core guidelines read: I.1 (the position and every property are
// arguments), C.41, Con.2.
// Performance guidelines read: MEM.9 (the table is sized at creation; a
// query allocates nothing).
namespace bw::physics {

enum class WindSourceKind : std::uint8_t { Directional, Point };

// A source's properties (contract 1): strength is its weight in the blend,
// speed the wind's magnitude, the gust amounts the least and greatest
// deviation it states; position and radius are a point source's, direction
// a directional source's.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Classes/Components/WindDirectionalSourceComponent.h:7-61
// Omitted: the component's render proxy, its activation and render-state calls and its
// GetDirectionalWindParameters; the game asks for the wind at a position only, on its
// own thread, so the values are held here directly.
struct WindSource {
  WindSourceKind kind{WindSourceKind::Directional};
  math::Vector3f position{math::zero_init};
  math::Vector3f direction{1.0F, 0.0F, 0.0F};
  float strength{};
  float speed{};
  float min_gust{};
  float max_gust{};
  float radius{};
};

struct WindSourceId {
  std::uint32_t value{0xFFFFFFFFU};
};

// Contract 3: the wind at a position.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Public/SceneProxies/WindSourceSceneProxy.h:10-29
struct WindParameters {
  math::Vector3f direction{1.0F, 0.0F, 0.0F};
  float speed{};
  float min_gust{};
  float max_gust{};
};

class WindSources {
public:
  explicit WindSources(std::uint32_t capacity);

  [[nodiscard]] bool add(const WindSource& source, WindSourceId& id);
  [[nodiscard]] bool set(WindSourceId id, const WindSource& source) noexcept;
  [[nodiscard]] bool remove(WindSourceId id) noexcept;

  [[nodiscard]] WindParameters parameters(const math::Vector3f& position) const noexcept;

private:
  std::uint32_t capacity_{};
  std::uint32_t next_id_{};
  // In the order added.
  std::vector<std::pair<std::uint32_t, WindSource>> sources_{};
};

} // namespace bw::physics

#endif

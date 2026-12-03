// The scene's wind sources (bw/physics/wind.hpp).
#include "bw/physics/wind.hpp"

#include "bw/math/vector/vector3.hpp"

#include <algorithm>
#include <cstdint>

namespace bw::physics {
namespace {

struct Sample {
  WindParameters wind{};
  float weight{};
};

// Contract 2: no value beyond a point source's radius.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/WindDirectionalSource.cpp:90-120
bool sample_of(const WindSource& source, const math::Vector3f& position, Sample& out) noexcept {
  if (source.kind == WindSourceKind::Directional) {
    out = {{source.direction, source.speed, source.min_gust, source.max_gust}, source.strength};
    return true;
  }
  const math::Vector3f offset = position - source.position;
  const float distance = offset.length();
  if (!(distance <= source.radius)) {
    return false;
  }
  const math::Vector3f scaled = offset / source.radius;
  const float falloff = std::max(1.0F - scaled.length_squared(), 0.0F);
  // At the source's own position the direction has no value; the sample
  // keeps its speed and weight with a zero direction.
  const math::Vector3f direction =
      distance > 0.0F ? offset / distance : math::Vector3f{math::zero_init};
  out = {{direction, source.speed * falloff, source.min_gust * falloff, source.max_gust * falloff},
         (source.radius - distance) / source.radius * source.strength};
  return true;
}

} // namespace

WindSources::WindSources(std::uint32_t capacity) : capacity_(capacity) {
  sources_.reserve(capacity);
}

bool WindSources::add(const WindSource& source, WindSourceId& id) {
  if (sources_.size() >= capacity_) {
    return false;
  }
  id = WindSourceId{next_id_++};
  sources_.emplace_back(id.value, source);
  return true;
}

bool WindSources::set(WindSourceId id, const WindSource& source) noexcept {
  const auto found = std::find_if(sources_.begin(), sources_.end(),
                                  [id](const auto& entry) { return entry.first == id.value; });
  if (found == sources_.end()) {
    return false;
  }
  found->second = source;
  return true;
}

bool WindSources::remove(WindSourceId id) noexcept {
  const auto found = std::find_if(sources_.begin(), sources_.end(),
                                  [id](const auto& entry) { return entry.first == id.value; });
  if (found == sources_.end()) {
    return false;
  }
  sources_.erase(found);
  return true;
}

// Contract 3.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Renderer/Private/RendererScene.cpp:3875-3908
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/Engine/Private/WindDirectionalSource.cpp:65-88 (the weighted sum and its
// normalisation)
WindParameters WindSources::parameters(const math::Vector3f& position) const noexcept {
  WindParameters sum{math::Vector3f{math::zero_init}, 0.0F, 0.0F, 0.0F};
  float total = 0.0F;
  std::uint32_t active = 0;
  for (const auto& entry : sources_) {
    Sample s{};
    if (!sample_of(entry.second, position, s)) {
      continue;
    }
    sum.speed += s.wind.speed * s.weight;
    sum.min_gust += s.wind.min_gust * s.weight;
    sum.max_gust += s.wind.max_gust * s.weight;
    sum.direction = sum.direction + (s.wind.direction * s.weight);
    total += s.weight;
    ++active;
  }
  if (total > 0.0F) {
    sum.speed /= total;
    sum.min_gust /= total;
    sum.max_gust /= total;
    sum.direction = sum.direction / total;
    static_cast<void>(sum.direction.normalize());
  }
  if (active == 0U) {
    sum.direction = math::Vector3f{1.0F, 0.0F, 0.0F};
  }
  return sum;
}

} // namespace bw::physics

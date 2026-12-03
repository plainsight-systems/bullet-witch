// The game's wind (bw/game/wind/wind_driver.hpp).
#include "bw/game/wind/wind_driver.hpp"

#include "bw/math/vector/vector3.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>

namespace bw::game::wind {
namespace {

// Contract 3's octave noise.
// Source: research/animation/reads/original-exe-chains.md, 2026, section 4.2 step 3 (the
// magnitude octaves)
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
float noise(double time, float frequency, std::uint32_t octaves, float frequency_multiplier,
            float weight_multiplier) {
  double phase = time * frequency;
  double amplitude = 1.0;
  double weighted = 0.0;
  double total = 0.0;
  for (std::uint32_t i = 0; i < octaves; ++i) {
    phase *= frequency_multiplier;
    amplitude *= weight_multiplier;
    total += amplitude;
    weighted += std::sin(phase) * amplitude;
  }
  return total > 0.0 ? static_cast<float>(weighted / total) : 0.0F;
}

math::Vector3f idle_direction(const physics::SecondaryWindRecord& values) {
  return math::Vector3f{values.idle_direction[0], values.idle_direction[1],
                        values.idle_direction[2]};
}

} // namespace

std::optional<WindDriver> WindDriver::create(const physics::SecondaryWindRecord& values,
                                             physics::WindSources& sources) {
  WindDriver made;
  made.values_ = values;
  physics::WindSource source{};
  source.direction = idle_direction(values);
  if (!sources.add(source, made.id_)) {
    return std::nullopt;
  }
  return made;
}

void WindDriver::start_gust(const math::Vector3f& direction, float strength) noexcept {
  const float duration = values_.gust_duration_seconds;
  if (!(strength > 0.0F) || !(duration > 0.0F) || direction.length_squared() <= 0.0F) {
    return;
  }
  gust_direction_ = direction.safe_normal();
  gust_strength_ = strength;
  gust_left_ = duration;
}

// Contract 4: only the time left goes; the gust's strength and direction
// stay, so the next drive's state still names the duration of the gust
// that started (contract 3) with none of it left.
void WindDriver::cancel_gust() noexcept { gust_left_ = 0.0F; }

// Contract 5: the source is written first, so a source no longer in
// `sources` leaves the driver as it was.
bool WindDriver::reset(physics::WindSources& sources) {
  physics::WindSource source{};
  source.direction = idle_direction(values_);
  if (!sources.set(id_, source)) {
    return false;
  }
  time_ = 0.0;
  gust_direction_ = math::Vector3f{math::zero_init};
  gust_strength_ = 0.0F;
  gust_left_ = 0.0F;
  return true;
}

// Contract 3: the original's idle wind, gust ramp and magnitude noise,
// animating the source's strength, speed and direction.
// Source: research/animation/reads/original-exe-chains.md, 2026, section 4.2 steps 3-4 (the
// gust ramp and the noise; its squared magnitude mapping and per-link exposure are not
// kept: the wind's force is the scene's, bw/animation/secondary_motion.hpp, contract 3)
WindDriverStep WindDriver::drive(physics::WindSources& sources, float seconds) {
  const float duration = gust_strength_ > 0.0F ? values_.gust_duration_seconds : 0.0F;
  float level = values_.idle_strength;
  math::Vector3f direction = idle_direction(values_);
  if (gust_left_ > 0.0F) {
    level = values_.gust_strength_scale * gust_strength_ *
            ((values_.gust_ramp_slope * gust_left_ / duration) + values_.gust_ramp_offset);
    direction = gust_direction_;
  }
  const float n = noise(time_, values_.magnitude_frequency, values_.magnitude_octaves,
                        values_.octave_frequency_multiplier, values_.octave_weight_multiplier);
  physics::WindSource source{};
  source.direction = direction;
  source.strength = 0.5F * (n + 1.0F) * level;
  source.speed = source.strength;
  WindDriverStep step{true, time_, gust_left_, duration, gust_strength_, gust_direction_, source};
  if (!sources.set(id_, source)) {
    step.ok = false;
    return step;
  }
  time_ += seconds;
  gust_left_ = std::max(0.0F, gust_left_ - seconds);
  return step;
}

} // namespace bw::game::wind

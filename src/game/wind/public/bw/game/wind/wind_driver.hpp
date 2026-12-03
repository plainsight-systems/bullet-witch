#ifndef BW_GAME_WIND_WIND_DRIVER_HPP
#define BW_GAME_WIND_WIND_DRIVER_HPP

#include "bw/math/vector/vector3.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"

#include <optional>

// Responsibility: the game's wind (docs/architecture/physics.md, "Wind"):
// one directional wind source in the scene's sources whose strength,
// speed and direction the game animates over time, the idle wind with its
// noise and the gusts a script starts, as a level script animates a wind
// source's properties. Its values are the original's, carried by the
// secondary asset's wind record (bw/physics/secondary_asset.hpp).
//
// Contract.
//   1. create(values, sources) adds the driver's directional source to
//      `sources` (strength, speed and gust amounts 0, the idle direction)
//      and gives the driver at time 0 with no gust; no value when
//      `sources` is full.
//   2. start_gust(direction, strength) starts a gust of strength S along
//      `direction` made unit, for the values' gust duration, replacing one
//      that lasts; nothing when S or the duration is not above 0 or the
//      direction is zero.
//   3. drive(sources, seconds) writes the source for a step of `seconds`
//      from the state at the driver's time, then advances it. The level s
//      is the idle strength and the direction the idle direction or, while
//      a gust lasts, s = gust_strength_scale * S * (gust_ramp_slope * left
//      / duration + gust_ramp_offset) and the gust's direction; the
//      source's strength and speed are both A s, A = 0.5 (n + 1), n the
//      noise at the driver's time over the values' magnitude octaves
//      (sum_i m^i sin(t w r^i) / sum_i m^i, i from 1 to k, w the base
//      frequency, r and m the octave multipliers). Then the time advances
//      by `seconds` and the gust's time left falls by it, not below 0. It
//      returns what it wrote and the state it read (the time and the gust
//      before the advance, its duration 0 until a gust has started); `ok`
//      is false, and nothing is written, when
//      the source is no longer in `sources`. Precondition: seconds above 0.
//   4. cancel_gust() ends a gust that lasts: the next drive writes the idle
//      wind of 3 (the idle strength and direction, under the noise at the
//      driver's time), and the state it returns has no gust left. Nothing
//      when no gust lasts. The time is not changed.
//   5. reset(sources) puts the driver back as create left it: time 0, no
//      gust, so the noise starts again from its phase at time 0, and its
//      source in `sources` written as create wrote it (strength, speed and
//      gust amounts 0, the idle direction). It returns false, and changes
//      nothing, when the source is no longer in `sources`.
//   The speed is what moves the bodies: a source's strength is its weight
//   in the blend of several (bw/physics/wind.hpp, contract 3).
//
// Core guidelines read: I.1 (the step is an argument; no clock is read),
// C.41, F.20.
namespace bw::game::wind {

// Contract 3.
struct WindDriverStep {
  bool ok{};
  double time{};
  float gust_left{};
  float gust_duration{};
  float gust_strength{};
  math::Vector3f gust_direction{math::zero_init};
  physics::WindSource source{};
};

class WindDriver {
public:
  [[nodiscard]] static std::optional<WindDriver> create(const physics::SecondaryWindRecord& values,
                                                        physics::WindSources& sources);

  void start_gust(const math::Vector3f& direction, float strength) noexcept;
  // Contract 4.
  void cancel_gust() noexcept;
  // Contract 5.
  [[nodiscard]] bool reset(physics::WindSources& sources);
  [[nodiscard]] WindDriverStep drive(physics::WindSources& sources, float seconds);

private:
  WindDriver() = default;
  double time_{};
  physics::SecondaryWindRecord values_{};
  physics::WindSourceId id_{};
  math::Vector3f gust_direction_{math::zero_init};
  // A gust's strength, 0 until one starts, and its time left; it lasts the
  // values' gust duration.
  float gust_strength_{};
  float gust_left_{};
};

} // namespace bw::game::wind

#endif

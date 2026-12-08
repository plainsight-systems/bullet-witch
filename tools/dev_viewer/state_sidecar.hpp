#ifndef BW_TOOLS_DEV_VIEWER_STATE_SIDECAR_HPP
#define BW_TOOLS_DEV_VIEWER_STATE_SIDECAR_HPP

#include "bw/development/preview/camera.hpp"
#include "bw/development/preview/scene.hpp"
#include "bw/game/characters/alicia/locomotion.hpp"
#include "bw/game/wind/wind_driver.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

// A dump's state sidecar (bw/dev_viewer/script.hpp, contract 4b), private
// to the executable: the facts of the frame the dump was drawn from, as
// one JSON object, written beside the dump with the extension `.json`.
namespace bw::dev_viewer {

// What the composition knew of the frame; every reference outlives the
// call.
struct SidecarFacts {
  const development::preview::PreviewSnapshot* snapshot{};
  // The processed move action and whether a script's drive gave it; the
  // steering yaw in degrees and whether it is fixed (else the camera's).
  std::array<float, 2> move{};
  bool drive{};
  float steering_yaw{};
  bool steering_fixed{};
  // The game's locomotion: whether it steers and animates the character,
  // its state, and the base layer's phase as the player reports it.
  bool locomotion{};
  game::alicia::LocomotionState animation{};
  float phase{};
  const development::preview::PreviewCameraView* camera{};
  // The registry's variables as JSON object members (switches.hpp).
  std::string switches{};
  // The rig: whether it is attached, and its motion's time; the wind's
  // last drive.
  bool rig_attached{};
  double rig_time{};
  const game::wind::WindDriverStep* wind{};
  // The last frame that ran a simulation tick, this one or an earlier
  // one: its tick count since the reset, its step, and whether it reset
  // the rig; 0, 0 and false before the first.
  std::uint64_t last_simulation_tick{};
  double last_simulation_delta{};
  bool last_rig_reset{};
};

// The sidecar's text.
[[nodiscard]] std::string sidecar_json(const SidecarFacts& facts);

// The sidecar's path for `dump`: its extension replaced by `.json`.
[[nodiscard]] std::filesystem::path sidecar_path(const std::filesystem::path& dump);

} // namespace bw::dev_viewer

#endif

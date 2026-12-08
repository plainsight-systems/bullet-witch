#ifndef BW_HOSTS_MACOS_REPLAY_TRACE_HPP
#define BW_HOSTS_MACOS_REPLAY_TRACE_HPP

#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/math/matrix/matrix4.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/world/secondary_rig.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>

// The secondary rig's dense replay trace of game_host and character_viewer,
// development trace only (BW_CAPTURE_TRACE; --replay FILE), in the library
// both link with the surface probes. It writes JSON lines, one a call:
//   - begin, at the rig's attach: the asset, the bone names in skeleton
//     order, the bodies (index, name, node, kind, parent, contact centre),
//     each main joint's own mass properties (bw/physics/secondary_asset.hpp,
//     contract 10), the projection's settings, the pose the rig's rest
//     geometry is made from (the skeleton's bind pose; the rig's dynamic
//     bodies rest at their bind relations) and the evaluated pose it was
//     attached at, with the placement of that attach;
//   - step, once a consumed step (a drive with a step above 0), written
//     after the rig's finish: the tick (the begin's tick plus the steps
//     since), the step in seconds and the bridge's clock before it, as
//     shortest round-trip doubles; whether it is the first since a begin
//     or a reset; the game's wind as the drive read it (whether there is
//     one, its gust before the step and the source's speed and direction
//     it wrote); the object and
//     model matrices and the floor's base height (the character's height)
//     of the drive; the clean bones (the evaluated pose before the rig
//     wrote its bones); after the step and the publication, the engine
//     bones, each dynamic body's contact point in the world with its
//     source node, and per body its place, velocities, last projection,
//     pushes, the forces they make (mass times the space push before and
//     after its clamp, and the external push) and stated place; the
//     bridge's drive record (bw/animation/secondary_motion.hpp, contract
//     6: first-drive state, the component's previous and current
//     transforms, the space, its places and basis, v and a, the push before
//     and after the clamp, the asset's external force, each root's control
//     point frame and head place, before and now); the scene's carry record
//     (bw/physics/scene.hpp, contract 11: its space places, whether it
//     carried, each body's and collider's place and velocities before and
//     after); the morph tracks by name;
//   - reset, at a reset: its tick;
//   - clean, with no rig (a run without the simulation): the tick, the
//     placement and the clean bones, so that a run's surfaces can be paired
//     with another run's pose.
// Matrices are written as the frame trace writes them: four rows of the
// row-vector matrix (the model transform's three rows as columns). It
// measures and writes; it changes nothing it is given.
namespace bw::hosts {

// The game's wind of a step, as the host's wind driver gave it
// (bw/game/wind/wind_driver.hpp, contract 3): whether the run has wind, the
// rig's clock before the step, the gust's time left before it, its
// duration, strength and direction, and the source's speed and direction.
struct ReplayWind {
  bool enabled{};
  double time{};
  float gust_left{};
  float gust_duration{};
  float gust_strength{};
  math::Vector3f gust_direction{math::zero_init};
  float speed{};
  math::Vector3f direction{math::zero_init};
};

class ReplayTrace {
public:
  // An empty string, or what failed.
  [[nodiscard]] std::string open(const std::filesystem::path& path, std::string_view asset);
  [[nodiscard]] bool is_open() const noexcept { return file_.is_open(); }

  // Placement: the character's object matrix and the model matrix under it
  // (the drawn mesh's transform is model times object).
  void begin(std::uint64_t tick, const world::SecondaryRig& rig,
             const animation::Skeleton& skeleton, std::span<const float> attached,
             const math::Matrix4f& object, const math::Matrix4f& model);
  // Before the rig's drive of a consumed step: what the step reads.
  void before(std::span<const float> clean, float seconds, const math::Matrix4f& object,
              const math::Matrix4f& model, float floor_base, const ReplayWind& wind);
  // After the rig's finish of that step: what it wrote; the step's line.
  void after(const world::SecondaryRig& rig, const animation::Publication& published);
  void reset(std::uint64_t tick);
  void clean(std::uint64_t tick, std::span<const float> clean, const math::Matrix4f& object,
             const math::Matrix4f& model);
  // An empty string, or what failed.
  [[nodiscard]] std::string close();

private:
  std::ofstream file_{};
  std::string asset_{};
  std::uint64_t tick_{};
  bool first_{};
  std::string pending_{};
};

} // namespace bw::hosts

#endif

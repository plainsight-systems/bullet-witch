#ifndef BW_WORLD_SECONDARY_RIG_HPP
#define BW_WORLD_SECONDARY_RIG_HPP

#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/secondary_motion.hpp"
#include "bw/animation/skeleton_asset.hpp"
#include "bw/content/loader.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"

#include <optional>
#include <span>
#include <string>
#include <vector>

// Responsibility: one character instance's secondary rig as the world
// composes it (docs/architecture/physics.md, "Secondary motion";
// animation.md, "Secondary motion"): it joins the character's player and
// its secondary bridge (bw/animation/secondary_motion.hpp) to the world's
// physics scene (bw/physics/scene.hpp, contract 10). The renderer owns
// none of it: it draws the palette the player publishes.
//
// Contract.
//   1. load(loader, skeleton_asset, skeleton, out): a skeleton naming no
//      secondary rig (bw/animation/skeleton_asset.hpp, rule 8) leaves `out`
//      absent and succeeds. Otherwise the rig's asset is loaded as kind
//      Secondary, decoded and bound to the skeleton by the bridge; a failure
//      names the step in its text and leaves `out` absent.
//   2. attach(physics, player, world), after an evaluate, makes the rig at
//      rest at the evaluated pose (a spawn) and reads it back (4); reset
//      does the same for a rig already made (a teleport, a costume
//      replacement on the same rig); remove takes it out of the scene.
//      An attach is a spawn: the bridge's time starts again at 0
//      (bw/animation/secondary_motion.hpp, contract 3). Attach and reset
//      leave this rig out of the scene's steps (bw/physics/scene.hpp,
//      contract 12) until its next drive, so the caller steps the scene
//      for everything else in that tick and the rig is not moved. This
//      hold-out is the rig's own state, apart from simulation_enabled (6):
//      a set_options before that drive keeps the rig out, and only the
//      drive takes it back into the scene's steps.
//      Precondition of the callers: a rig is not driven in the tick it is
//      attached or reset in; its next drive (3) is in the following tick.
//   3. drive(physics, player, step, world, wind), after the evaluate of a
//      tick with a step above 0, samples `wind` (bw/physics/wind.hpp,
//      contract 3) at each body's position, its place as last read, and
//      gives the scene the bridge's drive with those samples; the world
//      then steps its physics scene once.
//   4. finish(physics, player, world), after that step, reads the rig and
//      writes the bridge's output bones into the player's palette
//      (bw/animation/player.hpp, contract 10), the one the renderer draws.
//   Each call on an absent rig, or on one not attached, does nothing and
//   succeeds. A failure is the physics scene's error, named in the text.
//   `world` is the character's transform, three rows of four.
//   5. Development trace only (BW_CAPTURE_TRACE; a build without it has
//      none of this): after a drive, carry_trace() is the scene's record of
//      that drive's carry (bw/physics/scene.hpp, contract 11); the bridge's
//      drive_trace() is motion().drive_trace().
//   6. Runtime options. set_options(physics, player, world, options)
//      takes this rig's options at once, at the caller's frame boundary,
//      whether or not a tick follows (a paused frame included); a rig
//      starts with RigOptions{}. They are ordinary values of this rig,
//      never looked up by name:
//      a. component_acceleration_enabled is the bridge's option
//         (bw/animation/secondary_motion.hpp, contract 7);
//      b. gravity_scale multiplies the asset's gravity for this rig's
//         bodies (bw/physics/scene.hpp, contract 12); the cooked asset and
//         the scene's gravity are unchanged;
//      c. simulation_enabled turned false: the rig stays in the scene,
//         made and sized as it is, and is neither driven nor stepped
//         (scene.hpp, contract 12) until it is turned true; at once, the
//         player's palette is given back the last evaluate's transforms of
//         the rig's output bones (player.hpp, contract 10), so the palette
//         drawn is the animation alone, and while it stays false drive and
//         finish write no output bones. Turned true again: the rig is reset
//         at the last evaluated pose (as 2's reset), at rest, the palette
//         unchanged, and the next admitted tick does not drive it (2's
//         precondition: its finish reads it at rest); the tick after drives
//         it as 3. It is held out of the scene's steps as in 2 until that
//         drive. No time, pose or velocity from before it was turned off
//         is carried into the simulation.
//      On an absent or unattached rig the options are kept for its attach.
//      A failure is the physics scene's error, named in the text, as in 4.
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:64,
// 524-526 (with simulation disabled the node returns before simulating and writes no output:
// the pose is the animation's), 69-73 and 733 (component acceleration), 104-105 and 809
// (gravity scale).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Private/AnimationEditorPreviewScene.cpp:1213-1222 (the preview's
// gravity scale is a multiplier of the gravity, not a change of the asset).
// Departure: the source adds each update's delta time to its accumulated time (1666) and
// takes and clears it only in an enabled evaluation (524-530), so the time spent disabled is
// simulated when it is enabled again unless its time-based reset (68, 72) intervenes; here
// turning it back on resets at the current pose and replays no time (6c). The source reads
// its switches inside each evaluation; here the owner takes them at its frame boundary, so a
// change made while paused shows at once. Persona's gravity scale multiplies by 4
// internally (1216); this rig's scale is the node's plain multiplier, default 1.
//
// Core guidelines read: I.1, C.41, E.27.
namespace bw::world {

// Contract 6.
struct RigOptions {
  bool simulation_enabled{true};
  // Finite and not below 0.
  float gravity_scale{1.0F};
  bool component_acceleration_enabled{true};
};

struct SecondaryRigFailure {
  std::string text{};
  [[nodiscard]] bool ok() const noexcept { return text.empty(); }
};

class SecondaryRig {
public:
  [[nodiscard]] static SecondaryRigFailure load(const content::Loader& loader,
                                                const animation::SkeletonAssetView& skeleton_asset,
                                                const animation::Skeleton& skeleton,
                                                SecondaryRig& out);
  [[nodiscard]] bool present() const noexcept { return asset_.has_value(); }
  [[nodiscard]] bool attached() const noexcept { return rig_.has_value(); }

  using Rows = std::span<const float, animation::kTransformFloats>;
  [[nodiscard]] SecondaryRigFailure attach(physics::Scene& physics, animation::Player& player,
                                           Rows world);
  [[nodiscard]] SecondaryRigFailure reset(physics::Scene& physics, animation::Player& player,
                                          Rows world);
  [[nodiscard]] SecondaryRigFailure drive(physics::Scene& physics, const animation::Player& player,
                                          float step, Rows world, const physics::WindSources& wind);
  // Contract 6.
  [[nodiscard]] SecondaryRigFailure set_options(physics::Scene& physics, animation::Player& player,
                                                Rows world, const RigOptions& options);
  [[nodiscard]] SecondaryRigFailure finish(const physics::Scene& physics, animation::Player& player,
                                           Rows world);
  [[nodiscard]] SecondaryRigFailure remove(physics::Scene& physics);

  [[nodiscard]] animation::SecondaryMotion& motion() noexcept { return motion_; }
  [[nodiscard]] const animation::SecondaryMotion& motion() const noexcept { return motion_; }
  [[nodiscard]] const physics::SecondaryAssetView& asset() const noexcept { return view_; }
  [[nodiscard]] std::span<const physics::SecondaryBodyState> states() const noexcept {
    return states_;
  }
#if BW_CAPTURE_TRACE
  [[nodiscard]] const physics::SecondaryCarryTrace& carry_trace() const noexcept { return carry_; }
#endif

private:
  std::optional<content::AssetHandle> asset_{};
  physics::SecondaryAssetView view_{};
  animation::SecondaryMotion motion_{};
  std::optional<physics::SecondaryRigId> rig_{};
  std::vector<physics::SecondaryBodyState> states_{};
  std::vector<physics::WindParameters> wind_{};
  // Contract 6: the options taken, the last evaluate's transforms of the
  // output bones, and whether the next admitted tick skips the drive.
  // Contracts 2 and 6c: whether the rig is held out of the scene's steps
  // until a drive takes it back in, whatever the options say.
  RigOptions options_{};
  std::vector<float> evaluated_output_{};
  bool skip_next_drive_{};
  bool held_out_{};
#if BW_CAPTURE_TRACE
  physics::SecondaryCarryTrace carry_{};
#endif
};

} // namespace bw::world

#endif

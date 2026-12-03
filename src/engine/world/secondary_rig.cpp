// One character instance's secondary rig (bw/world/secondary_rig.hpp).
#include "bw/world/secondary_rig.hpp"

#include "bw/animation/player.hpp"
#include "bw/animation/pose.hpp"
#include "bw/animation/secondary_motion.hpp"
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/loader.hpp"
#include "bw/physics/scene.hpp"
#include "bw/physics/secondary_asset.hpp"
#include "bw/physics/wind.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>

namespace bw::world {
namespace {

SecondaryRigFailure failed(std::string_view step, unsigned error, unsigned index = 0) {
  return {"the secondary rig's " + std::string(step) + ": error " + std::to_string(error) +
          " at index " + std::to_string(index)};
}

} // namespace

SecondaryRigFailure SecondaryRig::load(const content::Loader& loader,
                                       const animation::SkeletonAssetView& skeleton_asset,
                                       const animation::Skeleton& skeleton, SecondaryRig& out) {
  out = SecondaryRig{};
  const std::string_view text = skeleton_asset.secondary_id();
  if (text.empty()) {
    return {};
  }
  const content::AssetIdResult id = content::make_asset_id(text);
  if (!id.ok()) {
    return failed("id " + std::string(text), static_cast<unsigned>(id.error));
  }
  content::LoadResult loaded = loader.load(id.id, content::AssetKind::Secondary);
  if (!loaded.ok()) {
    return {"the secondary rig " + std::string(text) + ": " +
            content::load_failure_text(loaded.failure)};
  }
  SecondaryRig made;
  made.asset_ = std::move(loaded.handle);
  const physics::SecondaryAssetFailure decoded =
      physics::decode_secondary_asset(made.asset_->payload(), made.view_);
  if (!decoded.ok()) {
    return failed("decode", static_cast<unsigned>(decoded.error), decoded.index);
  }
  const animation::SecondaryBindFailure bound =
      animation::SecondaryMotion::bind(skeleton, made.view_, made.motion_);
  if (!bound.ok()) {
    return failed("bind", static_cast<unsigned>(bound.error), bound.index);
  }
  made.states_.resize(made.view_.body_count());
  made.wind_.resize(made.view_.body_count());
  made.evaluated_output_.assign(made.motion_.output_bones().size() * animation::kTransformFloats,
                                0.0F);
  out = std::move(made);
  return {};
}

SecondaryRigFailure SecondaryRig::attach(physics::Scene& physics, animation::Player& player,
                                         Rows world) {
  if (!present() || attached()) {
    return {};
  }
  const animation::Publication published = player.publication();
  const physics::SecondaryDrive drive = motion_.reset(published.model, published.skinning, world);
  const physics::SecondaryRigResult made =
      physics.add_secondary_rig(view_, drive.bodies, drive.colliders, drive.floor);
  if (!made.ok()) {
    return failed("creation", static_cast<unsigned>(made.failure.error));
  }
  rig_ = made.id;
  // Contract 2: a spawn starts the bridge's time again.
  motion_.restart_time();
  // Contracts 2 and 6: options given before the attach are the rig's from
  // it; the rig is held out of the scene's steps until its next drive.
  held_out_ = true;
  if (const physics::PhysicsError options =
          physics.set_secondary_rig_options(made.id, {false, options_.gravity_scale});
      options != physics::PhysicsError::None) {
    return failed("options", static_cast<unsigned>(options));
  }
  return finish(physics, player, world);
}

// Contract 2: its callers do not simulate a reset's tick; the next tick's
// drive and step are the first after it.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:709
// Omitted: that node's setting to simulate in the reset's own tick, off by default; no rig asks
// for it.
SecondaryRigFailure SecondaryRig::reset(physics::Scene& physics, animation::Player& player,
                                        Rows world) {
  if (!attached()) {
    return {};
  }
  const animation::Publication published = player.publication();
  const physics::SecondaryDrive drive = motion_.reset(published.model, published.skinning, world);
  const physics::SecondaryRigId id = rig_.value_or(physics::SecondaryRigId{});
  if (const physics::PhysicsError reset = physics.reset_secondary_rig(id, drive);
      reset != physics::PhysicsError::None) {
    return failed("reset", static_cast<unsigned>(reset));
  }
  // The rig is held out of the scene's steps until its next drive.
  held_out_ = true;
  if (const physics::PhysicsError options =
          physics.set_secondary_rig_options(id, {false, options_.gravity_scale});
      options != physics::PhysicsError::None) {
    return failed("options", static_cast<unsigned>(options));
  }
  return finish(physics, player, world);
}

// The wind is asked for at each body's position before the step, as the
// pose it reads.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_AnimDynamics.cpp:1406-1428
SecondaryRigFailure SecondaryRig::drive(physics::Scene& physics, const animation::Player& player,
                                        float step, Rows world, const physics::WindSources& wind) {
  if (!attached() || !(step > 0.0F) || !options_.simulation_enabled) {
    return {};
  }
  // Contract 6c: the tick after a rig is turned on again is not driven: the
  // rig is put at rest again at this tick's pose, so the bridge's history
  // starts here and the first drive measures one tick of the character's
  // motion, and the scene still leaves it out of this tick's step. The
  // drive after it takes it back into the scene's steps.
  if (skip_next_drive_) {
    skip_next_drive_ = false;
    const animation::Publication published = player.publication();
    const physics::SecondaryDrive rest = motion_.reset(published.model, published.skinning, world);
    const physics::PhysicsError reset =
        physics.reset_secondary_rig(rig_.value_or(physics::SecondaryRigId{}), rest);
    return reset == physics::PhysicsError::None ? SecondaryRigFailure{}
                                                : failed("reset", static_cast<unsigned>(reset));
  }
  // This drive releases the hold-out of an attach, a reset or a turn back
  // on (contracts 2 and 6c).
  held_out_ = false;
  if (const physics::PhysicsError options = physics.set_secondary_rig_options(
          rig_.value_or(physics::SecondaryRigId{}), {true, options_.gravity_scale});
      options != physics::PhysicsError::None) {
    return failed("options", static_cast<unsigned>(options));
  }
  for (std::size_t k = 0; k < wind_.size(); ++k) {
    wind_[k] = wind.parameters(states_[k].place.position);
  }
  const animation::Publication published = player.publication();
  const physics::SecondaryDrive drive =
      motion_.drive(published.model, published.skinning, world, step, wind_);
  const physics::PhysicsError driven =
      physics.drive_secondary_rig(rig_.value_or(physics::SecondaryRigId{}), drive, step);
#if BW_CAPTURE_TRACE
  if (driven == physics::PhysicsError::None) {
    static_cast<void>(
        physics.read_secondary_carry(rig_.value_or(physics::SecondaryRigId{}), carry_));
  }
#endif
  return driven == physics::PhysicsError::None ? SecondaryRigFailure{}
                                               : failed("drive", static_cast<unsigned>(driven));
}

SecondaryRigFailure SecondaryRig::finish(const physics::Scene& physics, animation::Player& player,
                                         Rows world) {
  if (!attached()) {
    return {};
  }
  const physics::PhysicsError read =
      physics.read_secondary_rig(rig_.value_or(physics::SecondaryRigId{}), states_);
  if (read != physics::PhysicsError::None) {
    return failed("read", static_cast<unsigned>(read));
  }
  // Contract 6: the evaluated transforms of the output bones, before the
  // rig writes them, for a rig turned off to give back.
  const std::span<const float> model = player.publication().model;
  const std::span<const std::uint32_t> bones = motion_.output_bones();
  for (std::size_t k = 0; k < bones.size(); ++k) {
    std::copy_n(
        model.begin() +
            (static_cast<std::ptrdiff_t>(bones[k]) * std::ptrdiff_t{animation::kTransformFloats}),
        animation::kTransformFloats,
        evaluated_output_.begin() + static_cast<std::ptrdiff_t>(k * animation::kTransformFloats));
  }
  if (!options_.simulation_enabled) {
    return {};
  }
  motion_.output(states_, player.publication().model, world);
  player.apply_secondary(motion_.output_bones(), motion_.output_model());
  return {};
}

// Contract 6: taken at the caller's frame boundary.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:64,524-526
// (a disabled node writes no output: the pose is the animation's), 69-73 and 733 (component
// acceleration), 104-105 and 809 (gravity scale).
// Departure: turning simulation back on resets the rig at the current pose and replays no time
// (the header's departure note says why).
SecondaryRigFailure SecondaryRig::set_options(physics::Scene& physics, animation::Player& player,
                                              Rows world, const RigOptions& options) {
  if (!std::isfinite(options.gravity_scale) || options.gravity_scale < 0.0F) {
    return failed("options", static_cast<unsigned>(physics::PhysicsError::SecondaryRigInvalid));
  }
  motion_.set_component_acceleration_enabled(options.component_acceleration_enabled);
  const bool was = options_.simulation_enabled;
  options_ = options;
  if (!attached()) {
    return {};
  }
  const physics::SecondaryRigId id = rig_.value_or(physics::SecondaryRigId{});
  if (was && !options.simulation_enabled) {
    // Off: the palette is given back the evaluated transforms of the output
    // bones, so it shows the animation alone.
    skip_next_drive_ = false;
    player.apply_secondary(motion_.output_bones(), evaluated_output_);
  } else if (!was && options.simulation_enabled) {
    // On again: at rest at the last evaluated pose, the palette as it is,
    // and left out of the next tick's drive and step.
    const animation::Publication published = player.publication();
    const physics::SecondaryDrive drive = motion_.reset(published.model, published.skinning, world);
    if (const physics::PhysicsError reset = physics.reset_secondary_rig(id, drive);
        reset != physics::PhysicsError::None) {
      return failed("reset", static_cast<unsigned>(reset));
    }
    if (const physics::PhysicsError read = physics.read_secondary_rig(id, states_);
        read != physics::PhysicsError::None) {
      return failed("read", static_cast<unsigned>(read));
    }
    skip_next_drive_ = true;
    held_out_ = true;
  }
  // A rig held out by an attach, a reset or a turn back on stays out of
  // the scene's steps whatever the options; only its next drive takes it
  // back in.
  const physics::PhysicsError set = physics.set_secondary_rig_options(
      id, {options_.simulation_enabled && !held_out_, options_.gravity_scale});
  return set == physics::PhysicsError::None ? SecondaryRigFailure{}
                                            : failed("options", static_cast<unsigned>(set));
}

SecondaryRigFailure SecondaryRig::remove(physics::Scene& physics) {
  if (!attached()) {
    return {};
  }
  const physics::PhysicsError removed =
      physics.remove_secondary_rig(rig_.value_or(physics::SecondaryRigId{}));
  rig_.reset();
  return removed == physics::PhysicsError::None ? SecondaryRigFailure{}
                                                : failed("removal", static_cast<unsigned>(removed));
}

} // namespace bw::world

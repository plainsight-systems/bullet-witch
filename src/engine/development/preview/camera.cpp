// The preview's camera (bw/development/preview/camera.hpp).
#include "bw/development/preview/camera.hpp"

#include "bw/camera/pose.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/math/vector/vector3.hpp"
#include "bw/rendering/scene/orbit.hpp"
#include "bw/rendering/scene/view.hpp"

#include <cmath>
#include <numbers>
#include <optional>

namespace bw::development::preview {
namespace {

constexpr float kRadiansPerDegree = std::numbers::pi_v<float> / 180.0F;

// An angle wrapped into (-pi, pi], as orbit.hpp's turn wraps the yaw.
float wrapped(float radians) noexcept { return std::atan2(std::sin(radians), std::cos(radians)); }

struct Sphere {
  math::Vector3f centre{math::zero_init};
  float radius{};
};

// The envelope's bounding sphere: the box's centre and half its diagonal.
Sphere sphere_of(const PreviewEnvelope& bounds) noexcept {
  const math::Vector3f half = (bounds.max - bounds.min) * 0.5F;
  return {bounds.min + half, half.length()};
}

// The drawn view of a published pose: from its location along its forward,
// +z up, its vertical field and clip planes.
scene::PerspectiveView game_view(const camera::Pose& pose) noexcept {
  scene::PerspectiveView view{};
  view.eye = pose.location;
  view.target = pose.location + camera::forward(pose.yaw_degrees, pose.pitch_degrees);
  view.vertical_fov = camera::vertical_fov_degrees(pose) * kRadiansPerDegree;
  view.near_plane = pose.near_plane;
  view.far_plane = pose.far_plane;
  return view;
}

// The rest orbit about the envelope (contract 4's fit), with the given
// angles; none when the envelope's sphere does not frame.
// Radians, as orbit.hpp's camera holds them.
struct Angles {
  float yaw{};
  float pitch{};
};

std::optional<scene::OrbitCamera> fitted(const PreviewCameraFacts& facts, Angles angles) noexcept {
  const Sphere sphere = sphere_of(facts.bounds);
  std::optional<scene::OrbitCamera> orbit =
      scene::orbit_from_sphere(sphere.centre, sphere.radius, facts.aspect);
  if (orbit) {
    orbit->yaw = wrapped(angles.yaw);
    orbit->pitch =
        std::fmax(-scene::kOrbitPitchLimit, std::fmin(angles.pitch, scene::kOrbitPitchLimit));
  }
  return orbit;
}

// Contract 3: an orbit about the envelope's centre from the game camera's
// viewpoint. The orbit's eye lies at distance * (-cos p cos y, cos p sin
// y, sin p) from its target (orbit.hpp, contract 6) and the game camera
// looks along (cos Y cos P, sin Y cos P, sin P) (bw/camera/pose.hpp), so
// the eye behind the look is y = -Y, p = -P. Its distance is the eye's
// from the centre, and its pan offset puts its eye on the game camera's
// (the game camera need not aim through the centre). With no valid game
// pose it is the rest orbit.
std::optional<scene::OrbitCamera> from_game(const PreviewCameraFacts& facts) noexcept {
  if (!facts.game_valid) {
    return fitted(facts, Angles{});
  }
  std::optional<scene::OrbitCamera> orbit =
      fitted(facts, Angles{-facts.game.yaw_degrees * kRadiansPerDegree,
                           -facts.game.pitch_degrees * kRadiansPerDegree});
  if (orbit) {
    const math::Vector3f eye = facts.game.location;
    const math::Vector3f away =
        camera::forward(facts.game.yaw_degrees, facts.game.pitch_degrees) * -1.0F;
    orbit->distance = (eye - orbit->centre).length();
    // The dolly's range clamp, by no dolly; the offset taken after it, so
    // the eye stays where it was.
    *orbit = scene::dolly(*orbit, 0.0F);
    orbit->offset = eye - orbit->centre - (away * orbit->distance);
  }
  return orbit;
}

// Contract 5: the orbit yaw that puts the eye along the character's +x
// (Front), +y (Side) or -x (Back). With c the character's facing, the eye
// direction (cos a, sin a, 0) is the orbit's at yaw pi - a.
float preset_yaw(OrbitPreset preset, const world::Transform& character) noexcept {
  const float facing = camera::facing_yaw_degrees(character.rotation) * kRadiansPerDegree;
  float along = facing;
  if (preset == OrbitPreset::Side) {
    along = facing + (std::numbers::pi_v<float> / 2.0F);
  } else if (preset == OrbitPreset::Back) {
    along = facing + std::numbers::pi_v<float>;
  }
  return wrapped(std::numbers::pi_v<float> - along);
}

bool has_motion(const PreviewCameraInput& input) noexcept {
  return input.rotate_x != 0.0F || input.rotate_y != 0.0F || input.pan_x != 0.0F ||
         input.pan_y != 0.0F || input.dolly_lines != 0.0F;
}

} // namespace

// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Private/AnimationEditorViewportClient.cpp:383-456,907-995,
// 2389-2451,2527-2582
PreviewCameraView PreviewCamera::update(const PreviewCameraInput& input,
                                        const PreviewCameraFacts& facts) {
  bool cut = cut_pending_;
  cut_pending_ = false;
  // Contracts 3 and 6: a switch of mode, the first to Orbit made from the
  // game camera's viewpoint.
  std::optional<PreviewCameraMode> wanted = input.select;
  if (!wanted && input.toggle_mode) {
    wanted = mode_ == PreviewCameraMode::Game ? PreviewCameraMode::Orbit : PreviewCameraMode::Game;
  }
  if (wanted && *wanted != mode_) {
    mode_ = *wanted;
    cut = true;
    if (mode_ == PreviewCameraMode::Orbit && !orbit_) {
      orbit_ = from_game(facts);
    }
  }
  // Contract 5 holds a preset until another camera input arrives.
  if (input.frame || input.toggle_mode || input.select || has_motion(input)) {
    preset_.reset();
  }
  // Contract 4: enter Orbit, clear the pan, fit the envelope keeping the
  // angles.
  if (input.frame) {
    if (mode_ != PreviewCameraMode::Orbit) {
      mode_ = PreviewCameraMode::Orbit;
    }
    if (!orbit_) {
      orbit_ = from_game(facts);
    }
    if (orbit_) {
      if (std::optional<scene::OrbitCamera> fit =
              fitted(facts, Angles{orbit_->yaw, orbit_->pitch})) {
        orbit_ = fit;
      }
    }
    cut = true;
  }
  // Contract 5.
  if (input.preset) {
    mode_ = PreviewCameraMode::Orbit;
    preset_ = input.preset;
    preset_azimuth_ = preset_yaw(*input.preset, facts.character);
    if (std::optional<scene::OrbitCamera> fit = fitted(facts, Angles{preset_azimuth_, 0.0F})) {
      orbit_ = fit;
    }
    cut = true;
  }
  // Contract 1: Game mode shows the published game pose.
  if (mode_ == PreviewCameraMode::Game && facts.game_valid) {
    return PreviewCameraView{game_view(facts.game), cut || facts.game_cut, mode_, orbit_};
  }
  // Contract 1: from here the orbit is what is shown, and the view says so,
  // whatever mode is selected.
  // Contract 1: with no valid game pose the orbit is shown, made at its
  // first use as contract 4 frames it.
  if (!orbit_) {
    orbit_ = fitted(facts, Angles{});
    cut = true;
  }
  if (!orbit_) {
    // The envelope frames no sphere (orbit.hpp, contract 1): nothing to
    // look at, and the caller is told by the empty orbit.
    return PreviewCameraView{scene::PerspectiveView{}, cut, PreviewCameraMode::Orbit, std::nullopt};
  }
  // Contract 2: the target follows the envelope's centre; the angles,
  // distance and pan persist.
  orbit_->centre = sphere_of(facts.bounds).centre;
  if (mode_ == PreviewCameraMode::Orbit) {
    if (preset_) {
      orbit_->yaw = preset_azimuth_;
    }
    if (input.rotate_x != 0.0F || input.rotate_y != 0.0F) {
      *orbit_ = scene::turn(*orbit_, input.rotate_x, input.rotate_y, scene::kOrbitRadiansPerPixel);
    }
    if ((input.pan_x != 0.0F || input.pan_y != 0.0F) && facts.viewport_height > 0.0F) {
      *orbit_ = scene::pan(*orbit_, input.pan_x, input.pan_y,
                           scene::world_per_pixel(*orbit_, facts.viewport_height));
    }
    if (input.dolly_lines != 0.0F) {
      *orbit_ = scene::dolly(*orbit_, input.dolly_lines);
    }
  }
  return PreviewCameraView{scene::view_of(*orbit_), cut, PreviewCameraMode::Orbit, orbit_};
}

void PreviewCamera::reset() noexcept {
  mode_ = PreviewCameraMode::Game;
  orbit_.reset();
  preset_.reset();
  preset_azimuth_ = 0.0F;
  cut_pending_ = true;
}

PreviewCameraMode PreviewCamera::mode() const noexcept { return mode_; }

} // namespace bw::development::preview

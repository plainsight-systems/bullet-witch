#ifndef BW_DEVELOPMENT_PREVIEW_CAMERA_HPP
#define BW_DEVELOPMENT_PREVIEW_CAMERA_HPP

#include "bw/camera/pose.hpp"
#include "bw/development/preview/character.hpp"
#include "bw/rendering/scene/orbit.hpp"
#include "bw/rendering/scene/view.hpp"
#include "bw/world/object.hpp"

#include <cstdint>
#include <optional>

// Responsibility: the preview's camera (bw/development/preview/scene.hpp):
// it shows either the game's camera, which a participant evaluates in the
// preview's world, or an orbit that follows the character's completed
// preview envelope (scene.hpp, contract 6), and keeps both modes' state.
// It consumes completed facts and the composition's orbit input values; it
// does not read keys or buttons, possess the character or pause anything:
// the character keeps being steered in both modes. Usable while the
// simulation is paused: it runs on the real frame time.
//
// Contract.
//   1. A new camera is in Game mode with no orbit made. update(input,
//      facts) returns the frame's view, whether it is a camera cut, and the
//      mode it shows. In Game mode the view is the game camera's published
//      pose (facts.game, bw/world/world.hpp, contract 6) and its cut flag;
//      with no valid game pose the view is the orbit's (2), made at its
//      first use as 4 frames it.
//   2. Orbit mode (bw/rendering/scene/orbit.hpp's camera): its target is
//      the envelope's centre plus the pan offset, the centre taken from
//      facts.bounds every frame, so it follows the character without being
//      framed again; yaw, pitch, distance and the pan offset persist. The
//      input's rotate pixels turn it (turn, kOrbitRadiansPerPixel), its pan
//      pixels pan it in the view plane at world_per_pixel of
//      facts.viewport_height, its dolly lines dolly it. Never the floor's
//      or every model's bounds.
//   3. toggle (input.toggle_mode, the composition's Semicolon) switches
//      between the modes; the first switch to Orbit makes the orbit from
//      the game camera's current viewpoint (its eye, yaw and pitch, the
//      distance to the envelope's centre), later switches return to the
//      stored orbit; switching back to Game shows the game camera. Each
//      switch is a camera cut.
//   4. frame (input.frame, the composition's F) enters Orbit when needed,
//      clears the pan offset and fits the envelope's bounding sphere at
//      facts.aspect with the sphere framing of orbit.hpp (orbit_from_sphere:
//      its margin and limiting field of view), keeping the orbit's yaw and
//      pitch; a cut. A resize changes the aspect the next frame uses; only a
//      frame fits again.
//   5. preset (input.preset): an orbit snapped to the character's current
//      facing (facts.character's yaw): Front puts the eye along the
//      character's +x, Side along its +y, Back along its -x, level with the
//      envelope's centre, at the distance frame (4) fits; a cut. The
//      preset's world azimuth is kept, following the character's position,
//      until the next camera input other than none.
//   6. select (input.select) chooses a mode directly, as 3 does when it
//      changes the mode.
//   7. reset() forgets the orbit, returns to Game mode and marks the next
//      view a cut (a preview reset).
//
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/Persona/Private/AnimationEditorViewportClient.cpp:383-456 (a camera that
// follows the preview mesh's bounds with the camera locked), 907-995 (the look-at moved each
// tick by the followed target's move, not framed again), 2389-2451 (the camera target sphere of
// the preview mesh and focusing on a sphere), 2527-2582 (focus on the preview mesh).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Editor/UnrealEd/Private/EditorViewportCommands.cpp:204-205 (F frames the
// selection); Engine/Source/Editor/UnrealEd/Private/EditorViewportClient.cpp:5748-5769 (a locked
// camera orbits without Alt).
// Source: Unreal Engine, f45729c0b6f0, Engine/Config/BaseInput.ini:54 (Semicolon toggles the
// debug camera).
// Departure: the source's debug camera swaps the player to a debug controller
// (Engine/Source/Runtime/Engine/Private/DebugCameraManager.cpp:40-96); here the character stays
// possessed and steered in both modes, since the purpose is to inspect a moving character.
// Omitted: free-flight navigation, bone and root follow modes and the bone camera: the
// preview frames one character's envelope and reaches none of them.
namespace bw::development::preview {

enum class PreviewCameraMode : std::uint8_t { Game, Orbit };
enum class OrbitPreset : std::uint8_t { Front, Side, Back };

// The composition's input for one frame; the chord and key mapping that
// makes it is the composition's.
struct PreviewCameraInput {
  float rotate_x{};
  float rotate_y{};
  float pan_x{};
  float pan_y{};
  float dolly_lines{};
  bool frame{};
  bool toggle_mode{};
  std::optional<PreviewCameraMode> select{};
  std::optional<OrbitPreset> preset{};
};

// The completed facts the camera reads.
struct PreviewCameraFacts {
  PreviewEnvelope bounds{};
  world::Transform character{};
  // The game camera's pose as the world published it, and whether it is
  // valid and a cut.
  camera::Pose game{};
  bool game_valid{};
  bool game_cut{};
  // The viewport's width over its height, and its height in pixels.
  float aspect{1.0F};
  float viewport_height{};
};

struct PreviewCameraView {
  scene::PerspectiveView view{};
  bool cut{};
  PreviewCameraMode mode{PreviewCameraMode::Game};
  // The orbit as it stands, for the dump line and the state sidecar; none
  // before it is made.
  std::optional<scene::OrbitCamera> orbit{};
};

class PreviewCamera {
public:
  // Contracts 1 to 6.
  [[nodiscard]] PreviewCameraView update(const PreviewCameraInput& input,
                                         const PreviewCameraFacts& facts);
  // Contract 7.
  void reset() noexcept;
  [[nodiscard]] PreviewCameraMode mode() const noexcept;

private:
  PreviewCameraMode mode_{PreviewCameraMode::Game};
  std::optional<scene::OrbitCamera> orbit_{};
  std::optional<OrbitPreset> preset_{};
  float preset_azimuth_{};
  bool cut_pending_{true};
};

} // namespace bw::development::preview
#endif

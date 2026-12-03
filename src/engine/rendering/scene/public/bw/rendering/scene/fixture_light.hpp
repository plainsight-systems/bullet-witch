#ifndef BW_RENDERING_SCENE_FIXTURE_LIGHT_HPP
#define BW_RENDERING_SCENE_FIXTURE_LIGHT_HPP

#include "bw/rendering/shaders/parameter_block.hpp"

#include <cstdint>

// Responsibility: the one light a lit draw has until the scene renderer
// brings light lists: one directional light, one constant ambient
// color, the environment it reflects (one, or a list of reflection
// captures) and the height fog, in a static block of their own. It is a fixture, named for what
// it is: it leaves with the first light list, and nothing durable depends
// on its block. The lit shading model that consumes it is durable and is
// stated in forward_pass.hpp.
//
// Contract.
//   FixtureLight is static slot kFixtureLightSlot of the engine root
//   layout. direction is the unit vector from a surface toward the light,
//   in world space. The values are photometric, linear Rec. 709: color is
//   the light's illuminance in lux on a surface that faces it, so a
//   diffuse surface of albedo a facing the light sends out a * color / pi
//   cd/m2; ambient is the luminance in cd/m2 of a sky that is the same in
//   every direction: the light a surface of albedo 1 sends out under it,
//   and what a mirror shows of it (forward_pass.hpp, contract 3).
//   fixture_light() is the one value the model scene draws with:
//   direction normalize(-0.45, 0.4, 0.8), ambient (8000, 8000, 8000), a
//   clear sky, and color pi times that, (25132.741, 25132.741,
//   25132.741): a key that puts on a white surface facing it the
//   luminance the sky puts on it, so the side the key misses is one stop
//   under the side it lights and still reads. kFixtureEv100 is the
//   exposure of a camera set for this light, by the incident-light rule:
//   the EV100 at which a middle grey surface that faces the light and the
//   sky is shown at middle grey, log2((color / pi + ambient) / 1.2) =
//   log2(16000 / 1.2). A scene that holds nothing but a subject under the
//   fixture pins its exposure there (bw/rendering/model_scene.hpp,
//   model_scene_grade), since a meter with one subject to average exposes
//   for the subject's albedo.
//   environment_mode says what a surface reflects of its surroundings
//   (forward_pass.hpp, contract 3): kEnvironmentAmbient, the ambient sky
//   (fixture_light() sets it, so a scene that states no environment shades
//   as before); kEnvironmentColour, environment_color in every direction;
//   kEnvironmentCube, the cube at descriptor index `environment` sampled
//   with `environment_sampler`. environment_color and the cube's texels are
//   in the content's units, as an emissive is: the pass scales them by
//   content_luminance.
//   content_luminance is the luminance, cd/m2, of one content unit of
//   light: an emissive, a background (a stage's sky), an environment colour
//   and a cube's texels are multiplied by it. fixture_light() sets it to
//   the luminance of a white surface facing its key, color / pi + ambient,
//   (16000, 16000, 16000); a stage, whose content holds light in cd/m2,
//   sets it to 1.
//   Captures. capture_count is 0 (the environment above serves every
//   pixel) or 1 to kMaxCaptures: capture 0 the default and captures 1 on
//   in priority order (scene/reflection_capture.hpp). Each capture i has
//   capture_kind[i] = (shape, environment mode, cube descriptor index, 0),
//   shape 0 none (capture 0), 1 sphere, 2 box, the mode kEnvironmentColour
//   or kEnvironmentCube; capture_axis_x/y/z[i] a box's unit axes in xyz and
//   its half extents in w; capture_centre[i] the centre in xyz and a
//   sphere's radius in w; capture_colour[i] the colour of a Colour capture.
//   With captures, a pixel's environment is the capture that holds its
//   world position by the rule of reflection_capture.hpp, else capture 0,
//   sampled with environment_sampler; the fields above it are not read.
//   Fog. The exponential height fog every lit pixel takes (forward_pass.hpp,
//   contract 3): fog_inscattering, cd/m2; fog_density, per metre at
//   fog_height (world z, metres); fog_height_falloff, per metre;
//   fog_start_distance and fog_cutoff_distance, metres (a cutoff of 0 is
//   none); fog_min_transmittance, 1 minus the fog's largest opacity.
//   fixture_light() sets fog_density 0: no fog.
//   Component scales. Each lit term of forward_pass.hpp contract 3 is
//   multiplied by one scale of the view, so a view can take a term out of
//   its image: precomputed_indirect_scale the precomputed diffuse light
//   (per channel, before the albedo); direct_lighting_scale the key
//   light's diffuse and highlight; sky_light_scale the ambient, the
//   diffuse it sends and, with no environment, what a surface reflects of
//   it; reflection_scale every reflected indirect term (the E term);
//   emissive_scale the emissive; background_scale a background
//   instance's colour; fog_inscattering_scale the fog's inscattering; and
//   fog_transmittance_scale the fog's optical depth on the surface's own
//   light, so at 0 the light reaches the eye whole while the
//   inscattering keeps the fog's true transmittance. Every scale is 1 by
//   default, in fixture_light() and in a FixtureLight value-made, and a
//   scale of 1 changes no pixel; only a development capture sets another
//   value (bw/rendering/stage_scene.hpp, contract 9).
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Shaders/Private/BasePassPixelShader.usf:735-737 (precomputed light times
//   View.PrecomputedIndirectLightingColorScale);
//   Engine/Source/Runtime/Renderer/Private/SceneRendering.cpp:2052-2058,2098-2101 (that
//   scale, and the sky light's colour zeroed by its show flag);
//   Engine/Shaders/Private/ForwardLightingCommon.ush:369-374 and
//   Engine/Source/Runtime/Renderer/Private/LightGridInjection.cpp:1724 (direct lighting
//   zeroed by its show flag); Engine/Source/Runtime/Renderer/Private/IndirectLightRendering.cpp:736
//   (reflection captures bound only under the ReflectionEnvironment show flag);
//   Engine/Source/Runtime/Renderer/Private/FogRendering.cpp:952 (fog drawn only under the Fog
//   show flag).
//   Omitted: those show flags are on or off and remove a whole pass; here
//   each is a scale in the light block so the one forward pass serves
//   every split. The fog is split into inscattering and transmittance,
//   and emissive and background have scales of their own, with no source:
//   the light trace needs each term apart.
//
// The key is not a measured sun: its illuminance is the sky's luminance
// times pi, so a white surface facing it receives from the key what it
// receives from the sky.
//
// Read guidance: I.1 (the light is data in a block, not a constant in a
// shader).
namespace bw::scene {

inline constexpr std::uint32_t kEnvironmentAmbient = 0;
inline constexpr std::uint32_t kEnvironmentColour = 1;
inline constexpr std::uint32_t kEnvironmentCube = 2;

inline constexpr std::uint32_t kCaptureNone = 0;
inline constexpr std::uint32_t kCaptureSphere = 1;
inline constexpr std::uint32_t kCaptureBox = 2;
// The most captures one scene's block holds.
inline constexpr std::uint32_t kMaxCaptures = 16;

// Offsets: direction 0, color 16, ambient 32, environment_color 48,
// environment 60, environment_sampler 64, environment_mode 68,
// content_luminance 80, fog_density 96, fog_inscattering 112,
// fog_height_falloff 128, fog_height 132, fog_start_distance 136,
// fog_cutoff_distance 140, fog_min_transmittance 144, capture_count 148,
// capture_kind 160, capture_axis_x 416, capture_axis_y 672, capture_axis_z
// 928, capture_centre 1184, capture_colour 1440, precomputed_indirect_scale
// 1696, direct_lighting_scale 1712, sky_light_scale 1716, reflection_scale
// 1720, emissive_scale 1724, background_scale 1728, fog_inscattering_scale
// 1732, fog_transmittance_scale 1736; size 1744.
struct alignas(shaders::kBlockAlignment) FixtureLight {
  shaders::Float3 direction{};
  shaders::Float3 color{};
  shaders::Float3 ambient{};
  shaders::Float3 environment_color{};
  shaders::TextureIndex environment{};
  shaders::SamplerIndex environment_sampler{};
  std::uint32_t environment_mode{kEnvironmentAmbient};
  shaders::Float3 content_luminance{};
  float fog_density{};
  shaders::Float3 fog_inscattering{};
  float fog_height_falloff{};
  float fog_height{};
  float fog_start_distance{};
  float fog_cutoff_distance{};
  float fog_min_transmittance{};
  std::uint32_t capture_count{};
  shaders::Array<shaders::Uint4, kMaxCaptures> capture_kind{};
  shaders::Array<shaders::Float4, kMaxCaptures> capture_axis_x{};
  shaders::Array<shaders::Float4, kMaxCaptures> capture_axis_y{};
  shaders::Array<shaders::Float4, kMaxCaptures> capture_axis_z{};
  shaders::Array<shaders::Float4, kMaxCaptures> capture_centre{};
  shaders::Array<shaders::Float4, kMaxCaptures> capture_colour{};
  // The component scales, each 1 by default.
  shaders::Float3 precomputed_indirect_scale{1.0F, 1.0F, 1.0F};
  float direct_lighting_scale{1.0F};
  float sky_light_scale{1.0F};
  float reflection_scale{1.0F};
  float emissive_scale{1.0F};
  float background_scale{1.0F};
  float fog_inscattering_scale{1.0F};
  float fog_transmittance_scale{1.0F};
};
inline constexpr std::uint32_t kFixtureLightBytes = 1744;
static_assert(sizeof(FixtureLight) == kFixtureLightBytes);
inline constexpr std::uint32_t kFixtureLightSlot = 1;

// The camera's EV100 under the fixture light (the contract above).
inline constexpr float kFixtureEv100 = 13.7027F;

[[nodiscard]] FixtureLight fixture_light() noexcept;

} // namespace bw::scene

using FixtureLight = bw::scene::FixtureLight;
BW_PARAMETER_BLOCK_LAYOUT(FixtureLight, BW_PARAMETER_MEMBER(FixtureLight, direction),
                          BW_PARAMETER_MEMBER(FixtureLight, color),
                          BW_PARAMETER_MEMBER(FixtureLight, ambient),
                          BW_PARAMETER_MEMBER(FixtureLight, environment_color),
                          BW_PARAMETER_MEMBER(FixtureLight, environment),
                          BW_PARAMETER_MEMBER(FixtureLight, environment_sampler),
                          BW_PARAMETER_MEMBER(FixtureLight, environment_mode),
                          BW_PARAMETER_MEMBER(FixtureLight, content_luminance),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_density),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_inscattering),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_height_falloff),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_height),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_start_distance),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_cutoff_distance),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_min_transmittance),
                          BW_PARAMETER_MEMBER(FixtureLight, capture_count),
                          BW_PARAMETER_MEMBER(FixtureLight, capture_kind),
                          BW_PARAMETER_MEMBER(FixtureLight, capture_axis_x),
                          BW_PARAMETER_MEMBER(FixtureLight, capture_axis_y),
                          BW_PARAMETER_MEMBER(FixtureLight, capture_axis_z),
                          BW_PARAMETER_MEMBER(FixtureLight, capture_centre),
                          BW_PARAMETER_MEMBER(FixtureLight, capture_colour),
                          BW_PARAMETER_MEMBER(FixtureLight, precomputed_indirect_scale),
                          BW_PARAMETER_MEMBER(FixtureLight, direct_lighting_scale),
                          BW_PARAMETER_MEMBER(FixtureLight, sky_light_scale),
                          BW_PARAMETER_MEMBER(FixtureLight, reflection_scale),
                          BW_PARAMETER_MEMBER(FixtureLight, emissive_scale),
                          BW_PARAMETER_MEMBER(FixtureLight, background_scale),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_inscattering_scale),
                          BW_PARAMETER_MEMBER(FixtureLight, fog_transmittance_scale));
#endif

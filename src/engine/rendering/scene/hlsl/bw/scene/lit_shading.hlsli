// The lit shading model (bw/rendering/scene/forward_pass.hpp, contract 3):
// what the scene renderer does with a lit template's attributes under one
// directional light, a constant ambient term and an environment. Durable: the light it is
// called with this slice is the fixture's (fixture_light.hpp).
//
// With N = attributes.normal, V the unit vector from the world position to
// the eye (the same V the template was given), L the light direction,
// H = normalize(V + L):
//   n_l = saturate(N.L), n_h = saturate(N.H), v_h = saturate(V.H),
//   n_v = abs(N.V) + 1e-5;
//   r = clamp(roughness, kMinimumRoughness, 1), a = r * r;
//   f90 = attributes.f90 * saturate(kGrazingFadeScale * max(f0.r, f0.g, f0.b));
//   F = f0 + (f90 - f0) * (1 - v_h)^5;
//   D = a^2 / (pi * (n_h^2 * (a^2 - 1) + 1)^2);
//   Vis = 0.5 / (n_l * sqrt(n_v^2 * (1 - a^2) + a^2) + n_v * sqrt(n_l^2 * (1 - a^2) + a^2));
//   E = f0 * ab.x + f90 * ab.y, with q = r * c0 + c1, t = min(q.x^2,
//     2^(-9.28 * n_v)) * q.x + q.y, ab = (-1.04, 1.04) * t + q.zw;
//   diffuse = diffuse albedo * (1 - dot(E, (0.2126, 0.7152, 0.0722)));
//   M(c, o) = max(o, ((o * (2.0404 * c - 0.3324) + 0.6417 - 4.7951 * c)
//     * o + 2.7552 * c + 0.6903) * o), per channel;
//   color = (diffuse / pi + D * Vis * F) * light color * n_l
//           + (ambient + vertex light * content luminance) * diffuse albedo
//             * M(diffuse albedo, ambient occlusion)
//           + S * E * M(f0, ambient occlusion) * specular occlusion
//           + emissive * content luminance,
//   S the reflected environment (below; the ambient with no environment,
//   evaluated then as ambient times the sum of the two indirect terms).
// The two constants repeat forward_pass.hpp's kMinimumRoughness and
// kGrazingFadeScale.
//
// The diffuse is Lambert; the specular is D F G / (4 n.l n.v) with a GGX D,
// a = roughness^2, a Schlick F and the height-correlated masking-shadowing
// term written as the visibility Vis above. The ambient is a sky of one
// luminance in every direction: the surface sends it back by its albedo
// and reflects it by E, and each is occluded by M, the occlusion as light
// that bounces between surfaces of that colour sees it. Occlusion applies
// to that indirect light only. Specular occlusion scales the reflected sky
// alone: E still reduces the diffuse, and the light's highlight is
// unchanged, so a surface that reflects none of its surroundings keeps its
// key-light highlight. Emissive is a multiple of the content luminance,
// the luminance of one content unit of light (fixture_light.hpp). The F90 fade, the
// energy term and the minimum roughness are stated in forward_pass.hpp.
// The reflected sky (the E term) is what the environment gives along the
// reflected direction R = 2 (N.V) N - V: with the material's own cube
// bound, that cube; otherwise by the environment's mode: the ambient as
// above (kEnvironmentAmbient), the environment colour, or the scene's cube.
// A colour or a cube is in the content's units and is scaled by the
// content luminance, as an emissive is. A cube is sampled at mip (levels - 1) - 1 - (1 - 1.2 *
// log2(max(roughness, 0.001))), levels its mip count, the sharpest mip for
// a smooth surface.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Shaders/Private/ReflectionEnvironmentShared.ush:16-17,26-33,43-50 (the sky light's
// cubemap sampled along the reflection vector at a mip from roughness, scaled by the light's
// colour); Engine/Source/Runtime/Renderer/Private/IndirectLightRendering.cpp:731 (the largest
// mip passed is the mip count minus one).
// Omitted: the sky light's filtered (GGX-convolved) mip chain; a cooked
// cube's mips are 2x2 means of the level above, and nothing the game
// reaches prefilters a cube. The diffuse sky stays the ambient: the
// game's stages carry no irradiance for their cubes.
// There are no area lights. The diffuse is not
// retro-reflective. E is the analytic approximation, not a table, and the
// specular term is not raised for multiple scattering; E only reduces the
// diffuse.
#ifndef BW_SCENE_LIT_SHADING_HLSLI
#define BW_SCENE_LIT_SHADING_HLSLI

static const float bw_lit_pi = 3.14159265358979;
static const float bw_minimum_roughness = 0.04;
static const float bw_grazing_fade_scale = 50.0;

// The occlusion `occlusion` for light that bounces between surfaces of
// colour `color`.
float3 bw_lit_multi_bounce(float3 color, float occlusion) {
  const float3 a = 2.0404 * color - 0.3324;
  const float3 b = -4.7951 * color + 0.6417;
  const float3 c = 2.7552 * color + 0.6903;
  return max(occlusion, ((occlusion * a + b) * occlusion + c) * occlusion);
}

// What a surface reflects of its surroundings (fixture_light.hpp): mode
// 0 the ambient, 1 `color`, 2 the cube at `cube` with `sampler`.
struct BwEnvironment {
  uint mode;
  uint cube;
  uint sampler;
  float3 color;
};

static const uint bw_environment_cube = 2;

float3 bw_lit_environment_cube(uint cube, uint sampler, float3 direction, float roughness) {
  uint width;
  uint height;
  uint levels;
  BW_TEXTURE_CUBE(cube).GetDimensions(0, width, height, levels);
  const float from_1x1 = 1.0 - 1.2 * log2(max(roughness, 0.001));
  const float mip = max(float(levels) - 2.0 - from_1x1, 0.0);
  return BW_TEXTURE_CUBE(cube).SampleLevel(BW_SAMPLER(sampler), direction, mip).rgb;
}

// The caller passes the light colour, the ambient and the vertex light
// already times their component scales (fixture_light.hpp, Component
// scales); reflection_scale multiplies the E term and emissive_scale the
// emissive here. A scale of 1 multiplies exactly.
float3 bw_lit_shade(BwMaterialAttributes attributes, float3 view, float3 light_direction,
                    float3 light_color, float3 ambient, float3 vertex_light,
                    BwEnvironment environment, float3 content_luminance, float reflection_scale,
                    float emissive_scale) {
  const float3 n = attributes.normal;
  const float3 v = view;
  const float3 l = light_direction;
  const float3 h = normalize(v + l);
  const float n_l = saturate(dot(n, l));
  const float n_h = saturate(dot(n, h));
  const float v_h = saturate(dot(v, h));
  const float n_v = abs(dot(n, v)) + 1e-5;

  const float r = clamp(attributes.roughness, bw_minimum_roughness, 1.0);
  const float a = r * r;
  const float a2 = a * a;
  const float3 f0 = attributes.f0;
  const float3 f90 =
      attributes.f90 * saturate(bw_grazing_fade_scale * max(max(f0.r, f0.g), f0.b));

  const float d_denominator = n_h * n_h * (a2 - 1.0) + 1.0;
  const float d = a2 / (bw_lit_pi * d_denominator * d_denominator);
  const float vis = 0.5 / (n_l * sqrt(n_v * n_v * (1.0 - a2) + a2) +
                           n_v * sqrt(n_l * n_l * (1.0 - a2) + a2));
  const float3 f = f0 + (f90 - f0) * pow(1.0 - v_h, 5.0);

  const float4 q = r * float4(-1.0, -0.0275, -0.572, 0.022) + float4(1.0, 0.0425, 1.04, -0.04);
  const float t = min(q.x * q.x, exp2(-9.28 * n_v)) * q.x + q.y;
  const float2 ab = float2(-1.04, 1.04) * t + q.zw;
  const float3 e = f0 * ab.x + f90 * ab.y;
  const float3 diffuse =
      attributes.diffuse_albedo * (1.0 - dot(e, float3(0.2126, 0.7152, 0.0722)));

  const float occlusion = attributes.ambient_occlusion;
  const float3 sky_diffuse =
      attributes.diffuse_albedo * bw_lit_multi_bounce(attributes.diffuse_albedo, occlusion);
  const float3 sky_specular =
      e * bw_lit_multi_bounce(f0, occlusion) * attributes.specular_occlusion * reflection_scale;
  // The precomputed diffuse light, in content units, joins the ambient on
  // the diffuse indirect term alone, under the same occlusion: never the
  // reflected term, the emissive or the key light's n_l.
  // Source: Unreal Engine, f45729c0b6f0, Engine/Shaders/Private/BasePassPixelShader.usf:2036,2049-2054
  // (DiffuseIndirectLighting * DiffuseColorForIndirect under AOMultiBounce).
  // Omitted: that source's indirect occlusion from dynamic shadow casters
  // and its bent normal; nothing the game draws supplies either.
  const float3 baked_diffuse = vertex_light * content_luminance * sky_diffuse;
  // The ambient environment keeps the one-luminance sky's form.
  float3 indirect = ambient * (sky_diffuse + sky_specular) + baked_diffuse;
  if (attributes.environment_bound != 0 || environment.mode != 0) {
    const float3 r_direction = 2.0 * dot(n, v) * n - v;
    float3 reflected = environment.color * content_luminance;
    if (attributes.environment_bound != 0) {
      reflected = bw_lit_environment_cube(attributes.environment, environment.sampler,
                                          r_direction, attributes.roughness) *
                  content_luminance;
    } else if (environment.mode == bw_environment_cube) {
      reflected = bw_lit_environment_cube(environment.cube, environment.sampler, r_direction,
                                          attributes.roughness) *
                  content_luminance;
    }
    indirect = ambient * sky_diffuse + reflected * sky_specular + baked_diffuse;
  }
  return (diffuse / bw_lit_pi + d * vis * f) * light_color * n_l + indirect +
         attributes.emissive * content_luminance * emissive_scale;
}

// The reflection capture that holds `world` (bw/rendering/scene/reflection_capture.hpp,
// contracts 1 and 2), with capture 0, the default, when no other does: the
// first of captures 1 to count - 1 whose sphere holds it (distance below the
// radius) or whose box holds it (each axis offset at most its half extent).
uint bw_capture_at(uint count, float3 world) {
  for (uint i = 1; i < count; ++i) {
    const uint shape = FixtureLight.capture_kind[i].x;
    const float3 offset = world - FixtureLight.capture_centre[i].xyz;
    if (shape == 1) {
      if (length(offset) < FixtureLight.capture_centre[i].w) {
        return i;
      }
    } else if (abs(dot(offset, FixtureLight.capture_axis_x[i].xyz)) <=
                   FixtureLight.capture_axis_x[i].w &&
               abs(dot(offset, FixtureLight.capture_axis_y[i].xyz)) <=
                   FixtureLight.capture_axis_y[i].w &&
               abs(dot(offset, FixtureLight.capture_axis_z[i].xyz)) <=
                   FixtureLight.capture_axis_z[i].w) {
      return i;
    }
  }
  return 0;
}

// The exponential height fog of the ray from the eye to a point
// `camera_to_point` away (fixture_light.hpp, Fog): rgb the light it
// scatters toward the eye, a the share of the point's light that reaches
// the eye. The density at height z is fog_density * 2^(-falloff * (z -
// fog_height)); the ray's integral of it from fog_start_distance on, as a
// base-2 exponent; transmittance = max(2^(-integral), fog_min_transmittance),
// 1 beyond a nonzero fog_cutoff_distance; inscattering = fog_inscattering *
// fog_inscattering_scale * (1 - transmittance). The transmittance returned
// for the point's own light is the same expression with the integral times
// fog_transmittance_scale (fixture_light.hpp, Component scales); the
// inscattering keeps the unscaled transmittance.
// Source: Unreal Engine, f45729c0b6f0, Engine/Shaders/Private/HeightFogCommon.ush:207-216
// (the line integral and its Taylor form at zero falloff), 230-310 (start distance), 393-405
// (transmittance, minimum opacity, cutoff distance, fog colour);
// Engine/Source/Runtime/Renderer/Private/FogRendering.cpp:397-406 (the density at the observer's
// height).
// Omitted: the second fog layer, the inscattering cubemap, the directional inscattering lobe,
// the sky atmosphere's ambient term, the observer height clamp and the end distance on the
// ground plane: the game's fog is one uniform-colour layer, and its stages author none of
// them.
float4 bw_height_fog(float3 camera_to_point, float3 eye) {
  const float density = FixtureLight.fog_density;
  const float falloff = FixtureLight.fog_height_falloff;
  const float length_to_point = length(camera_to_point);
  const float start = min(FixtureLight.fog_start_distance, length_to_point);
  const float start_time = length_to_point > 0.0 ? start / length_to_point : 0.0;
  const float start_z = eye.z + start_time * camera_to_point.z;
  const float ray_length = (1.0 - start_time) * length_to_point;
  const float ray_z = (1.0 - start_time) * camera_to_point.z;
  const float origin = density * exp2(-max(-127.0, falloff * (start_z - FixtureLight.fog_height)));
  const float f = max(-127.0, falloff * ray_z);
  const float per_length = abs(f) > 1e-5 ? (1.0 - exp2(-f)) / f
                                     : log(2.0) - 0.5 * log(2.0) * log(2.0) * f;
  const float integral = origin * per_length * ray_length;
  float transmittance = max(saturate(exp2(-integral)), FixtureLight.fog_min_transmittance);
  // At the default scale the applied transmittance is the value above
  // itself, not a second evaluation that rounding could move.
  float applied = transmittance;
  if (FixtureLight.fog_transmittance_scale != 1.0) {
    applied = max(saturate(exp2(-(integral * FixtureLight.fog_transmittance_scale))),
                  FixtureLight.fog_min_transmittance);
  }
  if (FixtureLight.fog_cutoff_distance > 0.0 && length_to_point > FixtureLight.fog_cutoff_distance) {
    transmittance = 1.0;
    applied = 1.0;
  }
  return float4(FixtureLight.fog_inscattering * FixtureLight.fog_inscattering_scale *
                    (1.0 - transmittance),
                applied);
}

#endif

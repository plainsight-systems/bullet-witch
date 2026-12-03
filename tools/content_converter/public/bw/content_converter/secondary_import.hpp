#ifndef BW_CONTENT_CONVERTER_SECONDARY_IMPORT_HPP
#define BW_CONTENT_CONVERTER_SECONDARY_IMPORT_HPP

#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/character_import.hpp"
#include "bw/physics/secondary_asset.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: a costume's exported secondary motion rig
// (`out/PWn/export/secondary.json`, schema bw.secondary version 1) read
// into the secondary payload (bw/physics/secondary_asset.hpp), and that
// payload's encoder. Pure: bytes and the costume's imported skeleton in,
// the payload's data or a named failure out.
//
// Contract.
//   1. import_secondary(json, asset, skeleton) admits exactly the schema's
//      keys at every level, each typed, every number finite: a key missing,
//      unknown or of another type, a value out of its range, a name that
//      resolves to nothing, or a stated count, formula text or derived
//      value that disagrees with the data is JsonInvalid naming its path
//      from the file root (`secondary.bodies.4.joint.parent`). `asset` is
//      the file's asset word (PW0 to PW5). A formula the file states as
//      text (the wind's mapping and exposure, the carry's scale) is
//      admitted only as the exact text this import translates. The file's
//      longitudinal bias becomes each dynamic body's applied acceleration
//      (9).
//   2. Every position, direction and rotation is changed once from the
//      export basis into the engine's (source_bases.hpp, kExportBasis); a
//      per-axis value (an inertia diagonal, the carry influence) by its
//      axes. A joint frame is turned so that its local x is the twist axis
//      and y and z the two swing axes in the engine's frame (the export's
//      third axis reversed by the basis's reflection; both swing limits are
//      symmetric). Angles become radians.
//   3. Bodies are kept in the file's node order, each joint's parent before
//      its child (a parent after it is JsonInvalid). A body's flags state a
//      render bone when its map is `render_bone`, whose name must be a bone
//      of the skeleton, and an output bone when output_bones names it.
//      Every output bone and every collider's bone must be a bone of the
//      skeleton; a root's control point must be one the skeleton holds,
//      and the root's node at bind must stand on that point's first point
//      within kRootBindTolerance metres.
//   4. Attachments and pairs name bodies by name and colliders by bone; a
//      disabled pair is stored once, a below b, in the joint index space
//      (bw/physics/secondary_asset.hpp, rule 7), sorted. A dynamic body's
//      mass capsule gives its mass, centre of mass and inertia and its one
//      contact sphere its contact; its collider bits are the colliders it
//      names, which must be exactly its contact mask's; a root names none
//      and has no contact mask. The enabled pairs must be exactly the
//      dynamic bodies with their collider bits' colliders, the disabled
//      pairs every other pair of places, and every constrained pair among
//      the disabled. Every dynamic body's contact radius is the stated
//      sphere radius; every enabled pair's bind clearance, from the cooked
//      floats, is at least the stated clearance less kClearanceTolerance
//      metres, and their least is the stated least within it. A collider's
//      radius is the shrunk one and its source radius the source's.
//   5. The damping's per-step coefficients must equal (1 - exp(-d h)) / h
//      for the file's decay rate d and step h within a relative
//      kCoefficientTolerance; the payload stores d alone, so a consumer
//      computes the coefficient for its own step.
//   6. encode_secondary_asset(data, failure) writes the payload, names in
//      body then collider order in the string table, then the base bone's
//      when data.base_bone is not empty, and runs the decoder
//      over it; failure.error is the decoder's SecondaryAssetError and
//      index its record on a refusal, and nothing is returned.
//   7. The wind. The file's wind section is the original's driver and
//      mapping, which the game's wind driver takes from the payload's wind
//      record (bw/game/wind/wind_driver.hpp); its squared mapping and its
//      per-link exposure term are not translated. Every dynamic body is
//      moved by the wind (kSecondaryWindEnabled), with the wind scale
//      velocity_to_acceleration * wind_exposure_scale_m * mass /
//      kWindUnitScale, computed in double and rounded to float: the force
//      a unit of wind speed puts on the body, so that its push per unit
//      speed is the original's velocity_to_acceleration times its
//      exposure scale (0.1 of its link's length). wind_seed is the 32-bit
//      FNV-1a hash of the asset word.
//   8. The carry. The rig simulates in its character's space
//      (SecondarySpace::Component, no base bone) with no external force.
//      The file's carry moves a chain's history with its head by the
//      retained fraction r = 1 - q i per engine axis, i the influence and
//      q = 0.7 f + 0.5 its scale, while the head moves by its whole
//      displacement, so every update leaves the part c = q i of the head's
//      move behind relative to the head, at constant speed as much as
//      under acceleration. The payload states that carry as a continuous
//      mean approximation, a sustained relative-motion drive: its linear
//      acceleration scale A is c at the noise's mean (f = 0.5, q = 0.85)
//      and its linear velocity scale V the decay rate d times c, each per
//      axis (V computed in double, rounded to float), so a character at
//      constant velocity v feels -V v and one accelerating at a also
//      -A a; the drive does not end when the acceleration does. The
//      applied acceleration clamp is kAppliedAccelerationClamp m s^-2 per
//      axis, which the file does not state. The approximation leaves out:
//      q varying with the noise (and the term its change makes), each
//      chain's own animated control point or head translation (the push
//      takes the character's one motion; a head's own animated motion
//      reaches its chain through its joints, unscaled), the file's world
//      axes when the character tilts (the push scales along the
//      character's axes), the file's bypass of the first update, and its
//      geometric correction with velocity feedback, stitch and helpers.
//      The wind (7) is a different driver and stands in for none of it.
//   9. The longitudinal bias. Each dynamic body's applied acceleration
//      (bw/physics/secondary_asset.hpp) is its longitudinal_bias_m_s2 along
//      the unit segment from its parent's origin to its own at bind, turned
//      into its bind frame (frame Body), computed in double and rounded to
//      float; zero for a bias of 0. A nonzero bias with a segment of no
//      length is JsonInvalid at that path. The file's bias is a constant
//      push along the segment; the original's update of it from the moving
//      segment, and that update's order and first value, are left out.
//
// Core guidelines read: I.1, E.27, Con.5.
namespace bw::content_converter {

inline constexpr double kRootBindTolerance = 1.0e-5;
inline constexpr double kCoefficientTolerance = 1.0e-6;
// Contract 4: float rounding of the cooked frames and shapes, a micrometre.
inline constexpr double kClearanceTolerance = 1.0e-6;
// Contract 8: the applied acceleration clamp, m s^-2, per axis; the export
// states none.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/AnimGraphRuntime/Private/BoneControllers/AnimNode_RigidBody.cpp:193 (10000
// cm s^-2)
inline constexpr float kAppliedAccelerationClamp = 100.0F;

struct SecondaryBodyData {
  std::string name{};
  physics::SecondaryBodyRecord record{};
};
struct SecondaryColliderData {
  std::string name{};
  physics::SecondaryColliderRecord record{};
};
struct SecondaryAssetData {
  // The parameters; its counts, offsets and string size are the encoder's.
  physics::SecondaryPayloadHeader parameters{};
  std::vector<SecondaryBodyData> bodies{};
  std::vector<SecondaryColliderData> colliders{};
  std::vector<physics::SecondaryAttachmentRecord> attachments{};
  std::vector<physics::SecondaryPairRecord> disabled_pairs{};
  // The base bone's name, empty unless the space is BaseBone.
  std::string base_bone{};
};

struct SecondaryImport {
  SecondaryAssetData data{};
  ImportFailure failure{};
};

[[nodiscard]] SecondaryImport import_secondary(std::span<const std::byte> json,
                                               std::string_view asset,
                                               const SkeletonAssetData& skeleton);

[[nodiscard]] std::vector<std::byte> encode_secondary_asset(const SecondaryAssetData& data,
                                                            EncodeFailure& failure);

} // namespace bw::content_converter

#endif

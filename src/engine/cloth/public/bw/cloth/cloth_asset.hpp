#ifndef BW_CLOTH_CLOTH_ASSET_HPP
#define BW_CLOTH_CLOTH_ASSET_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the cloth payload of a cooked asset and its reader
// (docs/architecture/cloth.md, "Content cloth reads"; docs/architecture/
// content.md, "Asset kinds", Cloth): one model's garment as a simulation
// mesh, one a model that has a garment. It holds the simulation's
// constants, the particles with their bind place, their limits and the
// bone weights that give their animated place, the triangles between
// them, each particle's tethers, the reference bone and the id of the
// bodies asset the cloth collides with. What the step does with it is
// simulation.hpp's; the converter writes it
// (bw/content_converter/cloth_conversion.hpp). The model's mesh names its
// cloth (bw/rendering/geometry/mesh_asset.hpp, rule 8), and the mesh's
// rendered vertices follow the particles through their binding (rule 15).
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAsset/Source/ChaosClothAsset/Public/ChaosClothAsset/
// CollectionClothFacade.h:111-124, 204-221 (a simulation vertex holds a position, a normal,
// bone indices and weights, and its tethers; the render data is kept apart)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Source/Runtime/ClothingSystemRuntimeCommon/Public/ClothPhysicalMeshData.h:115-117 (a
// simulated vertex carries bone weights only to give its animated position)
//
// Units are metres, seconds and kilograms; model space, y up.
//
// Layout, little-endian, every record trivially copyable with no padding,
// read by copy: ClothPayloadHeader at 0, which holds the constants; then,
// at the offsets it names, each a multiple of 16 from the payload start:
// particle_count particle records, triangle_count triangle records,
// particle_count tether records (record i is particle i's), and the string
// table (bytes, no terminators).
//   ClothConstantsRecord, 124 bytes, the floats, the four words, then the
//   wind:
//     0  gravity f32[3]          the garment's, m/s^2, world axes
//     12 density                 0.35 kg/m^2
//     16 min_particle_mass       0.0001 kg
//     20 edge_stiffness          1
//     24 bending_stiffness       1
//     28 area_stiffness          1
//     32 buckling_ratio          0.5
//     36 buckling_stiffness      0.9
//     40 tether_stiffness        1
//     44 tether_scale            1
//     48 damping                 the garment's, on a 1/60 s base
//     52 collision_thickness     0.01 m
//     56 friction                0.8
//     60 drag                    0.035
//     64 lift                    0.035
//     68 air_density             1.225 kg/m^3
//     72 linear_velocity_scale f32[3]
//                                the garment's, per world axis
//     84 linear_velocity_noise_slope
//                                the garment's
//     88 linear_velocity_noise_offset
//                                the garment's: the share of the reference
//                                bone's translation along axis a the cloth
//                                does not follow is linear_velocity_scale[a]
//                                * (slope * noise + offset), noise the
//                                step's (simulation.hpp, step 2)
//     92 angular_velocity_scale  0.75
//     96 iterations u32          1
//     100 max_iterations u32     6
//     104 substeps u32           1
//     108 reference_bone u32     the skeleton bone of simulation.hpp, step 2
//     112 wind f32[3]            the cloth's own wind, m/s, world axes: a
//                                velocity added to the step's wind
//                                (simulation.hpp, step 5); the converter
//                                writes the description's `cloth_wind`
//   The values beside each field are what the converter writes: the
//   garment's are its description's `garment` block, converted
//   (bw/content_converter/conversion.hpp, "Cloth and bodies"); the others
//   the defaults of the property nodes of the current authoring path, with
//   the source's centimetres given in metres. Decode checks none of the
//   values, only rule 10.
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Plugins/ChaosCloth/Source/ChaosCloth/Public/ChaosCloth/ChaosClothConfig.h:362-370
//   (a cloth's own gravity), 406-492 (the linear velocity scale a vector, in world, component
//   or reference-bone space)
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//   ChaosClothingSimulationSolver.cpp:1184-1199 (World space takes the translation as it is)
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Private/
//   ChaosClothAsset/SimulationDefaultConfigNode.cpp:20-84
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//   ChaosClothingSimulationConfig.cpp:53-259
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Plugins/ChaosCloth/Source/ChaosCloth/Public/ChaosCloth/ChaosClothConfig.h:99, 120,
//   133, 183, 201-219, 225-231, 289-298, 318, 344, 370, 413, 446
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Source/Runtime/Experimental/Chaos/Private/Chaos/SoftsEvolution.cpp:406-426
//   (iterations 1, at most 6, substeps 1)
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/PBDBendingConstraintsBase.h:243-337
//   (buckling stiffness 0.9 at ratio 0.5)
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Source/Runtime/Experimental/Chaos/Public/Chaos/VelocityField.h:228-260 (air density
//   1.225, drag and lift 0.035)
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
//   ChaosClothingSimulationSolver.cpp:1409-1437 (minimum particle mass 0.0001)
//   Source: Unreal Engine, f45729c0b6f0,
//   Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Public/
//   ChaosClothAsset/SimulationAerodynamicsConfigNode.h:25-47 (a cloth's own wind velocity,
//   m/s, world space by default, 0 by default)
//   The bending as hinge-angle elements and the maximum of 6 iterations
//   are the property nodes' defaults; that read names the node headers
//   with no line, so they carry no citation here.
//   ClothParticleRecord, 112 bytes:
//     0   bind_position f32[3]   model space, the bind pose
//     12  bind_normal f32[3]     unit
//     24  max_distance f32       radius of the sphere about the animated
//                                position the particle stays within
//     28  backstop_distance f32
//     32  backstop_radius f32    0: no backstop
//     36  bones u32[8]           skeleton bones
//     68  weights f32[8]         a slot of weight 0 is unused
//     100 collision_thickness f32
//                                metres: the particle's height h against
//                                the body-surface collider (simulation.hpp,
//                                step 7g; bw/content_converter/
//                                cloth_conversion.hpp, rule 17)
//     104 reserved u32[2], 0
//   ClothTriangleRecord, 12 bytes: three particle indices u32.
//   ClothTetherRecord, 32 bytes: particles u32[4], each a kinematic
//     particle or kNoTether; lengths f32[4], the reference length of the
//     tether in the same slot.
//   The string table holds the bodies id.
//
// Terms. A particle is kinematic when its max distance is under
// kKinematicMaxDistance (is_kinematic), and dynamic otherwise. A piece is a
// set of particles connected through triangles, a particle with no
// triangle a piece of its own.
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosCloth/Source/ChaosCloth/Private/ChaosCloth/
// ChaosClothingSimulationCloth.cpp:287-301 (kinematic under 0.1, the source's centimetres)
// Source: Unreal Engine, f45729c0b6f0,
// Engine/Plugins/ChaosClothAssetDataflowNodes/Source/ChaosClothAssetDataflowNodes/Public/
// ChaosClothAsset/SimulationMaxDistanceConfigNode.h:17-39
//
// Contract (decode_cloth_asset refuses a payload that breaks a rule below
// and names a broken rule; with several broken, which one is named is not
// promised; a payload that decodes satisfies all of these):
//   1. The header fits; every section is 16-aligned and ends within the
//      payload (HeaderTruncated, SectionMisaligned, SectionOutOfBounds);
//      particle_count is at most kMaxClothParticles (SectionOutOfBounds).
//   2. Every particle index of a triangle or a tether is below
//      particle_count (IndexOutOfRange, index the triangle, or the
//      particle whose tether it is).
//   3. Each particle's eight weights are each at least 0 and sum to 1
//      within 0.0001 (WeightsInvalid, index the particle).
//   4. Each particle's bind normal is a unit vector, its length within
//      0.0001 of 1 (NormalNotUnit, index the particle).
//   5. No triangle names one particle twice or has an area of 0 at the
//      bind positions (TriangleDegenerate, index the triangle).
//   6. No particle's max distance, backstop distance, backstop radius or
//      collision thickness is below 0 (MapValueNegative, index the
//      particle).
//   7. The bodies id is a non-empty slice of the string table that
//      validates as an asset id (BodiesIdInvalid): the bodies asset the
//      cloth collides with (bodies_asset.hpp). The converter states it;
//      nothing derives it from the model's name.
//   8. Tethers (TetherInvalid, index the particle): a kinematic particle
//      has no tether, and every tether of a dynamic particle names a
//      kinematic particle; each used tether's length is finite and at least
//      0; a slot of kNoTether is unused.
//   9. Every piece holds at least one kinematic particle (PieceNotHeld,
//      index the piece's lowest particle).
//  10. The constants are ones the step is defined for (ConstantsInvalid):
//      every float of the constants is finite, gravity included;
//      iterations at least 1 and max_iterations at least iterations;
//      substeps 1, the only count the step is built for; damping at least
//      0 and below 1; density and min_particle_mass above 0; every
//      stiffness, the buckling ratio, the angular velocity scale and each
//      linear velocity scale within 0 to 1; the noise slope and offset at
//      least 0 and each linear velocity scale times their sum at most 1,
//      so the share carried, 1 - scale * (slope * noise + offset), is
//      within 0 to 1 for every noise in 0 to 1; tether_scale above 0;
//      collision_thickness, friction, drag, lift and air_density at least
//      0.
//  11. Each particle's bind position is finite (PositionInvalid, index the
//      particle).
//   Bone indices and the reference bone are not checked against a
//   skeleton here; the scene checks them against the model's skeleton
//   (bw/rendering/model_scene.hpp, contract 1f).
//   The converter writes the triangles of one layer, consistently wound
//   (bw/content_converter/cloth_conversion.hpp); decode does not check
//   that.
//
// Core guidelines read: SL.con.3 (every offset and count checked before a
// read), I.1 (the view is a function of the bytes alone).
namespace bw::cloth {
static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint32_t kMaxClothParticles = 65535;
inline constexpr std::uint32_t kMaxParticleInfluences = 8;
inline constexpr std::uint32_t kMaxTethers = 4;
inline constexpr std::uint32_t kNoTether = 0xFFFFFFFFU;
// 0.1 of the source's centimetres.
inline constexpr float kKinematicMaxDistance = 0.001F;

[[nodiscard]] constexpr bool is_kinematic(float max_distance) noexcept {
  return max_distance < kKinematicMaxDistance;
}

struct ClothConstantsRecord {
  std::array<float, 3> gravity{};
  float density{};
  float min_particle_mass{};
  float edge_stiffness{};
  float bending_stiffness{};
  float area_stiffness{};
  float buckling_ratio{};
  float buckling_stiffness{};
  float tether_stiffness{};
  float tether_scale{};
  float damping{};
  float collision_thickness{};
  float friction{};
  float drag{};
  float lift{};
  float air_density{};
  std::array<float, 3> linear_velocity_scale{};
  float linear_velocity_noise_slope{};
  float linear_velocity_noise_offset{};
  float angular_velocity_scale{};
  std::uint32_t iterations{};
  std::uint32_t max_iterations{};
  // Not built: substeps above 1 (simulation.hpp, step 3). The converter
  // writes 1 for every garment (the constants table above), so no cooked
  // cloth reaches it.
  std::uint32_t substeps{};
  std::uint32_t reference_bone{};
  std::array<float, 3> wind{};
};
static_assert(sizeof(ClothConstantsRecord) == 124);
static_assert(std::is_trivially_copyable_v<ClothConstantsRecord>);

struct ClothPayloadHeader {
  ClothConstantsRecord constants{};
  std::uint32_t particle_count{};
  std::uint32_t triangle_count{};
  std::uint32_t string_bytes{};
  std::uint32_t particles_offset{};
  std::uint32_t triangles_offset{};
  std::uint32_t tethers_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t bodies_id_offset{};
  std::uint32_t bodies_id_length{};
};
static_assert(sizeof(ClothPayloadHeader) == 160);
static_assert(std::is_trivially_copyable_v<ClothPayloadHeader>);

struct ClothParticleRecord {
  std::array<float, 3> bind_position{};
  std::array<float, 3> bind_normal{};
  float max_distance{};
  float backstop_distance{};
  float backstop_radius{};
  std::array<std::uint32_t, kMaxParticleInfluences> bones{};
  std::array<float, kMaxParticleInfluences> weights{};
  float collision_thickness{};
  std::array<std::uint32_t, 2> reserved{};
};
static_assert(sizeof(ClothParticleRecord) == 112);
static_assert(std::is_trivially_copyable_v<ClothParticleRecord>);

struct ClothTriangleRecord {
  std::array<std::uint32_t, 3> particles{};
};
static_assert(sizeof(ClothTriangleRecord) == 12);

struct ClothTetherRecord {
  std::array<std::uint32_t, kMaxTethers> particles{kNoTether, kNoTether, kNoTether, kNoTether};
  std::array<float, kMaxTethers> lengths{};
};
static_assert(sizeof(ClothTetherRecord) == 32);
static_assert(std::is_trivially_copyable_v<ClothTetherRecord>);

enum class ClothAssetError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  IndexOutOfRange,
  WeightsInvalid,
  NormalNotUnit,
  TriangleDegenerate,
  MapValueNegative,
  BodiesIdInvalid,
  TetherInvalid,
  PieceNotHeld,
  ConstantsInvalid,
  PositionInvalid,
};

struct ClothAssetFailure {
  ClothAssetError error{ClothAssetError::None};
  // The particle or triangle concerned, or 0.
  std::uint32_t index{};
};

// A validated view over payload bytes the caller keeps alive.
class ClothAssetView {
public:
  ClothAssetView() = default;
  [[nodiscard]] const ClothConstantsRecord& constants() const noexcept { return header_.constants; }
  [[nodiscard]] std::uint32_t particle_count() const noexcept { return header_.particle_count; }
  [[nodiscard]] std::uint32_t triangle_count() const noexcept { return header_.triangle_count; }
  // Preconditions: the index is below the matching count; tether(i) is
  // particle i's.
  [[nodiscard]] ClothParticleRecord particle(std::uint32_t index) const noexcept;
  [[nodiscard]] ClothTriangleRecord triangle(std::uint32_t index) const noexcept;
  [[nodiscard]] ClothTetherRecord tether(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view bodies_id() const noexcept;

private:
  friend ClothAssetFailure decode_cloth_asset(std::span<const std::byte>, ClothAssetView&) noexcept;
  std::span<const std::byte> payload_{};
  ClothPayloadHeader header_{};
};

// Fills `view` and returns None, or returns a failure and leaves `view`
// unspecified.
[[nodiscard]] ClothAssetFailure decode_cloth_asset(std::span<const std::byte> payload,
                                                   ClothAssetView& view) noexcept;

} // namespace bw::cloth

#endif

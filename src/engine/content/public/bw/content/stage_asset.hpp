#ifndef BW_CONTENT_STAGE_ASSET_HPP
#define BW_CONTENT_STAGE_ASSET_HPP

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <type_traits>

// Responsibility: the stage package payload of a cooked asset
// (docs/architecture/content.md, "Asset kinds", Stage): one stage variant,
// `stage.<namespace>.<variant>`, as the game loads it: the meshes it
// draws, each placed instance of them with its transform in the engine's
// frame, its sky, its reflection captures and environment sets, its collision pieces,
// the gimmicks it keeps resident without drawing or colliding with, its
// visibility class distances, its stage number and its spawn and
// inspection places. The converter
// writes it (bw/content_converter/stage_import.hpp); the game's stage
// policy reads it (bw/game/stage/stage_package.hpp). Nothing here loads
// another asset: every dependency is named by id and loaded by the caller.
//
// Layout, little-endian, records read by copy. StagePayloadHeader at 0;
// then, each at an offset that is a multiple of 16 from the payload start,
// in this order: the mesh records, the instance records, the collision
// records, the preload records, the capture records, the environment
// records, the mesh volume
// records, the volume records, the draw volume words, the clip records, the
// gimmick records, the gimmick part records, the gimmick clip records, the
// resident collision records and the string table (bytes, no terminators).
// Padding is zero.
//
// Contract (decode refuses a payload that breaks a rule below and names a
// broken rule; with several broken, which one is named is not promised):
//   1. The header fits; every section is 16-aligned, in the order above,
//      and inside the payload.
//   2. Every string slice (a record's offset and length) is non-empty and
//      inside the string table; the bytes are not validated as ids here,
//      the loader validates each when it loads it.
//   3. Every instance names a mesh below mesh_count and a kind of
//      StageInstanceKind; every transform float is finite.
//   4. sky_state is a StageSkyState. With None, sky_mesh is kNoStageMesh;
//      otherwise sky_mesh is below mesh_count and no instance names it:
//      the sky is drawn camera-relative, never as a placed instance.
//      sky_transform is finite.
//   5. Captures (CaptureInvalid, index the capture). capture_count is at
//      least 1. Capture 0 is the stage's default, shape None: what a point
//      inside no other capture takes. Every other capture's shape is Sphere
//      or Box, in priority order (capture 1 first). Every capture's
//      cube_state is a StageCubeState: a Cube capture names a cube id, a
//      Black one names none (offset and length 0) and carries its colour.
//      Its environment is below environment_count, or kNoStageEnvironment
//      when environment_count is 0. Its transform and extent are finite: a
//      Box's rows 0 to 2 are its x, y and z axes in the engine frame, each
//      of unit length and at right angles to the others within 1e-3, row 3
//      its centre, and its extent its three half extents, each above 0; a
//      Sphere's rows 0 to 2 are the identity, row 3 its centre, and its
//      extent (radius, 0, 0) with the radius above 0; capture 0's
//      transform and extent are zero. source_region and source_row name
//      where the capture came from, for a trace to read; nothing selects
//      by them, and any value is valid: source_region is the region id the
//      stage's source gives the capture's volume, a two's-complement 32-bit
//      integer (capture 0, which no volume holds, carries the region -1
//      that selects the default), and source_row the source's environment
//      row that region selects, or kNoStageSourceRow when the source has
//      no rows. Every reserved word is zero.
//   6. class_distance_state is 0 (the stage authors no distances: its
//      meshes have no visibility volumes, and nothing is culled by class)
//      or 1 (the three distances are finite and positive). Class 0's
//      cutoff is the selected environment's camera_far.
//   7. Every reserved word is zero.
//   8. Visibility volumes. There is one mesh volume record per mesh, in
//      mesh order. Its volume range [first_volume, first_volume +
//      volume_count) lies inside the volume records and its draw range
//      [first_draw, first_draw + draw_count) inside the draw volume words;
//      volume_count and draw_count are both zero (a mesh with no volumes:
//      every draw of it is drawn) or both above zero. Each draw volume word
//      is a draw's volume reference: its low 24 bits the id of one volume
//      record of its mesh's range, its high byte a visibility class below
//      kStageVisibilityClasses. Every volume's centre and radius are finite
//      and the radius is not negative (VolumeInvalid, index the mesh).
//      A mesh's draw range holds one word per draw of the mesh, in draw
//      order; the decoder cannot see the mesh, and whoever draws it checks
//      the count.
//   9. Every clip record is a string slice (StringInvalid, as 2): the id
//      of a material clip the stage plays, looping, from the stage's load.
//  10. Gimmicks (GimmickInvalid, index the gimmick). Each gimmick record's
//      name is a string slice; its skeleton is a string slice or empty
//      (offset and length 0); its collisions [first_collision,
//      first_collision + collision_count) lie inside the resident
//      collision records; its parts
//      [first_part, first_part + part_count) lie inside the part records,
//      each part naming a preload below preload_count and a joint; its
//      clips [first_clip, first_clip + clip_count) lie inside the gimmick
//      clip records, each a string slice; a gimmick with clips has a
//      skeleton and every part's joint is below kStageMaxGimmickJoints or
//      is kStageGimmickBlendPart.
//  11. spawn_state is a StageSpawnState (SpawnInvalid).
//  12. Every resident collision record is a string slice (StringInvalid,
//      as 2): the id of a collision asset of a model the stage keeps
//      resident, one per hit definition the model publishes.
//  13. inspection_state is 0 or 1; with 0, inspection_eye and
//      inspection_target are zero (SpawnInvalid).
//  14. Environments (EnvironmentInvalid, index the environment). Every
//      field is finite; light_direction has unit length within 1e-3;
//      camera_far is above 0; light_illuminance, sky_luminance,
//      fog_inscattering, content_luminance, fog_density, fog_height_falloff,
//      fog_start_distance, fog_cutoff_distance and bloom_intensity are not
//      negative; fog_max_opacity is 0 to 1; exposure_min_ev100 is at most
//      exposure_max_ev100; colour_gamma is above 0. source_block is the
//      index, in the source's keyed list of environment blocks, of the
//      block the set was made from, for a trace to read; any value is
//      valid.
// The mesh records name every mesh the package draws: the instances' and
// the sky's. A preload record names a mesh loaded with its materials and
// textures and never drawn or collided with until the game starts it
// (docs/architecture/scene.md, the stage's gimmicks). A resident
// collision is loaded with the stage and never met by a query until the
// game starts the gimmick that names it; one no gimmick names stays a
// resident definition. A gimmick is one resident model: its part meshes
// (preloads, each rigid on a joint of its skeleton), its collisions and
// its motion clips, all resident and none of them drawn or met by a query
// before the game starts the gimmick's slot: before that no instance of it
// exists.
// stage_number is the number the stage's name gives (ten times its third
// character's digit plus its fourth's: "st06" and "st06_boss" are 6).
// A volume's centre is in its mesh's space, engine frame, metres: a mesh
// placed at the identity (terrain) has it in stage space.
// Transforms are the engine's row-vector 4x4 (bw/math/matrix/matrix4.hpp)
// with its fourth column, (0, 0, 0, 1), dropped: rows 0 to 2 the
// rotation-scale part and row 3 the translation, three floats a row, in
// the engine's frame, metres. The sky's transform is its authored
// rotation and height; the camera's position is added to its translation
// each frame, and nothing else is.
// A capture is a volume a point is inside of (a sphere, the sphere's
// surface included; a box, its faces included) and what it gives a point
// inside it: a cube (or one colour) for reflections and an environment set
// for the view whose camera is inside it. Which capture a point takes is
// the scene's rule (bw/rendering/scene/reflection_capture.hpp): the first
// in priority order that holds it, else capture 0. An environment set is the
// generic light, fog and exposure of a stage at one place: one
// directional light (the direction it travels and its illuminance, lux, on
// a surface facing it), a sky of one luminance in every direction (cd/m2),
// exponential height fog (inscattering colour, cd/m2; density at
// fog_height and its falloff with height, per metre; the distance it
// starts at and the distance beyond which nothing is fogged, 0 for none;
// its largest opacity), the camera's far plane and the exposure: the
// compensation in stops, the EV100 range the meter may follow, and the
// grade's gamma and bloom intensity (bw/rendering/postprocess/grade.hpp);
// and the luminance, cd/m2 per channel, of one content unit of light (an
// emissive, the sky, a capture's cube or colour), which stands with the
// light, sky and fog values in front of the exposure meter.
// The accessors of a decoded view view the payload's bytes, which outlive
// the view.
//
// Core guidelines read: SL.con.3, C.183, E.27, I.1 (as collision_payload.hpp).
namespace bw::content {

static_assert(std::endian::native == std::endian::little);

inline constexpr std::uint32_t kNoStageMesh = 0xFFFFFFFFU;
inline constexpr std::uint32_t kStageTransformFloats = 12;
// A draw volume word: the volume id in the low bits, the class above.
inline constexpr std::uint32_t kStageVolumeIdBits = 24;
inline constexpr std::uint32_t kStageVolumeIdMask = (1U << kStageVolumeIdBits) - 1U;
inline constexpr std::uint32_t kStageVisibilityClasses = 4;
// A gimmick part's joint is an index into its skeleton, below this, or
// kStageGimmickBlendPart for a blend mesh, which follows the skeleton's
// joints by its vertices' weights.
inline constexpr std::uint32_t kStageMaxGimmickJoints = 256;
inline constexpr std::uint32_t kStageGimmickBlendPart = 0xFFFFFFFFU;
// A capture's environment when the stage has no environment set.
inline constexpr std::uint32_t kNoStageEnvironment = 0xFFFFFFFFU;
// A capture's source_row when the stage's source has no environment rows.
inline constexpr std::uint32_t kNoStageSourceRow = 0xFFFFFFFFU;

// A u32 in the file, as are the two enumerations below.
enum class StageInstanceKind : std::uint8_t {
  // A terrain piece, in stage space at the identity.
  Terrain = 1,
  // One part of a placed background object, at its body's matrix.
  Part = 2,
  // A blend mesh of a placed object.
  Blend = 3,
  // A baked mesh of a placed object, in stage space at the identity.
  Baked = 4,
};

enum class StageSkyState : std::uint8_t {
  // The authored no-sky state: nothing is drawn behind the stage.
  None = 0,
  // The namespace's own sky.
  Local = 1,
  // The sky of another namespace, the one the stage's script names.
  Shared = 2,
};

enum class StageCubeState : std::uint8_t {
  // A cube texture asset, by id.
  Cube = 1,
  // The default cube: one colour on every face (the stage names no cube
  // for this capture).
  Black = 2,
};

// Rule 5: a capture's volume. A u32 in the file.
enum class StageCaptureShape : std::uint8_t {
  // Capture 0: the stage's default, no volume.
  None = 0,
  Sphere = 1,
  Box = 2,
};

// Rule 11: where the player's spawn comes from.
enum class StageSpawnState : std::uint8_t {
  // The stage's script places the player at `spawn`.
  Script = 1,
  // No script places the player (an authored preview package): `spawn`
  // is never read, and the game places the player by its unscripted
  // preview policy (bw/game/stage/stage_package.hpp, contract 6b).
  Unscripted = 2,
};

struct StagePayloadHeader {
  std::uint32_t mesh_count{};
  std::uint32_t instance_count{};
  std::uint32_t collision_count{};
  std::uint32_t preload_count{};
  std::uint32_t capture_count{};
  std::uint32_t string_bytes{};
  std::uint32_t meshes_offset{};
  std::uint32_t instances_offset{};
  std::uint32_t collisions_offset{};
  std::uint32_t preloads_offset{};
  std::uint32_t captures_offset{};
  std::uint32_t strings_offset{};
  std::uint32_t sky_state{};
  std::uint32_t sky_mesh{kNoStageMesh};
  std::array<float, kStageTransformFloats> sky_transform{};
  std::uint32_t class_distance_state{};
  // Visibility classes 1, 2 and 3, metres (class 0 is the camera's far
  // distance).
  std::array<float, 3> class_distances{};
  // The player's spawn, engine frame, metres, and the facing the script
  // passes, degrees as stored.
  std::array<float, 3> spawn{};
  float spawn_facing_degrees{};
  // An authored inspection camera: its eye and the point it looks at,
  // engine frame (rule 13).
  std::array<float, 3> inspection_eye{};
  std::array<float, 3> inspection_target{};
  std::uint32_t volume_count{};
  std::uint32_t draw_volume_count{};
  std::uint32_t clip_count{};
  std::uint32_t mesh_volumes_offset{};
  std::uint32_t volumes_offset{};
  std::uint32_t draw_volumes_offset{};
  std::uint32_t clips_offset{};
  std::uint32_t stage_number{};
  std::uint32_t spawn_state{};
  std::uint32_t gimmick_count{};
  std::uint32_t gimmick_part_count{};
  std::uint32_t gimmick_clip_count{};
  std::uint32_t gimmicks_offset{};
  std::uint32_t gimmick_parts_offset{};
  std::uint32_t gimmick_clips_offset{};
  std::uint32_t resident_collision_count{};
  std::uint32_t resident_collisions_offset{};
  // Rule 13: 1 when the stage authors its inspection view (the eye and
  // target above), 0 when it authors none (both zero).
  std::uint32_t inspection_state{};
  // Rule 14: the environment sets.
  std::uint32_t environment_count{};
  std::uint32_t environments_offset{};
  std::array<std::uint32_t, 4> reserved{};
};
static_assert(sizeof(StagePayloadHeader) == 256);
static_assert(std::is_trivially_copyable_v<StagePayloadHeader>);

struct StageStringRecord {
  std::uint32_t offset{};
  std::uint32_t length{};
};
static_assert(sizeof(StageStringRecord) == 8);

struct StageInstanceRecord {
  std::uint32_t mesh{};
  std::uint32_t kind{};
  std::array<float, kStageTransformFloats> transform{};
};
static_assert(sizeof(StageInstanceRecord) == 56);
static_assert(std::is_trivially_copyable_v<StageInstanceRecord>);

// Rule 5: one reflection capture and the environment set it gives.
struct StageCaptureRecord {
  std::uint32_t shape{};
  std::uint32_t cube_state{};
  StageStringRecord cube{};
  std::array<float, 4> colour{};
  std::uint32_t environment{};
  std::uint32_t source_region{};
  std::uint32_t source_row{};
  std::uint32_t reserved{};
  std::array<float, kStageTransformFloats> transform{};
  std::array<float, 3> extent{};
  std::uint32_t reserved_last{};
};
static_assert(sizeof(StageCaptureRecord) == 112);
static_assert(std::is_trivially_copyable_v<StageCaptureRecord>);

// Rule 14: one environment set, engine frame, metres.
struct StageEnvironmentRecord {
  std::array<float, 3> light_direction{};
  float camera_far{};
  std::array<float, 3> light_illuminance{};
  float fog_density{};
  std::array<float, 3> sky_luminance{};
  float fog_height_falloff{};
  std::array<float, 3> fog_inscattering{};
  float fog_height{};
  float fog_start_distance{};
  float fog_cutoff_distance{};
  float fog_max_opacity{};
  float exposure_compensation{};
  float exposure_min_ev100{};
  float exposure_max_ev100{};
  float colour_gamma{};
  float bloom_intensity{};
  std::array<float, 3> content_luminance{};
  std::uint32_t source_block{};
};
static_assert(sizeof(StageEnvironmentRecord) == 112);
static_assert(std::is_trivially_copyable_v<StageEnvironmentRecord>);

// Rule 8: one per mesh.
struct StageMeshVolumeRecord {
  std::uint32_t first_volume{};
  std::uint32_t volume_count{};
  std::uint32_t first_draw{};
  std::uint32_t draw_count{};
};
static_assert(sizeof(StageMeshVolumeRecord) == 16);
static_assert(std::is_trivially_copyable_v<StageMeshVolumeRecord>);

// Rule 8: a bounding sphere a mesh's draws are culled by.
struct StageVolumeRecord {
  std::uint32_t id{};
  float radius{};
  std::array<float, 3> centre{};
  std::uint32_t reserved{};
};
static_assert(sizeof(StageVolumeRecord) == 24);
static_assert(std::is_trivially_copyable_v<StageVolumeRecord>);

// Rule 10: one gimmick of the stage, its game slot and its resident
// definitions.
struct StageGimmickRecord {
  StageStringRecord name{};
  // Its resident collisions, in the model's hit order.
  std::uint32_t first_collision{};
  std::uint32_t collision_count{};
  StageStringRecord skeleton{};
  // The gimmick slot _StartGimmick names.
  std::uint32_t slot{};
  std::uint32_t first_part{};
  std::uint32_t part_count{};
  std::uint32_t first_clip{};
  std::uint32_t clip_count{};
  std::uint32_t reserved{};
};
static_assert(sizeof(StageGimmickRecord) == 48);
static_assert(std::is_trivially_copyable_v<StageGimmickRecord>);

// Rule 10: a gimmick part mesh (a preload) and the joint it is rigid on.
struct StageGimmickPartRecord {
  std::uint32_t preload{};
  std::uint32_t joint{};
};
static_assert(sizeof(StageGimmickPartRecord) == 8);

enum class StagePayloadError : std::uint8_t {
  None,
  HeaderTruncated,
  SectionMisaligned,
  SectionOutOfBounds,
  StringInvalid,
  InstanceInvalid,
  SkyInvalid,
  CaptureInvalid,
  ClassDistanceInvalid,
  ReservedNotZero,
  VolumeInvalid,
  GimmickInvalid,
  SpawnInvalid,
  EnvironmentInvalid,
};

struct StagePayloadFailure {
  StagePayloadError error{StagePayloadError::None};
  // The record concerned for StringInvalid, InstanceInvalid,
  // CaptureInvalid, VolumeInvalid (the mesh), GimmickInvalid and
  // EnvironmentInvalid; 0 otherwise.
  std::uint32_t index{};
  [[nodiscard]] bool ok() const noexcept { return error == StagePayloadError::None; }
};

class StagePayloadView {
public:
  StagePayloadView() = default;
  [[nodiscard]] const StagePayloadHeader& header() const noexcept { return header_; }
  // Preconditions: index below the matching count.
  [[nodiscard]] std::string_view mesh(std::uint32_t index) const noexcept;
  [[nodiscard]] StageInstanceRecord instance(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view collision(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view preload(std::uint32_t index) const noexcept;
  [[nodiscard]] StageCaptureRecord capture(std::uint32_t index) const noexcept;
  [[nodiscard]] StageEnvironmentRecord environment(std::uint32_t index) const noexcept;
  [[nodiscard]] StageMeshVolumeRecord mesh_volumes(std::uint32_t mesh) const noexcept;
  [[nodiscard]] StageVolumeRecord volume(std::uint32_t index) const noexcept;
  [[nodiscard]] std::uint32_t draw_volume(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view clip(std::uint32_t index) const noexcept;
  [[nodiscard]] StageGimmickRecord gimmick(std::uint32_t index) const noexcept;
  [[nodiscard]] StageGimmickPartRecord gimmick_part(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view gimmick_clip(std::uint32_t index) const noexcept;
  [[nodiscard]] std::string_view resident_collision(std::uint32_t index) const noexcept;
  // The text of a string record of a decoded view.
  [[nodiscard]] std::string_view text(const StageStringRecord& record) const noexcept;

private:
  friend StagePayloadFailure decode_stage_payload(std::span<const std::byte>,
                                                  StagePayloadView&) noexcept;
  std::span<const std::byte> payload_{};
  StagePayloadHeader header_{};
};

[[nodiscard]] StagePayloadFailure decode_stage_payload(std::span<const std::byte> payload,
                                                       StagePayloadView& view) noexcept;

} // namespace bw::content

#endif

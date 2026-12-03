// The stage package payload's decoder and its view's accessors
// (bw/content/stage_asset.hpp).
#include "bw/content/stage_asset.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace bw::content {
namespace {

constexpr std::uint64_t kSectionAlignment = 16;

StagePayloadFailure failure(StagePayloadError error, std::uint32_t index = 0) {
  return StagePayloadFailure{error, index};
}

template <class T> T read_at(std::span<const std::byte> payload, std::uint64_t offset) noexcept {
  T value{};
  std::memcpy(&value, payload.data() + offset, sizeof(T));
  return value;
}

bool finite(std::span<const float> values) noexcept {
  for (const float v : values) {
    if (!std::isfinite(v)) {
      return false;
    }
  }
  return true;
}

bool string_valid(const StageStringRecord& s, std::uint32_t bytes) noexcept {
  return s.length != 0U && std::uint64_t{s.offset} + s.length <= bytes;
}

bool known_kind(std::uint32_t kind) noexcept {
  return kind >= static_cast<std::uint32_t>(StageInstanceKind::Terrain) &&
         kind <= static_cast<std::uint32_t>(StageInstanceKind::Baked);
}

// Rule 5's tolerance on a box's axes: unit length and right angles.
constexpr float kAxisTolerance = 1e-3F;

float dot3(const std::array<float, kStageTransformFloats>& t, std::size_t a,
           std::size_t b) noexcept {
  // a and b are below 3, so every index is below 9.
  // NOLINTBEGIN(cppcoreguidelines-pro-bounds-constant-array-index)
  return (t[a * 3] * t[b * 3]) + (t[(a * 3) + 1] * t[(b * 3) + 1]) +
         (t[(a * 3) + 2] * t[(b * 3) + 2]);
  // NOLINTEND(cppcoreguidelines-pro-bounds-constant-array-index)
}

bool capture_valid(const StageCaptureRecord& c, std::uint32_t index,
                   const StagePayloadHeader& h) noexcept {
  const bool cube = c.cube_state == static_cast<std::uint32_t>(StageCubeState::Cube) &&
                    string_valid(c.cube, h.string_bytes);
  const bool black = c.cube_state == static_cast<std::uint32_t>(StageCubeState::Black) &&
                     c.cube.offset == 0U && c.cube.length == 0U && finite(c.colour);
  const bool environment = h.environment_count == 0U ? c.environment == kNoStageEnvironment
                                                     : c.environment < h.environment_count;
  const bool reserved = c.reserved == 0U && c.reserved_last == 0U;
  if ((!cube && !black) || !environment || !reserved || !finite(c.transform) || !finite(c.extent)) {
    return false;
  }
  const bool zero_shape =
      std::all_of(c.transform.begin(), c.transform.end(), [](float v) { return v == 0.0F; }) &&
      std::all_of(c.extent.begin(), c.extent.end(), [](float v) { return v == 0.0F; });
  if (index == 0U) {
    return c.shape == static_cast<std::uint32_t>(StageCaptureShape::None) && zero_shape;
  }
  if (c.shape == static_cast<std::uint32_t>(StageCaptureShape::Sphere)) {
    constexpr std::array<float, 9> kIdentity{1.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 1.0F};
    return std::equal(kIdentity.begin(), kIdentity.end(), c.transform.begin()) &&
           c.extent[0] > 0.0F && c.extent[1] == 0.0F && c.extent[2] == 0.0F;
  }
  if (c.shape != static_cast<std::uint32_t>(StageCaptureShape::Box) || !(c.extent[0] > 0.0F) ||
      !(c.extent[1] > 0.0F) || !(c.extent[2] > 0.0F)) {
    return false;
  }
  for (std::size_t a = 0; a < 3; ++a) {
    for (std::size_t b = a; b < 3; ++b) {
      const float expected = a == b ? 1.0F : 0.0F;
      if (std::fabs(dot3(c.transform, a, b) - expected) > kAxisTolerance) {
        return false;
      }
    }
  }
  return true;
}

bool environment_valid(const StageEnvironmentRecord& e) noexcept {
  const std::array<float, 25> all{
      e.light_direction[0],   e.light_direction[1],    e.light_direction[2],
      e.camera_far,           e.light_illuminance[0],  e.light_illuminance[1],
      e.light_illuminance[2], e.fog_density,           e.sky_luminance[0],
      e.sky_luminance[1],     e.sky_luminance[2],      e.fog_height_falloff,
      e.fog_inscattering[0],  e.fog_inscattering[1],   e.fog_inscattering[2],
      e.fog_height,           e.fog_start_distance,    e.fog_cutoff_distance,
      e.fog_max_opacity,      e.exposure_compensation, e.exposure_min_ev100,
      e.exposure_max_ev100,   e.colour_gamma,          e.bloom_intensity,
      e.content_luminance[0]};
  if (!finite(all) || !finite(e.content_luminance)) {
    return false;
  }
  const float length = std::sqrt((e.light_direction[0] * e.light_direction[0]) +
                                 (e.light_direction[1] * e.light_direction[1]) +
                                 (e.light_direction[2] * e.light_direction[2]));
  const auto not_negative = [](std::span<const float> values) {
    return std::all_of(values.begin(), values.end(), [](float v) { return v >= 0.0F; });
  };
  return std::fabs(length - 1.0F) <= kAxisTolerance && e.camera_far > 0.0F &&
         not_negative(e.light_illuminance) && not_negative(e.sky_luminance) &&
         not_negative(e.fog_inscattering) && not_negative(e.content_luminance) &&
         e.fog_density >= 0.0F && e.fog_height_falloff >= 0.0F && e.fog_start_distance >= 0.0F &&
         e.fog_cutoff_distance >= 0.0F && e.bloom_intensity >= 0.0F && e.fog_max_opacity >= 0.0F &&
         e.fog_max_opacity <= 1.0F && e.exposure_min_ev100 <= e.exposure_max_ev100 &&
         e.colour_gamma > 0.0F;
}

} // namespace

StagePayloadFailure decode_stage_payload(std::span<const std::byte> payload,
                                         StagePayloadView& view) noexcept {
  view = StagePayloadView{};
  if (payload.size() < sizeof(StagePayloadHeader)) {
    return failure(StagePayloadError::HeaderTruncated);
  }
  StagePayloadHeader h{};
  std::memcpy(&h, payload.data(), sizeof(h));
  // Rule 1: each section aligned, after the one before, inside the payload.
  const std::array<std::pair<std::uint32_t, std::uint64_t>, 15> sections{{
      {h.meshes_offset, std::uint64_t{h.mesh_count} * sizeof(StageStringRecord)},
      {h.instances_offset, std::uint64_t{h.instance_count} * sizeof(StageInstanceRecord)},
      {h.collisions_offset, std::uint64_t{h.collision_count} * sizeof(StageStringRecord)},
      {h.preloads_offset, std::uint64_t{h.preload_count} * sizeof(StageStringRecord)},
      {h.captures_offset, std::uint64_t{h.capture_count} * sizeof(StageCaptureRecord)},
      {h.environments_offset, std::uint64_t{h.environment_count} * sizeof(StageEnvironmentRecord)},
      {h.mesh_volumes_offset, std::uint64_t{h.mesh_count} * sizeof(StageMeshVolumeRecord)},
      {h.volumes_offset, std::uint64_t{h.volume_count} * sizeof(StageVolumeRecord)},
      {h.draw_volumes_offset, std::uint64_t{h.draw_volume_count} * sizeof(std::uint32_t)},
      {h.clips_offset, std::uint64_t{h.clip_count} * sizeof(StageStringRecord)},
      {h.gimmicks_offset, std::uint64_t{h.gimmick_count} * sizeof(StageGimmickRecord)},
      {h.gimmick_parts_offset,
       std::uint64_t{h.gimmick_part_count} * sizeof(StageGimmickPartRecord)},
      {h.gimmick_clips_offset, std::uint64_t{h.gimmick_clip_count} * sizeof(StageStringRecord)},
      {h.resident_collisions_offset,
       std::uint64_t{h.resident_collision_count} * sizeof(StageStringRecord)},
      {h.strings_offset, h.string_bytes},
  }};
  std::uint64_t end = sizeof(StagePayloadHeader);
  for (const auto& [offset, size] : sections) {
    if (offset % kSectionAlignment != 0U) {
      return failure(StagePayloadError::SectionMisaligned);
    }
    if (offset < end || offset + size > payload.size()) {
      return failure(StagePayloadError::SectionOutOfBounds);
    }
    end = offset + size;
  }
  for (const std::uint32_t word : h.reserved) {
    if (word != 0U) {
      return failure(StagePayloadError::ReservedNotZero);
    }
  }
  // Rule 2: the string slices.
  const auto strings_valid = [&](std::uint32_t offset,
                                 std::uint32_t count) -> std::optional<std::uint32_t> {
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto s = read_at<StageStringRecord>(
          payload, offset + (std::uint64_t{i} * sizeof(StageStringRecord)));
      if (!string_valid(s, h.string_bytes)) {
        return i;
      }
    }
    return std::nullopt;
  };
  for (const auto& [offset, count] :
       {std::pair{h.meshes_offset, h.mesh_count}, std::pair{h.collisions_offset, h.collision_count},
        std::pair{h.preloads_offset, h.preload_count}, std::pair{h.clips_offset, h.clip_count},
        std::pair{h.gimmick_clips_offset, h.gimmick_clip_count},
        std::pair{h.resident_collisions_offset, h.resident_collision_count}}) {
    if (const std::optional<std::uint32_t> bad = strings_valid(offset, count)) {
      return failure(StagePayloadError::StringInvalid, *bad);
    }
  }
  // Rules 3 and 4.
  for (std::uint32_t i = 0; i < h.instance_count; ++i) {
    const auto r = read_at<StageInstanceRecord>(
        payload, h.instances_offset + (std::uint64_t{i} * sizeof(StageInstanceRecord)));
    if (r.mesh >= h.mesh_count || !known_kind(r.kind) || !finite(r.transform) ||
        (h.sky_mesh != kNoStageMesh && r.mesh == h.sky_mesh)) {
      return failure(StagePayloadError::InstanceInvalid, i);
    }
  }
  const bool sky_none = h.sky_state == static_cast<std::uint32_t>(StageSkyState::None);
  const bool sky_drawn = h.sky_state == static_cast<std::uint32_t>(StageSkyState::Local) ||
                         h.sky_state == static_cast<std::uint32_t>(StageSkyState::Shared);
  if ((!sky_none && !sky_drawn) || (sky_none && h.sky_mesh != kNoStageMesh) ||
      (sky_drawn && h.sky_mesh >= h.mesh_count) || !finite(h.sky_transform)) {
    return failure(StagePayloadError::SkyInvalid);
  }
  // Rule 5.
  if (h.capture_count < 1U) {
    return failure(StagePayloadError::CaptureInvalid);
  }
  for (std::uint32_t i = 0; i < h.capture_count; ++i) {
    const auto c = read_at<StageCaptureRecord>(
        payload, h.captures_offset + (std::uint64_t{i} * sizeof(StageCaptureRecord)));
    if (!capture_valid(c, i, h)) {
      return failure(StagePayloadError::CaptureInvalid, i);
    }
  }
  // Rule 14.
  for (std::uint32_t i = 0; i < h.environment_count; ++i) {
    const auto e = read_at<StageEnvironmentRecord>(
        payload, h.environments_offset + (std::uint64_t{i} * sizeof(StageEnvironmentRecord)));
    if (!environment_valid(e)) {
      return failure(StagePayloadError::EnvironmentInvalid, i);
    }
  }
  // Rule 6.
  const bool distances = h.class_distance_state == 1U && finite(h.class_distances) &&
                         h.class_distances[0] > 0.0F && h.class_distances[1] > 0.0F &&
                         h.class_distances[2] > 0.0F;
  if (h.class_distance_state != 0U && !distances) {
    return failure(StagePayloadError::ClassDistanceInvalid);
  }
  // Rule 8.
  for (std::uint32_t m = 0; m < h.mesh_count; ++m) {
    const auto r = read_at<StageMeshVolumeRecord>(
        payload, h.mesh_volumes_offset + (std::uint64_t{m} * sizeof(StageMeshVolumeRecord)));
    const bool empty = r.volume_count == 0U && r.draw_count == 0U;
    const bool held = r.volume_count != 0U && r.draw_count != 0U &&
                      std::uint64_t{r.first_volume} + r.volume_count <= h.volume_count &&
                      std::uint64_t{r.first_draw} + r.draw_count <= h.draw_volume_count;
    if (!empty && !held) {
      return failure(StagePayloadError::VolumeInvalid, m);
    }
    for (std::uint32_t v = 0; v < r.volume_count; ++v) {
      const auto volume = read_at<StageVolumeRecord>(
          payload,
          h.volumes_offset + (std::uint64_t{r.first_volume + v} * sizeof(StageVolumeRecord)));
      if (!finite(volume.centre) || !std::isfinite(volume.radius) || volume.radius < 0.0F) {
        return failure(StagePayloadError::VolumeInvalid, m);
      }
      if (volume.reserved != 0U) {
        return failure(StagePayloadError::ReservedNotZero);
      }
    }
    for (std::uint32_t d = 0; d < r.draw_count; ++d) {
      const auto word =
          read_at<std::uint32_t>(payload, h.draw_volumes_offset + (std::uint64_t{r.first_draw + d} *
                                                                   sizeof(std::uint32_t)));
      bool named = (word >> kStageVolumeIdBits) < kStageVisibilityClasses;
      bool found = false;
      for (std::uint32_t v = 0; named && !found && v < r.volume_count; ++v) {
        found =
            read_at<std::uint32_t>(payload, h.volumes_offset + (std::uint64_t{r.first_volume + v} *
                                                                sizeof(StageVolumeRecord))) ==
            (word & kStageVolumeIdMask);
      }
      named = named && found;
      if (!named) {
        return failure(StagePayloadError::VolumeInvalid, m);
      }
    }
  }
  // Rule 10.
  const auto empty_or_valid = [&h](const StageStringRecord& r) {
    return (r.offset == 0U && r.length == 0U) || string_valid(r, h.string_bytes);
  };
  for (std::uint32_t g = 0; g < h.gimmick_count; ++g) {
    const auto r = read_at<StageGimmickRecord>(
        payload, h.gimmicks_offset + (std::uint64_t{g} * sizeof(StageGimmickRecord)));
    if (r.reserved != 0U) {
      return failure(StagePayloadError::ReservedNotZero);
    }
    bool valid =
        string_valid(r.name, h.string_bytes) && empty_or_valid(r.skeleton) &&
        std::uint64_t{r.first_collision} + r.collision_count <= h.resident_collision_count &&
        std::uint64_t{r.first_part} + r.part_count <= h.gimmick_part_count &&
        std::uint64_t{r.first_clip} + r.clip_count <= h.gimmick_clip_count &&
        (r.clip_count == 0U || r.skeleton.length != 0U);
    for (std::uint32_t p = 0; valid && p < r.part_count; ++p) {
      const auto part = read_at<StageGimmickPartRecord>(
          payload, h.gimmick_parts_offset +
                       (std::uint64_t{r.first_part + p} * sizeof(StageGimmickPartRecord)));
      valid = part.preload < h.preload_count &&
              (part.joint < kStageMaxGimmickJoints || part.joint == kStageGimmickBlendPart);
    }
    if (!valid) {
      return failure(StagePayloadError::GimmickInvalid, g);
    }
  }
  // Rules 11 and 13.
  const bool spawn_known = h.spawn_state == static_cast<std::uint32_t>(StageSpawnState::Script) ||
                           h.spawn_state == static_cast<std::uint32_t>(StageSpawnState::Unscripted);
  const bool no_view = std::all_of(h.inspection_eye.begin(), h.inspection_eye.end(),
                                   [](float v) { return v == 0.0F; }) &&
                       std::all_of(h.inspection_target.begin(), h.inspection_target.end(),
                                   [](float v) { return v == 0.0F; });
  const bool view_known = h.inspection_state == 1U || (h.inspection_state == 0U && no_view);
  if (!spawn_known || !view_known) {
    return failure(StagePayloadError::SpawnInvalid);
  }
  view.payload_ = payload;
  view.header_ = h;
  return {};
}

std::string_view StagePayloadView::text(const StageStringRecord& record) const noexcept {
  if (record.length == 0U) {
    return {};
  }
  const auto* base =
      reinterpret_cast<const char*>(payload_.data() + header_.strings_offset + record.offset);
  return {base, record.length};
}

std::string_view StagePayloadView::mesh(std::uint32_t index) const noexcept {
  return text(read_at<StageStringRecord>(
      payload_, header_.meshes_offset + (std::uint64_t{index} * sizeof(StageStringRecord))));
}

StageInstanceRecord StagePayloadView::instance(std::uint32_t index) const noexcept {
  return read_at<StageInstanceRecord>(
      payload_, header_.instances_offset + (std::uint64_t{index} * sizeof(StageInstanceRecord)));
}

std::string_view StagePayloadView::collision(std::uint32_t index) const noexcept {
  return text(read_at<StageStringRecord>(
      payload_, header_.collisions_offset + (std::uint64_t{index} * sizeof(StageStringRecord))));
}

std::string_view StagePayloadView::preload(std::uint32_t index) const noexcept {
  return text(read_at<StageStringRecord>(
      payload_, header_.preloads_offset + (std::uint64_t{index} * sizeof(StageStringRecord))));
}

StageCaptureRecord StagePayloadView::capture(std::uint32_t index) const noexcept {
  return read_at<StageCaptureRecord>(
      payload_, header_.captures_offset + (std::uint64_t{index} * sizeof(StageCaptureRecord)));
}

StageEnvironmentRecord StagePayloadView::environment(std::uint32_t index) const noexcept {
  return read_at<StageEnvironmentRecord>(
      payload_,
      header_.environments_offset + (std::uint64_t{index} * sizeof(StageEnvironmentRecord)));
}

StageMeshVolumeRecord StagePayloadView::mesh_volumes(std::uint32_t mesh) const noexcept {
  return read_at<StageMeshVolumeRecord>(payload_,
                                        header_.mesh_volumes_offset +
                                            (std::uint64_t{mesh} * sizeof(StageMeshVolumeRecord)));
}

StageVolumeRecord StagePayloadView::volume(std::uint32_t index) const noexcept {
  return read_at<StageVolumeRecord>(
      payload_, header_.volumes_offset + (std::uint64_t{index} * sizeof(StageVolumeRecord)));
}

std::uint32_t StagePayloadView::draw_volume(std::uint32_t index) const noexcept {
  return read_at<std::uint32_t>(payload_, header_.draw_volumes_offset +
                                              (std::uint64_t{index} * sizeof(std::uint32_t)));
}

std::string_view StagePayloadView::clip(std::uint32_t index) const noexcept {
  return text(read_at<StageStringRecord>(
      payload_, header_.clips_offset + (std::uint64_t{index} * sizeof(StageStringRecord))));
}

StageGimmickRecord StagePayloadView::gimmick(std::uint32_t index) const noexcept {
  return read_at<StageGimmickRecord>(
      payload_, header_.gimmicks_offset + (std::uint64_t{index} * sizeof(StageGimmickRecord)));
}

StageGimmickPartRecord StagePayloadView::gimmick_part(std::uint32_t index) const noexcept {
  return read_at<StageGimmickPartRecord>(
      payload_,
      header_.gimmick_parts_offset + (std::uint64_t{index} * sizeof(StageGimmickPartRecord)));
}

std::string_view StagePayloadView::gimmick_clip(std::uint32_t index) const noexcept {
  return text(read_at<StageStringRecord>(
      payload_, header_.gimmick_clips_offset + (std::uint64_t{index} * sizeof(StageStringRecord))));
}

std::string_view StagePayloadView::resident_collision(std::uint32_t index) const noexcept {
  return text(
      read_at<StageStringRecord>(payload_, header_.resident_collisions_offset +
                                               (std::uint64_t{index} * sizeof(StageStringRecord))));
}

} // namespace bw::content

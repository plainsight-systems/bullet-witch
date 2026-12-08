// game_host's light trace (light_trace.hpp).
#include "light_trace.hpp"

#include "frame_trace.hpp"
#include "host_failure.hpp"
#include "stage_scene.hpp"

#include "bw/content/stage_asset.hpp"
#include "bw/hosts/game_host_options.hpp"
#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/graph/declaration.hpp"
#include "bw/rendering/postprocess/exposure.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/format.hpp"
#include "bw/rendering/rhi/resources.hpp"
#include "bw/rendering/rhi/synchronization.hpp"
#include "bw/rendering/scene/fixture_light.hpp"
#include "bw/rendering/shaders/parameter_block.hpp"
#include "bw/rendering/stage_scene.hpp"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace bw::hosts {
namespace {

namespace rhi = bw::rhi;

constexpr std::size_t kSceneColor = 0;
constexpr std::size_t kFactor = 1;
constexpr std::size_t kAdapted = 2;
constexpr std::size_t kHistogram = 3;
constexpr std::array<std::string_view, 4> kReadbackNames{
    "light trace scene colour", "light trace pre-exposure", "light trace adapted exposure",
    "light trace histogram"};
// Each histogram bucket is a low and a carry word (exposure.hpp, contract 11).
constexpr std::uint64_t kHistogramBytes = std::uint64_t{postprocess::kHistogramBuckets} * 8U;
// The largest finite half, the bound the forward pass writes scene colour
// under (bw/postprocess/pre_exposure.hlsli), as its bits.
constexpr std::uint16_t kHalfMaxBits = 0x7BFFU;

// A half's bits as the float it is, exactly: every half is a float.
float float_of_half(std::uint16_t bits) noexcept {
  const std::uint32_t sign = (std::uint32_t{bits} & 0x8000U) << 16U;
  const std::uint32_t exponent = (std::uint32_t{bits} >> 10U) & 0x1FU;
  const std::uint32_t mantissa = std::uint32_t{bits} & 0x3FFU;
  if (exponent == 0U) {
    // Zero or subnormal: mantissa * 2^-24, exact in a float.
    const float magnitude = std::ldexp(static_cast<float>(mantissa), -24);
    return sign != 0U ? -magnitude : magnitude;
  }
  if (exponent == 0x1FU) {
    return std::bit_cast<float>(sign | 0x7F800000U | (mantissa << 13U));
  }
  return std::bit_cast<float>(sign | ((exponent + 112U) << 23U) | (mantissa << 13U));
}

std::string text_of(const shaders::Float3& v) {
  const std::array<float, 3> a{v.x, v.y, v.z};
  return trace::numbers(a);
}

std::string text_of(const std::array<float, 3>& v) { return trace::numbers(v); }

std::string bits_of(float value) {
  std::ostringstream out;
  out << "\"0x" << std::hex << std::bit_cast<std::uint32_t>(value) << '"';
  return out.str();
}

// The block's lit fields and scales as uploaded (fixture_light.hpp).
std::string block_text(const scene::FixtureLight& b) {
  std::ostringstream out;
  out << "{\"direction\":" << text_of(b.direction) << ",\"color\":" << text_of(b.color)
      << ",\"ambient\":" << text_of(b.ambient)
      << ",\"environment_color\":" << text_of(b.environment_color)
      << ",\"environment_mode\":" << b.environment_mode
      << ",\"content_luminance\":" << text_of(b.content_luminance)
      << ",\"fog_density\":" << trace::number(b.fog_density)
      << ",\"fog_inscattering\":" << text_of(b.fog_inscattering)
      << ",\"fog_height_falloff\":" << trace::number(b.fog_height_falloff)
      << ",\"fog_height\":" << trace::number(b.fog_height)
      << ",\"fog_start_distance\":" << trace::number(b.fog_start_distance)
      << ",\"fog_cutoff_distance\":" << trace::number(b.fog_cutoff_distance)
      << ",\"fog_min_transmittance\":" << trace::number(b.fog_min_transmittance)
      << ",\"capture_count\":" << b.capture_count
      << ",\"scales\":{\"baked\":" << text_of(b.precomputed_indirect_scale)
      << ",\"direct\":" << trace::number(b.direct_lighting_scale)
      << ",\"ambient\":" << trace::number(b.sky_light_scale)
      << ",\"reflection\":" << trace::number(b.reflection_scale)
      << ",\"emissive\":" << trace::number(b.emissive_scale)
      << ",\"sky\":" << trace::number(b.background_scale)
      << ",\"fog_inscattering\":" << trace::number(b.fog_inscattering_scale)
      << ",\"fog_transmittance\":" << trace::number(b.fog_transmittance_scale) << "}}";
  return out.str();
}

// Every field of an environment set as the package records it.
std::string environment_text(const content::StageEnvironmentRecord& e) {
  std::ostringstream out;
  out << "{\"light_direction\":" << text_of(e.light_direction)
      << ",\"camera_far\":" << trace::number(e.camera_far)
      << ",\"light_illuminance\":" << text_of(e.light_illuminance)
      << ",\"fog_density\":" << trace::number(e.fog_density)
      << ",\"sky_luminance\":" << text_of(e.sky_luminance)
      << ",\"fog_height_falloff\":" << trace::number(e.fog_height_falloff)
      << ",\"fog_inscattering\":" << text_of(e.fog_inscattering)
      << ",\"fog_height\":" << trace::number(e.fog_height)
      << ",\"fog_start_distance\":" << trace::number(e.fog_start_distance)
      << ",\"fog_cutoff_distance\":" << trace::number(e.fog_cutoff_distance)
      << ",\"fog_max_opacity\":" << trace::number(e.fog_max_opacity)
      << ",\"exposure_compensation\":" << trace::number(e.exposure_compensation)
      << ",\"exposure_min_ev100\":" << trace::number(e.exposure_min_ev100)
      << ",\"exposure_max_ev100\":" << trace::number(e.exposure_max_ev100)
      << ",\"colour_gamma\":" << trace::number(e.colour_gamma)
      << ",\"bloom_intensity\":" << trace::number(e.bloom_intensity)
      << ",\"content_luminance\":" << text_of(e.content_luminance)
      << ",\"source_block\":" << e.source_block << '}';
  return out.str();
}

float texel(const std::vector<std::byte>& copy) {
  float value = 0.0F;
  std::memcpy(&value, copy.data(), sizeof(value));
  return value;
}

bool write_file(const std::filesystem::path& path, std::span<const char> bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  out.close();
  if (!out) {
    std::cerr << "game_host: the light trace cannot write " << path.string() << '\n';
    return false;
  }
  return true;
}

bool write_text(const std::filesystem::path& path, const std::string& text) {
  return write_file(path, std::span<const char>(text.data(), text.size()));
}

} // namespace

rendering::LightComponents light_components_of(std::uint32_t mask) noexcept {
  const auto on = [mask](std::uint32_t bit) { return (mask & (1U << bit)) != 0U ? 1.0F : 0.0F; };
  rendering::LightComponents components{};
  components.direct_lighting = on(0);
  components.precomputed_indirect = {on(1), on(1), on(1)};
  components.sky_light = on(2);
  components.reflection = on(3);
  components.emissive = on(4);
  components.background = on(5);
  components.fog_inscattering = on(6);
  components.fog_transmittance = on(7);
  return components;
}

bool LightTrace::open(rhi::Device& device, const std::filesystem::path& directory) {
  directory_ = directory;
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  if (error) {
    std::cerr << "game_host: the light trace directory " << directory.string()
              << " cannot be made: " << error.message() << '\n';
    return false;
  }
  for (std::size_t r = 0; r < readbacks_.size(); ++r) {
    rhi::GpuFenceResult fence = device.create_fence(kReadbackNames.at(r));
    if (!fence.ok()) {
      fail("light trace fence creation", fence.error(), fence.detail());
      return false;
    }
    readbacks_.at(r).fence = std::move(fence.value());
  }
  return true;
}

// Each fence has no write pending: it is new, its last write was waited on
// by read, or the frame that recorded it was dropped before the write.
bool LightTrace::mark(rhi::Device& device, graph::FrameGraph& graph, const StageScene& scene) {
  const StageScene::LightFrame& frame = scene.light_frame;
  rhi::TextureDescription colour{};
  colour.extent = rhi::Extent3{frame.size.width, frame.size.height, 1};
  colour.format = postprocess::kSceneColorFormat;
  rhi::TextureDescription texel_description{};
  texel_description.extent = rhi::Extent3{1, 1, 1};
  texel_description.format = postprocess::kExposureFormat;
  scene_layout_ = rhi::staging_layout(colour, 0);
  const std::array<std::uint64_t, 4> sizes{
      scene_layout_.total_bytes, rhi::staging_layout(texel_description, 0).total_bytes,
      rhi::staging_layout(texel_description, 0).total_bytes, kHistogramBytes};
  for (std::size_t r = 0; r < readbacks_.size(); ++r) {
    Readback& readback = readbacks_.at(r);
    if (readback.staging.get() == nullptr || readback.staging->size() != sizes.at(r)) {
      readback.staging.reset();
      rhi::StagingBufferResult staging =
          device.create_staging_buffer(sizes.at(r), kReadbackNames.at(r));
      if (!staging.ok()) {
        fail("light trace staging buffer creation", staging.error(), staging.detail());
        return false;
      }
      readback.staging = std::move(staging.value());
    }
    readback.bytes = sizes.at(r);
    readback.fence->reset();
  }
  const graph::BufferHandle histogram = postprocess::exposure_histogram(scene.chain.exposure);
  graph.mark_readback(frame.scene_color,
                      graph::ReadBack{readbacks_.at(kSceneColor).staging.get(),
                                      readbacks_.at(kSceneColor).fence.get(), 0});
  graph.mark_readback(
      frame.post.exposure.pre_exposure.factor,
      graph::ReadBack{readbacks_.at(kFactor).staging.get(), readbacks_.at(kFactor).fence.get(), 0});
  graph.mark_readback(frame.post.exposure.adapted,
                      graph::ReadBack{readbacks_.at(kAdapted).staging.get(),
                                      readbacks_.at(kAdapted).fence.get(), 0});
  graph.mark_readback(histogram, graph::ReadBack{readbacks_.at(kHistogram).staging.get(),
                                                 readbacks_.at(kHistogram).fence.get(), 0});
  marked_ = true;
  read_ = false;
  return true;
}

void LightTrace::dropped() noexcept { marked_ = false; }

bool LightTrace::read(rhi::Device& device) {
  if (!marked_) {
    return true;
  }
  marked_ = false;
  for (Readback& readback : readbacks_) {
    rhi::StagingLockResult locked =
        device.lock_staging(*readback.staging, *readback.fence, rhi::WaitPolicy::Block);
    if (!locked.ok()) {
      fail("locking the light trace's staging buffer", locked.error(), locked.detail());
      return false;
    }
    const std::span<const std::byte> bytes = locked.value().bytes;
    readback.copy.assign(bytes.begin(),
                         bytes.begin() + static_cast<std::ptrdiff_t>(readback.bytes));
    if (device.unlock_staging(*readback.staging) != rhi::StagingError::None) {
      std::cerr << "game_host: unlocking the light trace's staging buffer failed\n";
      return false;
    }
  }
  read_ = true;
  return true;
}

bool LightTrace::write(std::string_view mark, const StageScene& scene) const {
  if (!read_) {
    std::cerr << "game_host: the light trace has no readback for the mark " << mark << '\n';
    return false;
  }
  const StageScene::LightFrame& frame = scene.light_frame;
  const float factor = texel(readbacks_.at(kFactor).copy);
  const float adapted = texel(readbacks_.at(kAdapted).copy);

  // Scene colour: the halves as floats, the clamped and non-finite pixels,
  // and the largest light.
  const std::uint32_t width = scene_layout_.width;
  const std::uint32_t height = scene_layout_.height;
  std::vector<float> values(std::size_t{width} * height * 4U);
  std::uint64_t clamped = 0;
  std::uint64_t non_finite = 0;
  const std::vector<std::byte>& colour = readbacks_.at(kSceneColor).copy;
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      bool at_max = false;
      bool bad = false;
      for (std::uint32_t c = 0; c < 4U; ++c) {
        std::uint16_t bits = 0;
        std::memcpy(&bits,
                    colour.data() + (std::size_t{y} * scene_layout_.row_pitch) +
                        (std::size_t{x} * 8U) + (std::size_t{c} * 2U),
                    sizeof(bits));
        const float value = float_of_half(bits);
        values[(((std::size_t{y} * width) + x) * 4U) + c] = value;
        if (c < 3U) {
          at_max = at_max || (bits & 0x7FFFU) == kHalfMaxBits;
          bad = bad || !std::isfinite(value);
        }
      }
      clamped += at_max ? 1U : 0U;
      non_finite += bad ? 1U : 0U;
    }
  }
  const std::string name(mark);
  if (!write_file(directory_ / (name + ".scene_color.f32"),
                  std::span<const char>(reinterpret_cast<const char*>(values.data()),
                                        values.size() * sizeof(float)))) {
    return false;
  }
  std::ostringstream sidecar;
  sidecar << "{\"width\":" << width << ",\"height\":" << height
          << ",\"layout\":\"RGBA float32 little-endian, rows top first, each value the "
             "scene colour half as stored, exactly\",\"pre_exposure\":"
          << trace::number(factor) << ",\"pre_exposure_bits\":" << bits_of(factor)
          << ",\"light\":\"value / pre_exposure, cd/m2\",\"clamp_value\":65504"
          << ",\"clamped_pixels\":" << clamped << ",\"non_finite_pixels\":" << non_finite << "}\n";
  if (!write_text(directory_ / (name + ".scene_color.json"), sidecar.str())) {
    return false;
  }

  // The histogram as read back, and the meter derived from it.
  std::array<float, postprocess::kHistogramBuckets> histogram{};
  std::ostringstream raw;
  raw << '[';
  const std::vector<std::byte>& words = readbacks_.at(kHistogram).copy;
  for (std::uint32_t i = 0; i < postprocess::kHistogramBuckets; ++i) {
    std::array<std::uint32_t, 2> pair{};
    std::memcpy(pair.data(), words.data() + (std::size_t{i} * 8U), sizeof(pair));
    histogram.at(i) = postprocess::histogram_bucket_value(pair[0], pair[1]);
    raw << (i == 0U ? "" : ",") << '[' << pair[0] << ',' << pair[1] << ']';
  }
  raw << ']';
  const postprocess::Grade& grade = frame.grade;
  const float average =
      postprocess::windowed_average_luminance(histogram, grade.exposure_min_ev100);
  const float target = postprocess::target_exposure(
      average, grade.exposure_compensation, grade.exposure_min_ev100, grade.exposure_max_ev100);
  postprocess::AdaptationInputs adaptation{};
  adaptation.previous_exposure = factor;
  adaptation.average_luminance = average;
  adaptation.compensation_stops = grade.exposure_compensation;
  adaptation.delta_seconds = frame.delta_seconds;
  adaptation.reset = frame.reset;
  adaptation.min_ev100 = grade.exposure_min_ev100;
  adaptation.max_ev100 = grade.exposure_max_ev100;
  const float predicted = postprocess::adapt_exposure(adaptation);

  const content::StagePayloadView& view = scene.package.view;
  std::ostringstream out;
  out << "{\"mark\":\"" << name << "\",\"stage\":\"" << scene.stage_asset << "\""
      << ",\"size\":[" << frame.size.width << ',' << frame.size.height << ']'
      << ",\"eye_capture\":" << frame.capture;
  // The captures and their sources (stage_asset.hpp, rule 5).
  out << ",\"captures\":[";
  for (std::uint32_t c = 0; c < view.header().capture_count; ++c) {
    const content::StageCaptureRecord capture = view.capture(c);
    out << (c == 0U ? "" : ",") << "{\"index\":" << c << ",\"shape\":" << capture.shape
        << ",\"cube_state\":" << capture.cube_state << ",\"cube\":\""
        << (capture.cube_state == static_cast<std::uint32_t>(content::StageCubeState::Cube)
                ? std::string(view.text(capture.cube))
                : std::string())
        << "\",\"colour\":" << trace::numbers(capture.colour) << ",\"environment\":"
        << (capture.environment == content::kNoStageEnvironment
                ? std::string("null")
                : std::to_string(capture.environment))
        << ",\"source_region\":" << static_cast<std::int32_t>(capture.source_region)
        << ",\"source_row\":"
        << (capture.source_row == content::kNoStageSourceRow ? std::string("null")
                                                             : std::to_string(capture.source_row))
        << '}';
  }
  out << "],\"environment_sources\":[";
  for (std::uint32_t e = 0; e < view.header().environment_count; ++e) {
    out << (e == 0U ? "" : ",") << view.environment(e).source_block;
  }
  out << ']';
  const content::StageCaptureRecord eye = view.capture(frame.capture);
  out << ",\"eye_environment\":"
      << (eye.environment == content::kNoStageEnvironment ? std::string("null")
                                                          : std::to_string(eye.environment));
  out << ",\"environment\":"
      << (frame.inputs.environment.has_value() ? environment_text(*frame.inputs.environment)
                                               : std::string("null"));
  out << ",\"stage_block\":" << block_text(scene.stage->blocks.fixture_light_value)
      << ",\"character_block\":" << block_text(frame.character_light);
  out << ",\"grade\":{\"exposure_compensation\":" << trace::number(grade.exposure_compensation)
      << ",\"exposure_min_ev100\":" << trace::number(grade.exposure_min_ev100)
      << ",\"exposure_max_ev100\":" << trace::number(grade.exposure_max_ev100) << ",\"gamma\":"
      << trace::numbers(
             std::array<float, 3>{grade.whole.gamma.r, grade.whole.gamma.g, grade.whole.gamma.b})
      << ",\"bloom_intensity\":" << trace::number(grade.bloom_intensity)
      << ",\"vignette\":" << trace::number(grade.vignette) << '}';
  out << ",\"vignette\":{\"intensity\":" << trace::number(grade.vignette) << ",\"aspect\":"
      << trace::number(static_cast<float>(frame.size.height) / static_cast<float>(frame.size.width))
      << ",\"uv\":\"((x + 0.5) / width, (y + 0.5) / height)\"}";
  out << ",\"exposure\":{\"fixed\":" << (scene.light_frame.fixed_exposure ? "true" : "false")
      << ",\"pre_exposure\":" << trace::number(factor)
      << ",\"pre_exposure_bits\":" << bits_of(factor)
      << ",\"grade_exposure\":" << trace::number(adapted)
      << ",\"grade_exposure_bits\":" << bits_of(adapted)
      << ",\"delta_seconds\":" << trace::number(frame.delta_seconds)
      << ",\"reset\":" << (frame.reset ? "true" : "false")
      << ",\"derived_from_histogram\":{\"metered_average\":" << trace::number(average)
      << ",\"target_exposure\":" << trace::number(target)
      << ",\"adapted_prediction\":" << trace::number(predicted) << '}'
      << ",\"histogram_raw\":" << raw.str() << ",\"histogram\":" << trace::numbers(histogram)
      << '}';
  out << ",\"scene_color\":{\"clamped_pixels\":" << clamped
      << ",\"non_finite_pixels\":" << non_finite << "}}\n";
  return write_text(directory_ / (name + ".light.json"), out.str());
}

} // namespace bw::hosts

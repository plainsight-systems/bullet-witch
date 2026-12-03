#ifndef BW_HOSTS_MACOS_LIGHT_TRACE_HPP
#define BW_HOSTS_MACOS_LIGHT_TRACE_HPP

#include "stage_scene.hpp"

#include "bw/rendering/graph/builder.hpp"
#include "bw/rendering/rhi/device.hpp"
#include "bw/rendering/rhi/lifetime.hpp"
#include "bw/rendering/rhi/synchronization.hpp"
#include "bw/rendering/stage_scene.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

// Responsibility: game_host's light trace (bw/hosts/game_host_options.hpp,
// --light-trace), a development capture of what a stage frame was lit and
// exposed with, compiled only with BW_CAPTURE_TRACE. For each frame the
// host dumps it marks four readbacks on the frame's graph after the stage
// scene declares it (graph/declaration.hpp, contract 7): scene colour as
// the forward passes left it, before bloom and the grade; the frame's
// pre-exposure texel f; the adapted texel e the grade applies; and the
// exposure histogram (bw/rendering/postprocess/exposure.hpp, contracts 6
// and 11). After the frame executes it reads them, and at the mark it
// writes:
//   <mark>.scene_color.f32   scene colour as stored, each half converted
//                            exactly to a little-endian float32, RGBA,
//                            rows top first; light = value / f (cd/m2)
//   <mark>.scene_color.json  its width, height, layout, f and the count of
//                            pixels with a channel at the largest half
//   <mark>.light.json        the capture the eye selected and its source,
//                            every capture and environment set with their
//                            source fields, the selected set as recorded,
//                            the light block as uploaded for the stage and
//                            for her, the grade the chain took, f, e, the
//                            histogram's 64 raw buckets and values, the
//                            metered average and target derived from them
//                            by exposure.hpp's functions with the adaptation
//                            they predict beside e, and the vignette's
//                            intensity, aspect and size so it can be
//                            evaluated at any pixel (tone_mapping.hpp,
//                            contract 3).
// The metered average and the target are not stored by the GPU: they are
// computed here from the read-back histogram with the functions the
// adaptation kernel follows step for step, and the trace says so.
// light_components_of(mask) is the scales a component mask names
// (game_host_options.hpp, kLightComponentNames): 1 for a set bit, 0 else.
//
// Host-private: a source of the game_host target with the trace, included
// by no test.
namespace bw::hosts {

[[nodiscard]] rendering::LightComponents light_components_of(std::uint32_t mask) noexcept;

class LightTrace {
public:
  // The four fences. False after a failure line.
  bool open(rhi::Device& device, const std::filesystem::path& directory);
  // The frame's readbacks marked on `graph`, after `scene` declared its
  // frame and before the graph compiles. False after a failure line.
  bool mark(rhi::Device& device, graph::FrameGraph& graph, const StageScene& scene);
  // The frame was not executed: nothing was read back.
  void dropped() noexcept;
  // After the frame marked executed and ended: the readbacks copied out.
  // Nothing when no frame was marked. False after a failure line.
  bool read(rhi::Device& device);
  // The mark's three files. False after a failure line.
  bool write(std::string_view mark, const StageScene& scene) const;

private:
  struct Readback {
    rhi::Ref<rhi::GpuFence> fence{};
    rhi::Ref<rhi::StagingBuffer> staging{};
    std::uint64_t bytes{};
    std::vector<std::byte> copy{};
  };
  // Scene colour, the pre-exposure texel, the adapted texel, the histogram.
  std::array<Readback, 4> readbacks_{};
  rhi::StagingLayout scene_layout_{};
  std::filesystem::path directory_{};
  bool marked_{};
  bool read_{};
};

} // namespace bw::hosts

#endif

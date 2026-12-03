#ifndef BW_DEV_VIEWER_TRACE_HPP
#define BW_DEV_VIEWER_TRACE_HPP

#include "bw/dev_viewer/script.hpp"
#include "bw/rendering/model_scene.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the development trace of --trace (bw/dev_viewer/
// script.hpp, contract 7; viewer_options.hpp): the samples and the aim a
// script's trace commands mark, read from a model scene after its frame ran
// and from the copy buffer bytes the frame read back, and the file they
// make. Compiled only with BW_CAPTURE_TRACE; private to the viewer, which
// keeps the clock and the clips and calls this. Nothing here touches the
// device: final vertices are the bytes the GPU left, through export.hpp's
// drawn_position, never computed again from the cooked mesh.
namespace bw::dev_viewer {

// What the viewer knows of a marked frame that the scene does not hold.
struct TraceFrame {
  // The --asset the scene was built from.
  std::string_view mesh_id{};
  // Contract 7's tick and the frame step it counts in.
  std::uint64_t tick{};
  double step{};
  // The ids of the sources live on the scene's layers, in layer order.
  std::vector<std::string> clips{};
  // The frame's copy buffer as read back; empty for a scene with no feed.
  std::span<const std::byte> copy{};
  // The frame's dump as the script names it; empty when it has none.
  std::string screenshot{};
};

class TraceWriter {
public:
  // Each returns the failure's text, empty on success (contract 7).
  [[nodiscard]] std::string add_sample(const TraceRequest& request,
                                       const rendering::ModelScene& scene, const TraceFrame& frame);
  // `aim` the aim's name, `point` its point as the script last gave it.
  [[nodiscard]] std::string mark_aim(TraceMark mark, std::string_view aim,
                                     const rendering::ModelScene& scene,
                                     const std::array<float, 3>& point);
  void warn(std::string text);
  // A dump frame's final-surface probe (viewer_options.hpp,
  // --surface-baseline): its screenshot, its asset and the probe's JSON
  // object.
  struct Surface {
    std::string screenshot{};
    std::string asset{};
    std::string probe{};
  };
  void add_surface(const Surface& surface);
  [[nodiscard]] std::string write(const std::filesystem::path& file) const;

private:
  std::vector<std::string> warnings_{};
  std::vector<std::string> samples_{};
  std::vector<std::string> surfaces_{};
  // The aim's name, its two halves' local matrices and the after frame's
  // other members, as JSON text; each half empty until marked.
  std::string aim_name_{};
  std::string aim_before_{};
  std::string aim_after_{};
  std::string aim_members_{};
};

} // namespace bw::dev_viewer

#endif

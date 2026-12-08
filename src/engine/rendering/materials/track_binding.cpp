#include "bw/rendering/materials/track_binding.hpp"

#include "bw/rendering/materials/material.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the out-of-line part of
// bw/rendering/materials/track_binding.hpp.
//
// Contract, with the readings the header leaves to the implementation:
//   - A track is found by a linear search of the published names, the first
//     equal name taken; a character publishes a few dozen tracks and binds a
//     handful, so no index is kept.
//   - A write goes through MaterialInstance::set_scalar, whose name add
//     checked, so it cannot fail.
//   - `changed` is cleared first, then each touched index is inserted in
//     order, once.
namespace bw::materials {

namespace {

// The value of the first published track named `name`, or no value.
[[nodiscard]] std::optional<float> published(std::span<const std::string_view> names,
                                             std::span<const float> values,
                                             std::string_view name) noexcept {
  for (std::size_t k = 0; k < names.size(); ++k) {
    if (names[k] == name) {
      return values[k];
    }
  }
  return std::nullopt;
}

void mark(std::vector<std::uint32_t>& changed, std::uint32_t index) {
  const auto at = std::lower_bound(changed.begin(), changed.end(), index);
  if (at == changed.end() || *at != index) {
    changed.insert(at, index);
  }
}

} // namespace

MaterialError TrackBindings::add(const MaterialInstance& instance, std::uint32_t index,
                                 std::string_view track, std::string_view parameter) {
  const std::optional<float> parent = instance.scalar(parameter);
  if (!parent.has_value()) {
    return MaterialError::ParameterUnknown;
  }
  bindings_.push_back(
      Binding{std::string(track), std::string(parameter), index, *parent, 0.0F, false});
  return MaterialError::None;
}

void TrackBindings::apply(std::span<const std::string_view> track_names,
                          std::span<const float> track_values,
                          std::span<MaterialInstance> instances,
                          std::vector<std::uint32_t>& changed) {
  changed.clear();
  for (Binding& binding : bindings_) {
    MaterialInstance& instance = instances[binding.instance];
    const std::optional<float> value = published(track_names, track_values, binding.track);
    if (value.has_value()) {
      if (binding.wrote && binding.written == *value) {
        continue;
      }
      static_cast<void>(instance.set_scalar(binding.parameter, *value));
      binding.written = *value;
      binding.wrote = true;
      mark(changed, binding.instance);
    } else if (binding.wrote) {
      static_cast<void>(instance.set_scalar(binding.parameter, binding.parent_value));
      binding.wrote = false;
      mark(changed, binding.instance);
    }
  }
}

} // namespace bw::materials

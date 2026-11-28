#ifndef BW_RENDERING_MATERIALS_TRACK_BINDING_HPP
#define BW_RENDERING_MATERIALS_TRACK_BINDING_HPP

#include "bw/rendering/materials/material.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the binding of animation's weight tracks to scalar
// parameters of one placed mesh's material instances
// (docs/architecture/materials.md, invariant 10 and "Parameters at
// runtime"). A mesh lists bindings, each a track name, a draw and a scalar
// parameter of that draw's material's template
// (bw/rendering/geometry/mesh_asset.hpp, rule 14); a placed instance of
// the mesh has a material instance of its own for each bound draw, made
// when it enters, and once a frame, before any pass draws, the published
// value of each bound track is written into its parameter. This header
// holds the set of bindings and the write; who owns the instances and
// their ranges in the material buffer is the caller's
// (bw/rendering/model_draw.hpp).
//
// Contract.
//   1. add(instance, index, track, parameter) binds the track of that
//      name to the scalar parameter of that name of `instance`, which the
//      caller holds at `index` of the span it passes to apply. It is
//      ParameterUnknown, with nothing bound, when the instance's template
//      declares no such scalar: a binding never fails silently into no
//      write. The instance's value at the time of add is kept as the
//      parameter's parent value.
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/Engine/Private/Animation/AnimInstance.cpp:1745-1757 (named values of
//      the pose applied to the component's material parameters after the update).
//      Omitted: that source's lookup of a material parameter by the track's
//      own name on every material of the component. A binding here names its
//      draw and its parameter, cooked with the mesh, so a track reaches one
//      parameter of one range.
//   2. apply(track_names, track_values, instances, changed), once a frame:
//      for each binding, in the order added, when a track of its name is
//      published (the first of that name, bytewise) and its value differs
//      from the one this binding last wrote, or none was written, the
//      value is written into the parameter as published, with nothing
//      added; when no track of its name is published and the binding
//      wrote a value before, the parameter is set back to its parent
//      value (this departs from the cited function, which writes nothing
//      for a curve that is absent and so leaves the last value: a clip
//      that stops here must not leave its last offset on the surface).
//      `changed` receives, ascending and each once, the index of
//      every instance a write of this call touched; in a frame whose
//      published values equal the ones last written it is empty, so no
//      block is filled. Preconditions: track_names.size() equals
//      track_values.size(); `instances` is the span add's indices refer
//      to.
//   A TrackBindings is a value; it holds no pointer into the instances.
//
// Core guidelines read: I.1, E.27, F.20, R.14. Performance guidelines
// read: GPU.1 (a block crosses to the device only in a frame its value
// changed), MEM.9.
namespace bw::materials {

class TrackBindings {
public:
  [[nodiscard]] MaterialError add(const MaterialInstance& instance, std::uint32_t index,
                                  std::string_view track, std::string_view parameter);

  void apply(std::span<const std::string_view> track_names, std::span<const float> track_values,
             std::span<MaterialInstance> instances, std::vector<std::uint32_t>& changed);

  [[nodiscard]] std::size_t size() const noexcept { return bindings_.size(); }

private:
  struct Binding {
    std::string track{};
    std::string parameter{};
    std::uint32_t instance{};
    float parent_value{};
    float written{};
    bool wrote{};
  };
  std::vector<Binding> bindings_{};
};

} // namespace bw::materials

#endif

#ifndef BW_CONTENT_CONVERTER_CLOTH_MODEL_HPP
#define BW_CONTENT_CONVERTER_CLOTH_MODEL_HPP

#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/rig_text.hpp"

#include <optional>
#include <string>
#include <string_view>

// Responsibility: conversion.hpp's "Cloth and bodies" for one model: the
// steps 1 to 14 in order over the model's mesh and skeleton as the readers
// give them, the cloth and bodies data, and the mesh's bindings and cloth
// id written. Private to the conversion driver; the
// conversion test reaches it through the converted cache.
namespace bw::content_converter {

struct ModelCloth {
  // Empty, or the reason that fails the model's mesh, cloth and bodies,
  // naming the failure and its piece or draw.
  std::string failure{};
  // The cloth and bodies assets' data, both for a model with a garment
  // triangle and neither for one with none.
  std::optional<ClothAssetData> cloth{};
  std::optional<BodiesAssetData> bodies{};
};

// Runs the steps for a model the description lists, whose
// `body_min_size` it states: the caller passes that value as
// `body_min_size`. `mesh` is written only when no failure is returned: a
// binding for each group holding a garment vertex and its cloth id
// `<mesh_id>.cloth`; its vertices' weights and its draws' bone maps are
// left as they are. The cloth names `<mesh_id>.bodies`.
[[nodiscard]] ModelCloth convert_model_cloth(const RigDescription& description, float body_min_size,
                                             const SkeletonAssetData& skeleton,
                                             std::string_view mesh_id, MeshAssetData& mesh);

} // namespace bw::content_converter

#endif

#ifndef BW_CONTENT_CONVERTER_DEV_VIEWER_ASSETS_HPP
#define BW_CONTENT_CONVERTER_DEV_VIEWER_ASSETS_HPP

#include "bw/content_converter/asset_data.hpp"

#include <cstdint>
#include <string>
#include <string_view>

// Responsibility: the project-authored preview floor that
// `content_converter --dev-viewer-assets` writes (conversion.hpp, "Contract,
// --dev-viewer-assets"): its plane, its material and its grid texture,
// each built here as the data the converter's encoders take. Private to
// the tool; nothing here is game content, and nothing is read.
namespace bw::content_converter {

inline constexpr std::string_view kFloorMeshId = "development.preview.floor.mesh";
inline constexpr std::string_view kFloorMaterialId = "development.preview.floor.mesh.material.0";
inline constexpr std::string_view kFloorTextureId = "development.preview.floor.texture.grid";
// The authored description of the locomotion set the overlay carries.
inline constexpr std::string_view kLocomotionSetDescription = "chara/pw0/set/locomotion.txt";
inline constexpr std::string_view kLocomotionSetId = "remaster.chara.pw0.set.locomotion";

// Metres: the side of the square plane. It is the preview floor's extent
// (bw/development/preview/scene.hpp, kFloorExtent), stated again here
// because the converter is built in the configurations that hold no
// development component, so it cannot name that header.
inline constexpr float kFloorSide = 200.0F;
// Texels a side of the grid texture; the texture is one cell, one metre.
inline constexpr std::uint32_t kGridTexels = 64;

// The plane: one group, one draw of two triangles at z = 0, front faces
// up, its clusters built (clusters.hpp). Empty on success, else why not.
[[nodiscard]] std::string build_floor_mesh(MeshAssetData& out);
// Opaque, lit, roughness 1, no specular tint, its base colour the grid.
[[nodiscard]] MaterialAssetData floor_material();
// The grid, half-float linear texels with the full mip chain.
[[nodiscard]] TextureAssetData grid_texture();

} // namespace bw::content_converter

#endif

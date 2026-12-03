#ifndef BW_CONTENT_CONVERTER_DEFORMABLE_MESH_HPP
#define BW_CONTENT_CONVERTER_DEFORMABLE_MESH_HPP

#include "bw/content_converter/asset_data.hpp"

#include <vector>

// Responsibility: two mesh rules of the conversion (conversion.hpp), run
// on a model after the tangent handedness rule and before clusters and
// encoding. Private to the tool's library; the conversion test reaches
// them through the converted cache.
namespace bw::content_converter {

// "Morph sets, normal delta" (conversion.hpp): writes each target's normal
// delta from the group's rest positions, the target's position deltas and
// the group's triangles, the positions in the engine's frame with the
// export's triangle indices (character_import.hpp, "Frame"). The import
// builds each set from its group (character_import.hpp, contract 14), so
// its group's Position is float3, its vertex count is its group's and each
// target holds one delta a vertex; a set that does not is skipped, and the
// encoder or the consumer that pairs it with its group refuses it.
void write_morph_normal_deltas(const MeshAssetData& mesh,
                               std::vector<MorphTargetsData>& morph_sets);

// "Meshes, deformable streams": rewrites every group with BoneSlots or a
// morph set as Position, Normal and Tangent in stream 0, in that order,
// and every other attribute in stream 1 in the layout's order.
void split_deformable_streams(MeshAssetData& mesh);

} // namespace bw::content_converter

#endif

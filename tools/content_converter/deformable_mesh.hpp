#ifndef BW_CONTENT_CONVERTER_DEFORMABLE_MESH_HPP
#define BW_CONTENT_CONVERTER_DEFORMABLE_MESH_HPP

#include "bw/content_converter/asset_data.hpp"

#include <vector>

// Responsibility: three mesh rules of the conversion (conversion.hpp), run
// on a model after the tangent handedness rule and before clusters and
// encoding. Private to the tool's library; the conversion test reaches
// them through the converted cache.
namespace bw::content_converter {

// "Morph sets, normal delta": writes each target's normal delta from the
// group's rest positions, the target's position deltas and the group's
// triangles. The conversion has already failed by name (MorphDeltaInvalid)
// any set whose group's Position is not float3, whose vertex count is not
// its group's, or whose target does not hold one delta a vertex, so no
// such set reaches this function. A set whose group is not one of the
// mesh's is skipped; the encoder refuses it.
void write_morph_normal_deltas(const MeshAssetData& mesh,
                               std::vector<MorphTargetsData>& morph_sets);

// "Meshes, deformable streams": rewrites every group with BoneSlots or a
// morph set as Position, Normal and Tangent in stream 0, in that order,
// and every other attribute in stream 1 in the layout's order.
void split_deformable_streams(MeshAssetData& mesh);

// "Meshes, bone weights": rewrites every vertex whose four BoneWeights
// bytes sum to neither 0 nor 255 so that they sum to 255.
void rescale_bone_weights(MeshAssetData& mesh);

} // namespace bw::content_converter

#endif

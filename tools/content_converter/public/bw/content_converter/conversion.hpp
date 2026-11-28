#ifndef BW_CONTENT_CONVERTER_CONVERSION_HPP
#define BW_CONTENT_CONVERTER_CONVERSION_HPP
#include "bw/content/asset_id.hpp"
#include "bw/content/cooked_asset.hpp"
#include "bw/content/install.hpp"
#include "bw/content_converter/asset_data.hpp"
#include "bw/content_converter/texture_reader.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Responsibility: the conversion of an install into the converted-originals
// cache (docs/architecture/content.md, invariants 4, 6 and 7: converted on
// the player's machine into a local cache that records the install;
// deterministic; every asset carries its input hash and format version
// and is re-converted only when either changes) and the command line that
// drives it.
//
// Command line:
//   content_converter convert [--install DIR] --out DIR [--only PREFIX]
//       [--threads N] [--normal-green as-stored|flip] [--bc7-uber 0..4]
//   --install absent means Steam discovery (content install.hpp); --out
//   is the converted layer's directory, created if absent; --only limits
//   the assets written to ids with that prefix; --threads 0 (default) is
//   the hardware concurrency. Exit 0 when nothing failed, 1 when any asset
//   failed (the report still names every one), 2 on a usage error, an
//   install that does not locate or validate, an output directory that
//   cannot be written, a catalog that cannot be read, or a CrossOver
//   bottle listing the OS refuses during Steam discovery (named with the
//   OS message, never taken as no bottles). When the jobs ran before the
//   error (the cache record's write failed), the report is printed first,
//   then the error, and the exit is 2.
//
// Contract.
//   Plan: the container list is the union of the 25 .rat files' entries
//   (rat_index.hpp), sorted bytewise by relative path; one job per model
//   container (mesh, its materials, skeleton, morph sets) and one per
//   texture-holding container (every DDS and DDSC record), the model's
//   cloth and bodies with it ("Cloth and bodies" below); one per
//   character clip container (below); one per authored description
//   (below); containers of other kinds are counted as skipped by kind. plan_conversion is pure
//   over that list and decides by directory and name; a container of
//   another name that holds DDS or DDSC records (116 in the install)
//   becomes a Textures job in the run's index pass, which reads every
//   container once. The --only prefix is applied by the run, by asset id.
//   Ids: the mesh's id is the vfx2.mesh.create CALL's qualified name,
//   `model.<dir>.mesh`; materials, skeleton and shapes
//   by split_asset_id; a texture record by its qualified name, or the
//   container-record rule when it has none. Collisions: the first
//   container in catalog order keeps an id; a later container deriving
//   the same id fails, naming the first, and a losing model fails every
//   asset of it the prefix admits, split ids included; a texture id that
//   extends a mesh id (a path under the mesh's file) fails the texture.
//   Input hash (content::Hash, BLAKE3): over, in order, the format version
//   as 4 little-endian bytes, the kind, the id, then the bytes of every
//   source item in a fixed order: for a mesh, the mesh conversion revision
//   as the text "mesh-conversion <kMeshConversionRevision>", then
//   header.bin and every buffer record it names, in chunk order, plus the
//   two skeleton records, the morph records and, when the container has
//   one, `anim_mat.bin` (the names its track bindings take), and for a
//   model a description lists with a `garment`, the cloth items below;
//   for a cloth or a bodies asset, the text "cloth-conversion
//   <kClothConversionRevision>", the mesh's header.bin and buffer records,
//   the two skeleton records, and the description's `garment` statements
//   with the statements of their blocks, `body_min_size` and `cloth_wind`,
//   each as its line's words joined by one space, in file order (the cloth
//   items; the mesh takes the same); for a
//   material, the mapping revision as the text
//   "material-mapping <kMaterialMappingRevision>" (material_mapping.hpp),
//   the material's block bytes, the texture table's names, and the
//   descriptor and the PNG bytes of its base color texture record when it
//   has a BTX0 slot (the base alpha class the blend mode is mapped from is
//   a function of both), and the text "vertex-color 1" when the material
//   is written with that switch; for a skeleton, the text "skeleton-conversion
//   <kSkeletonConversionRevision>", its two records, the `_CPB` record of
//   its model's `controlpoint/controlpoint.cpr` when the install has one
//   (its control points, control_point_reader.hpp; a model with none is
//   written with none) and, when a description names it, the rig's id
//   (the skeleton
//   asset's bind field is written as BindBlock::B, the measured fact the
//   plan records; read_skeleton leaves it Unknown); for a texture, the
//   texture conversion revision as the text "texture-conversion
//   <kTextureConversionRevision>", then
//   the pipeline options that shape its bytes (the green convention and
//   the BC7 uber level, as text), then the descriptor and the PNG(s); for
//   morph targets, the mesh conversion revision text, the TS2V record and
//   its mesh's header.bin and buffer records (a split vertex of the mesh
//   repeats its delta). Every input that changes the output
//   bytes is in the hash, so a skip never keeps stale bytes.
//   Space. The original's data is left-handed: +y up, a character's left
//   along +x and its front along -z. The engine is right-handed, +y up
//   (bw/math/matrix/matrix4.hpp), and a model's front is along +z, its
//   left still along +x. Every reader of an original format gives its
//   output in the engine's space, the original's mirrored in z, so
//   nothing after a reader holds a left-handed value:
//     a point, a direction, a normal, a tangent's xyz, a translation or a
//     position delta (x, y, z) is written (x, y, -z);
//     a rotation (x, y, z, w) is written (-x, -y, z, w), the same turn
//     seen in the mirror; a scale is kept;
//     a triangle's indices (a, b, c) are written (a, c, b), so its
//     geometric normal stays on the side of its vertex normals;
//     a box's min and max are taken again from the mirrored corners.
//   The readers: mesh_reader.hpp (vertex streams, indices, bounds, morph
//   deltas), skeleton_reader.hpp (both blocks), clip_reader.hpp (bone
//   tracks), control_point_reader.hpp (the points). Texture coordinates,
//   weights, colours, weight tracks and texels have no side and are kept.
//   A description under `authored/` holds places and directions in the
//   original's space, and cook_rig mirrors them (rig_text.hpp, contract
//   2d).
//   Source: glTF 2.0 specification, 2021, section 3.3 "Coordinate System and Units" (right-handed,
//   +Y up, the front of an asset faces +Z)
//   Clips. A container `graphics/chara/<dir>/motion/compress/bundler.cpr`
//   or `.../motion/nocompress/bundler.cpr` is a Motion job: every `._ba`
//   record becomes a clip (clip_reader.hpp, read_motion_clip) of the
//   skeleton of `graphics/chara/<dir>/model/mesh.cpr`, whose id is the
//   name its `vfx.motion.create` CALL gives it, lower-cased
//   (`model.pw0.motion.compress.pw0_walk_l`); a compress clip's record
//   `<clip>.fp` in `motion/compress/Param/compressParam.cpr`, when there
//   is one, gives its events and blend times (clip_record_reader.hpp). A
//   container `.../shape/nocompress/bundler.cpr` is a Shapes job (`._sa`,
//   read_shape_clip) and `.../matanim/nocompress/bundler.cpr` under
//   `graphics/chara` a MaterialClips job (`._ma` with the container's
//   `.cil`, read_material_clip); each id is the list file's name for the
//   clip, lower-cased. Whether such a clip loops is not in the files: the
//   game marks the clips it asks for by a name with a leading '@' as not
//   looping. It asks for a character's numbered shape clips that way, so a
//   shape clip named `<directory>_<n>`, n a decimal number, does not
//   loop, and neither does `shape_m20_make`; every other shape clip and
//   every material clip loops. Motion sets of background objects and
//   effects, and material sets outside `graphics/chara`, are counted as
//   skipped by kind: nothing plays them yet.
//   One rule is the player character's: in every clip of `model.pw0` the
//   track of the bone named `Waist_direction` is written with the identity
//   rotation as its constant and no rotation keys. The game sets that
//   bone to identity each tick before anything reads it, and the yaw its
//   clips store there is a direction label, not a pose.
//   A clip fails by name with the reader's error and its track, the
//   record reader's error and its slot, or the encoder's failure; a clip
//   whose model has no skeleton fails as NoSkeleton, and one whose
//   model's container cannot be read or parsed fails with that
//   container's error, not as NoSkeleton. A `compressParam.cpr` that
//   exists and cannot be read or parsed fails every compress clip of the
//   character with its error: no clip is written without the events and
//   blend times its record holds. Tables a record
//   reader leaves unread are counted in the report's unmapped list as
//   `clip_record.<tag>`.
//   A clip with bone tracks is written with the bone names hash of its
//   model's skeleton (clip_asset.hpp).
//   Clip input hash: the text "clip-conversion <kClipConversionRevision>",
//   the clip's record, its `.fp` record when it has one, the `.cil` for a
//   material clip, and for a motion clip the two skeleton records.
//   Authored descriptions. The rig and clip set descriptions under
//   `tools/content_converter/authored/` are compiled into the converter,
//   each with its asset id: `chara/<name>/rig.txt` is
//   `remaster.chara.<name>.rig` (rig_text.hpp), one rig asset whatever
//   its `character` line lists, and
//   `chara/<name>/set/<set>.txt` is `remaster.chara.<name>.set.<set>`
//   (clip_set_text.hpp). A rig is cooked from its description alone and
//   reads no model. Its `character` line names the models played with
//   it: the skeleton of each, in `graphics/chara/<NAME>/` or, when the
//   install has none of that name, `concept/<NAME>/` (the player
//   character's other models, which hold no clips of their own and are
//   played with hers), found without regard to case, is written with the
//   rig's id (skeleton_asset.hpp, rule 7); a name two descriptions list
//   fails the later description. Each of those skeletons keeps its
//   control points as the model holds them. This is the converter's
//   knowledge of
//   which models share a rig; nothing at run time derives a rig from a
//   model's name. Input hash of a rig or a set: the text
//   "authored-conversion <kAuthoredConversionRevision>" and the
//   description's bytes. Nothing here reads the
//   original's executable: every value it holds that a description needs
//   is written in the description.
//   Cloth and bodies (bw/cloth/cloth_asset.hpp, bw/cloth/bodies_asset.hpp;
//   cloth_conversion.hpp, whose rule numbers these steps cite). For each
//   model a description's `character` line lists, when the description
//   states `body_min_size`, in this order, with the mesh and skeleton as
//   the readers give them, in the engine's space, at the bind pose:
//   1. Garment: for each `garment` statement, its sway bones are the
//      skeleton's bones its prefixes name; its triangles are those with a
//      vertex on one (cloth_conversion.hpp, "Terms"). A model with no
//      garment triangle gets no cloth asset, no bodies asset and no
//      binding, and that is not a failure. The body surface is the
//      triangles with no vertex on a sway bone of any garment or on a bone
//      a node of the description's chains drives (the hair). Steps 2 to 6
//      run for each garment alone.
//   2. One layer, about the vertical line through the model's origin
//      (rule 1).
//   3. The weld (rule 2).
//   4. W is the welded layer; its pieces are joined by the weld alone.
//   5. On W, the fixed vertices (rule 3) and each vertex's L, its distance
//      along W from them (rule 3).
//   6. The simulation sheet (rule 12) from W and L. The garments' sheets,
//      in statement order, are then the model's one particle set, "the
//      sheet" of the steps below, each piece with its garment's cone.
//   7. Weights (rule 4): the particles rule 12 marks fixed keep the
//      weights it gave them; every other is filled from the body surface.
//   8. The kinematic set is the fixed particles; max distances by the
//      garment's cone (rule 5), along the sheet.
//   9. Backstops (rule 6) against the body surface and the bodies as rule
//      10 fits them, before rules 13 and 14.
//  10. Tethers (rule 7).
//  11. Reference bone (rule 8) over the sheet's weights.
//  12. The render binding. The rendered vertices of the garment are the
//      vertices its triangles name, both layers, pleats and doubled panels
//      included, and with them each copy of one: a vertex that a triangle
//      of a draw holding a garment triangle names, that lies at exactly
//      the position of a vertex a garment triangle names (equal as
//      numbers, so 0 and -0 are one) and carries the
//      same bone weights (the same bones with the same weight bytes, in
//      any slot order). A copy is a vertex split off at a seam of normals
//      or texture coordinates whose own triangles have no vertex on a sway
//      bone. Each rendered vertex takes its binding to the sheet (rule 9)
//      from its own position, normal and tangent, so copies at one place
//      take one position binding and one blend and the layers of the cloth
//      stay together. A group that holds a rendered vertex is written with
//      a binding record for every vertex; a vertex of it that is not
//      rendered has blend 1 and particles 0 (a draw bound whole to one
//      bone among them: it stays that bone's). The vertices' bone weights
//      and the draws' bone maps are left as the mesh states them (rule
//      9a).
//      Source: Unreal Engine, f45729c0b6f0,
//      Engine/Source/Runtime/ClothingSystemRuntimeCommon/Private/ClothingAsset.cpp:614-654
//      (every vertex of the cloth's section is bound to the simulation mesh)
//      Difference: the source binds the whole section an author chose.
//      Here no author chooses one and a draw can hold the garment beside
//      surface that is not cloth (PW2's skirt draw holds its waist, on the
//      hips and spine alone), which the nearest sheet triangle would pull
//      along; so the set is the garment's triangles and their copies.
//  13. Bodies: fitted (rule 10) from the body surface at the
//      description's `body_min_size`, then under the garment (rule 13)
//      against the sheet's particles that are not fixed, with the cloth's
//      collision thickness and each body's own vertices, then those
//      in reach (rule 14) by the sheet's max distances; the bodies asset
//      holds those kept.
//  14. The collider (rule 16) from the body surface, its triangles' draws,
//      the sheet's max distances and the cloth's collision thickness; then
//      each particle's collision thickness (rule 17). The bodies asset
//      holds the collider; the cloth's particle records the thicknesses.
//   The bodies asset is `<mesh id>.bodies`; the cloth asset `<mesh
//   id>.cloth`, with the bodies id and the constants of
//   cloth_asset.hpp's layout, the wind the description's `cloth_wind`
//   with z negated. A model's garments share one constants record, and a
//   description's garments state the same `gravity`, `damping` and
//   `world_damping` (rig_text.hpp, GarmentInvalid), so the constants the
//   garment blocks state are any garment's: gravity its `gravity` with z
//   negated; damping 1 - (1 - VALUE)^(1 / (60 * kGarmentStepSeconds)),
//   its `damping` on the step's 1/60 s base; the linear velocity scale its
//   `world_damping` X Y Z, kept (a factor per axis, not a direction), and
//   the noise slope and offset its SLOPE and OFFSET. Every other constant
//   is the value cloth_asset.hpp's layout gives beside it. The mesh is
//   written with the cloth id (mesh_asset.hpp, rule 8). A model gets one cloth asset however many
//   garments it has (step 6).
//   Failures, each naming the model and failing its mesh, cloth and
//   bodies: ClothInputInvalid, with the reason, an input the rules take
//   as a precondition (cloth_conversion.hpp, "Terms") that the mesh or
//   skeleton breaks: a group holding a garment or body triangle with no
//   Position or Normal attribute or one of a type the conversion does not
//   read, or with BoneSlots or BoneWeights missing or of such a type; a
//   bone slot past its draw's bone map; a triangle or draw index past its group;
//   a bone index past the skeleton or past the sway flags; a bind
//   transform that is not invertible; a skeleton that gives no bind pose;
//   a vertex of a body triangle whose weights do not sum to 1 within
//   0.0001;
//   SheetEmpty (rule 12), a garment whose simulation sheet has no
//   triangle, with the garment's name; PieceNotFixed (rule 5) and
//   PieceUnmatched (rule 4), with the piece of the sheet; WeightsUnsolved
//   (rule 4), with the particle;
//   ClothTooManyParticles, a sheet over cloth::kMaxClothParticles
//   particles; NoBody (rules 10 and 14);
//   ClothNoReferenceBone, a sheet whose weighted bones share no bone on
//   their paths to the root. A description that fails to parse
//   (rig_text.hpp) fails its rig and, naming each model it lists, that
//   model's mesh, cloth and bodies.
//   Meshes, deformable streams: a group with BoneSlots or a morph set is
//   written with Position, Normal and Tangent in stream 0, in that order,
//   and every other attribute in stream 1 in the layout's order
//   (mesh_asset.hpp, rule 12); other groups keep their streams.
//   Meshes, bone weights: a vertex whose four weight bytes sum to
//   neither 0 nor 255 is written with them rescaled to sum to 255: each
//   becomes floor(w * 255 / sum), and what is then left to 255 is added
//   to the largest, the first of equals. The skinning sums the weights
//   as written (skinned_instances.hpp, contract 5), so a vertex whose
//   weights fall short is drawn toward the model's origin by the
//   shortfall. A vertex whose weights are all 0 is kept.
//   Source: glTF 2.0 specification, 2021, section 3.7.3.3 "Skinned Mesh Attributes" (a
//   vertex's joint weights sum to 1; normalized integer weights are adjusted
//   so they do)
//   Meshes, track bindings (mesh_asset.hpp, rule 14): for a character
//   mesh, each `TANM` chunk whose first word n is 0 or 1 gives, for every
//   draw of the material it follows, two bindings: track `<name>.u` to
//   parameter `texcoord<n>_offset_u` and `<name>.v` to
//   `texcoord<n>_offset_v`, `<name>` the entry of the mesh's
//   `anim_mat.bin` list at the chunk's second word: the offset the
//   original adds to the vertex's texture coordinate set n, which the
//   first base texture and the normal map read for n = 0 and the second
//   base texture for n = 1. A `TANM` whose first word is above 1 moves a
//   set the lit template does not read; it gives no binding and is
//   counted in the unmapped list as `mesh_chunk.TANM`.
//   Morph sets, normal delta (morph_targets_asset.hpp): for each target,
//   the vertex normals are computed from the target's positions (rest
//   plus delta) and from the rest positions by one function, the
//   normalized sum of the unit normals of the triangles that use the
//   vertex or a vertex at the same rest position, over the group's
//   triangles; the delta is the first less the second, and zero for a
//   vertex no triangle uses. A morph set whose group's position is not
//   float3, whose vertex count is not its group's, or whose target does
//   not hold one delta a vertex fails by name (MorphDeltaInvalid) with
//   its mesh; none is written with a zero normal delta in its place.
//   Meshes, clusters (build_clusters, clusters.hpp): after the tangent
//   handedness below is written, every mesh's draws are split into
//   clusters and one detail level by that header's contract, and the two
//   tables are encoded with the mesh (mesh_asset.hpp, rules 10 and 11). A
//   failure fails the mesh by name, with the ClusterError and its draw.
//   Meshes, tangent handedness (write_tangent_handedness, a pure function
//   of the mesh and its morph sets, run before either is encoded): every
//   tangent the content stores has w = +1, mirrored texture coordinates or
//   not, so the conversion writes the sign. The rule reads the reader's
//   output, in the engine's space. A triangle is three consecutive
//   indices of a draw's range, each plus the draw's base vertex. For each
//   triangle of a group whose layout has Tangent, with positions P, texture
//   coordinate set 0 as stored and the sum N of its three vertex normals:
//   h = sign((u1 - u0) * (v2 - v0) - (u2 - u0) * (v1 - v0)) *
//   sign(dot(cross(P1 - P0, P2 - P0), N)), which is the sign of
//   dot(cross(dP/du, dP/dv), N). A triangle has no h when its texture area
//   is under 1e-12 in magnitude, when dot(cross(P1 - P0, P2 - P0), N) is
//   zero, or when either is not finite; a group without Position, Normal
//   or TexCoord0 has no triangle with h. Each corner of a triangle with h
//   gets w = -h. A
//   vertex whose corners all agree takes that w; a vertex used only by
//   triangles without h, or by none, takes -1; a vertex whose corners
//   disagree keeps -1 and is copied once with +1, the copy placed after
//   the last vertex of the draw that holds the original, in the order the
//   originals appear, with every stream of the vertex repeated (stream 1
//   included) and, in every target of the group's morph set, its delta
//   repeated at the copy's place; each index of a triangle with h = -1
//   that named the original names the copy. A draw's vertex_count grows
//   by its copies and its min_index is kept; the base vertex of every
//   later draw of the group rises by the copies placed before it, so the
//   draws' vertex ranges stay disjoint (mesh_asset.hpp, rule 13) and no
//   index changes but those that name a copy. The stored tangent's xyz is kept; w is written as
//   -32767 or +32767. The normal map's two channels are kept as stored
//   (--normal-green as-stored is the rule for this content): with this w
//   the frame w * cross(normal, tangent) of the lit template has its
//   bitangent along -dP/dv, the frame the content's normal maps are read
//   in.
//   Each failure names its group (TangentHandednessError, one rule each):
//     TangentTypeUnsupported    a Tangent that is not short4n, which
//                               cannot hold the sign;
//     DrawOutOfRange            a draw's range past the group's indices,
//                               or an index naming a vertex past the
//                               group's count;
//     DrawRangesOverlap         two draws of the group share an index
//                               position, or a vertex that needs a copy,
//                               either of which could need two remaps;
//     MorphVertexCountMismatch  the morph set of a group whose layout has
//                               Tangent has another vertex count than
//                               the group;
//     VertexCountOverflow       the copies take the group past 65,535
//                               vertices.
//   On a failure the mesh and the morph sets are left partly written and
//   the run writes none of them: the mesh and every morph set of it fail
//   with the enumerator's name and the group.
//   Materials, vertex colour: a material of a character mesh
//   (`graphics/chara`) is mapped with vertex_color when every draw that
//   uses it comes from a group whose layout has Color0; the original
//   multiplies such a surface's colour and alpha by the vertex's. A
//   material with some draws from a group with Color0 and some without
//   fails by name (VertexColorMixed).
//   Omitted: vertex colours of meshes outside `graphics/chara`. Their
//   shaders in the original were not read, and no lit parameter is
//   written for them, as before.
//   Materials: a material's base alpha class is classify_base_alpha of
//   its BTX0 record's decoded PNG (material_mapping.hpp), Opaque for a
//   record whose texels are halfs (texture_reader.hpp, half_texels), and
//   NoTexture without a BTX0 slot; the PNG is decoded only when the
//   material is converted, not when it is skipped. A material whose BTX0
//   slot names a record that is not a 2D texture, is not indexed, whose
//   descriptor the texture plan refuses, or whose container, descriptor
//   or PNG cannot be read fails, naming which.
//   A material that map_material refuses fails with the error's name and
//   the name it gives, like any other failed asset.
//   Incremental: an output file that exists, parses, carries
//   kCookedFormatVersion and the same input hash is skipped unread
//   further; a material is skipped only when its unmapped fields file
//   also exists and parses, and that file is read to count its fields for
//   the report; anything else is rewritten.
//   Write: the whole file to "<path>.tmp" in the output directory, then
//   renamed over the destination, so a reader never sees a partial asset;
//   a failure removes the temporary. Directories are created as needed.
//   A material's unmapped fields file (material_mapping.hpp) is written
//   the same way, before the material's asset, at the asset's path with
//   kUnmappedFieldsSuffix appended; when that write fails the material
//   fails by name and its asset is not written. No asset id maps to that
//   path (a layer file ends with the cooked extension), nothing walks a
//   layer directory, and the game never opens it.
//   Parallel: jobs run on `threads` workers; each job's output depends on
//   its inputs alone, so the cache bytes are the same for any thread
//   count and any order; the report is sorted by id before it is printed.
//   Record: after the jobs, the converted cache record
//   (content layers.hpp) is written with the install path and the
//   graphics container count, last, so a cache without the record is one
//   whose conversion did not finish.
//   Report: converted, skipped (unchanged), skipped by kind, failed with
//   id and reason, unmapped fields with counts, the elapsed seconds and
//   bytes written; render_report prints it in that order, one line each,
//   each line carrying its count or its id and reason in decimal, the
//   seconds line last but one; the label wording is the tool's own and no
//   caller parses it. Deterministic but for the time line.
//   Determinism: two runs over the same install produce byte-identical
//   caches, record included.
//   Collision: one job per stage piece's hit container,
//   `graphics/bg/<stage>/terrain/<piece>/hit/cpe_hit.cpr`, decided by
//   plan_conversion from the path alone. The job reads the container's
//   `chit.bin` and `ehit.bin` records, builds the collision data and
//   writes one asset of kind Collision (hit_reader.hpp, contracts 2, 5
//   and 6). Its id is the container-record id of the container's path
//   with the record name `collision`
//   (content asset_id.hpp, asset_id_from_container_record). Its input
//   hash is over the format version, the kind, the id, the text
//   "collision-conversion <kCollisionConversionRevision>", then for
//   `chit.bin` and for `ehit.bin`, in that order, one byte saying whether
//   the record is there and its bytes when it is. A read, build or encode failure fails the asset
//   with the error's name and its shape or part. The shapes the build leaves out are counted in the
//   report under one label per class, on a build failure too. Hit containers of objects and
//   characters are counted as skipped by kind: their `phit.bin` records are the bodies of props and
//   characters, which nothing reads until those have bodies.
//
// Core guidelines read: CP.3 and CP.31 (jobs share nothing writable and
// carry their results by value), CP.23 (workers are joined before the
// report), E.27 (every failure is a named row, never a stop), I.1 (every
// path and option is an argument). Performance guidelines read: GDSA.8
// and GDSA.13 (work is partitioned by container, the unit of input, and
// grouped by kind), CACHE.1 (per-job state is per thread, nothing shared
// is written during the run), TLM.5 was read; the report is formatted once
// at the end.
namespace bw::content_converter {

enum class JobKind : std::uint8_t {
  Model,
  Textures,
  Other,
  Motion,
  Shapes,
  MaterialClips,
  // One authored description; `container` is its path under the authored
  // directory.
  Authored,
  // A stage piece's hit container.
  Collision,
};

struct ConversionJob {
  // Relative to the data root, '/' separators.
  std::string container{};
  JobKind kind{JobKind::Other};
};

struct ConvertOptions {
  std::optional<std::filesystem::path> install{};
  std::filesystem::path output{};
  std::string only_prefix{};
  std::uint32_t threads{};
  TexturePipelineOptions texture{};
};

enum class UsageError : std::uint8_t {
  None,
  UnknownCommand,
  UnknownOption,
  MissingValue,
  DuplicateOption,
  OutputMissing,
  BadNumber,
  BadNormalGreen,
};
struct ConvertParse {
  ConvertOptions options{};
  UsageError error{UsageError::None};
  // The argument concerned, or empty when none is (no arguments,
  // OutputMissing).
  std::string_view argument{};
  [[nodiscard]] bool ok() const noexcept { return error == UsageError::None; }
};
[[nodiscard]] ConvertParse parse_convert_arguments(std::span<const std::string_view> arguments);
inline constexpr std::string_view kConvertUsage =
    "content_converter convert [--install DIR] --out DIR [--only PREFIX] [--threads N] "
    "[--normal-green as-stored|flip] [--bc7-uber 0..4]";

// Numbers the mesh rules above: any change to them changes the number,
// and the number is in every mesh's and morph set's input hash, so a rule
// change reconverts meshes and nothing else.
// 8: a mesh carries its cloth id and its groups' bindings.
// 9: a garment's rendered vertices are bound to the simulation sheet.
inline constexpr std::uint32_t kMeshConversionRevision = 9;
// Numbers the skeleton reader's rules the same way. 4: no `carry`.
inline constexpr std::uint32_t kSkeletonConversionRevision = 4;
// Numbers the rules of "Cloth and bodies" above and of
// cloth_conversion.hpp the same way; it is in every cloth, bodies and
// garment mesh input hash. 2: seams, the simulation sheet sampled from
// the garment, and the bodies kept under the garment and in its reach.
// 3: the largest body under the garment with its ends carried out, the
// tethers' paths, small triangles in the weights, the inputs refused by
// name.
// 4: a rendered vertex's blend clamped to 0 to 1.
// 5: the garment's values in the constants.
// 6: the body-surface collider and each particle's collision thickness.
// 7: an ambiguous twin pair settled by its neighbours or dropped whole.
// 8: the twin search finds pairs whose corners match two to one.
// 9: pieces joined by the weld alone; a twin pair settled by each member's
// own edges.
// 10: a sheet column with rows under 0.66 of the spacing left out.
// 11: that fraction back to 0.25; an open piece keeps its own triangles.
// 12: a rendered vertex of the garment keeps the mesh's own weights.
// 13: a copy of a garment vertex, at its place with its weights, is bound
// with it.
// 14: the binding's normal and tangent tips are a centimetre out.
inline constexpr std::uint32_t kClothConversionRevision = 14;
// Numbers the texture rules of texture_reader.hpp the same way: it is in
// every texture's input hash, so a rule change reconverts textures.
inline constexpr std::uint32_t kTextureConversionRevision = 1;
// Numbers the clip rules and the authored description rules above the
// same way.
inline constexpr std::uint32_t kClipConversionRevision = 3;
// 5: the grammar loses `carry` and gains `garment` and `body_min_size`.
// 6: the grammar gains `group`, and a rig's layer records carry a group.
// 7: `garment` starts a block: its gravity, damping and world damping.
inline constexpr std::uint32_t kAuthoredConversionRevision = 7;
// Numbers the collision rules of hit_reader.hpp the same way: it is in
// every collision asset's input hash.
inline constexpr std::uint32_t kCollisionConversionRevision = 1;

enum class TangentHandednessError : std::uint8_t {
  None,
  TangentTypeUnsupported,
  DrawOutOfRange,
  DrawRangesOverlap,
  MorphVertexCountMismatch,
  VertexCountOverflow,
};
struct TangentHandednessResult {
  TangentHandednessError error{TangentHandednessError::None};
  // The group the error names; 0 when there is none.
  std::uint32_t group{};
  [[nodiscard]] bool ok() const noexcept { return error == TangentHandednessError::None; }
};
// The rule "Meshes, tangent handedness" above. `morph_sets` are the mesh's,
// each naming its group.
[[nodiscard]] TangentHandednessResult
write_tangent_handedness(MeshAssetData& mesh, std::vector<MorphTargetsData>& morph_sets);

// Pure: the jobs for a sorted container list, kinds decided by the
// container's directory and name (model/mesh.cpr is Model; texture/
// texture.cpr, shared_texture/*.cpr and cubemap/*.cpr are Textures; under
// graphics/chara, motion/compress/bundler.cpr and motion/nocompress/
// bundler.cpr are Motion, shape/nocompress/bundler.cpr Shapes and
// matanim/nocompress/bundler.cpr MaterialClips); the run's index pass adds
// any other container holding DDS or DDSC records, and one Authored job
// per compiled-in description, after the containers, in id order.
[[nodiscard]] std::vector<ConversionJob>
plan_conversion(std::span<const std::string> containers_sorted);

struct FailedAsset {
  std::string id{};
  std::string reason{};
};
struct UnmappedCount {
  std::string field{};
  std::uint64_t count{};
};
struct ConversionReport {
  std::uint64_t converted{};
  std::uint64_t skipped_unchanged{};
  std::uint64_t skipped_by_kind{};
  std::vector<FailedAsset> failed{};
  std::vector<UnmappedCount> unmapped{};
  std::uint64_t bytes_written{};
  double seconds{};
};
[[nodiscard]] std::string render_report(const ConversionReport& report);

enum class ConvertError : std::uint8_t {
  None,
  InstallNotLocated,
  OutputNotWritable,
  CatalogUnreadable,
};
// The report is filled only after the jobs ran; an error with an empty
// report means the run stopped before them, and the executable prints the
// report first when it is not empty. The executable's stderr names the
// error enumerator (install.hpp or ConvertError) and the path concerned.
struct ConvertResult {
  ConversionReport report{};
  ConvertError error{ConvertError::None};
  std::string detail{};
  [[nodiscard]] bool ok() const noexcept { return error == ConvertError::None; }
};

// The OS-bound run over a located install.
[[nodiscard]] ConvertResult run_conversion(const ConvertOptions& options,
                                           const content::InstallLocation& install);

// The input hash of a list of items, in order, as the contract states.
// Framing: the format version as 4 little-endian bytes, the kind as 4
// little-endian bytes, then the id and each item as an 8-byte
// little-endian length followed by its bytes; finish() is BLAKE3 of that
// buffer (content cooked_asset.hpp, hash_bytes), so a test can compute
// the expected value.
class InputHasher {
public:
  InputHasher(content::AssetKind kind, std::string_view id);
  void add(std::span<const std::byte> bytes);
  void add_text(std::string_view text);
  [[nodiscard]] content::Hash finish() const noexcept;

private:
  std::vector<std::byte> buffer_{};
};

} // namespace bw::content_converter

#endif
